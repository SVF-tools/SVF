//===----- CFLAlias.cpp -- CFL Alias Analysis Client--------------//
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
 *  Created on: June 27 , 2022
 *      Author: Pei Xu
 */

#include "CFL/CFLAlias.h"
#include "Util/SVFUtil.h"
#include <tuple>

using namespace SVF;
using namespace SVFUtil;

/*!
 * On the fly call graph construction
 * callsites is candidate indirect callsites need to be analyzed based on points-to results
 * newEdges is the new indirect call edges discovered
 */
void CFLAlias::onTheFlyCallGraphSolve(const CallSiteToFunPtrMap& callsites, CallEdgeMap& newEdges)
{
    for(CallSiteToFunPtrMap::const_iterator iter = callsites.begin(), eiter = callsites.end(); iter!=eiter; ++iter)
    {
        const CallICFGNode* cs = iter->first;

        if (cs->isVirtualCall())
        {
            const SVFVar* vtbl = cs->getVtablePtr();

            assert(vtbl != nullptr);
            NodeID vtblId = vtbl->getId();
            resolveCPPIndCalls(cs, getCFLPts(vtblId), newEdges);
        }
        else
            resolveIndCalls(iter->first,getCFLPts(iter->second),newEdges);
    }
}

/*!
 * Connect formal and actual parameters for indirect callsites
 */

void CFLAlias::connectCaller2CalleeParams(const CallICFGNode* cs, const FunObjVar* F)
{
    assert(F);

    DBOUT(DAndersen, outs() << "connect parameters from indirect callsite " << cs->toString() << " to callee " << *F << "\n");

    const CallICFGNode* callBlockNode = cs;
    const RetICFGNode* retBlockNode = cs->getRetICFGNode();

    if(SVFUtil::isHeapAllocExtFunViaRet(F) && pag->callsiteHasRet(retBlockNode))
    {
        heapAllocatorViaIndCall(cs);
    }

    if (pag->funHasRet(F) && pag->callsiteHasRet(retBlockNode))
    {
        const PAGNode* cs_return = pag->getCallSiteRet(retBlockNode);
        const PAGNode* fun_return = pag->getFunRet(F);
        if (cs_return->isPointer() && fun_return->isPointer())
        {
            NodeID dstrec = cs_return->getId();
            NodeID srcret = fun_return->getId();
            addCopyEdge(srcret, dstrec);
        }
        else
        {
            DBOUT(DAndersen, outs() << "not a pointer ignored\n");
        }
    }

    if (pag->hasCallSiteArgsMap(callBlockNode) && pag->hasFunArgsList(F))
    {

        // connect actual and formal param
        const PAG::ValVarList& csArgList = pag->getCallSiteArgsList(callBlockNode);
        const PAG::ValVarList& funArgList = pag->getFunArgsList(F);
        //Go through the fixed parameters.
        DBOUT(DPAGBuild, outs() << "      args:");
        PAG::ValVarList::const_iterator funArgIt = funArgList.begin(), funArgEit = funArgList.end();
        PAG::ValVarList::const_iterator csArgIt  = csArgList.begin(), csArgEit = csArgList.end();
        for (; funArgIt != funArgEit; ++csArgIt, ++funArgIt)
        {
            //Some programs (e.g. Linux kernel) leave unneeded parameters empty.
            if (csArgIt  == csArgEit)
            {
                DBOUT(DAndersen, outs() << " !! not enough args\n");
                break;
            }
            const PAGNode *cs_arg = *csArgIt ;
            const PAGNode *fun_arg = *funArgIt;

            if (cs_arg->isPointer() && fun_arg->isPointer())
            {
                DBOUT(DAndersen, outs() << "process actual parm  " << cs_arg->toString() << " \n");
                NodeID srcAA = cs_arg->getId();
                NodeID dstFA = fun_arg->getId();
                addCopyEdge(srcAA, dstFA);
            }
        }

        //Any remaining actual args must be varargs.
        if (F->isVarArg())
        {
            NodeID vaF = pag->getVarargNode(F);
            DBOUT(DPAGBuild, outs() << "\n      varargs:");
            for (; csArgIt != csArgEit; ++csArgIt)
            {
                const PAGNode *cs_arg = *csArgIt;
                if (cs_arg->isPointer())
                {
                    NodeID vnAA = cs_arg->getId();
                    addCopyEdge(vnAA,vaF);
                }
            }
        }
        if(csArgIt != csArgEit)
        {
            writeWrnMsg("too many args to non-vararg func.");
            writeWrnMsg("(" + cs->getSourceLoc() + ")");
        }
    }
}

void CFLAlias::heapAllocatorViaIndCall(const CallICFGNode* cs)
{
    assert(cs->getCalledFunction() == nullptr && "not an indirect callsite?");
    const RetICFGNode* retBlockNode = cs->getRetICFGNode();
    const PAGNode* cs_return = pag->getCallSiteRet(retBlockNode);
    NodeID srcret;
    CallSite2DummyValPN::const_iterator it = callsite2DummyValPN.find(cs);
    if(it != callsite2DummyValPN.end())
    {
        srcret = it->second;
    }
    else
    {
        NodeID valNode = pag->addDummyValNode();
        NodeID objNode = pag->addDummyObjNode(cs->getType());
        callsite2DummyValPN.insert(std::make_pair(cs,valNode));
        graph->addCFLNode(valNode, new CFLNode(valNode));
        graph->addCFLNode(objNode, new CFLNode(objNode));
        srcret = valNode;
    }

    NodeID dstrec = cs_return->getId();
    addCopyEdge(srcret, dstrec);
}

/*!
 * Update call graph for the input indirect callsites
 */
bool CFLAlias::updateCallGraph(const CallSiteToFunPtrMap& callsites)
{
    CallEdgeMap newEdges;
    onTheFlyCallGraphSolve(callsites,newEdges);
    for(CallEdgeMap::iterator it = newEdges.begin(), eit = newEdges.end(); it!=eit; ++it )
    {
        for(FunctionSet::iterator cit = it->second.begin(), ecit = it->second.end(); cit!=ecit; ++cit)
        {
            connectCaller2CalleeParams(it->first,*cit);
        }
    }

    return (!solver->isWorklistEmpty());
}

const Set<CFGrammar::Attribute>& CFLAlias::getGepLabels() const
{
    static const Set<CFGrammar::Attribute> noLabels;
    auto it = grammar->getKindToAttrsMap().find(grammar->strToKind("gep"));
    return it != grammar->getKindToAttrsMap().end() ? it->second : noLabels;
}

/*!
 * A node with an addr edge from an object (the object's start) points to the object, which is
 * field 0, and a node that a GEP or a chain of GEPs from the start defines (an edge
 * start --gep_f--> node) points to field f. GEP edges derived while solving are not read:
 * gep_1 -> gep_0 F gep_1 can join a start to a node that points into several objects.
 */
void CFLAlias::initFieldNodes()
{
    fieldNodes.clear();
    fieldNodeOf.clear();
    if (byteGepChains.empty())
        return;
    CFGrammar::Kind addrKind = grammar->strToKind("addr");
    CFGrammar::Kind gepKind = grammar->strToKind("gep");
    for (auto it = graph->begin(); it != graph->end(); ++it)
    {
        CFLNode* start = it->second;
        std::vector<NodeID> objs;
        for (const CFLEdge* addr : start->getInEdgeWithTy(addrKind))
        {
            if (SVFUtil::isa<BaseObjVar>(pag->getGNode(addr->getSrcID())))
                objs.push_back(addr->getSrcID());
        }
        if (objs.size() != 1)
            continue;
        FieldNode startField{start->getId(), objs.front(), 0};
        fieldNodes.emplace(start->getId(), startField);
        fieldNodeOf.emplace(std::make_pair(start->getId(), APOffset(0)), start->getId());
        for (const CFLEdge* edge : start->getOutEdges())
        {
            if (edge->getEdgeKindWithMask() != gepKind)
                continue;
            FieldNode fieldNode{start->getId(), objs.front(), (APOffset)edge->getEdgeAttri()};
            fieldNodes.emplace(edge->getDstID(), fieldNode);
            fieldNodeOf.emplace(std::make_pair(fieldNode.start, fieldNode.field), edge->getDstID());
        }
    }
}

/*!
 * Field f > 0 is reached with gep_f. Field 0 is reached with gep_0 and with a copy edge: labels are
 * matched pairwise, so a direct access through dst must match gep_0 from the start, and a GEP from
 * dst, after a copy or a load, the same GEP from the start. AnyField is reached with a copy edge
 * and every label, as every field of a field-insensitive object.
 */
bool CFLAlias::addFieldEdges(NodeID start, NodeID dst, APOffset field)
{
    bool added = false;
    if (field == AnyField)
    {
        added |= addCopyEdge(start, dst);
        for (CFGrammar::Attribute label : getGepLabels())
            added |= addGepEdge(start, dst, label);
        return added;
    }
    added |= addGepEdge(start, dst, field);
    if (field == 0)
        added |= addCopyEdge(start, dst);
    return added;
}

bool CFLAlias::addFieldNode(const FieldNode& fieldNode)
{
    if (fieldNodeOf.count(std::make_pair(fieldNode.start, fieldNode.field)))
        return false;
    NodeID node = pag->addDummyValNode();
    graph->addCFLNode(node, new CFLNode(node));
    fieldNodes.emplace(node, fieldNode);
    fieldNodeOf.emplace(std::make_pair(fieldNode.start, fieldNode.field), node);
    addFieldEdges(fieldNode.start, node, fieldNode.field);
    return true;
}

/*!
 * Connect the nodes defined by a chain of GEPs with a constant byte offset
 * (AliasCFLGraphBuilder::getByteGepChains). Such a node points to a field that depends on the
 * object the chain's root points to, which the points-to analyses find object by object
 * (PAG::getFieldsAtByteOffset). Here the objects come from the V edges solved so far, as the
 * callees of indirect calls do in updateCallGraph.
 *
 * The fields the root points to are read from its V edges to fieldNodes. For each, the chain gives
 * fields of the same object, and the chain's node gets the edges to each of them from the
 * object's start (addFieldEdges). When the chain gives no field, or one that no label stands
 * for, the node points to every field of the object (AnyField), as Andersen makes the object
 * field-insensitive. Andersen keeps a black hole or a constant object as it is; here they are
 * resolved as any other object, since typed GEPs into a constant object have field labels that
 * the field the root points to would not match.
 *
 * The chain's node is not read as a node of fieldNodes: it may point into several objects, and a
 * V edge from another root to it does not show which of them that root points to. Each field it
 * gets has a node in fieldNodes instead (addFieldNode), so that a chain whose root points to the
 * field, as through a load of the chain's node, finds it.
 *
 * Example: for struct S { int *p; int *q; } s and a parameter r with r = &s at a call, the chain
 * of q = (char *)r + 8 has root r, which has a V edge to &s, the start of s. Field 0 of s gives
 * field 1, so q gets &s --gep_1--> q and aliases &s.q.
 *
 * Returns whether an edge was added.
 */
bool CFLAlias::updateByteGeps()
{
    if (byteGepChains.empty())
        return false;

    // The fields that each chain's node points to, found before any edge is added
    const Set<CFGrammar::Attribute>& labels = getGepLabels();
    std::vector<std::pair<NodeID, FieldNode>> moves;
    for (const auto& item : byteGepChains)
    {
        const AliasCFLGraphBuilder::GepChain& chain = item.second;
        OrderedSet<std::tuple<NodeID, NodeID, APOffset>> rootFields;
        for (const CFLEdge* v : graph->getGNode(chain.root)->getOutEdgeWithTy(graph->getStartKind()))
        {
            auto it = fieldNodes.find(v->getDstID());
            if (it != fieldNodes.end())
                rootFields.emplace(it->second.start, it->second.obj, it->second.field);
        }
        for (const auto& rootField : rootFields)
        {
            NodeID start = std::get<0>(rootField);
            NodeID obj = std::get<1>(rootField);
            APOffset field = std::get<2>(rootField);
            std::optional<Set<APOffset>> fields;
            if (field != AnyField)
                fields = chain.getFields(pag, pag->getBaseObject(obj), field);
            bool labelled = fields.has_value();
            for (APOffset f : fields.value_or(Set<APOffset>()))
                labelled &= labels.count(f) != 0;
            if (labelled)
            {
                for (APOffset f : *fields)
                    moves.emplace_back(item.first, FieldNode{start, obj, f});
            }
            else
                moves.emplace_back(item.first, FieldNode{start, obj, AnyField});
        }
    }

    bool added = false;
    for (const auto& move : moves)
    {
        added |= addFieldEdges(move.second.start, move.first, move.second.field);
        added |= addFieldNode(move.second);
    }
    return added;
}

/*!
 * A chain whose root has a V edge to a node that a GEP defines, outside fieldNodes and with no V
 * edge to fieldNodes itself, may point to a field that no node stands for, as a pointer into an
 * inner struct passed as an argument does: its root aliases a pointer that a GEP from another
 * pointer defines and that no field node explains. The chain's node then gets a copy edge and
 * every label from the root (as addFieldEdges does for AnyField, but from the root rather than a
 * start), so that it matches, pairwise, every access through the root, in addition to the edges
 * that updateByteGeps gives it for the fields the root points to in fieldNodes. A V edge from
 * the root to a node that no GEP defines does not show that the root points anywhere: with
 * PEGGrammar, nodes that one value is copied into have V edges between them whether or not the
 * value points anywhere.
 *
 * Edges are never removed, so CFLAlias::solve calls this only when the call graph and
 * updateByteGeps have nothing more to add: a node that has a V edge to fieldNodes only after a
 * later round, as when another chain adds the node of the field it points to, does not connect a
 * chain to its root as a whole in an earlier one.
 *
 * Returns whether an edge was added.
 */
bool CFLAlias::connectByteGepRoots()
{
    CFGrammar::Kind gepKind = grammar->strToKind("gep");
    auto definedByGep = [this, gepKind](NodeID id)
    {
        for (const CFLEdge* edge : graph->getGNode(id)->getInEdges())
        {
            if (edge->getEdgeKindWithMask() == gepKind)
                return true;
        }
        return false;
    };
    Map<NodeID, bool> explained;
    auto pointsToFieldNode = [this, &explained](NodeID id)
    {
        auto it = explained.find(id);
        if (it != explained.end())
            return it->second;
        bool found = false;
        for (const CFLEdge* v : graph->getGNode(id)->getOutEdgeWithTy(graph->getStartKind()))
        {
            found = fieldNodes.count(v->getDstID()) != 0;
            if (found)
                break;
        }
        explained.emplace(id, found);
        return found;
    };
    bool added = false;
    for (const auto& item : byteGepChains)
    {
        NodeID root = item.second.root;
        for (const CFLEdge* v : graph->getGNode(root)->getOutEdgeWithTy(graph->getStartKind()))
        {
            NodeID dst = v->getDstID();
            if (dst == root || fieldNodes.count(dst) || !definedByGep(dst))
                continue;
            if (!pointsToFieldNode(dst))
            {
                added |= addFieldEdges(root, item.first, AnyField);
                break;
            }
        }
    }
    return added;
}

void CFLAlias::initialize()
{
    stat = new CFLStat(this);

    // Parameter Checking
    checkParameter();

    // Build CFL Grammar
    buildCFLGrammar();

    // Build CFL Graph
    buildCFLGraph();

    // Normalize CFL Grammar
    normalizeCFLGrammar();

    // Initialize solver
    initializeSolver();

    initFieldNodes();
}

void CFLAlias::initializeSolver()
{
    solver = new CFLSolver(graph, grammar);
}

void CFLAlias::finalize()
{
    numOfChecks = solver->numOfChecks;

    if(Options::PrintCFL() == true)
    {
        if (Options::CFLGraph().empty())
            pag->dump("PAG");
        grammar->dump("Grammar");
        graph->dump("CFLGraph");
    }
    if (Options::CFLGraph().empty())
        PointerAnalysis::finalize();
}

void CFLAlias::solve()
{
    // Start solving
    double start = stat->getClk(true);

    solver->solve();
    if (Options::CFLGraph().empty())
    {
        // Both updates read the same solution, so that one solve takes the edges of both.
        // Chains are connected to their roots as a whole only when neither adds an edge
        // (connectByteGepRoots).
        auto update = [this]()
        {
            bool callGraphChanged = updateCallGraph(pag->getIndirectCallsites());
            bool byteGepsChanged = updateByteGeps();
            if (callGraphChanged || byteGepsChanged)
                return true;
            return connectByteGepRoots();
        };
        while (update())
        {
            numOfIteration++;
            solver->solve();
        }
    } // Only cflgraph built from bc could reanalyze by update call graph

    double end = stat->getClk(true);
    timeOfSolving += (end - start) / TIMEINTERVAL;
}

void POCRAlias::initializeSolver()
{
    solver = new POCRSolver(graph, grammar);
}

void POCRHybrid::initializeSolver()
{
    solver = new POCRHybridSolver(graph, grammar);
}
