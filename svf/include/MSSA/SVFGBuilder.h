//===- SVFGBuilder.h -- Building SVFG-----------------------------------------//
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
 * AndersenMemSSA.h
 *
 *  Created on: Oct 27, 2013
 *      Author: Yulei Sui
 */

#ifndef ANDERSENMEMSSA_H_
#define ANDERSENMEMSSA_H_

#include "MemoryModel/PointerAnalysis.h"
#include "Graphs/SVFG.h"
#include "Util/Options.h"

namespace SVF
{

class MRGenerator;

/*!
 * SVFG Builder: memory SSA, then the SVFG built from it.
 */
class SVFGBuilder
{

public:
    /// Constructor
    explicit SVFGBuilder(bool _SVFGWithIndCall = Options::SVFGWithIndirectCall())
        : SVFGWithIndCall(_SVFGWithIndCall)
    {
    }

    /// Destructor
    virtual ~SVFGBuilder() = default;

    /// Build Memory SSA
    virtual std::unique_ptr<MemSSA> buildMSSA(BVDataPTAImpl* pta, bool ptrOnlyMSSA);

    /// Build the (pointer-only or full) SVFG on pta: memory SSA, the graph,
    /// the indirect calls pta resolved (if built with them) and the
    /// statistics. The memory SSA is moved to mssaOut if given, otherwise
    /// it is released.
    std::unique_ptr<SVFG> build(BVDataPTAImpl* pta, bool ptrOnly,
                                std::unique_ptr<MemSSA>* mssaOut = nullptr);

protected:
    /// Hook supplying the MRGenerator for the MemSSA built above. The default
    /// builds the stock generator selected by Options::MemPar(); MTASVFGBuilder
    /// overrides this to inject a thread-aware (ThreadMRG) generator. Ownership
    /// transfers to the MemSSA constructed in buildMSSA.
    virtual std::unique_ptr<MRGenerator> createMRGenerator(BVDataPTAImpl* pta, bool ptrOnlyMSSA);

    /// SVFG with precomputed indirect call edges
    bool SVFGWithIndCall;
};

} // End namespace SVF

#endif /* ANDERSENMEMSSA_H_ */
