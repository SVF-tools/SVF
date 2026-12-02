//===- SrcSnkDDA.cpp -- Source-sink analysis of SABER -----------------------//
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

#include "SABER/SrcSnkDDA.h"
#include "MSSA/SVFGBuilder.h"
#include "SABER/SaberCheckerAPI.h"
#include "Util/Options.h"
#include "WPA/Andersen.h"

using namespace SVF;
using namespace SVFUtil;

namespace
{
inline bool isCallKind(SVFG::EdgeKind k)
{
    return k == SVFG::CallDir || k == SVFG::CallInd;
}
inline bool isRetKind(SVFG::EdgeKind k)
{
    return k == SVFG::RetDir || k == SVFG::RetInd;
}
inline bool isIndKind(SVFG::EdgeKind k)
{
    return k >= SVFG::IntraInd;
}
} // namespace

SrcSnkDDA::SrcSnkDDA()
    : pag(PAG::getPAG()), condAllocator(std::make_unique<SaberCondAllocator>())
{
    finalCond = condAllocator->getFalseCond();
}

SrcSnkDDA::~SrcSnkDDA() = default;

//===----------------------------------------------------------------------===//
// Graph
//===----------------------------------------------------------------------===//

void SrcSnkDDA::initialize()
{
    ander = AndersenWaveDiff::createAndersenWaveDiff(pag);
    callgraph = ander->getCallGraph();
    buildGraph(!Options::SABERFULLSVFG());
    condAllocator->allocate();
    initSrcs();
    initSnks();
}

void SrcSnkDDA::buildGraph(bool ptrOnly)
{
    {
        SVFGBuilder builder;
        std::unique_ptr<MemSSA> mssa = builder.buildMSSA(ander, ptrOnly);
        graph = std::make_unique<SVFG>(*mssa, ptrOnly);
    }
    collectGlobals();
    rmDerefDirEdges();
    rmIncomingEdgeForSUStore();
    addExtActualParmNodes();

    std::vector<SVFG::NewEdge> edges;
    for (const auto& [cs, funs] : ander->getIndCallMap())
        for (const FunObjVar* fun : funs)
            graph->connectCallerAndCallee(cs, fun, edges);
}

void SrcSnkDDA::collectGlobals()
{
    NodeVector worklist;
    for (const auto& [id, var] : *pag)
    {
        if (SVFUtil::isa<DummyValVar, DummyObjVar>(var))
            continue;
        if (const GepObjVar* gepobj = SVFUtil::dyn_cast<GepObjVar>(var))
            if (SVFUtil::isa<DummyObjVar>(pag->getSVFVar(gepobj->getBaseNode())))
                continue;
        if ((isa<ObjVar>(var) && isa<GlobalObjVar>(pag->getBaseObject(id))) ||
                (isa<ValVar>(var) && isa<GlobalValVar>(pag->getBaseValVar(id))))
            worklist.push_back(id);
    }
    Map<NodeID, PointsTo> cache;
    while (!worklist.empty())
    {
        const NodeID id = worklist.back();
        worklist.pop_back();
        globs.set(id);
        for (NodeID o : ander->getPts(id))
            globs |= collectPtsChain(o, cache);
    }
}

/// Points-to closure of id (globals reachable from it).
PointsTo& SrcSnkDDA::collectPtsChain(NodeID id, Map<NodeID, PointsTo>& cache)
{
    const NodeID baseId = pag->getBaseObjVarID(id);
    auto it = cache.find(baseId);
    if (it != cache.end())
        return it->second;
    PointsTo& pts = cache[baseId];
    if (!Options::CollectExtRetGlobals() && ander->isFIObjNode(baseId))
    {
        const ValVar* valVar = SVFUtil::dyn_cast<ValVar>(pag->getSVFVar(baseId));
        if (valVar && valVar->getICFGNode() && SVFUtil::isExtCall(valVar->getICFGNode()))
            return pts;
    }
    pts |= pag->getFieldsAfterCollapse(baseId);
    FIFOWorkList<NodeID> worklist;
    for (NodeID o : pts)
        worklist.push(o);
    while (!worklist.empty())
    {
        const NodeID n = worklist.pop();
        for (NodeID o : ander->getPts(n))
            pts |= collectPtsChain(o, cache);
    }
    return pts;
}

bool SrcSnkDDA::accessGlobal(const SVFVar* var) const
{
    PointsTo pts = ander->getPts(var->getId());
    pts.set(var->getId());
    return pts.intersects(globs);
}

/// Remove the direct edge from a dereferenced pointer's definition to the
/// load or store dereferencing it.
void SrcSnkDDA::rmDerefDirEdges()
{
    for (MemberID m = 0; m < graph->getMemberNum(); ++m)
    {
        const SVFValue::GNodeK k = graph->getKind(m);
        if (k != SVFValue::Store && k != SVFValue::Load)
            continue;
        const SVFStmt* stmt = graph->getStmt(m);
        const ValVar* ptr = SVFUtil::cast<ValVar>(k == SVFValue::Store ? stmt->getDstNode() : stmt->getSrcNode());
        const MemberID def = graph->getDef(ptr);
        const u32_t n = graph->removeInEdges(m, [&](const SVFG::Edge& e)
        {
            return e.src == def && e.kind == SVFG::IntraDir;
        });
        (void)n;
        assert(n == 1 && "Edge not found!");
        if (accessGlobal(ptr))
            globalMembers.set(m);
    }
}

bool SrcSnkDDA::isStrongUpdate(MemberID store) const
{
    const PointsTo& dstCPSet = ander->getPts(graph->getStmt(store)->getDstID());
    if (dstCPSet.count() != 1)
        return false;
    const NodeID singleton = *dstCPSet.begin();
    return !ander->isHeapMemObj(singleton) && !ander->isArrayMemObj(singleton) &&
           !pag->getBaseObject(singleton)->isFieldInsensitive() &&
           !ander->isLocalVarInRecursiveFun(singleton);
}

/// A strong-update store does not receive indirect values.
void SrcSnkDDA::rmIncomingEdgeForSUStore()
{
    for (MemberID m = 0; m < graph->getMemberNum(); ++m)
    {
        if (graph->getKind(m) != SVFValue::Store || !isStrongUpdate(m))
            continue;
        graph->removeInEdges(m, [&](const SVFG::Edge& e)
        {
            if (!isIndKind(e.kind))
                return false;
            if (graph->getKind(e.src) == SVFValue::Store)
                removedSUVFEdges[e.src].insert(m);
            return true;
        });
    }
}

/// Extra actual parameters for the arguments of deallocation calls.
void SrcSnkDDA::addExtActualParmNodes()
{
    for (const auto& [cs, args] : pag->getCallSiteArgsMap())
    {
        CallGraph::FunctionSet callees;
        callgraph->getCallees(cs, callees);
        for (const FunObjVar* fun : callees)
        {
            if (!SaberCheckerAPI::getCheckerAPI()->isMemDealloc(fun) &&
                    !SaberCheckerAPI::getCheckerAPI()->isFClose(fun))
                continue;
            for (const ValVar* arg : args)
            {
                if (!arg->isPointer())
                    continue;
                const NodeID x = graph->getMemberNum() + extraParms.size();
                const MemberID def = graph->getDef(arg);
                assert(def != SVFG::NoMember && "argument without a definition");
                extraParms.push_back(ExtraParm{arg, cs, def});
                extraParmOf[std::make_pair(arg->getId(), cs)] = x;
                extraSuccs[def].push_back(x);
            }
        }
    }
}

SVFValue::GNodeK SrcSnkDDA::getKind(NodeID n) const
{
    return isExtraNode(n) ? SVFValue::AParm : graph->getKind(n);
}

const ICFGNode* SrcSnkDDA::getICFGNode(NodeID n) const
{
    if (isExtraNode(n))
        return extraParms[n - graph->getMemberNum()].cs;
    const u32_t g = graph->getGroup(n);
    const ICFG* icfg = pag->getICFG();
    return g < icfg->getTotalNodeNum() ? icfg->getICFGNode(g) : nullptr;
}

/// ProgSlice::getSVFGNodeBB
const SVFBasicBlock* SrcSnkDDA::getBB(NodeID n) const
{
    if (getKind(n) == SVFValue::NPtr)
        return nullptr;
    return getICFGNode(n)->getBB();
}

const SVFVar* SrcSnkDDA::getValue(NodeID n) const
{
    if (isExtraNode(n))
        return extraParms[n - graph->getMemberNum()].var;
    return graph->getValue(n);
}

const FunObjVar* SrcSnkDDA::getFun(NodeID n) const
{
    return getICFGNode(n)->getFun();
}

NodeID SrcSnkDDA::getDef(const ValVar* var) const
{
    const MemberID m = graph->getDef(var);
    assert(m != SVFG::NoMember && "no definition");
    return m;
}

NodeID SrcSnkDDA::getActualParm(const ValVar* arg, const CallICFGNode* cs) const
{
    auto it = extraParmOf.find(std::make_pair(arg->getId(), cs));
    if (it != extraParmOf.end())
        return it->second;
    const MemberID m = graph->findMember(cs->getId(), SVFValue::AParm, arg->getId());
    assert(m != SVFG::NoMember && "no actual parameter");
    return m;
}

NodeID SrcSnkDDA::getStmtNode(const SVFStmt* stmt) const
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
        assert(false && "unexpected statement");
        abort();
    }
    const MemberID m = graph->findMember(stmt->getICFGNode()->getId(), k, stmt->getEdgeID());
    assert(m != SVFG::NoMember && "no statement node");
    return m;
}

//===----------------------------------------------------------------------===//
// Traversal (SrcSnkDDA)
//===----------------------------------------------------------------------===//

void SrcSnkDDA::analyze()
{
    initialize();
    ContextCond::setMaxCxtLen(Options::CxtLimit());
    for (NodeID src : sources)
    {
        setCurSlice(src);
        forwardTraverse(src);
        // Reaching a global: assume the memory is used until the program exits.
        if (!reachGlobal)
        {
            for (NodeID sink : sliceSinks)
                backwardTraverse(sink);
            if (allPathReachableSolve())
                allReachable = true;
        }
        reportBug();
    }
}

void SrcSnkDDA::setCurSlice(NodeID src)
{
    source = src;
    sliceSinks.clear();
    forwardSlice.clear();
    backwardSlice.clear();
    partialReachable = allReachable = reachGlobal = false;
    conds.clear();
    finalCond = condAllocator->getFalseCond();
    forwardVisited.clear();
    backwardVisited.clear();
}

void SrcSnkDDA::forwardTraverse(NodeID src)
{
    FIFOWorkList<CxtDPItem> worklist;
    worklist.push(CxtDPItem(src, ContextCond()));
    while (!worklist.empty())
    {
        const CxtDPItem item = worklist.pop();
        const NodeID n = item.getCurNodeID();
        if (isSink(n))
        {
            sliceSinks.insert(n);
            forwardSlice.insert(n);
            partialReachable = true;
        }
        else
            forwardSlice.insert(n);

        forEachSucc(n, [&](NodeID dst, SVFG::EdgeKind k, CallSiteID csId)
        {
            CxtDPItem newItem(dst, item.getContexts());
            if (isGlobalNode(dst) || reachGlobal)
            {
                reachGlobal = true;
                return;
            }
            if (isCallKind(k))
                newItem.pushContext(csId);
            else if (isRetKind(k) && !newItem.matchContext(csId))
                return;
            if (!forwardVisited[dst].insert(newItem).second)
                return;
            worklist.push(newItem);
        });
    }
}

/// Backward without contexts: the forward traversal matched them.
void SrcSnkDDA::backwardTraverse(NodeID sink)
{
    FIFOWorkList<NodeID> worklist;
    worklist.push(sink);
    while (!worklist.empty())
    {
        const NodeID n = worklist.pop();
        if (forwardSlice.count(n))
            backwardSlice.insert(n);
        forEachPred(n, [&](NodeID src, SVFG::EdgeKind, CallSiteID)
        {
            if (backwardVisited.insert(src).second)
                worklist.push(src);
        });
    }
}

/// SrcSnkDDA::isInAWrapper
bool SrcSnkDDA::isInAWrapper(NodeID src, CallSiteSet& csSet)
{
    bool reachFunExit = false;
    FIFOWorkList<NodeID> worklist;
    worklist.push(src);
    NodeBS visited;
    u32_t step = 0;
    while (!worklist.empty())
    {
        const NodeID n = worklist.pop();
        if (visited.test(n))
            continue;
        visited.set(n);
        if (step++ > Options::MaxStepInWrapper())
            return false;
        bool fail = false;
        forEachSucc(n, [&](NodeID succ, SVFG::EdgeKind k, CallSiteID csId)
        {
            if (fail)
                return;
            if (k == SVFG::CallDir)
            {
                fail = true;
            }
            else if (k == SVFG::RetDir)
            {
                reachFunExit = true;
                csSet.insert(callgraph->getCallSite(csId));
            }
            else if (k == SVFG::IntraDir)
            {
                // Keep following intra-procedural copies of the value.
                switch (getKind(succ))
                {
                case SVFValue::Copy:
                case SVFValue::Gep:
                case SVFValue::TIntraPhi:
                case SVFValue::TInterPhi:
                case SVFValue::FRet:
                case SVFValue::ARet:
                case SVFValue::Store:
                    worklist.push(succ);
                    break;
                default:
                    break;
                }
            }
            else if (k == SVFG::IntraInd)
            {
                // One level of store-load.
                const SVFValue::GNodeK sk = getKind(succ);
                if (sk == SVFValue::Load || sk == SVFValue::MIntraPhi)
                    worklist.push(succ);
            }
            else
                fail = true;
        });
        if (fail)
            return false;
    }
    return reachFunExit;
}

//===----------------------------------------------------------------------===//
// Path conditions (ProgSlice)
//===----------------------------------------------------------------------===//

SrcSnkDDA::Condition SrcSnkDDA::getVFCond(NodeID n) const
{
    auto it = conds.find(n);
    return it == conds.end() ? condAllocator->getFalseCond() : it->second;
}

bool SrcSnkDDA::setVFCond(NodeID n, const Condition& cond)
{
    auto it = conds.find(n);
    if (it != conds.end() && condAllocator->isEquivalentBranchCond(it->second, cond))
        return false;
    conds[n] = cond;
    return true;
}

void SrcSnkDDA::setCurEvalNode(NodeID n)
{
    Set<const SVFVar*> succValues;
    forEachSucc(n, [&](NodeID succ, SVFG::EdgeKind, CallSiteID)
    {
        succValues.insert(getValue(succ));
    });
    condAllocator->setCurEvalValues(getValue(n), std::move(succValues));
}

/// ProgSlice::AllPathReachableSolve
bool SrcSnkDDA::allPathReachableSolve()
{
    FIFOWorkList<NodeID> worklist;
    worklist.push(source);
    setVFCond(source, condAllocator->getTrueCond());
    while (!worklist.empty())
    {
        const NodeID n = worklist.pop();
        setCurEvalNode(n);
        const Condition invalidCond = computeInvalidCondFromRemovedSUVFEdge(n);
        const Condition cond = getVFCond(n);
        forEachSucc(n, [&](NodeID succ, SVFG::EdgeKind k, CallSiteID csId)
        {
            if (!backwardSlice.count(succ))
                return;
            const SVFBasicBlock* nodeBB = getBB(n);
            const SVFBasicBlock* succBB = getBB(succ);
            condAllocator->clearCFCond();
            Condition vfCond;
            if (isCallKind(k))
                vfCond = condAllocator->ComputeInterCallVFGGuard(nodeBB, succBB,
                         callgraph->getCallSite(csId)->getParent());
            else if (isRetKind(k))
                vfCond = condAllocator->ComputeInterRetVFGGuard(nodeBB, succBB,
                         callgraph->getCallSite(csId)->getParent());
            else
                vfCond = condAllocator->ComputeIntraVFGGuard(nodeBB, succBB);
            vfCond = condAllocator->condAnd(vfCond, condAllocator->condNeg(invalidCond));
            const Condition succPathCond = condAllocator->condAnd(cond, vfCond);
            if (setVFCond(succ, condAllocator->condOr(getVFCond(succ), succPathCond)))
                worklist.push(succ);
        });
    }
    return isSatisfiableForAll();
}

/// ProgSlice::computeInvalidCondFromRemovedSUVFEdge
SrcSnkDDA::Condition SrcSnkDDA::computeInvalidCondFromRemovedSUVFEdge(NodeID cur)
{
    Set<const SVFBasicBlock*> validOutBBs;
    forEachSucc(cur, [&](NodeID succ, SVFG::EdgeKind, CallSiteID)
    {
        if (backwardSlice.count(succ))
            validOutBBs.insert(getBB(succ));
    });
    Condition invalidCond = condAllocator->getFalseCond();
    auto it = removedSUVFEdges.find(cur);
    if (it != removedSUVFEdges.end())
        for (MemberID succ : it->second)
            if (!validOutBBs.count(getBB(succ)))
            {
                condAllocator->clearCFCond();
                invalidCond = condAllocator->condOr(invalidCond,
                                                    condAllocator->ComputeIntraVFGGuard(getBB(cur), getBB(succ)));
            }
    return invalidCond;
}

bool SrcSnkDDA::isSatisfiableForAll()
{
    Condition guard = condAllocator->getFalseCond();
    for (NodeID sink : sliceSinks)
        guard = condAllocator->condOr(guard, getVFCond(sink));
    finalCond = guard;
    return condAllocator->isAllPathReachable(guard);
}

bool SrcSnkDDA::isSatisfiableForPairs()
{
    for (auto it = sliceSinks.begin(); it != sliceSinks.end(); ++it)
        for (auto sit = it; sit != sliceSinks.end(); ++sit)
        {
            if (*it == *sit)
                continue;
            const Condition guard = condAllocator->condAnd(getVFCond(*sit), getVFCond(*it));
            if (!condAllocator->isEquivalentBranchCond(guard, condAllocator->getFalseCond()))
            {
                finalCond = guard;
                return false;
            }
        }
    return true;
}

void SrcSnkDDA::evalFinalCond2Event(GenericBug::EventStack& eventStack) const
{
    for (NodeID e : condAllocator->exactCondElem(finalCond))
    {
        const ICFGNode* tinst = condAllocator->getCondInst(e);
        const u32_t taken = condAllocator->isNegCond(e) ? 0 : 1;
        eventStack.push_back(SVFBugEvent(SVFBugEvent::Branch | ((taken << 4) & BRANCHFLAGMASK), tinst));
    }
}

std::string SrcSnkDDA::evalFinalCond() const
{
    std::stringstream rawstr;
    Set<std::string> locations;
    for (NodeID e : condAllocator->exactCondElem(finalCond))
    {
        const ICFGNode* tinst = condAllocator->getCondInst(e);
        locations.insert(tinst->getSourceLoc() + (condAllocator->isNegCond(e) ? "|False" : "|True"));
    }
    for (const std::string& loc : locations)
        rawstr << "\t\t  --> (" << loc << ") \n";
    return rawstr.str();
}
