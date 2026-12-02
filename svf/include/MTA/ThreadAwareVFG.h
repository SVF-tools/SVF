//===- ThreadAwareVFG.h -- The thread-aware value-flow graph of SlicedMTA ----//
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
 * What SlicedMTA and its slicers need from the thread-aware value-flow graph
 * (VFG_pre): its node IDs, the [THREAD-VF] candidate queries, backward data
 * dependence, the FSMPTA execution-dependency closure, replacing the thread
 * interference overlay, and solving FSMPTA on a node subset.
 *
 * SVFGThreadAwareVFG implements it with MTASVFGBuilder and an SVFG;
 * GroupThreadAwareVFG (MTA/GroupThreadAwareVFG.h) with a GroupSVFG
 * ("mta -mta-group-svfg").
 */

#ifndef INCLUDE_MTA_THREADAWAREVFG_H_
#define INCLUDE_MTA_THREADAWAREVFG_H_

#include "MTA/MTASVFGBuilder.h"

#include <functional>
#include <memory>

namespace SVF
{

class AndersenWaveDiff;
class BVDataPTAImpl;
class LockAnalysis;
class MHP;
class SlicedSVFGView;

class ThreadAwareVFG
{
public:
    typedef MTASVFGBuilder::ThreadVFCandidateList CandidateList;
    /// (source, destination, source ICFG node, destination ICFG node,
    /// lock-span witnesses)
    typedef std::function<void(NodeID, NodeID, const ICFGNode*, const ICFGNode*,
                               const Set<const ICFGNode*>&)> QueryVisitor;

    virtual ~ThreadAwareVFG() = default;

    virtual u32_t getNodeNum() const = 0;
    virtual size_t getThreadAwareEdgeCount() const = 0;
    /// The [THREAD-VF] candidate edges recorded while building VFG_pre.
    virtual void forEachThreadVFQuery(const QueryVisitor& visit) const = 0;

    /// Nodes reachable backward over every value-flow edge from the
    /// statement nodes of the seeds and the definitions of their address
    /// pointers (MTASlicerBase::computeDataDependenceSVFGNodes).
    virtual NodeBS dataDependence(const OrderedSet<const SVFStmt*>& seeds) const = 0;
    /// ICFG nodes of the statement nodes among ids.
    virtual void collectStmtICFGNodes(const NodeBS& ids, std::set<const ICFGNode*>& out) const = 0;
    /// FSMPTA::buildExecutionDependencyClosure
    virtual NodeBS executionClosure(AndersenWaveDiff* ander, const NodeBS& ids) const = 0;

    /// Replace the interference overlay with one built from the main-phase
    /// MHP and lock analyses, within scope (null: the whole graph), from
    /// candidates only if given (MTASVFGBuilder::replaceThreadAwareOverlay).
    virtual void replaceOverlay(MHP* mhp, LockAnalysis* lock, const NodeBS* scope,
                                const CandidateList* candidates) = 0;

    /// Run FSMPTA on the nodes in kept (null: all nodes).
    virtual std::unique_ptr<BVDataPTAImpl> solve(AndersenWaveDiff& ander, const NodeBS* kept) = 0;

    virtual void dump(const std::string&) {}
};

/// VFG_pre as an SVFG built by MTASVFGBuilder.
class SVFGThreadAwareVFG : public ThreadAwareVFG
{
public:
    SVFGThreadAwareVFG(AndersenWaveDiff* ander, MHP* mhp, LockAnalysis* lock);
    ~SVFGThreadAwareVFG() override;

    u32_t getNodeNum() const override;
    size_t getThreadAwareEdgeCount() const override
    {
        return builder->getThreadAwareEdgeCount();
    }
    void forEachThreadVFQuery(const QueryVisitor& visit) const override;
    NodeBS dataDependence(const OrderedSet<const SVFStmt*>& seeds) const override;
    void collectStmtICFGNodes(const NodeBS& ids, std::set<const ICFGNode*>& out) const override;
    NodeBS executionClosure(AndersenWaveDiff* ander, const NodeBS& ids) const override;
    void replaceOverlay(MHP* mhp, LockAnalysis* lock, const NodeBS* scope,
                        const CandidateList* candidates) override;
    std::unique_ptr<BVDataPTAImpl> solve(AndersenWaveDiff& ander, const NodeBS* kept) override;
    void dump(const std::string& name) override;

private:
    std::unique_ptr<MTASVFGBuilder> builder;
    SVFG* svfg;
    /// The view FSMPTA solves; it must outlive the solver.
    std::unique_ptr<SlicedSVFGView> solveView;
};

} // End namespace SVF

#endif /* INCLUDE_MTA_THREADAWAREVFG_H_ */
