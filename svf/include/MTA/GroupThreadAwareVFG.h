//===- GroupThreadAwareVFG.h -- SlicedMTA's thread-aware VFG on GroupSVFG ----//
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
 * GroupThreadAwareVFG.h
 *
 * VFG_pre ("mta -mta-group-svfg") as a pointer-only GroupSVFG built from the
 * thread-aware memory SSA of MTASVFGBuilder. As MTASVFGBuilder does for an
 * SVFG, after the build
 *  - each start routine's FormalOUTs are connected to the ActualOUTs at the
 *    sites joining it (a return binding from the routine's exit group to the
 *    join's return group), and
 *  - thread interference (MHP) edges store -> load and store <-> store are
 *    added as a replaceable overlay, pruned by the lock-span head/tail tests.
 * Node IDs are GroupSVFG member IDs. FSMPTA is GroupFlowSensitive solving the
 * members of a slice.
 */

#ifndef INCLUDE_MTA_GROUPTHREADAWAREVFG_H_
#define INCLUDE_MTA_GROUPTHREADAWAREVFG_H_

#include "Graphs/GroupSVFG.h"
#include "MTA/ThreadAwareVFG.h"

namespace SVF
{

class GroupThreadAwareVFG : public ThreadAwareVFG
{
public:
    typedef GroupSVFG::MemberID MemberID;

    GroupThreadAwareVFG(AndersenWaveDiff* ander, MHP* mhp, LockAnalysis* lock);
    ~GroupThreadAwareVFG() override;

    u32_t getNodeNum() const override
    {
        return graph->getMemberNum();
    }
    size_t getThreadAwareEdgeCount() const override
    {
        return graph->getMHPEdgeNum();
    }
    void forEachThreadVFQuery(const QueryVisitor& visit) const override;
    NodeBS dataDependence(const OrderedSet<const SVFStmt*>& seeds) const override;
    void collectStmtICFGNodes(const NodeBS& ids, std::set<const ICFGNode*>& out) const override;
    NodeBS executionClosure(AndersenWaveDiff* ander, const NodeBS& ids) const override;
    void replaceOverlay(MHP* mhp, LockAnalysis* lock, const NodeBS* scope,
                        const CandidateList* candidates) override;
    std::unique_ptr<BVDataPTAImpl> solve(AndersenWaveDiff& ander, const NodeBS* kept) override;

    inline const GroupSVFG* getGroupSVFG() const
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

    std::unique_ptr<GroupSVFG> graph;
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

#endif /* INCLUDE_MTA_GROUPTHREADAWAREVFG_H_ */
