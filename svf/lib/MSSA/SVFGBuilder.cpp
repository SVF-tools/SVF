//===- SVFGBuilder.cpp -- SVFG builder----------------------------------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2017>  <Yulei Sui>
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
 * SVFGBuilder.cpp
 *
 *  Created on: Apr 15, 2014
 *      Author: Yulei Sui
 */
#include "MSSA/SVFGBuilder.h"
#include "Graphs/CallGraph.h"
#include "MSSA/MemPartition.h"
#include "MSSA/MemSSA.h"
#include "Graphs/PAG.h"
#include "Util/Options.h"
#include "Util/SVFUtil.h"
#include "WPA/Andersen.h"

using namespace SVF;
using namespace SVFUtil;

std::unique_ptr<SVFG> SVFGBuilder::build(BVDataPTAImpl* pta, bool ptrOnly,
        std::unique_ptr<MemSSA>* mssaOut)
{
    std::unique_ptr<MemSSA> mssa = buildMSSA(pta, ptrOnly);
    DBOUT(DGENERAL, outs() << pasMsg("Build Sparse Value-Flow Graph \n"));
    std::unique_ptr<SVFG> graph;
    if (!Options::ReadSVFG().empty())
        graph = SVFG::readFromFile(Options::ReadSVFG(), pta);
    else
    {
        graph = std::make_unique<SVFG>(*mssa, ptrOnly);
        if (!Options::WriteSVFG().empty())
            graph->writeToFile(Options::WriteSVFG());
    }
    if (SVFGWithIndCall)
    {
        std::vector<SVFG::NewEdge> edges;
        for (const auto& [cs, callees] : pta->getIndCallMap())
            for (const FunObjVar* callee : callees)
                graph->connectCallerAndCallee(cs, callee, edges);
    }
    if (pta->printStat())
        graph->performStat();
    if (Options::DumpVFG())
        graph->dump("svfg_final");
    if (mssaOut)
        *mssaOut = std::move(mssa);
    return graph;
}

/*!
 * Build the stock MRGenerator selected by Options::MemPar(). MTASVFGBuilder
 * overrides this hook to inject a thread-aware (ThreadMRG) generator instead.
 */
std::unique_ptr<MRGenerator> SVFGBuilder::createMRGenerator(BVDataPTAImpl* pta, bool ptrOnlyMSSA)
{
    switch (Options::MemPar())
    {
    case MemSSA::MemPartition::Distinct:
        return std::make_unique<DistinctMRG>(pta, ptrOnlyMSSA);
    case MemSSA::MemPartition::IntraDisjoint:
        return std::make_unique<IntraDisjointMRG>(pta, ptrOnlyMSSA);
    case MemSSA::MemPartition::InterDisjoint:
        return std::make_unique<InterDisjointMRG>(pta, ptrOnlyMSSA);
    default:
        assert(false && "unrecognised memory partition strategy");
        return nullptr;
    }
}

std::unique_ptr<MemSSA> SVFGBuilder::buildMSSA(BVDataPTAImpl* pta,
        bool ptrOnlyMSSA)
{

    DBOUT(DGENERAL, outs() << pasMsg("Build Memory SSA \n"));

    auto mssa = std::make_unique<MemSSA>(pta, createMRGenerator(pta, ptrOnlyMSSA));

    for (const auto& item : *(PAG::getPAG()->getCallGraph()))
    {

        const FunObjVar* fun = item.second->getFunction();
        if (isExtCall(fun))
            continue;

        mssa->buildMemSSA(*fun);
    }

    mssa->performStat();
    if (Options::DumpMSSA())
    {
        mssa->dumpMSSA();
    }

    return mssa;
}
