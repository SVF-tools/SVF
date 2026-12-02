//===- GroupFlowSensitive.cpp -- Flow-sensitive analysis on GroupSVFG --------//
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

#include "WPA/GroupFlowSensitive.h"
#include "MSSA/SVFGBuilder.h"
#include "Util/Options.h"
#include "Util/PTAStat.h"
#include "WPA/Andersen.h"

#include <algorithm>
#include <chrono>
#include <tuple>

using namespace SVF;
using namespace SVFUtil;

namespace
{
double secondsSince(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}
} // namespace

GroupFlowSensitive::GroupFlowSensitive(PAG* pag, PTATY type)
    : BVDataPTAImpl(pag, type)
{
}

GroupFlowSensitive::~GroupFlowSensitive() = default;

void GroupFlowSensitive::analyze()
{
    initialize();
    solveConstraints();
    finalize();
}

void GroupFlowSensitive::initialize()
{
    PointerAnalysis::initialize();
    stat = new PTAStat(this);
    assert(!Options::ClusterFs() && !Options::PlainMappingFs() &&
           "GroupFlowSensitive: points-to set clustering is not supported");
    assert(Options::ReadAnder().empty() && Options::WriteAnder().empty() &&
           "GroupFlowSensitive: reading/writing points-to results is not supported");

    ander = AndersenWaveDiff::createAndersenWaveDiff(getPAG());

    auto start = std::chrono::steady_clock::now();
    SVFGBuilder builder;
    std::unique_ptr<MemSSA> mssa = builder.buildMSSA(ander, true);
    ownedGraph = std::make_unique<GroupSVFG>(*mssa, true);
    graph = ownedGraph.get();
    // The graph keeps copies of the memory regions' points-to sets.
    mssa.reset();
    buildTime = secondsSince(start);
    graphBytes = graph->memoryBytes();
}

void GroupFlowSensitive::solveConstraints()
{
    auto start = std::chrono::steady_clock::now();
    do
    {
        numOfIteration++;
        callGraphSCC->find();
        initWorklist();
        solveWorklist();
    }
    while (updateCallGraph(getIndirectCallsites()));
    solveTime = secondsSince(start);
}

void GroupFlowSensitive::finalize()
{
    if (print_stat)
    {
        SVFUtil::outs() << PTAName() << ": members " << graph->getMemberNum()
                        << ", graph " << graphBytes / 1048576.0 << " MiB"
                        << ", build " << buildTime << " s, solve " << solveTime
                        << " s, iterations " << numOfIteration
                        << ", processed " << numOfProcessed << "\n";
    }
    BVDataPTAImpl::finalize();
}

namespace
{
/// Position of a node kind in the SVFG's node creation order
/// (VFG::addVFGNodes, then SVFG::addSVFGNodesForAddrTakenVars).
u32_t creationRank(SVFValue::GNodeK k)
{
    switch (k)
    {
    case SVFValue::NPtr: return 0;
    case SVFValue::Addr: return 1;
    case SVFValue::Copy: return 2;
    case SVFValue::Gep: return 3;
    case SVFValue::Load: return 4;
    case SVFValue::Store: return 5;
    case SVFValue::AParm: return 6;
    case SVFValue::ARet: return 7;
    case SVFValue::FParm: return 8;
    case SVFValue::FRet: return 9;
    case SVFValue::TIntraPhi: return 10;
    case SVFValue::TInterPhi: return 10;
    case SVFValue::BinaryOp: return 11;
    case SVFValue::UnaryOp: return 12;
    case SVFValue::Branch: return 13;
    case SVFValue::Cmp: return 14;
    case SVFValue::MPhi: return 15;
    case SVFValue::MIntraPhi: return 15;
    case SVFValue::MInterPhi: return 15;
    case SVFValue::FPIN: return 16;
    case SVFValue::FPOUT: return 17;
    case SVFValue::APIN: return 18;
    case SVFValue::APOUT: return 19;
    default: return 20;
    }
}
} // namespace

/*!
 * Seed the FIFO worklist with every member, as FlowSensitive does with
 * WPAFSSolver::SCCDetect + WPASolver::initWorklist: SCCs in the order Tarjan's
 * algorithm completes them, the members of one SCC in descending ID order.
 *
 * Roots are visited in the SVFG's node creation order (by kind, then by
 * statement or variable). The order matters for results where the SVFG has
 * no def-use edge: a copy of a constant (e.g. inttoptr) reads the
 * constant's points-to set without an edge from its Addr node, so the Addr
 * node has to be processed first, as it is in the SVFG.
 */
void GroupFlowSensitive::initWorklist()
{
    const u32_t n = graph->getMemberNum();
    std::vector<MemberID> roots(n);
    std::vector<std::tuple<u32_t, u32_t, u32_t>> sortKey(n);
    for (MemberID m = 0; m < n; ++m)
    {
        roots[m] = m;
        if (!isKept(m))
            continue;
        const SVFValue::GNodeK k = graph->getKind(m);
        u32_t a = graph->getKey(m), b = 0;
        if (k == SVFValue::Addr || k == SVFValue::Copy || k == SVFValue::Gep ||
                k == SVFValue::Load || k == SVFValue::Store)
        {
            // SVFStmt sets are ordered by (kind, source, destination).
            a = graph->getStmt(m)->getSrcID();
            b = graph->getStmt(m)->getDstID();
        }
        sortKey[m] = std::make_tuple(creationRank(k), a, b);
    }
    std::stable_sort(roots.begin(), roots.end(), [&](MemberID x, MemberID y)
    {
        return sortKey[x] < sortKey[y];
    });
    std::vector<std::tuple<u32_t, u32_t, u32_t>>().swap(sortKey);

    // Iterative Tarjan.
    std::vector<u32_t> index(n, 0), low(n, 0);
    std::vector<bool> onStack(n, false);
    std::vector<MemberID> stack;
    std::vector<std::pair<MemberID, std::vector<MemberID>>> frames;
    u32_t counter = 0;
    auto open = [&](MemberID v)
    {
        index[v] = low[v] = ++counter;
        stack.push_back(v);
        onStack[v] = true;
        std::vector<MemberID> succs;
        graph->forEachSucc(v, [&](const GroupSVFG::Edge& e)
        {
            if (followInSCC(e) && isKept(e.dst))
                succs.push_back(e.dst);
        });
        // Visit successors in their stored order.
        std::reverse(succs.begin(), succs.end());
        frames.emplace_back(v, std::move(succs));
    };
    for (MemberID root : roots)
    {
        if (index[root] || !isKept(root))
            continue;
        open(root);
        while (!frames.empty())
        {
            auto& [v, succs] = frames.back();
            if (!succs.empty())
            {
                const MemberID w = succs.back();
                succs.pop_back();
                if (!index[w])
                    open(w);
                else if (onStack[w])
                    low[v] = std::min(low[v], index[w]);
                continue;
            }
            const MemberID done = v;
            frames.pop_back();
            if (!frames.empty())
            {
                const MemberID parent = frames.back().first;
                low[parent] = std::min(low[parent], low[done]);
            }
            if (low[done] != index[done])
                continue;
            std::vector<MemberID> scc;
            MemberID w;
            do
            {
                w = stack.back();
                stack.pop_back();
                onStack[w] = false;
                scc.push_back(w);
            }
            while (w != done);
            std::sort(scc.begin(), scc.end(), std::greater<MemberID>());
            for (MemberID x : scc)
                worklist.push(x);
        }
    }
}

void GroupFlowSensitive::solveWorklist()
{
    while (!worklist.empty())
        processNode(worklist.pop());
}

void GroupFlowSensitive::processNode(MemberID m)
{
    numOfProcessed++;
    if (processMember(m))
        propagate(m);
    df()->clearAllDFOutUpdatedVar(m);
}

/// FlowSensitive::processSVFGNode
bool GroupFlowSensitive::processMember(MemberID m)
{
    switch (graph->getKind(m))
    {
    case SVFValue::Addr:
        return processAddr(m);
    case SVFValue::Copy:
        return processCopy(m);
    case SVFValue::Gep:
        return processGep(m);
    case SVFValue::Load:
        return processLoad(m);
    case SVFValue::Store:
        return processStore(m);
    case SVFValue::TIntraPhi:
    case SVFValue::TInterPhi:
        return processPhi(m);
    case SVFValue::FPIN:
    case SVFValue::FPOUT:
    case SVFValue::APIN:
    case SVFValue::APOUT:
    case SVFValue::MPhi:
    case SVFValue::MIntraPhi:
    case SVFValue::MInterPhi:
    case SVFValue::AParm:
    case SVFValue::FParm:
    case SVFValue::ARet:
    case SVFValue::FRet:
    case SVFValue::NPtr:
        return true;
    case SVFValue::Cmp:
    case SVFValue::BinaryOp:
    case SVFValue::UnaryOp:
    case SVFValue::Branch:
        return false;
    default:
        assert(false && "unexpected kind of GroupSVFG member");
        return false;
    }
}

void GroupFlowSensitive::propagate(MemberID m)
{
    graph->forEachSucc(m, [&](const GroupSVFG::Edge& e)
    {
        if (isKept(e.dst) && propAlongEdge(e))
            worklist.push(e.dst);
    });
}

/// FlowSensitive::propFromSrcToDst
bool GroupFlowSensitive::propAlongEdge(const GroupSVFG::Edge& edge)
{
    switch (edge.kind)
    {
    case GroupSVFG::IntraDir:
    case GroupSVFG::CallDir:
    case GroupSVFG::RetDir:
    {
        // Actual-param -> formal-param and formal-ret -> actual-ret pass the
        // top-level pointer's points-to set; other direct edges only signal
        // that the source's definition changed.
        const SVFValue::GNodeK srcKind = graph->getKind(edge.src);
        if (srcKind == SVFValue::AParm)
        {
            assert(graph->getKind(edge.dst) == SVFValue::FParm && "expecting a formal param node");
            return unionPts(graph->getParamVar(edge.dst)->getId(),
                            getPts(graph->getParamVar(edge.src)->getId()));
        }
        if (srcKind == SVFValue::FRet)
        {
            assert(graph->getKind(edge.dst) == SVFValue::ARet && "expecting an actual return node");
            return unionPts(graph->getParamVar(edge.dst)->getId(),
                            getPts(graph->getParamVar(edge.src)->getId()));
        }
        return true;
    }
    default:
    {
        bool changed = false;
        for (NodeID ptd : *edge.label)
        {
            if (propVarPtsFromSrcToDst(ptd, edge.src, edge.dst))
                changed = true;
            if (isFieldInsensitive(ptd))
                for (NodeID field : getAllFieldsObjVars(ptd))
                    if (propVarPtsFromSrcToDst(field, edge.src, edge.dst))
                        changed = true;
        }
        return changed;
    }
    }
}

bool GroupFlowSensitive::propVarPtsFromSrcToDst(NodeID var, MemberID src, MemberID dst)
{
    if (graph->getKind(src) == SVFValue::Store)
        return df()->updateDFInFromOut(src, var, dst, var);
    return df()->updateDFInFromIn(src, var, dst, var);
}

bool GroupFlowSensitive::processAddr(MemberID m)
{
    const SVFStmt* addr = graph->getStmt(m);
    NodeID srcID = addr->getSrcID();
    if (isFieldInsensitive(srcID))
        srcID = getFIObjVar(srcID);
    return addPts(addr->getDstID(), srcID);
}

bool GroupFlowSensitive::processCopy(MemberID m)
{
    const SVFStmt* copy = graph->getStmt(m);
    return unionPts(copy->getDstID(), copy->getSrcID());
}

bool GroupFlowSensitive::processPhi(MemberID m)
{
    const MultiOpndStmt* phi = SVFUtil::cast<MultiOpndStmt>(graph->getStmt(m));
    bool changed = false;
    const NodeID res = phi->getResID();
    for (const ValVar* op : phi->getOpndVars())
        if (unionPts(res, getPts(op->getId())))
            changed = true;
    return changed;
}

bool GroupFlowSensitive::processGep(MemberID m)
{
    const GepStmt* gepStmt = SVFUtil::cast<GepStmt>(graph->getStmt(m));
    const PointsTo& srcPts = getPts(graph->getStmt(m)->getSrcID());
    PointsTo tmpDstPts;
    if (gepStmt->isVariantFieldGep())
    {
        for (NodeID o : srcPts)
        {
            if (isBlkObjOrConstantObj(o))
            {
                tmpDstPts.set(o);
                continue;
            }
            setObjFieldInsensitive(o);
            tmpDstPts.set(getFIObjVar(o));
        }
    }
    else
    {
        for (NodeID o : srcPts)
        {
            if (isBlkObjOrConstantObj(o) || isFieldInsensitive(o))
            {
                tmpDstPts.set(o);
                continue;
            }
            tmpDstPts.set(getGepObjVar(o, gepStmt->getAccessPath().getConstantStructFldIdx()));
        }
    }
    return unionPts(graph->getStmt(m)->getDstID(), tmpDstPts);
}

bool GroupFlowSensitive::processLoad(MemberID m)
{
    const LoadStmt* load = SVFUtil::cast<LoadStmt>(graph->getStmt(m));
    bool changed = false;
    const NodeID dstVar = graph->getStmt(m)->getDstID();
    const PointsTo& srcPts = getPts(graph->getStmt(m)->getSrcID());
    if (load->getLHSVar()->isPointer())
    {
        for (NodeID ptd : srcPts)
        {
            if (pag->isConstantObj(ptd))
                continue;
            if (df()->updateTLVPts(m, ptd, dstVar))
                changed = true;
            if (isFieldInsensitive(ptd))
                for (NodeID field : getAllFieldsObjVars(ptd))
                    if (df()->updateTLVPts(m, field, dstVar))
                        changed = true;
        }
    }
    return changed;
}

bool GroupFlowSensitive::processStore(MemberID m)
{
    const StoreStmt* store = SVFUtil::cast<StoreStmt>(graph->getStmt(m));
    const PointsTo& dstPts = getPts(graph->getStmt(m)->getDstID());
    // See FlowSensitive::processStore: a store with an empty pointer points-to
    // set is not processed, so a later strong update is not lost.
    if (dstPts.empty())
        return false;

    bool changed = false;
    if (!getPts(graph->getStmt(m)->getSrcID()).empty() && store->getRHSVar()->isPointer())
    {
        for (NodeID ptd : dstPts)
        {
            if (pag->isConstantObj(ptd))
                continue;
            if (df()->updateATVPts(graph->getStmt(m)->getSrcID(), m, ptd))
                changed = true;
        }
    }

    NodeID singleton;
    if (isStrongUpdate(m, singleton))
    {
        hasSU.set(m);
        if (df()->updateAllDFOutFromIn(m, singleton, true))
            changed = true;
    }
    else
    {
        hasSU.reset(m);
        if (df()->updateAllDFOutFromIn(m, 0, false))
            changed = true;
    }
    return changed;
}

bool GroupFlowSensitive::isStrongUpdate(MemberID m, NodeID& singleton)
{
    const PointsTo& dstCPSet = getPts(graph->getStmt(m)->getDstID());
    if (dstCPSet.count() != 1)
        return false;
    singleton = *dstCPSet.begin();
    // Strong update can be made if this points-to target is not heap, array
    // or field-insensitive.
    return !isHeapMemObj(singleton) && !isArrayMemObj(singleton) &&
           !pag->getBaseObject(singleton)->isFieldInsensitive() &&
           !isLocalVarInRecursiveFun(singleton);
}

/// FlowSensitive::updateCallGraph
bool GroupFlowSensitive::updateCallGraph(const CallSiteToFunPtrMap& callsites)
{
    CallEdgeMap newEdges;
    onTheFlyCallGraphSolve(callsites, newEdges);

    // Bound the new edges by the Andersen's call graph.
    const CallEdgeMap& andersCallEdgeMap = ander->getIndCallMap();
    for (auto& [cs, funs] : newEdges)
    {
        auto andersIt = andersCallEdgeMap.find(cs);
        if (andersIt == andersCallEdgeMap.end())
        {
            funs.clear();
            continue;
        }
        for (auto it = funs.begin(); it != funs.end();)
        {
            if (andersIt->second.find(*it) == andersIt->second.end())
                it = funs.erase(it);
            else
                ++it;
        }
    }

    std::vector<GroupSVFG::NewEdge> edges;
    for (const auto& [cs, funs] : newEdges)
        for (const FunObjVar* fun : funs)
            graph->connectCallerAndCallee(cs, fun, edges);
    if (kept != nullptr)
        edges.erase(std::remove_if(edges.begin(), edges.end(), [&](const GroupSVFG::NewEdge& e)
    {
        return !isKept(e.src) || !isKept(e.dst);
    }), edges.end());
    updateConnectedNodes(edges);
    return !newEdges.empty();
}

/// FlowSensitive::updateConnectedNodes
void GroupFlowSensitive::updateConnectedNodes(const std::vector<GroupSVFG::NewEdge>& edges)
{
    for (const GroupSVFG::NewEdge& edge : edges)
    {
        const SVFValue::GNodeK dstKind = graph->getKind(edge.dst);
        if (dstKind == SVFValue::TIntraPhi || dstKind == SVFValue::TInterPhi)
        {
            worklist.push(edge.dst);
        }
        else if (dstKind == SVFValue::FPIN || dstKind == SVFValue::APOUT)
        {
            bool changed = false;
            for (NodeID ptd : edge.label)
            {
                if (propVarPtsAfterCGUpdated(ptd, edge.src, edge.dst))
                    changed = true;
                if (isFieldInsensitive(ptd))
                    for (NodeID field : getAllFieldsObjVars(ptd))
                        if (propVarPtsAfterCGUpdated(field, edge.src, edge.dst))
                            changed = true;
            }
            if (changed)
                worklist.push(edge.dst);
        }
    }
}

bool GroupFlowSensitive::propVarPtsAfterCGUpdated(NodeID var, MemberID src, MemberID dst)
{
    if (graph->getKind(src) == SVFValue::Store)
        return df()->updateAllDFInFromOut(src, var, dst, var);
    return df()->updateAllDFInFromIn(src, var, dst, var);
}
