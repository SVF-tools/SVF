//===- GroupThreadAwareVFG.cpp -- SlicedMTA's thread-aware VFG on GroupSVFG --//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2026>  <Yulei Sui>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
//===----------------------------------------------------------------------===//

#include "MTA/GroupThreadAwareVFG.h"
#include "Graphs/ThreadCallGraph.h"
#include "MSSA/MemSSA.h"
#include "MTA/MTASVFGBuilder.h"
#include "Util/PTAStat.h"
#include "WPA/Andersen.h"
#include "WPA/GroupFlowSensitive.h"

#include <deque>

using namespace SVF;

namespace
{
/// StmtVFGNode kinds.
bool isStmtKind(SVFValue::GNodeK k)
{
    return k == SVFValue::Addr || k == SVFValue::Copy || k == SVFValue::Gep ||
           k == SVFValue::Store || k == SVFValue::Load;
}

/// FSMPTA: flow-sensitive solving of the members of a slice of an already
/// built thread-aware GroupSVFG.
class GroupFSMPTA final : public GroupFlowSensitive
{
public:
    GroupFSMPTA(AndersenWaveDiff& pre, GroupSVFG& g, const NodeBS* keptMembers)
        : GroupFlowSensitive(pre.getPAG()), pre(&pre), external(&g)
    {
        kept = keptMembers;
    }

    void initialize() override
    {
        PointerAnalysis::initialize();
        stat = new PTAStat(this);
        // SlicedMTA reports its own summary (as FSMPTA does).
        disablePrintStat();
        ander = pre;
        graph = external;
    }

    const std::string PTAName() const override
    {
        return "GroupFSMPTA";
    }

private:
    AndersenWaveDiff* pre;
    GroupSVFG* external;
};
} // namespace

GroupThreadAwareVFG::GroupThreadAwareVFG(AndersenWaveDiff* a, MHP* m, LockAnalysis* l)
    : ander(a), mhp(m), lock(l)
{
    // The thread-aware memory SSA: forks forward the spawnee's REF set,
    // joins expose its MOD set (MTASVFGBuilder::createMRGenerator).
    MTASVFGBuilder builder(mhp, lock, MTASVFGBuilder::InterferenceEdgeMode::SlicingOnly);
    std::unique_ptr<MemSSA> mssa = builder.buildMSSA(ander, true);
    graph = std::make_unique<GroupSVFG>(*mssa, true);
    connectJoinEdges(*mssa);
    // The pre-analysis overlay is sliced, never solved: no edge labels.
    labelEdges = false;
    recordQueries = true;
    connectMHPEdges();
}

GroupThreadAwareVFG::~GroupThreadAwareVFG() = default;

/// MTASVFGBuilder::connectThreadJoinEdges
void GroupThreadAwareVFG::connectJoinEdges(MemSSA& mssa)
{
    ThreadCallGraph* tcg = SVFUtil::dyn_cast<ThreadCallGraph>(mssa.getPTA()->getCallGraph());
    if (tcg == nullptr)
        return;
    ICFG* icfg = PAG::getPAG()->getICFG();
    for (const auto& [fun, mus] : mssa.getFunToRetMuSetMap())
    {
        if (mus.empty())
            continue;
        ThreadCallGraph::InstSet joinSites;
        tcg->getJoinSites(tcg->getCallGraphNode(fun), joinSites);
        for (const CallICFGNode* cs : joinSites)
            if (mssa.hasCHI(cs))
                graph->addRetBinding(icfg->getFunExitICFGNode(fun)->getId(),
                                     cs->getRetICFGNode()->getId());
    }
}

const ICFGNode* GroupThreadAwareVFG::stmtICFGNode(MemberID m) const
{
    return graph->getStmt(m)->getICFGNode();
}

NodeID GroupThreadAwareVFG::addrPtr(MemberID m) const
{
    const SVFStmt* stmt = graph->getStmt(m);
    return isStore(m) ? stmt->getDstID() : stmt->getSrcID();
}

GroupThreadAwareVFG::MemberID GroupThreadAwareVFG::stmtMember(const SVFStmt* stmt) const
{
    SVFValue::GNodeK k;
    switch (stmt->getEdgeKind())
    {
    case SVFStmt::Addr:
        k = SVFValue::Addr;
        break;
    case SVFStmt::Copy:
        k = SVFValue::Copy;
        break;
    case SVFStmt::Gep:
        k = SVFValue::Gep;
        break;
    case SVFStmt::Load:
        k = SVFValue::Load;
        break;
    case SVFStmt::Store:
        k = SVFValue::Store;
        break;
    default:
        return GroupSVFG::NoMember;
    }
    if (stmt->getICFGNode() == nullptr)
        return GroupSVFG::NoMember;
    return graph->findMember(stmt->getICFGNode()->getId(), k, stmt->getEdgeID());
}

void GroupThreadAwareVFG::forEachThreadVFQuery(const QueryVisitor& visit) const
{
    for (const auto& [edge, witnesses] : queries)
        visit(edge.first, edge.second, stmtICFGNode(edge.first), stmtICFGNode(edge.second),
              witnesses);
}

NodeBS GroupThreadAwareVFG::dataDependence(const OrderedSet<const SVFStmt*>& seeds) const
{
    NodeBS visited;
    std::deque<MemberID> worklist;
    auto enqueue = [&](MemberID m)
    {
        if (m != GroupSVFG::NoMember && !visited.test(m))
        {
            visited.set(m);
            worklist.push_back(m);
        }
    };
    PAG* pag = PAG::getPAG();
    for (const SVFStmt* stmt : seeds)
    {
        enqueue(stmtMember(stmt));
        NodeID ptr = 0;
        if (const LoadStmt* load = SVFUtil::dyn_cast<LoadStmt>(stmt))
            ptr = load->getRHSVarID();
        else if (const StoreStmt* store = SVFUtil::dyn_cast<StoreStmt>(stmt))
            ptr = store->getLHSVarID();
        if (ptr != 0)
            if (const ValVar* v = SVFUtil::dyn_cast<ValVar>(pag->getGNode(ptr)))
                enqueue(graph->getDef(v));
    }
    while (!worklist.empty())
    {
        const MemberID m = worklist.front();
        worklist.pop_front();
        graph->forEachPred(m, [&](const GroupSVFG::Edge& e)
        {
            enqueue(e.src);
        });
    }
    return visited;
}

void GroupThreadAwareVFG::collectStmtICFGNodes(const NodeBS& ids,
        std::set<const ICFGNode*>& out) const
{
    const u32_t n = graph->getMemberNum();
    for (NodeID m : ids)
    {
        if (m >= n || !isStmtKind(graph->getKind(m)))
            continue;
        if (const ICFGNode* node = stmtICFGNode(m))
            out.insert(node);
    }
}

/// FSMPTA::buildExecutionDependencyClosure
NodeBS GroupThreadAwareVFG::executionClosure(AndersenWaveDiff* pre, const NodeBS& ids) const
{
    NodeBS closure = ids;
    std::deque<MemberID> worklist;
    for (NodeID m : ids)
        worklist.push_back(m);
    auto enqueue = [&](MemberID m)
    {
        if (m != GroupSVFG::NoMember && !closure.test(m))
        {
            closure.set(m);
            worklist.push_back(m);
        }
    };
    NodeBS demandedVars;
    auto demand = [&](const SVFVar* var)
    {
        const ValVar* val = var ? SVFUtil::dyn_cast<ValVar>(var) : nullptr;
        if (val == nullptr || !val->isPointer() || demandedVars.test(val->getId()))
            return;
        demandedVars.set(val->getId());
        enqueue(graph->getDef(val));
    };

    PAG* pag = PAG::getPAG();
    const ICFG* icfg = pag->getICFG();
    Set<const CallICFGNode*> indirectSites;
    Set<const FunObjVar*> indirectTargets;
    for (const auto& [cs, funPtr] : pag->getIndirectCallsites())
    {
        demand(pag->getGNode(funPtr));
        indirectSites.insert(cs);
    }
    for (const auto& [cs, targets] : pre->getIndCallMap())
        for (const FunObjVar* target : targets)
            indirectTargets.insert(target);

    const u32_t n = graph->getMemberNum();
    for (MemberID m = 0; m < n; ++m)
    {
        const SVFValue::GNodeK k = graph->getKind(m);
        const u32_t g = graph->getGroup(m);
        const ICFGNode* loc = g < icfg->getTotalNodeNum() ? icfg->getICFGNode(g) : nullptr;
        const CallICFGNode* cs = nullptr;
        if (loc == nullptr)
            ;
        else if (const CallICFGNode* call = SVFUtil::dyn_cast<CallICFGNode>(loc))
            cs = call;
        else if (const RetICFGNode* ret = SVFUtil::dyn_cast<RetICFGNode>(loc))
            cs = ret->getCallICFGNode();
        bool boundary = false;
        switch (k)
        {
        case SVFValue::AParm:
        case SVFValue::ARet:
        case SVFValue::APIN:
        case SVFValue::APOUT:
            boundary = cs != nullptr && indirectSites.count(cs);
            break;
        case SVFValue::FParm:
        case SVFValue::FRet:
        case SVFValue::FPIN:
        case SVFValue::FPOUT:
            boundary = loc != nullptr && indirectTargets.count(loc->getFun());
            break;
        case SVFValue::MInterPhi:
            boundary = cs != nullptr ? indirectSites.count(cs) > 0
                       : (loc != nullptr && indirectTargets.count(loc->getFun()) > 0);
            break;
        case SVFValue::Gep:
            boundary = SVFUtil::cast<GepStmt>(graph->getStmt(m))->isVariantFieldGep();
            break;
        default:
            break;
        }
        if (boundary)
            enqueue(m);
    }

    while (!worklist.empty())
    {
        const MemberID m = worklist.front();
        worklist.pop_front();
        graph->forEachPred(m, [&](const GroupSVFG::Edge& e)
        {
            enqueue(e.src);
        });
        // Top-level pointers read while m is processed (collectNodeInputDependencies).
        switch (graph->getKind(m))
        {
        case SVFValue::Copy:
        case SVFValue::Gep:
        case SVFValue::Load:
            demand(graph->getStmt(m)->getSrcNode());
            break;
        case SVFValue::Store:
            demand(graph->getStmt(m)->getDstNode());
            demand(graph->getStmt(m)->getSrcNode());
            break;
        case SVFValue::TIntraPhi:
        case SVFValue::TInterPhi:
            for (const ValVar* op : SVFUtil::cast<MultiOpndStmt>(graph->getStmt(m))->getOpndVars())
                demand(op);
            break;
        case SVFValue::AParm:
        case SVFValue::FRet:
            demand(graph->getParamVar(m));
            break;
        default:
            break;
        }
    }
    return closure;
}

void GroupThreadAwareVFG::replaceOverlay(MHP* m, LockAnalysis* l, const NodeBS* s,
        const CandidateList* c)
{
    graph->clearMHPEdges();
    mhp = m;
    lock = l;
    scope = s;
    candidates = c;
    recordQueries = false;
    labelEdges = true;
    queries.clear();
    predCache.clear();
    succCache.clear();
    headCache.clear();
    tailCache.clear();
    connectMHPEdges();
    scope = nullptr;
    candidates = nullptr;
}

std::unique_ptr<BVDataPTAImpl> GroupThreadAwareVFG::solve(AndersenWaveDiff& pre, const NodeBS* kept)
{
    auto solver = std::make_unique<GroupFSMPTA>(pre, *graph, kept);
    solver->analyze();
    return solver;
}

void GroupThreadAwareVFG::addTDEdge(MemberID src, MemberID dst, MemberID srcAcc, MemberID dstAcc)
{
    assert(inScope(src) && inScope(dst) && "thread-aware overlay edge escaped its scope");
    NodeBS label;
    if (labelEdges)
    {
        PointsTo pts = ander->getPts(addrPtr(srcAcc));
        pts &= ander->getPts(addrPtr(dstAcc));
        label = pts.toNodeBS();
    }
    graph->addMHPEdge(src, dst, label);
}

const NodeBS& GroupThreadAwareVFG::predecessors(MemberID m)
{
    auto found = predCache.find(m);
    if (found != predCache.end())
        return found->second;
    NodeBS result, visited;
    std::vector<MemberID> worklist;
    auto visitPreds = [&](MemberID x)
    {
        graph->forEachPred(x, [&](const GroupSVFG::Edge& e)
        {
            if (e.kind >= GroupSVFG::IntraInd && e.kind != GroupSVFG::MHPInd &&
                    inScope(e.src) && !visited.test(e.src))
            {
                visited.set(e.src);
                worklist.push_back(e.src);
            }
        });
    };
    visitPreds(m);
    while (!worklist.empty())
    {
        const MemberID x = worklist.back();
        worklist.pop_back();
        if (isStore(x))
            result.set(x);
        else
            visitPreds(x);
    }
    return predCache[m] = std::move(result);
}

const NodeBS& GroupThreadAwareVFG::successors(MemberID m)
{
    auto found = succCache.find(m);
    if (found != succCache.end())
        return found->second;
    NodeBS result, visited;
    std::vector<MemberID> worklist;
    auto visitSuccs = [&](MemberID x)
    {
        graph->forEachSucc(x, [&](const GroupSVFG::Edge& e)
        {
            if (e.kind >= GroupSVFG::IntraInd && e.kind != GroupSVFG::MHPInd &&
                    inScope(e.dst) && !visited.test(e.dst))
            {
                visited.set(e.dst);
                worklist.push_back(e.dst);
            }
        });
    };
    visitSuccs(m);
    while (!worklist.empty())
    {
        const MemberID x = worklist.back();
        worklist.pop_back();
        if (isStore(x) || isLoad(x))
            result.set(x);
        else
            visitSuccs(x);
    }
    return succCache[m] = std::move(result);
}

bool GroupThreadAwareVFG::isHeadOfSpan(MemberID m)
{
    auto found = headCache.find(m);
    if (found != headCache.end())
        return found->second;
    bool head = true;
    for (NodeID p : predecessors(m))
        if (lock->isInSameSpan(stmtICFGNode(p), stmtICFGNode(m)))
        {
            head = false;
            break;
        }
    return headCache[m] = head;
}

bool GroupThreadAwareVFG::isTailOfSpan(MemberID m)
{
    assert(isStore(m) && "tail test only for stores");
    auto found = tailCache.find(m);
    if (found != tailCache.end())
        return found->second;
    bool tail = true;
    for (NodeID s : successors(m))
        if (!isLoad(s) && lock->isInSameSpan(stmtICFGNode(s), stmtICFGNode(m)))
        {
            tail = false;
            break;
        }
    return tailCache[m] = tail;
}

/// MTASVFGBuilder::recordThreadVFSource
void GroupThreadAwareVFG::recordQuery(MemberID src, MemberID dst, bool commonLock)
{
    Set<const ICFGNode*>& query = queries[ {src, dst}];
    if (!commonLock)
        return;
    const ICFGNode* srcNode = stmtICFGNode(src);
    const ICFGNode* dstNode = stmtICFGNode(dst);
    for (NodeID s : successors(src))
        if (isStore(s) && lock->isInSameSpan(stmtICFGNode(s), srcNode))
            query.insert(stmtICFGNode(s));
    for (NodeID p : predecessors(dst))
        if (lock->isInSameSpan(stmtICFGNode(p), dstNode))
            query.insert(stmtICFGNode(p));
}

void GroupThreadAwareVFG::handleStoreLoad(MemberID store, MemberID load)
{
    const ICFGNode* storeNode = stmtICFGNode(store);
    const ICFGNode* loadNode = stmtICFGNode(load);
    if (!mhp->mayHappenInParallel(storeNode, loadNode))
        return;
    const bool commonLock = lock->isProtectedByCommonLock(storeNode, loadNode);
    if (recordQueries)
        recordQuery(store, load, commonLock);
    if (!commonLock || (isTailOfSpan(store) && isHeadOfSpan(load)))
        addTDEdge(store, load, store, load);
}

void GroupThreadAwareVFG::handleStoreStore(MemberID first, MemberID second)
{
    const ICFGNode* firstNode = stmtICFGNode(first);
    const ICFGNode* secondNode = stmtICFGNode(second);
    if (!mhp->mayHappenInParallel(firstNode, secondNode))
        return;
    const bool commonLock = lock->isProtectedByCommonLock(firstNode, secondNode);
    if (recordQueries)
    {
        recordQuery(first, second, commonLock);
        recordQuery(second, first, commonLock);
    }
    if (commonLock)
    {
        if (isTailOfSpan(first) && isHeadOfSpan(second))
            addTDEdge(first, second, first, second);
        if (isTailOfSpan(second) && isHeadOfSpan(first))
            addTDEdge(second, first, first, second);
    }
    else
    {
        addTDEdge(first, second, first, second);
        addTDEdge(second, first, first, second);
    }
}

/// MTASVFGBuilder::connectMHPEdges
void GroupThreadAwareVFG::connectMHPEdges()
{
    if (candidates != nullptr)
    {
        OrderedSet<std::pair<MemberID, MemberID>> doneStorePairs;
        for (const auto& c : *candidates)
        {
            const MemberID src = c.sourceNodeId, dst = c.destinationNodeId;
            assert(isStore(src) && "thread-aware candidate source must be a store");
            assert(inScope(src) && inScope(dst) && "thread-aware candidate escaped its scope");
            if (isLoad(dst))
                handleStoreLoad(src, dst);
            else if (isStore(dst) &&
                     doneStorePairs.insert({std::min(src, dst), std::max(src, dst)}).second)
                handleStoreStore(src, dst);
        }
        return;
    }

    std::vector<MemberID> stores, loads;
    const u32_t n = graph->getMemberNum();
    for (MemberID m = 0; m < n; ++m)
    {
        if (!(isStore(m) || isLoad(m)) || stmtICFGNode(m) == nullptr || !inScope(m))
            continue;
        (isStore(m) ? stores : loads).push_back(m);
    }
    Map<NodeID, NodeBS> objToStores, objToLoads;
    for (MemberID s : stores)
        for (NodeID o : ander->getPts(addrPtr(s)))
            objToStores[o].set(s);
    for (MemberID l : loads)
        for (NodeID o : ander->getPts(addrPtr(l)))
            objToLoads[o].set(l);

    for (MemberID s : stores)
    {
        NodeBS candLoads, candStores;
        for (NodeID o : ander->getPts(addrPtr(s)))
        {
            candStores |= objToStores[o];
            auto it = objToLoads.find(o);
            if (it != objToLoads.end())
                candLoads |= it->second;
        }
        for (NodeID l : candLoads)
            handleStoreLoad(s, l);
        for (NodeID t : candStores)
            if (t > s)
                handleStoreStore(s, t);
    }
}
