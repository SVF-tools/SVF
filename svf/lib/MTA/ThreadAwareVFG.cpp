//===- ThreadAwareVFG.cpp -- The thread-aware value-flow graph of SlicedMTA --//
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

#include "MTA/ThreadAwareVFG.h"
#include "Graphs/SlicedGraphs.h"
#include "MTA/FSMPTA.h"
#include "WPA/Andersen.h"

#include <deque>

using namespace SVF;

SVFGThreadAwareVFG::SVFGThreadAwareVFG(AndersenWaveDiff* ander, MHP* mhp, LockAnalysis* lock)
    : builder(std::make_unique<MTASVFGBuilder>(mhp, lock,
              MTASVFGBuilder::InterferenceEdgeMode::SlicingOnly))
{
    // The pre-analysis overlay is sliced, never solved: its interference
    // edges carry no labels. Main-phase labels come with replaceOverlay.
    svfg = builder->buildPTROnlySVFG(ander);
}

SVFGThreadAwareVFG::~SVFGThreadAwareVFG() = default;

u32_t SVFGThreadAwareVFG::getNodeNum() const
{
    return svfg->getSVFGNodeNum();
}

void SVFGThreadAwareVFG::forEachThreadVFQuery(const QueryVisitor& visit) const
{
    for (const auto& [edge, witnesses] : builder->getThreadVFQueryMap())
        visit(edge.first->getId(), edge.second->getId(), edge.first->getICFGNode(),
              edge.second->getICFGNode(), witnesses);
}

NodeBS SVFGThreadAwareVFG::dataDependence(const OrderedSet<const SVFStmt*>& seeds) const
{
    NodeBS visited;
    std::deque<NodeID> worklist;
    auto enqueue = [&](const SVFGNode* node)
    {
        if (node != nullptr && !visited.test(node->getId()))
        {
            visited.set(node->getId());
            worklist.push_back(node->getId());
        }
    };
    PAG* pag = svfg->getPAG();
    // VFG_pre is pointer-only: a load/store of a non-pointer value has no
    // statement node, so also seed the definition of its address pointer.
    for (const SVFStmt* stmt : seeds)
    {
        if (svfg->hasStmtVFGNode(stmt))
            enqueue(svfg->getStmtVFGNode(stmt));
        NodeID addrPtr = 0;
        if (const LoadStmt* load = SVFUtil::dyn_cast<LoadStmt>(stmt))
            addrPtr = load->getRHSVarID();
        else if (const StoreStmt* store = SVFUtil::dyn_cast<StoreStmt>(stmt))
            addrPtr = store->getLHSVarID();
        if (addrPtr != 0)
        {
            const ValVar* ptr = SVFUtil::dyn_cast<ValVar>(pag->getGNode(addrPtr));
            if (ptr != nullptr && svfg->hasDefSVFGNode(ptr))
                enqueue(svfg->getDefSVFGNode(ptr));
        }
    }
    while (!worklist.empty())
    {
        const SVFGNode* node = svfg->getSVFGNode(worklist.front());
        worklist.pop_front();
        for (const VFGEdge* edge : node->getInEdges())
            enqueue(edge->getSrcNode());
    }
    return visited;
}

void SVFGThreadAwareVFG::collectStmtICFGNodes(const NodeBS& ids, std::set<const ICFGNode*>& out) const
{
    for (NodeID id : ids)
    {
        if (!svfg->hasSVFGNode(id))
            continue;
        if (const StmtVFGNode* stmtNode = SVFUtil::dyn_cast<StmtVFGNode>(svfg->getSVFGNode(id)))
            if (stmtNode->getICFGNode() != nullptr)
                out.insert(stmtNode->getICFGNode());
    }
}

NodeBS SVFGThreadAwareVFG::executionClosure(AndersenWaveDiff* ander, const NodeBS& ids) const
{
    return FSMPTA<const SlicedSVFGView*>::buildExecutionDependencyClosure(svfg, ander, ids);
}

void SVFGThreadAwareVFG::replaceOverlay(MHP* mhp, LockAnalysis* lock, const NodeBS* scope,
                                        const CandidateList* candidates)
{
    if (scope == nullptr)
    {
        builder->replaceThreadAwareOverlay(mhp, lock, MTASVFGBuilder::ThreadVFBuildConfig::wholeProgram());
        return;
    }
    const SlicedSVFGView view(svfg, *scope);
    builder->replaceThreadAwareOverlay(mhp, lock,
                                       MTASVFGBuilder::ThreadVFBuildConfig::mainPhase(view, candidates));
}

std::unique_ptr<BVDataPTAImpl> SVFGThreadAwareVFG::solve(AndersenWaveDiff& ander, const NodeBS* kept)
{
    if (kept == nullptr)
    {
        auto solver = std::make_unique<FSMPTA<SVFG*>>(ander, *svfg, svfg);
        solver->analyze();
        return solver;
    }
    solveView = std::make_unique<SlicedSVFGView>(svfg, *kept);
    auto solver = std::make_unique<FSMPTA<const SlicedSVFGView*>>(ander, *svfg, solveView.get());
    solver->analyze();
    return solver;
}

void SVFGThreadAwareVFG::dump(const std::string& name)
{
    svfg->dump(name);
    if (solveView)
        solveView->dump("sliced_svfg");
}
