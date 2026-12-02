//===----- CFLVF.cpp -- CFL Value Flow Client--------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013->  <Yulei Sui>
//

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.

// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
//===----------------------------------------------------------------------===//

/*
 * CFLAlias.cpp
 *
 *  Created on: September 7 , 2022
 *      Author: Pei Xu
 */

#include "CFL/CFLGramGraphChecker.h"
#include "CFL/CFLVF.h"
#include "MemoryModel/PointerAnalysis.h"
#include "SABER/SrcSnkDDA.h"
#include "WPA/Andersen.h"

using namespace SVF;
using namespace SVFUtil;

namespace
{
/// The SABER value-flow graph, without sources or sinks.
class CFLValueFlowGraph : public SrcSnkDDA
{
public:
    void initSrcs() override {}
    void initSnks() override {}

    void build(AndersenWaveDiff* pta)
    {
        ander = pta;
        callgraph = pta->getCallGraph();
        buildGraph(false);
    }
    u32_t nodeNum() const
    {
        return getNodeNum();
    }
    std::vector<VFCFLGraphBuilder::VFEdge> edges() const
    {
        std::vector<VFCFLGraphBuilder::VFEdge> out;
        for (NodeID n = 0; n < getNodeNum(); ++n)
            forEachSucc(n, [&](NodeID dst, SVFG::EdgeKind kind, CallSiteID csId)
        {
            out.push_back(VFCFLGraphBuilder::VFEdge{n, dst, kind, csId});
        });
        return out;
    }

protected:
    void reportBug() override {}
};
} // namespace

CFLVF::CFLVF(PAG* pag) : CFLBase(pag, PTATY::CFLFSCS_WPA)
{
}

CFLVF::~CFLVF() = default;

void CFLVF::buildCFLGraph()
{
    // Build CFL Graph
    VFCFLGraphBuilder cflGraphBuilder = VFCFLGraphBuilder();
    if (Options::CFLGraph().empty()) // built from PAG
    {
        PointerAnalysis::initialize();
        AndersenWaveDiff* ander = AndersenWaveDiff::createAndersenWaveDiff(pag);
        auto g = std::make_unique<CFLValueFlowGraph>();
        g->build(ander);
        graph = cflGraphBuilder.buildBigraph(g->nodeNum(), g->edges(), grammarBase->getStartKind(), grammarBase);
        vfg = std::move(g);
    }
    else
        graph = cflGraphBuilder.build(Options::CFLGraph(), grammarBase);

    // Check CFL Graph and Grammar are accordance with grammar
    CFLGramGraphChecker cflChecker = CFLGramGraphChecker();
    cflChecker.check(grammarBase, &cflGraphBuilder, graph);
}

void CFLVF::initialize()
{
    // Parameter Checking
    checkParameter();

    // Build CFL Grammar
    buildCFLGrammar();

    // Build CFL Graph
    buildCFLGraph();

    // Normalize grammar
    normalizeCFLGrammar();

    // Initialize solver
    solver = new CFLSolver(graph, grammar);
}

void CFLVF::checkParameter()
{
    // Check for valid grammar file before parsing other options
    std::string filename = Options::GrammarFilename();
    bool vfgfile = (filename.rfind("VFGGrammar.txt") == filename.length() - std::string("VFGGrammar.txt").length());
    if (!Options::Customized()  && !vfgfile)
    {
        SVFUtil::errs() << "Invalid VFG grammar file: " << Options::GrammarFilename() << "\n"
                        << "Please use a file that ends with 'VFG.txt', "
                        << "or use the -customized flag to allow custom grammar files.\n";
        assert(false && "grammar loading failed!");  // exit with error
    }
}


void CFLVF::finalize()
{
    if(Options::PrintCFL())
    {
        if (Options::CFLGraph().empty())
            pag->dump("PAG");
        grammar->dump("Grammar");
        graph->dump("CFLGraph");
    }
}
