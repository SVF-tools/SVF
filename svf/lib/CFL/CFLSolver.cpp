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
#include <chrono>
#include <cstdlib>
#include <iostream>

using namespace SVF;

double CFLSolver::numOfChecks = 0;

void CFLSolver::initialize()
{
    for(auto it = graph->begin(); it!= graph->end(); it++)
    {
        for(const CFLEdge* edge : (*it).second->getOutEdges())
        {
            pushIntoWorklist(edge);
        }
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

    auto begin_first = std::chrono::high_resolution_clock::now();
    while (!isWorklistEmpty())
    {
        /// Select and remove an edge Y(i,j) from worklist
        const CFLEdge* Y_edge = popFromWorklist();
        processCFLEdge(Y_edge);
    }

    auto end_first = std::chrono::high_resolution_clock::now();
    if (Options::CFLAliasMeasureAlgorithmRuntime())
    {
        auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                        end_first - begin_first)
                        .count();
        std::cout << "Time passed: " << diff << " ms" << std::endl;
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
    auto begin_init = std::chrono::high_resolution_clock::now();
    initialize();

    std::vector<GrB_Matrix> outputs(nonTermsCount, nullptr);
    auto outputOwners = ownMatrices(outputs);
    auto end_init = std::chrono::high_resolution_clock::now();
    if (Options::CFLAliasMeasureAlgorithmRuntime())
    {
        auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                        end_init - begin_init)
                        .count();
        std::cout << "MTX: for init time passed: " << diff << " ms"
                  << std::endl;
    }

    auto begin_first = std::chrono::high_resolution_clock::now();
    char message[LAGRAPH_MSG_LEN] = {};
    GrB_Info result = LAGraph_CFL_reachability(
        outputs.data(), adjMatricesHolder.data(), termsCount, nonTermsCount,
        rules.data(), rules.size(), message);
    checkLAGraphResult(result, "LAGraph_CFL_reachability", message);

    auto end_first = std::chrono::high_resolution_clock::now();
    if (Options::CFLAliasMeasureAlgorithmRuntime())
    {
        auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                        end_first - begin_first)
                        .count();
        std::cout << "Time passed: " << diff << " ms" << std::endl;
    }
    yetToBeSolved = false;
    worklist.clear();
    auto begin_finish = std::chrono::high_resolution_clock::now();
    if (SVF::Options::MTXCopyBackOnlyStarting())
    {
        auto startLabel = SVFToLAGraphNonTerm[graph->getStartKind()];
        convertResultFromLAGraph(outputs[startLabel], graph->getStartKind());
    }
    else
    {
        convertResultsFromLAGraph(outputs);
    }

    auto end_finish = std::chrono::high_resolution_clock::now();
    if (Options::CFLAliasMeasureAlgorithmRuntime())
    {
        auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                        end_finish - begin_finish)
                        .count();
        std::cout << "MTX: for copy back time passed: " << diff << " ms"
                  << std::endl;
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

AdvMTXSolver::AdvMTXSolver(CFLGraph* _graph, CFGrammar* _grammar)
    : MatrixCFLSolverBase(_graph, _grammar)
{
    checkIndexedRules();
    LAGraph_Init(nullptr);
    setupGraphNodesMaps();
    setupRules();
    LAGraphRules = initRules();
}

[[noreturn]] void AdvMTXSolver::rejectIndexedGrammar(const std::string& reason,
                                                     Symbol symbol) const
{
    std::string symbolName = grammar->kindToStr(symbol.kind);
    if (symbol.variableAttribute != 0)
        symbolName += "_" + std::string(1, char(symbol.variableAttribute));
    else if (grammar->getAttrSyms().count(symbol.kind) != 0)
        symbolName += "_" + std::to_string(symbol.attribute);

    SVFUtil::errs() << "AdvMTXSolver requires uniformly indexed grammar "
                       "rules: "
                    << reason << " (symbol " << symbolName << ")\n";
    std::abort();
}

void AdvMTXSolver::insertSymbols(const std::unordered_set<int>& symbolsSet)
{
    for (auto kind : symbolsSet)
    {
        if (symbolKindToBase.count(kind) != 0)
            continue;
        symbolKindToBase[kind] = symbolsCount;
        auto found = symbolAttributes.find(kind);
        // Unused declared symbols still get a single empty input matrix.
        std::vector<unsigned> attributes = found == symbolAttributes.end()
                                               ? std::vector<unsigned>{0}
                                               : found->second;
        for (auto attribute : attributes)
        {
            Symbol symbol(kind);
            symbol.attribute = attribute;
            SVFToLAGraphSymbol[symbol] = symbolsCount;
            LAGraphToSVFSymbol[symbolsCount++] = symbol;
        }
    }
}

void AdvMTXSolver::setupRules()
{
    std::unordered_map<std::vector<Symbol>, CFGrammar::Productions,
                       CFGrammar::SymbolVectorHash>
        ProductionToIndices;

    for (auto& [termName, termId] : grammar->getTerminals())
        origTerms.insert(termId);
    for (auto& [termName, termId] : grammar->getNonterminals())
        origNonTerms.insert(termId);

    // Counts refer to dense LAGraph positions, not original attributes.
    for (const auto& [kind, attributes] : symbolAttributes)
        SVFSymbolKindToMaxAttrVal[kind] = attributes.size() - 1;

    CFGrammar::Symbol epsilonTerm = 0;
    if (grammar->getTerminals().count("epsilon"))
    {
        epsilonTerm = grammar->strToKind("epsilon");
        SVFToLAGraphSymbol[epsilonTerm] = -1;
        symbolKindToBase[epsilonTerm.kind] = -1;
        LAGraphToSVFSymbol[-1] = epsilonTerm;
    }

    for (auto& prod : grammar->getEpsilonProds())
    {
        auto& nonterm = grammar->getLHSSymbol(prod);
        assert(origTerms.count(nonterm.kind) == 0);

        CFGrammar::Symbol zeroedNonTerm = nonterm.kind;
        origRules[zeroedNonTerm].insert({epsilonTerm});
    }

    for (auto& [singleRhs, prods_vec] : grammar->getSingleRHSToProds())
    {
        for (auto& prod : prods_vec)
        {
            auto& nonterm = grammar->getLHSSymbol(prod);
            auto rhs = prod.at(1);
            assert(origTerms.count(nonterm.kind) == 0);

            CFGrammar::Symbol zeroedNonTerm = nonterm.kind;
            CFGrammar::Symbol zeroedRhs = rhs.kind;
            origRules[zeroedNonTerm].insert({zeroedRhs});
        }
    }

    for (auto& [firstRhs, prods_vec] : grammar->getFirstRHSToProds())
    {
        for (auto& prod : prods_vec)
        {
            auto& Nonterm = grammar->getLHSSymbol(prod);
            assert(origTerms.count(Nonterm.kind) == 0);
            auto FirstRhs = prod.at(1);
            auto SecondRhs = prod.at(2);

            CFGrammar::Symbol zeroedNonTerm = Nonterm.kind;
            CFGrammar::Symbol zeroedFirstRhs = FirstRhs.kind;
            CFGrammar::Symbol zeroedSecondRhs = SecondRhs.kind;
            origRules[zeroedNonTerm].insert({zeroedFirstRhs, zeroedSecondRhs});
        }
    }

    // LAGraph requires the start symbol at position zero.
    insertSymbols({int(grammar->getStartKind())});
    insertSymbols(origTerms);
    insertSymbols(origNonTerms);
}

void AdvMTXSolver::checkIndexedRules()
{
    GrammarBase::Productions productions;
    for (const auto& prod : grammar->getEpsilonProds())
        productions.insert(prod);
    for (const auto& [rhs, prods] : grammar->getSingleRHSToProds())
        productions.insert(prods.begin(), prods.end());
    for (const auto& [rhs, prods] : grammar->getFirstRHSToProds())
        productions.insert(prods.begin(), prods.end());

    symbolAttributes.clear();
    for (const auto& prod : productions)
        for (Symbol symbol : prod)
        {
            if (symbol.variableAttribute != 0)
                rejectIndexedGrammar("unexpanded index variable", symbol);
            symbolAttributes[symbol.kind].push_back(symbol.attribute);
        }
    for (auto& [kind, attributes] : symbolAttributes)
    {
        std::sort(attributes.begin(), attributes.end());
        attributes.erase(std::unique(attributes.begin(), attributes.end()),
                         attributes.end());
    }

    std::unordered_map<Production, std::unordered_set<unsigned>,
                       GrammarBase::SymbolVectorHash>
        families;
    for (const auto& prod : productions)
    {
        Production shape;
        const std::vector<unsigned>* domain = nullptr;
        unsigned index = 0;
        for (Symbol symbol : prod)
        {
            const auto& attributes = symbolAttributes.at(symbol.kind);
            // A family containing only zero stays fixed.
            if (attributes.size() != 1 || attributes.front() != 0)
            {
                if (domain != nullptr &&
                    (*domain != attributes || index != symbol.attribute))
                    rejectIndexedGrammar(
                        "indexed symbols must have matching attributes "
                        "and attribute domains",
                        symbol);
                domain = &attributes;
                index = symbol.attribute;
            }
            shape.push_back(Symbol(symbol.kind));
        }
        families[shape].insert(index);
    }
    for (const auto& [shape, indices] : families)
    {
        size_t count = 1;
        for (Symbol symbol : shape)
            count = std::max(count, symbolAttributes.at(symbol.kind).size());
        if (indices.size() != count)
            rejectIndexedGrammar(
                "incomplete indexed rule family for its attribute domain",
                shape.front());
    }
}

bool AdvMTXSolver::pushIntoWorklist(const CFLEdge* item)
{
    // Will redo the initialization in initialize() anyway.
    // Just set the flag, that we are not done
    yetToBeSolved = true;

    return true;
}

bool AdvMTXSolver::isWorklistEmpty()
{
    return !yetToBeSolved;
}

void AdvMTXSolver::convertGraphToLAGraph()
{
    resetInputMatrices(symbolsCount);

    auto& kindToAttrMap = grammar->getKindToAttrsMap();
    for (auto& edgeIt : graph->getCFLEdges())
    {
        auto SVFSymbol = GrammarBase::Symbol(edgeIt->getEdgeKind());

        if (origTerms.count(SVFSymbol.kind) && SVFSymbol.attribute > 0)
        {
            if (kindToAttrMap.count(SVFSymbol.kind) == 0)
                continue;
            if (kindToAttrMap.at(SVFSymbol.kind).count(SVFSymbol.attribute) ==
                0)
                continue;
        }

        int edgeKind = SVFToLAGraphSymbol.at(SVFSymbol);
        if (edgeKind == -1)
            continue;

        insertInputEdge(edgeKind, edgeIt);
    }
}

int AdvMTXSolver::maxAttrValOrZero(int kind)
{
    if (SVFSymbolKindToMaxAttrVal.count(kind))
        return SVFSymbolKindToMaxAttrVal.at(kind);
    return 0;
}

int AdvMTXSolver::getProdInfo(int svfKind, bool prodA,
                              uint8_t& indexedTermsUpdate, int& maxAttrVal)
{
    auto maxSingleRhsInd = maxAttrValOrZero(svfKind) + 1;
    if (maxSingleRhsInd > 1)
    {
        auto update =
            prodA ? LAGraph_EWNCF_INDEX_PROD_A : LAGraph_EWNCF_INDEX_PROD_B;
        indexedTermsUpdate |= update;
    }
    assert(!(maxAttrVal > 1 && maxSingleRhsInd > 1 &&
             maxAttrVal != maxSingleRhsInd) &&
           "Different maximums!!");
    maxAttrVal = std::max(maxSingleRhsInd, maxAttrVal);
    auto singleRhsTermLAGraph = symbolKindToBase.at(svfKind);

    return singleRhsTermLAGraph;
}

int AdvMTXSolver::handleTermInDoubleProd(std::vector<LAGraph_rule_EWCNF>& rules,
                                         int kind, int LAGraphId)
{
    if (origNonTerms.count(kind))
        return LAGraphId;
    if (SVFTermToLAGraphNonTerm.count(kind))
        return SVFTermToLAGraphNonTerm.at(kind);

    int NewLAGraphNonTermId = symbolsCount;
    SVFTermToLAGraphNonTerm[kind] = NewLAGraphNonTermId;

    auto indexCount = maxAttrValOrZero(kind) + 1;
    for (int i = 0; i < indexCount; ++i)
    {
        Symbol SVFSymbol(kind);
        SVFSymbol.attribute = symbolAttributes.at(kind).at(i);

        int LAGraphNonTermId = symbolsCount++;
        LAGraphAddedNonTerms.insert(LAGraphNonTermId);
        LAGraphToSVFSymbol[LAGraphNonTermId] = SVFSymbol;
    }

    uint8_t indexedSymbols =
        indexCount > 1
            ? (LAGraph_EWNCF_INDEX_NONTERM | LAGraph_EWNCF_INDEX_PROD_A)
            : 0;

    rules.push_back({.nonterm = NewLAGraphNonTermId,
                     .prod_A = LAGraphId,
                     .prod_B = -1,
                     .indexed_count = static_cast<uint32_t>(indexCount),
                     .indexed = indexedSymbols});
    return NewLAGraphNonTermId;
}

std::vector<LAGraph_rule_EWCNF> AdvMTXSolver::initRules()
{
    std::vector<LAGraph_rule_EWCNF> rules;
    rules.reserve(origRules.size());
    int identityNonTerm = -1;

    for (const auto& [nonTerm, prods] : origRules)
    {
        auto nonTermIndexCount = maxAttrValOrZero(nonTerm.kind) + 1;
        uint8_t nonTermIndexed =
            nonTermIndexCount > 1 ? LAGraph_EWNCF_INDEX_NONTERM : 0;
        auto nonTermLAGraph = symbolKindToBase.at(nonTerm.kind);

        for (const auto& prod : prods)
        {
            auto indexedCount = nonTermIndexCount;
            uint8_t indexedSymbols = nonTermIndexed;

            assert(prod.size() == 1 || prod.size() == 2);
            int prodA =
                getProdInfo(prod[0], true, indexedSymbols, indexedCount);
            int prodB = -1;
            if (prod.size() == 2)
            {
                prodB =
                    getProdInfo(prod[1], false, indexedSymbols, indexedCount);
                prodA = handleTermInDoubleProd(rules, prod[0], prodA);
                prodB = handleTermInDoubleProd(rules, prod[1], prodB);
            }
            else if (origNonTerms.count(prod[0].kind) != 0)
            {
                // A -> B becomes A -> B E, E -> epsilon. Substituting B's
                // productions would correlate independent index families.
                // Binary rules also propagate unit cycles to a fixed point.
                if (identityNonTerm == -1)
                {
                    identityNonTerm = symbolsCount++;
                    LAGraphAddedNonTerms.insert(identityNonTerm);
                    LAGraph_rule_EWCNF epsilonRule{};
                    epsilonRule.nonterm = identityNonTerm;
                    epsilonRule.prod_A = -1;
                    epsilonRule.prod_B = -1;
                    epsilonRule.indexed_count = 1;
                    rules.push_back(epsilonRule);
                }
                prodB = identityNonTerm;
            }

            LAGraph_rule_EWCNF rule{};
            rule.nonterm = nonTermLAGraph;
            rule.prod_A = prodA;
            rule.prod_B = prodB;
            rule.indexed_count = indexedCount;
            rule.indexed = indexedSymbols;
            rules.push_back(rule);
        }
    }
    return rules;
}

void AdvMTXSolver::convertResultsFromLAGraph(
    const std::vector<GrB_Matrix>& outputs)
{
    for (int LAGraphSymbolId = 0, endI = outputs.size();
         LAGraphSymbolId != endI; ++LAGraphSymbolId)
    {
        if (LAGraphAddedNonTerms.count(LAGraphSymbolId) != 0)
            continue;
        auto SVFSymbol = LAGraphToSVFSymbol.at(LAGraphSymbolId);
        if (origTerms.count(SVFSymbol.kind))
            continue;
        auto matrix = outputs[LAGraphSymbolId];
        convertResultFromLAGraph(matrix, SVFSymbol);
    }
}

void AdvMTXSolver::solve()
{
    convertGraphToLAGraph();
    std::vector<GrB_Matrix> outputs(symbolsCount, nullptr);
    auto outputOwners = ownMatrices(outputs);

    auto begin_first = std::chrono::high_resolution_clock::now();
    u32_t configuredOptimizations = Options::AdvancedMTXOptimizations();
    if ((configuredOptimizations & ~u32_t(AllOptimizations)) != 0)
    {
        SVFUtil::errs() << "Invalid -adv-mtx-optimizations mask: "
                        << configuredOptimizations
                        << "; supported bits are 1, 2, 4, and 8\n";
        std::abort();
    }

    char message[LAGRAPH_MSG_LEN] = {};
    GrB_Info result = LAGraph_CFL_reachability_adv(
        outputs.data(), adjMatricesHolder.data(), symbolsCount,
        LAGraphRules.data(), LAGraphRules.size(), message,
        static_cast<int8_t>(configuredOptimizations));
    checkLAGraphResult(result, "LAGraph_CFL_reachability_adv", message);
    auto end_first = std::chrono::high_resolution_clock::now();
    if (Options::CFLAliasMeasureAlgorithmRuntime())
    {
        auto diff = std::chrono::duration_cast<std::chrono::milliseconds>(
                        end_first - begin_first)
                        .count();
        std::cout << "Time passed: " << diff << " ms" << std::endl;
    }
    yetToBeSolved = false;
    worklist.clear();
    if (SVF::Options::MTXCopyBackOnlyStarting())
    {
        auto startLabel = SVFToLAGraphSymbol[graph->getStartKind()];
        convertResultFromLAGraph(outputs[startLabel], graph->getStartKind());
    }
    else
    {
        convertResultsFromLAGraph(outputs);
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

void POCRSolver::initialize()
{
    /// Edges added to the graph since the last solve (CFLAlias::solve adds edges between solves)
    /// enter succMap and predMap
    buildCFLData();

    for(auto edge : graph->getCFLEdges())
    {
        pushIntoWorklist(edge);
    }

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
    /// Edges added to the graph since the last solve (CFLAlias::solve adds edges between solves)
    /// enter succMap and predMap
    buildCFLData();

    for(auto edge : graph->getCFLEdges())
    {
        pushIntoWorklist(edge);
    }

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