//===- SrcSnkDDA.h -- Source-sink analysis of SABER -------------------------//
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
 * SrcSnkDDA.h
 *
 * Source-sink value-flow analysis of SABER (with program slicing on the
 * SVFG), the base of the leak / file / double-free checkers.
 *
 * The SVFG is changed before the analysis: the direct edge
 * from a dereferenced pointer's definition to a load or store is removed, the
 * indirect in-edges of strong-update stores are removed, and every pointer
 * argument of a deallocation (or fclose) call gets an extra actual-parameter
 * node with only an edge from the argument's definition. Those extra nodes
 * are not SVFG members: they are numbered after the members.
 */

#ifndef INCLUDE_SABER_SRCSNKDDA_H_
#define INCLUDE_SABER_SRCSNKDDA_H_

#include "Util/SVFBugReport.h"
#include "Graphs/SVFG.h"
#include "SABER/SaberCondAllocator.h"
#include "Util/DPItem.h"
#include "Util/WorkList.h"

namespace SVF
{

class AndersenWaveDiff;

class SrcSnkDDA
{
public:
    typedef SVFG::MemberID MemberID;
    typedef SaberCondAllocator::Condition Condition;
    typedef OrderedSet<NodeID> NodeSet;
    typedef Set<const CallICFGNode*> CallSiteSet;

    SrcSnkDDA();
    virtual ~SrcSnkDDA();

    virtual bool runOnModule(PAG*)
    {
        analyze();
        return false;
    }
    virtual void analyze();
    virtual void initialize();

    virtual void initSrcs() = 0;
    virtual void initSnks() = 0;
    virtual bool isSourceLikeFun(const FunObjVar*)
    {
        return false;
    }
    virtual bool isSinkLikeFun(const FunObjVar*)
    {
        return false;
    }

    inline const SVFG* getSVFG() const
    {
        return graph.get();
    }
    inline const NodeSet& getSources() const
    {
        return sources;
    }
    inline const NodeSet& getSinks() const
    {
        return sinks;
    }
    inline const SVFBugReport& getBugReport() const
    {
        return report;
    }
    SaberCondAllocator* getSaberCondAllocator() const
    {
        return condAllocator.get();
    }

protected:
    virtual void reportBug() = 0;

    /// Nodes: SVFG members, then the extra actual parameters.
    //@{
    inline bool isExtraNode(NodeID n) const
    {
        return n >= graph->getMemberNum();
    }
    SVFValue::GNodeK getKind(NodeID n) const;
    const ICFGNode* getICFGNode(NodeID n) const;
    const SVFBasicBlock* getBB(NodeID n) const;
    /// VFGNode::getValue
    const SVFVar* getValue(NodeID n) const;
    const FunObjVar* getFun(NodeID n) const;
    /// f(dst, edge kind, call site ID)
    template <typename F> void forEachSucc(NodeID n, F f) const;
    /// f(src, edge kind, call site ID)
    template <typename F> void forEachPred(NodeID n, F f) const;
    NodeID getDef(const ValVar* var) const;
    /// VFG::getActualParmVFGNode, after AddExtActualParmSVFGNodes
    NodeID getActualParm(const ValVar* arg, const CallICFGNode* cs) const;
    NodeID getStmtNode(const SVFStmt* stmt) const;
    //@}

    inline bool isGlobalNode(NodeID n) const
    {
        return !isExtraNode(n) && globalMembers.test(n);
    }
    inline bool isSource(NodeID n) const
    {
        return sources.count(n);
    }
    inline bool isSink(NodeID n) const
    {
        return sinks.count(n);
    }
    inline void addToSources(NodeID n)
    {
        sources.insert(n);
    }
    inline void addToSinks(NodeID n)
    {
        sinks.insert(n);
    }
    inline CallGraph* getCallgraph() const
    {
        return callgraph;
    }

    bool isInAWrapper(NodeID src, CallSiteSet& csSet);

    /// The current slice (ProgSlice).
    //@{
    inline NodeID getSource() const
    {
        return source;
    }
    /// Reaching a global counts as reaching a sink on every path.
    inline bool isAllPathReachable() const
    {
        return allReachable || reachGlobal;
    }
    inline bool isSomePathReachable() const
    {
        return partialReachable || reachGlobal;
    }
    bool isSatisfiableForAll();
    bool isSatisfiableForPairs();
    std::string evalFinalCond() const;
    void evalFinalCond2Event(GenericBug::EventStack& eventStack) const;
    //@}

    PAG* pag;
    AndersenWaveDiff* ander = nullptr;
    CallGraph* callgraph = nullptr;
    std::unique_ptr<SVFG> graph;
    SVFBugReport report;

    /// Build the SVFG (with the indirect calls Andersen resolved) and change
    /// it for SABER: dereference direct edges and strong-update stores'
    /// indirect in-edges removed and the extra actual parameters added.
    void buildGraph(bool ptrOnly);
    /// Members plus extra actual parameters.
    inline u32_t getNodeNum() const
    {
        return graph->getMemberNum() + extraParms.size();
    }

private:
    void collectGlobals();
    PointsTo& collectPtsChain(NodeID id, Map<NodeID, PointsTo>& cache);
    bool accessGlobal(const SVFVar* var) const;
    bool isStrongUpdate(MemberID store) const;
    void rmDerefDirEdges();
    void rmIncomingEdgeForSUStore();
    void addExtActualParmNodes();

    void setCurSlice(NodeID src);
    void forwardTraverse(NodeID src);
    void backwardTraverse(NodeID sink);
    bool allPathReachableSolve();
    Condition computeInvalidCondFromRemovedSUVFEdge(NodeID cur);
    Condition getVFCond(NodeID n) const;
    bool setVFCond(NodeID n, const Condition& cond);
    void setCurEvalNode(NodeID n);

    std::unique_ptr<SaberCondAllocator> condAllocator;
    NodeSet sources;
    NodeSet sinks;

    PointsTo globs;
    NodeBS globalMembers;
    /// Strong-update stores' removed indirect in-edges, by source store.
    Map<MemberID, OrderedSet<MemberID>> removedSUVFEdges;

    /// Extra actual parameters: (var, callsite, definition) per extra node.
    struct ExtraParm
    {
        const ValVar* var;
        const CallICFGNode* cs;
        MemberID def;
    };
    std::vector<ExtraParm> extraParms;
    Map<std::pair<NodeID, const CallICFGNode*>, NodeID> extraParmOf;
    Map<MemberID, std::vector<NodeID>> extraSuccs;

    /// Slice state.
    NodeID source = 0;
    OrderedSet<NodeID> sliceSinks, forwardSlice, backwardSlice;
    bool partialReachable = false, allReachable = false, reachGlobal = false;
    Map<NodeID, Condition> conds;
    Condition finalCond;
    Map<NodeID, Set<CxtDPItem>> forwardVisited;
    Set<NodeID> backwardVisited;
};

template <typename F>
void SrcSnkDDA::forEachSucc(NodeID n, F f) const
{
    if (isExtraNode(n))
        return;
    graph->forEachSucc(n, [&](const SVFG::Edge& e)
    {
        f(e.dst, e.kind, e.csId);
    });
    auto it = extraSuccs.find(n);
    if (it != extraSuccs.end())
        for (NodeID x : it->second)
            f(x, SVFG::IntraDir, 0);
}

template <typename F>
void SrcSnkDDA::forEachPred(NodeID n, F f) const
{
    if (isExtraNode(n))
    {
        f(extraParms[n - graph->getMemberNum()].def, SVFG::IntraDir, 0);
        return;
    }
    graph->forEachPred(n, [&](const SVFG::Edge& e)
    {
        f(e.src, e.kind, e.csId);
    });
}

} // End namespace SVF

#endif /* INCLUDE_SABER_SRCSNKDDA_H_ */
