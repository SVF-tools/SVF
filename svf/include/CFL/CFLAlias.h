//===----- CFLAlias.h -- CFL Alias Analysis Client--------------//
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
 * CFLAlias.h
 *
 *  Created on: March 5, 2022
 *      Author: Yulei Sui
 */

#ifndef INCLUDE_CFL_CFLALIAS_H_
#define INCLUDE_CFL_CFLALIAS_H_

#include "CFL/CFLBase.h"
#include "CFL/CFLStat.h"
#include "MemoryModel/PTATY.h"
#include "SVFValues/SVFType.h"
#include "Util/GeneralType.h"

namespace SVF
{

class CFLAlias : public CFLBase
{

public:
    typedef OrderedMap<const CallICFGNode*, NodeID> CallSite2DummyValPN;

    CFLAlias(PAG* pag) : CFLBase(pag, PTATY::CFLFICI_WPA)
    {
    }

    /// Initialize the grammar, graph, solver
    virtual void initialize();

    /// Initialize Solver
    virtual void initializeSolver();


    /// Print grammar and graph
    virtual void finalize();

    /// Solving CFL Reachability
    virtual void solve();

    /// Interface exposed to users of our Alias analysis, given PAGNodeID
    virtual AliasResult alias(NodeID node1, NodeID node2)
    {
        if(graph->hasEdge(graph->getGNode(node1), graph->getGNode(node2), graph->startKind))
            return AliasResult::MayAlias;
        else
            return AliasResult::NoAlias;
    }

    /// Get points-to targets of a pointer.  V In this context
    virtual const PointsTo& getCFLPts(NodeID ptr)
    {
        /// Check V Dst of ptr.
        CFLNode *funNode = graph->getGNode(ptr);
        for(auto outedge = funNode->getOutEdges().begin(); outedge!=funNode->getOutEdges().end(); outedge++)
        {
            if((*outedge)->getEdgeKind() == graph->getStartKind())
            {
                // Need to Find dst addr src
                SVFVar *vNode = pag->getGNode((*outedge)->getDstID());
                NodeID basevNodeID;
                // Remove pag->getBaseValVar, PAG api change
                if (vNode->hasIncomingEdges(SVFStmt::Gep))
                {
                    SVFStmt::SVFStmtSetTy& geps = vNode->getIncomingEdges(SVFStmt::Gep);
                    SVFVar::iterator it = geps.begin();
                    basevNodeID = (*it)->getSrcID();
                }
                else
                    basevNodeID = vNode->getId();
                addPts(ptr, basevNodeID);
                for(auto inEdge = vNode->getInEdges().begin(); inEdge!=vNode->getInEdges().end(); inEdge++)
                {
                    if((*inEdge)->getEdgeKind() == 0)
                    {
                        addPts(ptr, (*inEdge)->getSrcID());
                    }
                }
            }
        }
        return getPts(ptr);
    }

    /// Need Original one for virtual table

    /// Add copy edge on constraint graph
    virtual inline bool addCopyEdge(NodeID src, NodeID dst)
    {
        const CFLEdge *edge = graph->hasEdge(graph->getGNode(src),graph->getGNode(dst), 1);
        if (edge != nullptr )
        {
            return false;
        }
        CFGrammar::Kind copyKind = grammar->strToKind("copy");
        CFGrammar::Kind copybarKind = grammar->strToKind("copybar");
        solver->pushIntoWorklist(graph->addCFLEdge(graph->getGNode(src),graph->getGNode(dst), copyKind));
        solver->pushIntoWorklist(graph->addCFLEdge(graph->getGNode(dst),graph->getGNode(src), copybarKind));
        return true;
    }

    /// Add gep edge with a field label on constraint graph
    virtual inline bool addGepEdge(NodeID src, NodeID dst, CFGrammar::Attribute field)
    {
        CFGrammar::Kind gepKind = CFGrammar::getAttributedKind(field, grammar->strToKind("gep"));
        if (graph->hasEdge(graph->getGNode(src), graph->getGNode(dst), gepKind) != nullptr)
            return false;
        CFGrammar::Kind gepbarKind = CFGrammar::getAttributedKind(field, grammar->strToKind("gepbar"));
        solver->pushIntoWorklist(graph->addCFLEdge(graph->getGNode(src), graph->getGNode(dst), gepKind));
        solver->pushIntoWorklist(graph->addCFLEdge(graph->getGNode(dst), graph->getGNode(src), gepbarKind));
        return true;
    }

    /// Given an object, get all the nodes having whose pointsto contains the object
    virtual const NodeSet& getRevPts(NodeID nodeId)
    {
        /// Check Outgoing flowtobar edge dst of ptr
        abort(); // to be implemented
    }

    /// Update call graph for the input indirect callsites
    virtual bool updateCallGraph(const CallSiteToFunPtrMap& callsites);

    /// Connect the nodes defined by a chain of GEPs with a constant byte offset to the fields
    /// of the objects their root points to
    bool updateByteGeps();

    /// Connect the node of each chain whose root points only to fields that fieldNodes does not
    /// stand for to the root, as a whole, once nothing else changes
    bool connectByteGepRoots();

    /// Record the nodes that point to one field of one object before solving (fieldNodes)
    void initFieldNodes();

    /// On the fly call graph construction
    virtual void onTheFlyCallGraphSolve(const CallSiteToFunPtrMap& callsites, CallEdgeMap& newEdges);

    /// Connect formal and actual parameters for indirect callsites
    void connectCaller2CalleeParams(const CallICFGNode* cs, const FunObjVar* F);

    void heapAllocatorViaIndCall(const CallICFGNode* cs);

private:
    CallSite2DummyValPN callsite2DummyValPN;        ///< Map an instruction to a dummy obj which created at an indirect callsite, which invokes a heap allocator

    /// A pointer to field `field` of object `obj`, whose start (the node with the addr edge from
    /// obj) is `start`. Field AnyField stands for all the fields of an object that a byte offset
    /// made field-insensitive.
    struct FieldNode
    {
        NodeID start;
        NodeID obj;
        APOffset field;
    };
    static constexpr APOffset AnyField = -1;
    /// Nodes that point to one field of one object and nothing else, and the node of each
    /// (start, field). A V edge from a pointer to such a node thus shows that the pointer points
    /// to that field; a V edge to a node that points into several objects does not show which.
    /// initFieldNodes clears them and records the starts and the nodes that GEPs from them
    /// define, before the first solve; addFieldNode adds a node for each other field that
    /// updateByteGeps reaches. Nodes are only added, as edges are.
    Map<NodeID, FieldNode> fieldNodes;
    Map<std::pair<NodeID, APOffset>, NodeID> fieldNodeOf;

    /// The field labels of GEP edges, all registered before the grammar was normalized
    const Set<CFGrammar::Attribute>& getGepLabels() const;
    /// Add the edges that make dst point to field `field` of the object whose start is `start`
    bool addFieldEdges(NodeID start, NodeID dst, APOffset field);
    /// Add a node to fieldNodes for a field, unless one stands for it
    bool addFieldNode(const FieldNode& fieldNode);
};

class POCRAlias : public CFLAlias
{
public:
    POCRAlias(PAG* pag) : CFLAlias(pag)
    {
    }
    /// Initialize POCR Solver
    virtual void initializeSolver();
};

class POCRHybrid : public CFLAlias
{
public:
    POCRHybrid(PAG* pag) : CFLAlias(pag)
    {
    }

    /// Initialize POCRHybrid Solver
    virtual void initializeSolver();
};
} // End namespace SVF

#endif /* INCLUDE_CFL_CFLALIAS_H_*/
