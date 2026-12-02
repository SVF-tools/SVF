//===- GroupSaber.h -- Saber source-sink checkers on GroupSVFG --------------//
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
 * GroupSaber.h
 *
 * SrcSnkDDA, ProgSlice and the leak / file / double-free checkers of SABER,
 * run on a GroupSVFG instead of an SVFG ("saber -saber-group-svfg").
 *
 * The graph is changed as SaberSVFGBuilder changes the SVFG: the direct edge
 * from a dereferenced pointer's definition to a load or store is removed, the
 * indirect in-edges of strong-update stores are removed, and every pointer
 * argument of a deallocation (or fclose) call gets an extra actual-parameter
 * node with only an edge from the argument's definition. Those extra nodes
 * are not GroupSVFG members: they are numbered after the members.
 */

#ifndef INCLUDE_SABER_GROUPSABER_H_
#define INCLUDE_SABER_GROUPSABER_H_

#include "Util/SVFBugReport.h"
#include "Graphs/GroupSVFG.h"
#include "SABER/SaberCondAllocator.h"
#include "Util/DPItem.h"
#include "Util/WorkList.h"

namespace SVF
{

class AndersenWaveDiff;

class GroupSrcSnkDDA
{
public:
    typedef GroupSVFG::MemberID MemberID;
    typedef SaberCondAllocator::Condition Condition;
    typedef OrderedSet<NodeID> NodeSet;
    typedef Set<const CallICFGNode*> CallSiteSet;

    GroupSrcSnkDDA();
    virtual ~GroupSrcSnkDDA();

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

    inline const GroupSVFG* getGroupSVFG() const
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

    /// Nodes: GroupSVFG members, then the extra actual parameters.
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
    std::unique_ptr<GroupSVFG> graph;
    SVFBugReport report;

private:
    void buildGraph();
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

class GroupLeakChecker : public GroupSrcSnkDDA
{
public:
    void initSrcs() override;
    void initSnks() override;
    bool isSourceLikeFun(const FunObjVar* fun) override;
    bool isSinkLikeFun(const FunObjVar* fun) override;

protected:
    void reportBug() override;
    void testsValidation();
    void validateSuccessTests(const FunObjVar* fun);
    void validateExpectedFailureTests(const FunObjVar* fun);

    inline const CallICFGNode* getSrcCSID(NodeID src) const
    {
        auto it = srcToCS.find(src);
        assert(it != srcToCS.end() && "source node not at a callsite??");
        return it->second;
    }
    Map<NodeID, const CallICFGNode*> srcToCS;
};

class GroupFileChecker : public GroupLeakChecker
{
public:
    bool isSourceLikeFun(const FunObjVar* fun) override;
    bool isSinkLikeFun(const FunObjVar* fun) override;

protected:
    void reportBug() override;
};

class GroupDoubleFreeChecker : public GroupLeakChecker
{
protected:
    void reportBug() override;
    void testsValidation();
    void validateSuccessTests(const FunObjVar* fun);
    void validateExpectedFailureTests(const FunObjVar* fun);
};

template <typename F>
void GroupSrcSnkDDA::forEachSucc(NodeID n, F f) const
{
    if (isExtraNode(n))
        return;
    graph->forEachSucc(n, [&](const GroupSVFG::Edge& e)
    {
        f(e.dst, e.kind, e.csId);
    });
    auto it = extraSuccs.find(n);
    if (it != extraSuccs.end())
        for (NodeID x : it->second)
            f(x, GroupSVFG::IntraDir, 0);
}

template <typename F>
void GroupSrcSnkDDA::forEachPred(NodeID n, F f) const
{
    if (isExtraNode(n))
    {
        f(extraParms[n - graph->getMemberNum()].def, GroupSVFG::IntraDir, 0);
        return;
    }
    graph->forEachPred(n, [&](const GroupSVFG::Edge& e)
    {
        f(e.src, e.kind, e.csId);
    });
}

} // End namespace SVF

#endif /* INCLUDE_SABER_GROUPSABER_H_ */
