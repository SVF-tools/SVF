//===- GroupFlowSensitive.h -- Flow-sensitive analysis on GroupSVFG ----------//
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
 * GroupFlowSensitive.h
 *
 * The sparse flow-sensitive analysis of FlowSensitive, run on a pointer-only
 * GroupSVFG instead of a pointer-only SVFG. Data-flow facts are keyed by
 * GroupSVFG member IDs. The memory SSA is released once the graph is built.
 *
 * Selected with "wpa -fspta -fs-group-svfg". The transfer functions, the
 * worklist order (FIFO seeded in topological order of the graph's SCCs) and
 * the on-the-fly call graph update follow FlowSensitive.
 */

#ifndef INCLUDE_WPA_GROUPFLOWSENSITIVE_H_
#define INCLUDE_WPA_GROUPFLOWSENSITIVE_H_

#include "Graphs/GroupSVFG.h"
#include "MemoryModel/PointerAnalysisImpl.h"
#include "Util/WorkList.h"

namespace SVF
{

class AndersenWaveDiff;

class GroupFlowSensitive : public BVDataPTAImpl
{
public:
    typedef GroupSVFG::MemberID MemberID;

    explicit GroupFlowSensitive(PAG* pag, PTATY type = PTATY::FSSPARSE_WPA);
    ~GroupFlowSensitive() override;

    void analyze() override;
    void initialize() override;
    void finalize() override;
    virtual void solveConstraints();

    const std::string PTAName() const override
    {
        return "GroupFlowSensitive";
    }

    inline const GroupSVFG* getGroupSVFG() const
    {
        return graph;
    }

protected:
    /// Process a member; returns whether its successors must be updated.
    bool processMember(MemberID m);
    virtual void processNode(MemberID m);
    void propagate(MemberID m);
    virtual bool propAlongEdge(const GroupSVFG::Edge& edge);
    /// Whether initWorklist's SCC detection follows this edge.
    virtual bool followInSCC(const GroupSVFG::Edge&) const
    {
        return true;
    }
    bool propVarPtsFromSrcToDst(NodeID var, MemberID src, MemberID dst);

    bool processAddr(MemberID m);
    bool processCopy(MemberID m);
    bool processPhi(MemberID m);
    bool processGep(MemberID m);
    virtual bool processLoad(MemberID m);
    virtual bool processStore(MemberID m);
    bool isStrongUpdate(MemberID m, NodeID& singleton);

    /// Push every member, in topological order of the SCCs.
    virtual void initWorklist();
    void solveWorklist();

    bool updateCallGraph(const CallSiteToFunPtrMap& callsites) override;
    virtual void updateConnectedNodes(const std::vector<GroupSVFG::NewEdge>& edges);
    bool propVarPtsAfterCGUpdated(NodeID var, MemberID src, MemberID dst);

    inline DFPTDataTy* df() const
    {
        return getDFPTDataTy();
    }

    /// Whether m is solved: all members, or only those in kept if set.
    inline bool isKept(MemberID m) const
    {
        return kept == nullptr || kept->test(m);
    }

    /// The graph solved on: ownedGraph, or one owned by a subclass's caller.
    GroupSVFG* graph = nullptr;
    std::unique_ptr<GroupSVFG> ownedGraph;
    /// If set, only these members (and the edges between them) are solved.
    const NodeBS* kept = nullptr;
    AndersenWaveDiff* ander = nullptr;
    FIFOWorkList<NodeID> worklist;
    NodeBS hasSU;

    /// Statistics.
    u32_t numOfIteration = 0;
    u64_t numOfProcessed = 0;
    double buildTime = 0;
    double solveTime = 0;
    size_t graphBytes = 0;
};

} // End namespace SVF

#endif /* INCLUDE_WPA_GROUPFLOWSENSITIVE_H_ */
