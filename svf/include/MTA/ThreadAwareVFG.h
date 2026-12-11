//===- ThreadAwareVFG.h -- SlicedMTA's thread-aware value-flow graph -------//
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

/*
 * ThreadAwareVFG.h
 *
 * VFG_pre: a pointer-only SVFG built from the thread-aware memory SSA of
 * MTASVFGBuilder. After the build
 *  - each start routine's FormalOUTs are connected to the ActualOUTs at the
 *    sites joining it (a return binding from the routine's exit group to the
 *    join's return group), and
 *  - thread interference (MHP) edges store -> load and store <-> store are
 *    added as a replaceable overlay, pruned by the lock-span head/tail tests.
 * It gives SlicedMTA and its slicers the node IDs (SVFG member IDs), the
 * [THREAD-VF] candidate queries, backward data dependence, the FSMPTA
 * execution-dependency closure, overlay replacement, and FSMPTA (flow-
 * sensitive analysis on the graph, restricted to the members of a slice).
 */

#ifndef INCLUDE_MTA_THREADAWAREVFG_H_
#define INCLUDE_MTA_THREADAWAREVFG_H_

#include "Graphs/SVFG.h"
#include "MTA/MTASVFGBuilder.h"

#include <functional>
#include <memory>

namespace SVF
{

class AndersenWaveDiff;
class BVDataPTAImpl;
class LockAnalysis;
class MHP;

class ThreadAwareVFG
{
public:
    typedef SVFG::MemberID MemberID;
    typedef MTASVFGBuilder::ThreadVFCandidateList CandidateList;
    /// (source, destination, source ICFG node, destination ICFG node,
    /// lock-span witnesses)
    typedef std::function<void(NodeID, NodeID, const ICFGNode*, const ICFGNode*,
                               const Set<const ICFGNode*>&)> QueryVisitor;

    ThreadAwareVFG(AndersenWaveDiff* ander, MHP* mhp, LockAnalysis* lock);
    ~ThreadAwareVFG();

    u32_t getNodeNum() const
    {
        return graph->getMemberNum();
    }
    size_t getThreadAwareEdgeCount() const
    {
        return graph->getMHPEdgeNum();
    }
    /// The [THREAD-VF] candidate edges recorded while building VFG_pre.
    void forEachThreadVFQuery(const QueryVisitor& visit) const;
    /// Members reachable backward over every value-flow edge from the
    /// statement members of the seeds and the definitions of their address
    /// pointers (MTASlicerBase::computeDataDependenceSVFGNodes).
    NodeBS dataDependence(const OrderedSet<const SVFStmt*>& seeds) const;
    /// ICFG nodes of the statement members among ids.
    void collectStmtICFGNodes(const NodeBS& ids, std::set<const ICFGNode*>& out) const;
    /// FSMPTA execution-dependency closure of ids.
    NodeBS executionClosure(AndersenWaveDiff* ander, const NodeBS& ids) const;
    /// Replace the interference overlay with one built from the main-phase
    /// MHP and lock analyses, within scope (null: the whole graph), from
    /// candidates only if given.
    void replaceOverlay(MHP* mhp, LockAnalysis* lock, const NodeBS* scope,
                        const CandidateList* candidates);
    /// Run FSMPTA on the members in kept (null: all members).
    std::unique_ptr<BVDataPTAImpl> solve(AndersenWaveDiff& ander, const NodeBS* kept);

    void dump(const std::string& name) const
    {
        graph->dump(name);
    }

    inline const SVFG* getSVFG() const
    {
        return graph.get();
    }

private:
    inline bool inScope(MemberID m) const
    {
        return scope == nullptr || scope->test(m);
    }
    inline bool isStore(MemberID m) const
    {
        return graph->getKind(m) == SVFValue::Store;
    }
    inline bool isLoad(MemberID m) const
    {
        return graph->getKind(m) == SVFValue::Load;
    }
    const ICFGNode* stmtICFGNode(MemberID m) const;
    /// Address pointer of a load or store member.
    NodeID addrPtr(MemberID m) const;
    MemberID stmtMember(const SVFStmt* stmt) const;

    void connectJoinEdges(MemSSA& mssa);
    void connectMHPEdges();
    void handleStoreLoad(MemberID store, MemberID load);
    void handleStoreStore(MemberID first, MemberID second);
    void recordQuery(MemberID src, MemberID dst, bool commonLock);
    void addTDEdge(MemberID src, MemberID dst, MemberID srcAcc, MemberID dstAcc);

    /// Lock-span head/tail tests (MTASVFGBuilder): stores reaching m backward
    /// and stores/loads reached forward over non-MHP indirect edges.
    //@{
    const NodeBS& predecessors(MemberID m);
    const NodeBS& successors(MemberID m);
    bool isHeadOfSpan(MemberID m);
    bool isTailOfSpan(MemberID m);
    //@}

    std::unique_ptr<SVFG> graph;
    AndersenWaveDiff* ander;
    MHP* mhp;
    LockAnalysis* lock;

    /// Overlay construction state.
    const NodeBS* scope = nullptr;
    const CandidateList* candidates = nullptr;
    bool recordQueries = true;
    bool labelEdges = false;
    Map<std::pair<MemberID, MemberID>, Set<const ICFGNode*>> queries;
    Map<MemberID, NodeBS> predCache, succCache;
    Map<MemberID, bool> headCache, tailCache;
};

} // End namespace SVF

#endif /* INCLUDE_MTA_THREADAWAREVFG_H_ */
