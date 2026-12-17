//===----- CFLSolver.cpp -- Context-free language reachability solver--------------//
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
 * CFLSolver.cpp
 *
 *  Created on: March 5, 2022
 *      Author: Yulei Sui
 */

#include "CFL/CFLSolver.h"
#include "CFL/CFGrammar.h"
#include "Util/Options.h"
#include "Util/SVFUtil.h"
#include <algorithm>
#include <cstdlib>

using namespace SVF;

double CFLSolver::numOfChecks = 0;

/*!
 * The first solve starts from every edge of the graph. A later one starts from the worklist: an
 * edge added between two solves (CFLAlias::solve) is pushed when it is added, and processing it
 * joins it with every edge of the graph, so the edges solved before need not be processed again.
 * Epsilon edges are added to the nodes that lack them, which after the first solve are the nodes
 * added since.
 */
void CFLSolver::initialize()
{
    if (!initialized)
    {
        for(auto it = graph->begin(); it!= graph->end(); it++)
        {
            for(const CFLEdge* edge : (*it).second->getOutEdges())
            {
                pushIntoWorklist(edge);
            }
        }
        initialized = true;
    }

    /// Foreach production X -> epsilon
    ///     add X(i,i) if not exist to E and to worklist
    for(const Production& prod : grammar->getEpsilonProds())
    {
        for(auto it = graph->begin(); it!= graph->end(); it++)
        {
            Symbol X = grammar->getLHSSymbol(prod);
            CFLNode* i = (*it).second;
            if(const CFLEdge* edge = graph->addCFLEdge(i, i, X))
            {
                pushIntoWorklist(edge);
            }
        }
    }
}

void CFLSolver::processCFLEdge(const CFLEdge* Y_edge)
{
    CFLNode* i = Y_edge->getSrcNode();
    CFLNode* j = Y_edge->getDstNode();

    /// For each production X -> Y
    ///     add X(i,j) if not exist to E and to worklist
    Symbol Y = Y_edge->getEdgeKind();
    if (grammar->hasProdsFromSingleRHS(Y))
        for(const Production& prod : grammar->getProdsFromSingleRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            numOfChecks++;
            if(const CFLEdge* newEdge = graph->addCFLEdge(i, j, X))
            {
                pushIntoWorklist(newEdge);
            }
        }

    /// For each production X -> Y Z
    /// Foreach outgoing edge Z(j,k) from node j do
    ///     add X(i,k) if not exist to E and to worklist
    if (grammar->hasProdsFromFirstRHS(Y))
        for(const Production& prod : grammar->getProdsFromFirstRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            for(const CFLEdge* Z_edge : j->getOutEdgeWithTy(grammar->getSecondRHSSymbol(prod)))
            {
                CFLNode* k = Z_edge->getDstNode();
                numOfChecks++;
                if(const CFLEdge* newEdge = graph->addCFLEdge(i, k, X))
                {
                    pushIntoWorklist(newEdge);
                }
            }
        }

    /// For each production X -> Z Y
    /// Foreach incoming edge Z(k,i) to node i do
    ///     add X(k,j) if not exist to E and to worklist
    if(grammar->hasProdsFromSecondRHS(Y))
        for(const Production& prod : grammar->getProdsFromSecondRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            for(const CFLEdge* Z_edge : i->getInEdgeWithTy(grammar->getFirstRHSSymbol(prod)))
            {
                CFLNode* k = Z_edge->getSrcNode();
                numOfChecks++;
                if(const CFLEdge* newEdge = graph->addCFLEdge(k, j, X))
                {
                    pushIntoWorklist(newEdge);
                }
            }
        }
}


void CFLSolver::solve()
{
    /// initial worklist
    initialize();

    while(!isWorklistEmpty())
    {
        /// Select and remove an edge Y(i,j) from worklist
        const CFLEdge* Y_edge = popFromWorklist();
        processCFLEdge(Y_edge);
    }
}

#if SVF_ENABLE_MATRIX_CFL
void CFLSolver::checkLAGraphResult(GrB_Info result, const char* operation,
                                   const char* message)
{
    if (result == GrB_SUCCESS)
        return;

    SVFUtil::errs() << "LAGraph operation '" << operation
                    << "' failed with status " << result;
    if (message != nullptr && message[0] != '\0')
        SVFUtil::errs() << ": " << message;
    SVFUtil::errs() << '\n';
    std::abort();
}

MatrixCFLSolverBase::MatrixCFLSolverBase(CFLGraph* graph, CFGrammar* grammar)
    : CFLSolver(graph, grammar)
{
}

void MatrixCFLSolverBase::setupGraphNodesMaps()
{
    SVFToLAGraphNodes.clear();
    LAGraphToSVFNodes.clear();
    GrB_Index index = 0;
    for (const auto& [nodeID, node] : *graph)
    {
        SVFToLAGraphNodes[nodeID] = index;
        LAGraphToSVFNodes[index++] = nodeID;
    }
    nodeNum = index;
}

void MatrixCFLSolverBase::convertResultFromLAGraph(GrB_Matrix matrix, Symbol label)
{
    GrB_Index count = 0;
    checkLAGraphResult(GrB_Matrix_nvals(&count, matrix), "GrB_Matrix_nvals",
                       nullptr);
    std::vector<GrB_Index> rows(count);
    std::vector<GrB_Index> columns(count);
    auto values = std::make_unique<bool[]>(count);
    checkLAGraphResult(
        GrB_Matrix_extractTuples_BOOL(rows.data(), columns.data(), values.get(),
                                      &count, matrix),
        "GrB_Matrix_extractTuples_BOOL", nullptr);
    for (GrB_Index i = 0; i < count; ++i)
        if (values[i])
            graph->addCFLEdge(graph->getGNode(LAGraphToSVFNodes.at(rows[i])),
                              graph->getGNode(LAGraphToSVFNodes.at(columns[i])),
                              label);
}

std::vector<MatrixCFLSolverBase::MatrixOwner> MatrixCFLSolverBase::ownMatrices(
    std::vector<GrB_Matrix>& slots)
{
    std::vector<MatrixOwner> owners;
    owners.reserve(slots.size());
    for (auto& slot : slots)
        owners.emplace_back(&slot, &GrB_Matrix_free);
    return owners;
}

void MatrixCFLSolverBase::resetInputMatrices(size_t count)
{
    setupGraphNodesMaps();
    adjMatrices.clear();
    adjMatricesHolder.assign(count, nullptr);
    adjMatrices = ownMatrices(adjMatricesHolder);
    for (auto& matrix : adjMatricesHolder)
        checkLAGraphResult(GrB_Matrix_new(&matrix, GrB_BOOL, nodeNum, nodeNum),
                           "GrB_Matrix_new", nullptr);
}

void MatrixCFLSolverBase::insertInputEdge(size_t matrixIndex, const CFLEdge* edge)
{
    checkLAGraphResult(
        GrB_Matrix_setElement_BOOL(adjMatricesHolder.at(matrixIndex), true,
                                   SVFToLAGraphNodes.at(edge->getSrcID()),
                                   SVFToLAGraphNodes.at(edge->getDstID())),
        "GrB_Matrix_setElement_BOOL", nullptr);
}

MTXSolver::MTXSolver(CFLGraph* _graph, CFGrammar* _grammar)
    : MatrixCFLSolverBase(_graph, _grammar)
{
    LAGraph_Init(nullptr);
    setupNonTermMaps();
    setupTermMaps();
    convertGrammarToLAGraphRules();
}

bool MTXSolver::pushIntoWorklist(const CFLEdge* item)
{
    // Will redo the initialization in initialize() anyway.
    // Just set the flag, that we are not done
    yetToBeSolved = true;

    return true;
}

bool MTXSolver::isWorklistEmpty()
{
    return !yetToBeSolved;
}

void MTXSolver::initialize()
{
    convertGraphToLAGraph();
    yetToBeSolved = true;
}

void MTXSolver::solve()
{
    initialize();

    std::vector<GrB_Matrix> outputs(nonTermsCount, nullptr);
    auto outputOwners = ownMatrices(outputs);

    char message[LAGRAPH_MSG_LEN] = {};
    GrB_Info result = LAGraph_CFL_reachability(
        outputs.data(), adjMatricesHolder.data(), termsCount, nonTermsCount,
        rules.data(), rules.size(), message);
    checkLAGraphResult(result, "LAGraph_CFL_reachability", message);

    yetToBeSolved = false;
    worklist.clear();
    if (SVF::Options::MTXCopyBackOnlyStarting())
    {
        auto startLabel = SVFToLAGraphNonTerm[graph->getStartKind()];
        convertResultFromLAGraph(outputs[startLabel], graph->getStartKind());
    }
    else
    {
        convertResultsFromLAGraph(outputs);
    }
}

static bool checkProductionsSame(
    const GrammarBase::SymbolMap<GrammarBase::Symbol, GrammarBase::Productions>&
        firstRHS,
    const GrammarBase::SymbolMap<GrammarBase::Symbol, GrammarBase::Productions>&
        secondRHS)
{
    GrammarBase::Productions fromFirstRhs;
    GrammarBase::Productions fromSecondRhs;
    for (auto& [firstRhs, prods_vec] : firstRHS)
    {
        for (auto& prod : prods_vec)
        {
            fromFirstRhs.insert(prod);
        }
    }
    for (auto& [secondRhs, prods_vec] : secondRHS)
    {
        for (auto& prod : prods_vec)
        {
            fromSecondRhs.insert(prod);
        }
    }

    return fromFirstRhs == fromSecondRhs;
}

void MTXSolver::setupTermMaps()
{
    termsCount = 0;
    for (auto& [nonterm, prod] : grammar->getSingleRHSToProds())
    {
        for (auto& single_prod : prod)
        {
            assert(single_prod.size() == 2);
            auto& termOrNonTerm = single_prod.back();
            if (SVFToLAGraphNonTerm.count(termOrNonTerm) > 0)
                continue;
            SVFToLAGraphTerm[termOrNonTerm] = termsCount;
            LAGraphToSVFTerm[termsCount] = termOrNonTerm;
            ++termsCount;
        }
    }

    for (auto& [nonterm, prod] : grammar->getFirstRHSToProds())
    {
        for (auto& single_prod : prod)
        {
            assert(single_prod.size() == 3);
            for (auto& termOrNonTerm : single_prod)
            {
                if (SVFToLAGraphNonTerm.count(termOrNonTerm) > 0)
                    continue;

                int newTerm = termsCount;
                bool alreadyInserted =
                    SVFToLAGraphTerm.count(termOrNonTerm) > 0;
                if (alreadyInserted)
                {
                    newTerm = SVFToLAGraphTerm.at(termOrNonTerm);
                }
                else
                {
                    SVFToLAGraphTerm[termOrNonTerm] = newTerm;
                    LAGraphToSVFTerm[newTerm] = termOrNonTerm;
                }

                // handle case of rule type A -> Bc by introducing new non term
                // and doing A -> BD D -> c
                if (SVFTermToLAGraphNonTerm.count(termOrNonTerm) == 0)
                {
                    SVFTermToLAGraphNonTerm[termOrNonTerm] = nonTermsCount;
                    LAGraphNonTermToSVFTerm[nonTermsCount] = termOrNonTerm;

                    // TODO Should be a separate function call
                    rules.push_back({.nonterm = nonTermsCount,
                                     .prod_A = newTerm,
                                     .prod_B = -1,
                                     .index = 0});
                    ++nonTermsCount;
                }
                if (!alreadyInserted)
                    ++termsCount;
            }
        }
    }

    auto& epsilonProds = grammar->getEpsilonProds();
    if (!epsilonProds.empty())
    {
        auto& epsilonTerm = epsilonProds.begin()->back();
        SVFToLAGraphTerm[epsilonTerm] = -1;
        LAGraphToSVFTerm[-1] = epsilonTerm;
    }

    // LAGraph starts nonterminal outputs empty. Give each original
    // nonterminal a terminal input that can seed its existing graph edges.
    for (const auto& [symbol, id] : SVFToLAGraphNonTerm)
    {
        SVFNonTermToLAGraphInput[symbol] = termsCount;
        LAGraphToSVFTerm[termsCount++] = symbol;
    }
}

void MTXSolver::setupNonTermMaps()
{
    assert(checkProductionsSame(grammar->getFirstRHSToProds(),
                                grammar->getSecondRHSToProds()));
    std::unordered_set<int> nonterminalKinds;
    for (const auto& [name, kind] : grammar->getNonterminals())
        nonterminalKinds.insert(kind);

    nonTermsCount = 0;
    auto registerNonterminal = [this](Symbol symbol) {
        if (SVFToLAGraphNonTerm.count(symbol) != 0)
            return;
        SVFToLAGraphNonTerm[symbol] = nonTermsCount;
        LAGraphToSVFNonTerm[nonTermsCount] = symbol;
        ++nonTermsCount;
    };
    // LAGraph requires the start nonterminal to have index zero.
    registerNonterminal(Symbol(grammar->getStartKind()));

    auto insertProduction = [&](const Production& prod, bool epsilon) {
        for (Symbol symbol : prod)
            if (nonterminalKinds.count(symbol.kind) != 0)
                registerNonterminal(symbol);
        Production rhs;
        if (!epsilon)
            rhs.assign(prod.begin() + 1, prod.end());
        origRules[prod.front()].insert(std::move(rhs));
    };
    for (const auto& prod : grammar->getEpsilonProds())
        insertProduction(prod, true);
    for (const auto& [rhs, prods] : grammar->getSingleRHSToProds())
        for (const auto& prod : prods)
            insertProduction(prod, false);
    for (const auto& [rhs, prods] : grammar->getFirstRHSToProds())
        for (const auto& prod : prods)
            insertProduction(prod, false);
}

void MTXSolver::handleSingleNonTermRules()
{
    std::unordered_map<GrammarBase::Symbol, GrammarBase::Productions,
                       CFGrammar::SymbolHash>
        expandedRules;
    for (const auto& [symbol, id] : SVFToLAGraphNonTerm)
    {
        std::vector<Symbol> workList{symbol};
        std::unordered_set<Symbol, CFGrammar::SymbolHash> visited;
        while (!workList.empty())
        {
            Symbol current = workList.back();
            workList.pop_back();
            if (!visited.insert(current).second)
                continue;

            // X ->* Y must inherit supplied Y edges as well as Y's rules.
            LAGraph_rule_WCNF inputRule{};
            inputRule.nonterm = id;
            inputRule.prod_A = SVFNonTermToLAGraphInput.at(current);
            inputRule.prod_B = -1;
            rules.push_back(inputRule);

            auto found = origRules.find(current);
            if (found == origRules.end())
                continue;
            for (const auto& rhs : found->second)
            {
                if (rhs.size() == 1 &&
                    SVFToLAGraphNonTerm.count(rhs.front()) != 0)
                    workList.push_back(rhs.front());
                else
                    expandedRules[symbol].insert(rhs);
            }
        }
    }
    origRules = std::move(expandedRules);
}

void MTXSolver::convertGrammarToLAGraphRules()
{
    handleSingleNonTermRules();

    auto convertSVFNonTermToLAGraph = [this](GrammarBase::Symbol kind) {
        if (SVFTermToLAGraphNonTerm.count(kind) > 0)
        {
            return SVFTermToLAGraphNonTerm[kind];
        }
        return SVFToLAGraphNonTerm.at(kind);
    };

    for (auto& [nonTerm, prods_vec] : origRules)
    {
        for (auto& prod : prods_vec)
        {
            LAGraph_rule_WCNF newRule{.nonterm =
                                          SVFToLAGraphNonTerm.at(nonTerm),
                                      .prod_A = -1,
                                      .prod_B = -1,
                                      .index = 0};

            if (prod.empty())
            {
                // Empty RHS represents epsilon, including inherited rules.
            }
            else if (prod.size() == 1)
            {
                newRule.prod_A = SVFToLAGraphTerm.at(prod.at(0));
            }
            else if (prod.size() == 2)
            {
                newRule.prod_A = convertSVFNonTermToLAGraph(prod.at(0));
                newRule.prod_B = convertSVFNonTermToLAGraph(prod.at(1));
            }
            else
            {
                assert(false && "Wrong size of prods vec!!!!\n");
            }
            rules.push_back(std::move(newRule));
        }
    }
}

void MTXSolver::convertGraphToLAGraph()
{
    resetInputMatrices(termsCount);

    for (auto& edgeIt : graph->getCFLEdges())
    {
        Symbol symbol(edgeIt->getEdgeKind());
        int edgeKind;
        auto terminal = SVFToLAGraphTerm.find(symbol);
        auto nonterminal = SVFNonTermToLAGraphInput.find(symbol);
        if (terminal != SVFToLAGraphTerm.end())
            edgeKind = terminal->second;
        else if (nonterminal != SVFNonTermToLAGraphInput.end())
            edgeKind = nonterminal->second;
        else
            continue;

        if (edgeKind == -1)
            continue;

        insertInputEdge(edgeKind, edgeIt);
    }
}

void MTXSolver::convertResultsFromLAGraph(
    const std::vector<GrB_Matrix>& outputs)
{
    for (int LAGraphNonTermId = 0, endI = outputs.size();
         LAGraphNonTermId != endI; ++LAGraphNonTermId)
    {
        if (LAGraphToSVFNonTerm.count(LAGraphNonTermId) == 0)
            continue;

        auto Label = LAGraphToSVFNonTerm[LAGraphNonTermId];
        auto matrix = outputs[LAGraphNonTermId];
        convertResultFromLAGraph(matrix, Label);
    }
}

#endif

void POCRSolver::buildCFLData()
{
    for (CFLEdge* edge: graph->getCFLEdges())
        addEdge(edge->getSrcID(), edge->getDstID(), edge->getEdgeKind());
}

void POCRSolver::processCFLEdge(const CFLEdge* Y_edge)
{
    CFLNode* i = Y_edge->getSrcNode();
    CFLNode* j = Y_edge->getDstNode();

    /// For each production X -> Y
    ///     add X(i,j) if not exist to E and to worklist
    Symbol Y = Y_edge->getEdgeKind();
    if (grammar->hasProdsFromSingleRHS(Y))
        for(const Production& prod : grammar->getProdsFromSingleRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            numOfChecks++;
            if (addEdge(i->getId(), j->getId(), X))
            {
                const CFLEdge* newEdge = graph->addCFLEdge(Y_edge->getSrcNode(), Y_edge->getDstNode(), X);
                pushIntoWorklist(newEdge);
            }

        }

    /// For each production X -> Y Z
    /// Foreach outgoing edge Z(j,k) from node j do
    ///     add X(i,k) if not exist to E and to worklist
    if (grammar->hasProdsFromFirstRHS(Y))
        for(const Production& prod : grammar->getProdsFromFirstRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            NodeBS diffDsts = addEdges(i->getId(), getSuccMap(j->getId())[grammar->getSecondRHSSymbol(prod)], X);
            numOfChecks += getSuccMap(j->getId())[grammar->getSecondRHSSymbol(prod)].count();
            for (NodeID diffDst: diffDsts)
            {
                const CFLEdge* newEdge = graph->addCFLEdge(i, graph->getGNode(diffDst), X);
                pushIntoWorklist(newEdge);
            }
        }

    /// For each production X -> Z Y
    /// Foreach incoming edge Z(k,i) to node i do
    ///     add X(k,j) if not exist to E and to worklist
    if(grammar->hasProdsFromSecondRHS(Y))
        for(const Production& prod : grammar->getProdsFromSecondRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            NodeBS diffSrcs = addEdges(getPredMap(i->getId())[grammar->getFirstRHSSymbol(prod)], j->getId(), X);
            numOfChecks += getPredMap(i->getId())[grammar->getFirstRHSSymbol(prod)].count();
            for (NodeID diffSrc: diffSrcs)
            {
                const CFLEdge* newEdge = graph->addCFLEdge(graph->getGNode(diffSrc), j, X);
                pushIntoWorklist(newEdge);
            }
        }
}

/*!
 * As in CFLSolver::initialize, the first solve starts from every edge of the graph, and a later
 * one from the worklist, which holds the edges added since the last solve (CFLAlias::solve pushes
 * each edge it adds). The edges a solve starts from enter succMap and predMap before any edge is
 * processed, so that processing each joins it with every edge of the graph.
 */
void POCRSolver::initializeCFLData()
{
    if (!initialized)
    {
        buildCFLData();
        for(auto edge : graph->getCFLEdges())
        {
            pushIntoWorklist(edge);
        }
        initialized = true;
        return;
    }
    std::vector<const CFLEdge*> addedEdges;
    while (!isWorklistEmpty())
        addedEdges.push_back(popFromWorklist());
    for (const CFLEdge* edge : addedEdges)
    {
        addEdge(edge->getSrcID(), edge->getDstID(), edge->getEdgeKind());
        pushIntoWorklist(edge);
    }
}

void POCRSolver::initialize()
{
    initializeCFLData();

    /// Foreach production X -> epsilon
    ///     add X(i,i) if not exist to E and to worklist
    for(const Production& prod : grammar->getEpsilonProds())
    {
        for(auto IDMap : getSuccMap())
        {
            Symbol X = grammar->getLHSSymbol(prod);
            if (addEdge(IDMap.first, IDMap.first, X))
            {
                CFLNode* i = graph->getGNode(IDMap.first);
                const CFLEdge* newEdge = graph->addCFLEdge(i, i, X);
                pushIntoWorklist(newEdge);
            }
        }
    }
}

void POCRHybridSolver::processCFLEdge(const CFLEdge* Y_edge)
{
    CFLNode* i = Y_edge->getSrcNode();
    CFLNode* j = Y_edge->getDstNode();

    /// For each production X -> Y
    ///     add X(i,j) if not exist to E and to worklist
    Symbol Y = Y_edge->getEdgeKind();
    if (grammar->hasProdsFromSingleRHS(Y))
        for(const Production& prod : grammar->getProdsFromSingleRHS(Y))
        {
            Symbol X = grammar->getLHSSymbol(prod);
            numOfChecks++;
            if (addEdge(i->getId(), j->getId(), X))
            {
                const CFLEdge* newEdge = graph->addCFLEdge(Y_edge->getSrcNode(), Y_edge->getDstNode(), X);
                pushIntoWorklist(newEdge);
            }

        }

    /// For each production X -> Y Z
    /// Foreach outgoing edge Z(j,k) from node j do
    ///     add X(i,k) if not exist to E and to worklist
    if (grammar->hasProdsFromFirstRHS(Y))
        for(const Production& prod : grammar->getProdsFromFirstRHS(Y))
        {
            if ((grammar->getLHSSymbol(prod) == grammar->strToSymbol("F")) && (Y == grammar->strToSymbol("F")) && (grammar->getSecondRHSSymbol(prod) == grammar->strToSymbol("F")))
            {
                addArc(i->getId(), j->getId());
            }
            else
            {
                Symbol X = grammar->getLHSSymbol(prod);
                NodeBS diffDsts = addEdges(i->getId(), getSuccMap(j->getId())[grammar->getSecondRHSSymbol(prod)], X);
                numOfChecks += getSuccMap(j->getId())[grammar->getSecondRHSSymbol(prod)].count();
                for (NodeID diffDst: diffDsts)
                {
                    const CFLEdge* newEdge = graph->addCFLEdge(i, graph->getGNode(diffDst), X);
                    pushIntoWorklist(newEdge);
                }
            }
        }

    /// For each production X -> Z Y
    /// Foreach incoming edge Z(k,i) to node i do
    ///     add X(k,j) if not exist to E and to worklist
    if(grammar->hasProdsFromSecondRHS(Y))
        for(const Production& prod : grammar->getProdsFromSecondRHS(Y))
        {
            if ((grammar->getLHSSymbol(prod) == grammar->strToSymbol("F")) && (Y == grammar->strToSymbol("F")) && (grammar->getFirstRHSSymbol(prod) == grammar->strToSymbol("F")))
            {
                addArc(i->getId(), j->getId());
            }
            else
            {
                Symbol X = grammar->getLHSSymbol(prod);
                NodeBS diffSrcs = addEdges(getPredMap(i->getId())[grammar->getFirstRHSSymbol(prod)], j->getId(), X);
                numOfChecks += getPredMap(i->getId())[grammar->getFirstRHSSymbol(prod)].count();
                for (NodeID diffSrc: diffSrcs)
                {
                    const CFLEdge* newEdge = graph->addCFLEdge(graph->getGNode(diffSrc), j, X);
                    pushIntoWorklist(newEdge);
                }
            }
        }
}

void POCRHybridSolver::initialize()
{
    initializeCFLData();

    // init hybrid dataset
    for (auto it = graph->begin(); it != graph->end(); ++it)
    {
        NodeID nId = it->first;
        addInd_h(nId, nId);
    }

    ///     add X(i,i) if not exist to E and to worklist
    for(const Production& prod : grammar->getEpsilonProds())
    {
        for(auto IDMap : getSuccMap())
        {
            Symbol X = grammar->getLHSSymbol(prod);
            if (addEdge(IDMap.first, IDMap.first, X))
            {
                CFLNode* i = graph->getGNode(IDMap.first);
                const CFLEdge* newEdge = graph->addCFLEdge(i, i, X);
                pushIntoWorklist(newEdge);
            }
        }
    }
}

void POCRHybridSolver::addArc(NodeID src, NodeID dst)
{
    if(hasEdge(src, dst, grammar->strToSymbol("F")))
        return;

    for (auto& iter: indMap[src])
    {
        meld(iter.first, getNode_h(iter.first, src), getNode_h(dst, dst));
    }
}


void POCRHybridSolver::meld(NodeID x, TreeNode* uNode, TreeNode* vNode)
{
    numOfChecks++;

    TreeNode* newVNode = addInd_h(x, vNode->id);
    if (!newVNode)
        return;

    insertEdge_h(uNode, newVNode);
    for (TreeNode* vChild: vNode->children)
    {
        meld_h(x, newVNode, vChild);
    }
}

bool POCRHybridSolver::hasInd_h(NodeID src, NodeID dst)
{
    auto it = indMap.find(dst);
    if (it == indMap.end())
        return false;
    return (it->second.find(src) != it->second.end());
}

POCRHybridSolver::TreeNode* POCRHybridSolver::addInd_h(NodeID src, NodeID dst)
{
    TreeNode* newNode = new TreeNode(dst);
    auto resIns = indMap[dst].insert(std::make_pair(src, newNode));
    if (resIns.second)
        return resIns.first->second;
    delete newNode;
    return nullptr;
}

void POCRHybridSolver::addArc_h(NodeID src, NodeID dst)
{
    if (!hasInd_h(src, dst))
    {
        for (auto iter: indMap[src])
        {
            meld_h(iter.first, getNode_h(iter.first, src), getNode_h(dst, dst));
        }
    }
}

void POCRHybridSolver::meld_h(NodeID x, TreeNode* uNode, TreeNode* vNode)
{
    TreeNode* newVNode = addInd_h(x, vNode->id);
    if (!newVNode)
        return;

    insertEdge_h(uNode, newVNode);
    for (TreeNode* vChild: vNode->children)
    {
        meld_h(x, newVNode, vChild);
    }
}