//===----- CFLBase.h -- CFL Analysis Client Base--------------//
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
 * CFLBase.h
 *
 *  Created on: Oct 12, 2022
 *      Author: Pei Xu
 */

#ifndef INCLUDE_CFL_CFLBASE_H_
#define INCLUDE_CFL_CFLBASE_H_

#include "CFL/CFLGraphBuilder.h"
#include "CFL/CFLSolver.h"
#include "CFL/CFGrammar.h"
#include "MemoryModel/PointerAnalysisImpl.h"
#include "MemoryModel/PTATY.h"

namespace SVF
{

class CFLGraph;
class CFLStat;
class PAG;

/// CFL Client Base Class
class CFLBase : public BVDataPTAImpl
{

public:
    CFLBase(PAG* pag, PTATY pty) : BVDataPTAImpl(pag, pty), pag(pag), graph(nullptr), grammar(nullptr), solver(nullptr)
    {
    }

    /// Destructor
    virtual ~CFLBase()
    {
        delete solver;
        delete grammarBase;
    }

    /// Parameter Checking
    virtual void checkParameter();

    /// Build Grammar from text file
    virtual void buildCFLGrammar();

    /// Build CFLGraph based on Option
    virtual void buildCFLGraph();

    /// Normalize grammar
    virtual void normalizeCFLGrammar();

    /// Get CFL graph
    CFLGraph* getCFLGraph();

    /// Count the num of Nonterminal Edges
    virtual void countSumEdges();

    /// Solving CFL Reachability
    virtual void solve();

    /// Finalize extra stat info passing
    virtual void finalize();

    /// Perform analyze (main part of CFLR Analysis)
    virtual void analyze();

    /// Statistics
    //@{
    // Grammar
    static double timeOfBuildCFLGrammar;            // Time of building grammarBase from text file
    static double timeOfNormalizeGrammar;           // Time of normalizing grammarBase to CFGrammar
    // Graph
    static double timeOfBuildCFLGraph;              // Time of building CFLGraph
    static double numOfTerminalEdges;               // Number of terminal labeled edges
    static double numOfTemporaryNonterminalEdges;   // Number of temporary (ie. X0, X1..) nonterminal labeled edges
    static double numOfNonterminalEdges;            // Number of nonterminal labeled edges
    static double numOfStartEdges;                  // Number of start nonterminal labeled edges
    // Solver
    static double numOfIteration;                   // Number solving Iteration
    static double numOfChecks;                  // Number of checks
    static double timeOfSolving;                    // time of solving CFL Reachability
    //@}

protected:
    PAG* pag;
    CFLGraph* graph;
    GrammarBase* grammarBase;
    CFGrammar* grammar;
    CFLSolver* solver;
    /// Nodes defined by a chain of GEPs with a constant byte offset, from the builder of a graph
    /// built from the PAG (AliasCFLGraphBuilder::getByteGepChains)
    AliasCFLGraphBuilder::GepChainMap byteGepChains;
};

} // End namespace SVF

#endif /* INCLUDE_CFL_CFLBASE_H_*/
