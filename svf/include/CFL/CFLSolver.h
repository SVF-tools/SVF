//===----- CFLSolver.h -- Context-free language reachability solver--------------//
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
 * CFLSolver.h
 *
 *  Created on: March 5, 2022
 *      Author: Yulei Sui， Yuxiang Lei
 */

#ifndef INCLUDE_CFL_CFLSolver_H_
#define INCLUDE_CFL_CFLSolver_H_

#include "CFL/CFGrammar.h"
#include "Graphs/CFLGraph.h"
#include "Util/GeneralType.h"
#include "Util/WorkList.h"
#include "Util/config.h"
#if SVF_ENABLE_MATRIX_CFL
#    include "LAGraphX.h"
#endif
#include <memory>

using namespace std;

namespace SVF
{
typedef GrammarBase::Symbol Label;

class CFLSolver
{

public:
    /// Define worklist
    typedef FIFOWorkList<const CFLEdge*> WorkList;
    typedef CFGrammar::Production Production;
    typedef CFGrammar::Symbol Symbol;

    static double numOfChecks;

    CFLSolver(CFLGraph* _graph, CFGrammar* _grammar): graph(_graph), grammar(_grammar)
    {
    }

    virtual ~CFLSolver()
    {
        delete graph;
        delete grammar;
    }

    /// Initialize worklist
    virtual void initialize();

    /// Process CFLEdge
    virtual void processCFLEdge(const CFLEdge* Y_edge);

    /// Start solving
    virtual void solve();

    /// Return CFL Graph
    inline const CFLGraph* getGraph() const
    {
        return graph;
    }

    /// Return CFL Grammar
    inline const CFGrammar* getGrammar() const
    {
        return grammar;
    }
    virtual inline bool pushIntoWorklist(const CFLEdge* item)
    {
        return worklist.push(item);
    }
    virtual inline bool isWorklistEmpty()
    {
        return worklist.empty();
    }

protected:
    /// Worklist operations
    //@{
    inline const CFLEdge* popFromWorklist()
    {
        return worklist.pop();
    }

    inline bool isInWorklist(const CFLEdge* item)
    {
        return worklist.find(item);
    }
    //@}

protected:
#if SVF_ENABLE_MATRIX_CFL
    static void checkLAGraphResult(GrB_Info result, const char* operation,
                                   const char* message);

#endif

    CFLGraph* graph;
    CFGrammar* grammar;
    /// Worklist for resolution
    WorkList worklist;
    /// Whether every edge of the graph has been pushed into the worklist (initialize)
    bool initialized = false;

};

#if SVF_ENABLE_MATRIX_CFL
/// Shared GraphBLAS storage and graph conversion for matrix solvers.
struct MatrixCFLSolverBase : public CFLSolver
{
    using MatrixOwner = std::unique_ptr<GrB_Matrix, decltype(&GrB_Matrix_free)>;

    MatrixCFLSolverBase(CFLGraph* graph, CFGrammar* grammar);
    MatrixCFLSolverBase(const MatrixCFLSolverBase&) = delete;
    MatrixCFLSolverBase& operator=(const MatrixCFLSolverBase&) = delete;

    std::unordered_map<NodeID, GrB_Index> SVFToLAGraphNodes;
    std::unordered_map<GrB_Index, NodeID> LAGraphToSVFNodes;
    // Owners must be destroyed before the slots they point into.
    std::vector<GrB_Matrix> adjMatricesHolder;
    std::vector<MatrixOwner> adjMatrices;
    size_t nodeNum{};

    void setupGraphNodesMaps();

    void convertResultFromLAGraph(GrB_Matrix matrix, Symbol label);

protected:
    // The caller keeps slots alive and at a stable address until owners die.
    static std::vector<MatrixOwner> ownMatrices(std::vector<GrB_Matrix>& slots);

    void resetInputMatrices(size_t count);

    void insertInputEdge(size_t matrixIndex, const CFLEdge* edge);
};

struct MTXSolver : public MatrixCFLSolverBase
{
    MTXSolver(CFLGraph* _graph, CFGrammar* _grammar);
    std::vector<LAGraph_rule_WCNF> rules;
    std::unordered_map<GrammarBase::Symbol, GrammarBase::Productions,
                       CFGrammar::SymbolHash>
        origRules;

    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFToLAGraphNonTerm;
    std::unordered_map<int, GrammarBase::Symbol> LAGraphToSVFNonTerm;
    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFToLAGraphTerm;
    std::unordered_map<int, GrammarBase::Symbol> LAGraphToSVFTerm;

    // Synthetic terminal inputs preserve supplied nonterminal relations.
    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFNonTermToLAGraphInput;

    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFTermToLAGraphNonTerm;
    std::unordered_map<int, GrammarBase::Symbol> LAGraphNonTermToSVFTerm;

    int termsCount{};
    int nonTermsCount{};
    bool yetToBeSolved = false;

    bool pushIntoWorklist(const CFLEdge* item) override;

    bool isWorklistEmpty() override;

    void setupTermMaps();
    void setupNonTermMaps();

    void handleSingleNonTermRules();
    void convertGrammarToLAGraphRules();

    void convertGraphToLAGraph();

    void convertResultsFromLAGraph(const std::vector<GrB_Matrix>& outputs);

    void initialize() override;

    void solve() override;
};

struct AdvMTXSolver : public MatrixCFLSolverBase
{
    enum Optimization : uint8_t
    {
        EmptyOptimization = 1U << 0,
        FormatOptimization = 1U << 1,
        LazyOptimization = 1U << 2,
        BlockOptimization = 1U << 3,
    };

    static constexpr uint8_t AllOptimizations =
        EmptyOptimization | FormatOptimization | LazyOptimization |
        BlockOptimization;

    AdvMTXSolver(CFLGraph* _graph, CFGrammar* _grammar);

    [[noreturn]] void rejectIndexedGrammar(const std::string& reason,
                                           Symbol symbol) const;

    void insertSymbols(const std::unordered_set<int>& symbolsSet);

    void setupRules();

    // Preserve sparse original attributes while validating the rule families
    // that will be expanded over consecutive LAGraph positions.
    void checkIndexedRules();

    bool pushIntoWorklist(const CFLEdge* item) override;
    bool isWorklistEmpty() override;

    void convertGraphToLAGraph();

    int maxAttrValOrZero(int kind);

    // TODO Maybe bad design? Do not use out params?
    int getProdInfo(int svfKind, bool prodA, uint8_t& indexedTermsUpdate,
                    int& maxAttrVal);

    int handleTermInDoubleProd(std::vector<LAGraph_rule_EWCNF>& rules, int kind,
                               int LAGraphId);

    std::vector<LAGraph_rule_EWCNF> initRules();

    void convertResultsFromLAGraph(const std::vector<GrB_Matrix>& outputs);

    void solve() override;

private:
    bool yetToBeSolved = false;
    // TODO Style
    size_t symbolsCount = 0;
    std::unordered_map<int, GrammarBase::Symbol> LAGraphToSVFSymbol;
    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFToLAGraphSymbol;
    std::unordered_map<GrammarBase::Symbol, int, CFGrammar::SymbolHash>
        SVFTermToLAGraphNonTerm;
    std::unordered_set<GrammarBase::Symbol, CFGrammar::SymbolHash>
        LAGraphAddedNonTerms;

    std::unordered_set<int> origTerms;
    std::unordered_set<int> origNonTerms;
    std::unordered_map<GrammarBase::Symbol, GrammarBase::Productions,
                       CFGrammar::SymbolHash>
        origRules;
    std::unordered_map<int, std::vector<unsigned>> symbolAttributes;
    std::unordered_map<int, int> symbolKindToBase;
    std::unordered_map<int, int> SVFSymbolKindToMaxAttrVal;
    std::vector<LAGraph_rule_EWCNF> LAGraphRules;
};

#endif

/// Solver Utilize CFLData
class POCRSolver : public CFLSolver
{
public:
    typedef std::map<const Label, NodeBS> TypeMap;                  // Label with SparseBitVector of NodeID
    typedef std::unordered_map<NodeID, TypeMap> DataMap;            // Each Node has a TypeMap
    typedef typename DataMap::iterator iterator;                    // iterator for each node
    typedef typename DataMap::const_iterator const_iterator;

protected:
    DataMap succMap;                                                // succ map for nodes contains Label: Edgeset
    DataMap predMap;                                                // pred map for nodes contains Label: edgeset
    const NodeBS emptyData;                                         // ??
    NodeBS diff;
    // union/add data
    //@{
    inline bool addPred(const NodeID key, const NodeID src, const Label ty)
    {
        return predMap[key][ty].test_and_set(src);
    };

    inline bool addSucc(const NodeID key, const NodeID dst, const Label ty)
    {
        return succMap[key][ty].test_and_set(dst);
    };

    inline bool addPreds(const NodeID key, const NodeBS& data, const Label ty)
    {
        if (data.empty())
            return false;
        return predMap[key][ty] |= data;                            // union of sparsebitvector (add to LHS)
    }

    inline bool addSuccs(const NodeID key, const NodeBS& data, const Label ty)
    {
        if (data.empty())
            return false;
        return succMap[key][ty] |= data;                            // // union of sparsebitvector (add to LHS)
    }
    //@}
public:

    virtual void clear()
    {
        succMap.clear();
        predMap.clear();
    }

    inline const_iterator begin() const
    {
        return succMap.begin();
    }

    inline const_iterator end() const
    {
        return succMap.end();
    }

    inline iterator begin()
    {
        return succMap.begin();
    }

    inline iterator end()
    {
        return succMap.end();
    }

    inline DataMap& getSuccMap()
    {
        return succMap;
    }

    inline DataMap& getPredMap()
    {
        return predMap;
    }

    inline TypeMap& getSuccMap(const NodeID key)
    {
        return succMap[key];
    }

    inline TypeMap& getPredMap(const NodeID key)
    {
        return predMap[key];
    }

    inline NodeBS& getSuccs(const NodeID key, const Label ty)
    {
        return succMap[key][ty];
    }

    inline NodeBS& getPreds(const NodeID key, const Label ty)
    {
        return predMap[key][ty];
    }

    // Alias data operations
    //@{
    inline bool addEdge(const NodeID src, const NodeID dst, const Label ty)
    {
        addSucc(src, dst, ty);
        return addPred(dst, src, ty);
    }

    /// add edges and return the set of added edges (dst) for src
    inline NodeBS addEdges(const NodeID src, const NodeBS& dstData, const Label ty)
    {
        NodeBS newDsts;
        if (addSuccs(src, dstData, ty))
        {
            for (const NodeID datum: dstData)
                if (addPred(datum, src, ty))
                    newDsts.set(datum);
        }
        return newDsts;
    }

    /// add edges and return the set of added edges (src) for dst
    inline NodeBS addEdges(const NodeBS& srcData, const NodeID dst, const Label ty)
    {
        NodeBS newSrcs;
        if (addPreds(dst, srcData, ty))
        {
            for (const NodeID datum: srcData)
                if (addSucc(datum, dst, ty))
                    newSrcs.set(datum);
        }
        return newSrcs;
    }

    /// find src -> find src[ty] -> find dst in set
    inline bool hasEdge(const NodeID src, const NodeID dst, const Label ty)
    {
        const_iterator iter1 = succMap.find(src);
        if (iter1 == succMap.end())
            return false;

        auto iter2 = iter1->second.find(ty);
        if (iter2 == iter1->second.end())
            return false;

        return iter2->second.test(dst);
    }

    /* This is a dataset version, to be modified to a cflData version */
    inline void clearEdges(const NodeID key)
    {
        succMap[key].clear();
        predMap[key].clear();
    }
    //@}

    POCRSolver(CFLGraph* _graph, CFGrammar* _grammar) : CFLSolver(_graph, _grammar)
    {
    }
    /// Destructor
    virtual ~POCRSolver()
    {
    }

    /// Process CFLEdge
    virtual void processCFLEdge(const CFLEdge* Y_edge);

    /// Init CFLData
    virtual void buildCFLData();

    virtual void initialize();

protected:
    /// Push the edges that a solve starts from and put them into succMap and predMap
    void initializeCFLData();
};
/*!
 * Hybrid graph representation for transitive relations
 * The implementation is based on
 * Yuxiang Lei, Yulei Sui, Shuo Ding, and Qirun Zhang.
 * Taming Transitive Redundancy for Context-Free Language Reachability.
 * ACM SIGPLAN Conference on Object-Oriented Programming, Systems, Languages, and Applications
 */
/// Solver Utilize Hybrid Representation of Graph
class POCRHybridSolver : public POCRSolver
{
//Hybrid
//{@
public:
    struct TreeNode
    {
        NodeID id;
        std::unordered_set<TreeNode*> children;

        TreeNode(NodeID nId) : id(nId)
        {}

        ~TreeNode()
        {
        }

        inline bool operator==(const TreeNode& rhs) const
        {
            return id == rhs.id;
        }

        inline bool operator<(const TreeNode& rhs) const
        {
            return id < rhs.id;
        }
    };

public:
    Map<NodeID, std::unordered_map<NodeID, TreeNode*>> indMap;   // indMap[v][u] points to node v in tree(u)

    bool hasInd_h(NodeID src, NodeID dst);

    /// Add a node dst to tree(src)
    TreeNode* addInd_h(NodeID src, NodeID dst);

    /// Get the node dst in tree(src)
    TreeNode* getNode_h(NodeID src, NodeID dst)
    {
        return indMap[dst][src];
    }

    /// add v into desc(x) as a child of u
    void insertEdge_h(TreeNode* u, TreeNode* v)
    {
        u->children.insert(v);
    }

    void addArc_h(NodeID src, NodeID dst);

    void meld_h(NodeID x, TreeNode* uNode, TreeNode* vNode);
//@}
public:
    POCRHybridSolver(CFLGraph* _graph, CFGrammar* _grammar) : POCRSolver(_graph, _grammar)
    {
    }
    /// Destructor
    virtual ~POCRHybridSolver()
    {
        for (auto iter1: indMap)
        {
            for (auto iter2: iter1.second)
            {
                delete iter2.second;
                iter2.second = NULL;
            }
        }
    }

    /// Process CFLEdge
    virtual void processCFLEdge(const CFLEdge* Y_edge);

    virtual void initialize();

public:
    void addArc(NodeID src, NodeID dst);
    void meld(NodeID x, TreeNode* uNode, TreeNode* vNode);
};
}

#endif /* INCLUDE_CFL_CFLSolver_H_*/
