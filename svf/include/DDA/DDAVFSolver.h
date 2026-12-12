//===- DDAVFSolver.h -- Demand-driven analysis value-flow solver------------//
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
 * DDAVFSolver.h
 *
 *  Created on: Jul 3, 2014
 *      Author: Yulei Sui
 */

#ifndef VALUEFLOWDDA_H_
#define VALUEFLOWDDA_H_

#include <algorithm>
#include <memory>
#include <vector>

#include "DDA/DDAStat.h"
#include "Graphs/SVFG.h"
#include "MSSA/SVFGBuilder.h"
#include "MemoryModel/PointsTo.h"
#include "WPA/Andersen.h"
#include "Util/GeneralType.h"

namespace SVF
{

/*!
 * Value-Flow Based Demand-Driven Points-to Analysis
 *
 * Runs on a pointer-only SVFG; a location (DPIm::getLoc) is a member ID.
 */
template<class CVar, class CPtSet, class DPIm>
class DDAVFSolver
{
    friend class DDAStat;
public:
    typedef SVFG::MemberID Loc;
    typedef SVFG::Edge VFEdge;
    typedef std::vector<SVFG::NewEdge> NewEdges;
    typedef SCCDetection<CallGraph*> CallGraphSCC;
    typedef CallGraphEdge::CallInstSet CallInstSet;
    typedef PAG::CallSiteSet CallSiteSet;
    typedef OrderedSet<DPIm> DPTItemSet;
    typedef OrderedMap<DPIm, CPtSet> DPImToCPtSetMap;
    typedef OrderedMap<DPIm,CVar> DPMToCVarMap;
    typedef OrderedMap<DPIm,DPIm> DPMToDPMMap;
    typedef OrderedMap<NodeID, DPTItemSet> LocToDPMVecMap;
    typedef OrderedMap<Loc, DPTItemSet> StoreToPMSetMap;

    ///Constructor
    DDAVFSolver(): outOfBudgetQuery(false),_pag(nullptr),_ander(nullptr),_callGraph(nullptr), _callGraphSCC(nullptr), ddaStat(nullptr)
    {
    }
    /// Destructor
    virtual ~DDAVFSolver()
    {
        _ander = nullptr;
        _callGraph = nullptr;
        _callGraphSCC = nullptr;
    }
    /// Return candidate pointers for DDA
    inline NodeBS& getCandidateQueries()
    {
        return candidateQueries;
    }
    /// Given CVar and location return a new DPItem
    virtual inline DPIm getDPIm(const CVar& var, Loc loc) const
    {
        DPIm dpm(var,loc);
        return dpm;
    }
    /// Union pts
    virtual bool unionDDAPts(CPtSet& pts, const CPtSet& targetPts)
    {
        return (pts |= targetPts);
    }
    /// Union pts
    virtual bool unionDDAPts(DPIm dpm, const CPtSet& targetPts)
    {
        CPtSet& pts = isTopLevelPtrStmt(dpm.getLoc()) ? dpmToTLCPtSetMap[dpm] : dpmToADCPtSetMap[dpm];
        return pts |= targetPts;
    }
    /// Add pts
    virtual void addDDAPts(CPtSet& pts, const CVar& var)
    {
        pts.set(var);
    }
    /// Return the value-flow graph
    inline SVFG* getSVFG() const
    {
        return _svfg.get();
    }
    // Dump cptsSet
    inline void dumpCPtSet(const CPtSet& cpts) const
    {
        SVFUtil::outs() << "{";
        for(typename CPtSet::iterator it = cpts.begin(), eit = cpts.end(); it!=eit; ++it)
        {
            SVFUtil::outs() << (*it) << " ";
        }
        SVFUtil::outs() << "}\n";
    }
    /// Compute points-to
    virtual const CPtSet& findPT(const DPIm& dpm)
    {

        if(isbkVisited(dpm))
        {
            const CPtSet& cpts = getCachedPointsTo(dpm);
            DBOUT(DDDA, SVFUtil::outs() << "\t already backward visited dpm: ");
            DBOUT(DDDA, dpm.dump());
            DBOUT(DDDA, SVFUtil::outs() << "\t return points-to: ");
            DBOUT(DDDA, dumpCPtSet(cpts));
            return cpts;
        }

        DBOUT(DDDA, SVFUtil::outs() << "\t backward visit dpm: ");
        DBOUT(DDDA, dpm.dump());
        markbkVisited(dpm);
        addDpmToLoc(dpm);

        if(testOutOfBudget(dpm) == false)
        {

            CPtSet pts;
            handleSingleStatement(dpm, pts);

            /// Add successors of current stmt if its pts has been changed.
            updateCachedPointsTo(dpm, pts);
        }
        return getCachedPointsTo(dpm);
    }

protected:
    inline SVFValue::GNodeK getKind(Loc loc) const
    {
        return _svfg->getKind(loc);
    }
    inline bool isStore(Loc loc) const
    {
        return getKind(loc) == SVFValue::Store;
    }
    inline bool isLoad(Loc loc) const
    {
        return getKind(loc) == SVFValue::Load;
    }

    /// Handle single statement
    virtual void handleSingleStatement(const DPIm& dpm, CPtSet& pts)
    {
        /// resolve function pointer first at indirect callsite
        resolveFunPtr(dpm);

        const Loc node = dpm.getLoc();
        switch (getKind(node))
        {
        case SVFValue::Addr:
            handleAddr(pts,dpm,SVFUtil::cast<AddrStmt>(_svfg->getStmt(node)));
            break;
        case SVFValue::Copy:
        case SVFValue::TPhi:
        case SVFValue::TIntraPhi:
        case SVFValue::TInterPhi:
        case SVFValue::AParm:
        case SVFValue::FParm:
        case SVFValue::ARet:
        case SVFValue::FRet:
        case SVFValue::NPtr:
            backtraceAlongDirectVF(pts,dpm);
            break;
        case SVFValue::Gep:
        {
            CPtSet gepPts;
            backtraceAlongDirectVF(gepPts,dpm);
            unionDDAPts(pts, processGepPts(SVFUtil::cast<GepStmt>(_svfg->getStmt(node)),gepPts));
            break;
        }
        case SVFValue::Load:
        {
            const LoadStmt* load = SVFUtil::cast<LoadStmt>(_svfg->getStmt(node));
            if(load->getLHSVar()->isPointer() == false)
                return;

            CPtSet loadpts;
            startNewPTCompFromLoadSrc(loadpts,dpm);
            for(typename CPtSet::iterator it = loadpts.begin(), eit = loadpts.end(); it!=eit; ++it)
            {
                backtraceAlongIndirectVF(pts,getDPImWithOldCond(dpm,*it,node));
            }
            break;
        }
        case SVFValue::Store:
        {
            const StoreStmt* store = SVFUtil::cast<StoreStmt>(_svfg->getStmt(node));
            if(store->getRHSVar()->isPointer() == false)
                return;

            if(isMustAlias(getLoadDpm(dpm),dpm))
            {
                DBOUT(DDDA, SVFUtil::outs() << "+++must alias for load and store:");
                DBOUT(DDDA, getLoadDpm(dpm).dump());
                DBOUT(DDDA, dpm.dump());
                DBOUT(DDDA, SVFUtil::outs() << "+++\n");
                DOSTAT(ddaStat->_NumOfMustAliases++);
                backtraceToStoreSrc(pts,dpm);
            }
            else
            {
                CPtSet storepts;
                startNewPTCompFromStoreDst(storepts,dpm);
                for(typename CPtSet::iterator it = storepts.begin(), eit = storepts.end(); it!=eit; ++it)
                {
                    if(propagateViaObj(*it,getLoadCVar(dpm)))
                    {
                        backtraceToStoreSrc(pts,getDPImWithOldCond(dpm,*it,node));

                        if(isStrongUpdate(storepts,node))
                        {
                            DBOUT(DDDA, SVFUtil::outs() << "backward strong update for obj " << dpm.getCurNodeID() << "\n");
                            DOSTAT(addSUStat(dpm,node);)
                        }
                        else
                        {
                            DOSTAT(rmSUStat(dpm,node);)
                            backtraceAlongIndirectVF(pts,getDPImWithOldCond(dpm,*it,node));
                        }
                    }
                    else
                    {
                        backtraceAlongIndirectVF(pts,dpm);
                    }
                }
            }
            break;
        }
        default:
            if (SVFG::isMRKind(getKind(node)))
                backtraceAlongIndirectVF(pts,dpm);
            else
                assert(false && "unexpected kind of SVFG nodes");
        }
    }

    /// A value-flow edge reaching a traversed location, for recomputation.
    struct AffectedEdge
    {
        Loc dst;
        bool indirect;
    };

    /// recompute points-to for value-flow cycles and indirect calls
    void reCompute(const DPIm& dpm)
    {
        /// re-compute due to indirect calls
        NewEdges newIndirectEdges;
        if(_pag->isFunPtr(dpm.getCurNodeID()))
        {
            const CallSiteSet& csSet = _pag->getIndCallSites(dpm.getCurNodeID());
            for(CallSiteSet::const_iterator it = csSet.begin(), eit = csSet.end(); it!=eit; ++it)
                updateCallGraphAndSVFG(dpm, (*it),newIndirectEdges);
        }
        /// callgraph scc detection for local variable in recursion
        if(!newIndirectEdges.empty())
            _callGraphSCC->find();
        std::vector<AffectedEdge> edges;
        for (const SVFG::NewEdge& e : newIndirectEdges)
            edges.push_back(AffectedEdge{e.dst, !SVFG::isDirectEdge(e.kind)});
        reComputeForEdges(dpm,edges,true);

        /// re-compute for transitive closures
        edges.clear();
        _svfg->forEachSucc(dpm.getLoc(), [&](const VFEdge& e)
        {
            edges.push_back(AffectedEdge{e.dst, !SVFG::isDirectEdge(e.kind)});
        });
        reComputeForEdges(dpm,edges,false);
    }

    /// Traverse along out edges to find all nodes which may be affected by locDPM.
    void reComputeForEdges(const DPIm& dpm, const std::vector<AffectedEdge>& edgeSet, bool indirectCall = false)
    {
        for (const AffectedEdge& edge : edgeSet)
        {
            typename LocToDPMVecMap::const_iterator locIt = getLocToDPMVecMap().find(edge.dst);
            /// Only collect nodes we have traversed
            if (locIt == getLocToDPMVecMap().end())
                continue;
            DPTItemSet dpmSet(locIt->second.begin(), locIt->second.end());
            for(typename DPTItemSet::const_iterator it = dpmSet.begin(),eit = dpmSet.end(); it!=eit; ++it)
            {
                const DPIm& dstDpm = *it;
                if(!indirectCall && edge.indirect && !isLoad(edge.dst))
                {
                    if(dstDpm.getCurNodeID() == dpm.getCurNodeID())
                    {
                        DBOUT(DDDA,SVFUtil::outs() << "\t Recompute, forward from :");
                        DBOUT(DDDA, dpm.dump());
                        DOSTAT(ddaStat->_NumOfStepInCycle++);
                        clearbkVisited(dstDpm);
                        findPT(dstDpm);
                    }
                }
                else
                {
                    if(indirectCall)
                        DBOUT(DDDA,SVFUtil::outs() << "\t Recompute for indirect call from :");
                    else
                        DBOUT(DDDA,SVFUtil::outs() << "\t Recompute forward from :");
                    DBOUT(DDDA, dpm.dump());
                    DOSTAT(ddaStat->_NumOfStepInCycle++);
                    clearbkVisited(dstDpm);
                    findPT(dstDpm);
                }
            }
        }
    }

    /// Build the pointer-only value-flow graph on Andersen's analysis
    virtual inline void buildSVFG(PAG* pag)
    {
        _ander = AndersenWaveDiff::createAndersenWaveDiff(pag);
        SVFGBuilder builder;
        _svfg = builder.build(_ander, true);
        _pag = pag;
    }
    /// Reset visited map for next points-to query
    virtual inline void resetQuery()
    {
        if(outOfBudgetQuery)
            OOBResetVisited();

        locToDpmSetMap.clear();
        dpmToloadDpmMap.clear();
        loadToPTCVarMap.clear();
        outOfBudgetQuery = false;
        ddaStat->_NumOfStep = 0;
    }
    /// Reset visited map if the current query is out-of-budget
    inline void OOBResetVisited()
    {
        for(typename LocToDPMVecMap::const_iterator it = locToDpmSetMap.begin(),eit = locToDpmSetMap.end(); it!=eit; ++it)
        {
            DPTItemSet dpmSet(it->second.begin(), it->second.end());
            for(typename DPTItemSet::const_iterator dit = dpmSet.begin(),deit=dpmSet.end(); dit!=deit; ++dit)
                if(isOutOfBudgetDpm(*dit)==false)
                    clearbkVisited(*dit);
        }
    }
    /// Definition of a top-level variable
    inline Loc getDefSVFGNode(const ValVar* valVar) const
    {
        const Loc def = _svfg->getDef(valVar);
        assert(def != SVFG::NoMember && "no definition");
        return def;
    }
    /// Backward traverse along indirect value flows
    void backtraceAlongIndirectVF(CPtSet& pts, const DPIm& oldDpm)
    {
        NodeID obj = oldDpm.getCurNodeID();
        if (_pag->isConstantObj(obj))
            return;
        // Collect first: resolving calls while traversing adds edges.
        std::vector<VFEdge> edges;
        _svfg->forEachPred(oldDpm.getLoc(), [&](const VFEdge& e)
        {
            if (!SVFG::isDirectEdge(e.kind) && e.label->test(obj))
                edges.push_back(VFEdge{e.src, e.dst, e.kind, e.csId, nullptr});
        });
        for (const VFEdge& edge : edges)
        {
            DBOUT(DDDA, SVFUtil::outs() << "\t\t==backtrace indirectVF svfgNode " <<
                  edge.dst << " --> " << edge.src << "\n");
            backwardPropDpm(pts,oldDpm.getCurNodeID(),oldDpm,edge);
        }
    }
    /// Backward traverse along direct value flows
    void backtraceAlongDirectVF(CPtSet& pts, const DPIm& oldDpm)
    {
        std::vector<VFEdge> edges;
        _svfg->forEachPred(oldDpm.getLoc(), [&](const VFEdge& e)
        {
            if (SVFG::isDirectEdge(e.kind))
                edges.push_back(e);
        });
        for (const VFEdge& edge : edges)
        {
            DBOUT(DDDA, SVFUtil::outs() << "\t\t==backtrace directVF svfgNode " <<
                  edge.dst << " --> " << edge.src << "\n");
            backwardPropDpm(pts,_svfg->getLHSTopLevPtr(edge.src)->getId(),oldDpm,edge);
        }
    }

    /// Backward traverse for top-level pointers of load/store statements
    ///@{
    inline void startNewPTCompFromLoadSrc(CPtSet& pts, const DPIm& oldDpm)
    {
        const Loc load = oldDpm.getLoc();
        const LoadStmt* stmt = SVFUtil::cast<LoadStmt>(_svfg->getStmt(load));
        const Loc loadSrc = getDefSVFGNode(stmt->getRHSVar());
        DBOUT(DDDA, SVFUtil::outs() << "!##start new computation from loadSrc svfgNode " <<
              load << " --> " << loadSrc << "\n");
        backwardPropDpm(pts,stmt->getRHSVarID(),oldDpm,VFEdge{loadSrc, load, SVFG::IntraDir, 0, nullptr});

    }
    inline void startNewPTCompFromStoreDst(CPtSet& pts, const DPIm& oldDpm)
    {
        const Loc store = oldDpm.getLoc();
        const StoreStmt* stmt = SVFUtil::cast<StoreStmt>(_svfg->getStmt(store));
        const Loc storeDst = getDefSVFGNode(stmt->getLHSVar());
        DBOUT(DDDA, SVFUtil::outs() << "!##start new computation from storeDst svfgNode " <<
              store << " --> " << storeDst << "\n");
        backwardPropDpm(pts,stmt->getLHSVarID(),oldDpm,VFEdge{storeDst, store, SVFG::IntraDir, 0, nullptr});
    }
    inline void backtraceToStoreSrc(CPtSet& pts, const DPIm& oldDpm)
    {
        const Loc store = oldDpm.getLoc();
        const StoreStmt* stmt = SVFUtil::cast<StoreStmt>(_svfg->getStmt(store));
        const Loc storeSrc = getDefSVFGNode(stmt->getRHSVar());
        DBOUT(DDDA, SVFUtil::outs() << "++backtrace to storeSrc from svfgNode " << getLoadDpm(oldDpm).getLoc() << " to "<<
              store << " to " << storeSrc <<"\n");
        backwardPropDpm(pts,stmt->getRHSVarID(),oldDpm,VFEdge{storeSrc, store, SVFG::IntraDir, 0, nullptr});
    }
    //@}

    /// dpm transit during backward tracing
    virtual void backwardPropDpm(CPtSet& pts, NodeID ptr,const DPIm& oldDpm,const VFEdge& edge)
    {
        DPIm dpm(oldDpm);
        dpm.setLocVar(edge.src,ptr);
        DOTIMESTAT(double start = DDAStat::getClk(true));
        /// handle context-/path- sensitivity
        if(handleBKCondition(dpm,edge)==false)
        {
            DOTIMESTAT(ddaStat->_TotalTimeOfBKCondition += DDAStat::getClk(true) - start);
            DBOUT(DDDA, SVFUtil::outs() << "\t!!! infeasible path svfgNode: " << edge.dst << " --| " << edge.src << "\n");
            DOSTAT(ddaStat->_NumOfInfeasiblePath++);
            return;
        }

        /// record the source of load dpm
        if(!SVFG::isDirectEdge(edge.kind))
            addLoadDpmAndCVar(dpm,getLoadDpm(oldDpm),getLoadCVar(oldDpm));

        DOSTAT(ddaStat->_NumOfDPM++);
        /// handle out of budget case
        unionDDAPts(pts,findPT(dpm));
    }
    /// whether load and store are aliased
    virtual bool isMustAlias(const DPIm&, const DPIm&)
    {
        return false;
    }
    /// Return TRUE if this is a strong update STORE statement.
    virtual bool isStrongUpdate(const CPtSet& dstCPSet, Loc store)
    {
        if (dstCPSet.count() == 1)
        {
            /// Find the unique element in cpts
            typename CPtSet::iterator it = dstCPSet.begin();
            const CVar& var = *it;
            // Strong update can be made if this points-to target is not heap, array or field-insensitive.
            if (!isHeapCondMemObj(var,store) && !isArrayCondMemObj(var)
                    && !isFieldInsenCondMemObj(var) && !isLocalCVarInRecursion(var))
            {
                return true;
            }
        }
        return false;
    }
    /// Whether a local variable is in function recursions
    virtual inline bool isLocalCVarInRecursion(const CVar& var) const
    {
        NodeID id = getPtrNodeID(var);
        const BaseObjVar* baseObj = _pag->getBaseObject(id);
        assert(baseObj && "base object is null??");
        if(SVFUtil::isa<StackObjVar>(baseObj))
        {
            if(const FunObjVar* svffun = _pag->getSVFVar(id)->getFunction())
            {
                return _callGraphSCC->isInCycle(_callGraph->getCallGraphNode(svffun)->getId());
            }
        }
        return false;
    }

    /// If the points-to contain the object obj, we could move forward along indirect value-flow edge
    virtual inline bool propagateViaObj(const CVar& storeObj, const CVar& loadObj)
    {
        return getPtrNodeID(storeObj) == getPtrNodeID(loadObj);
    }
    /// resolve function pointer
    void resolveFunPtr(const DPIm& dpm)
    {
        if(const CallICFGNode* cbn= _svfg->isCallSiteRet(dpm.getLoc()))
        {
            if(_pag->isIndirectCallSites(cbn))
            {
                NodeID funPtr = _pag->getFunPtr(cbn);
                DPIm funPtrDpm(dpm);
                funPtrDpm.setLocVar(getDefSVFGNode(_pag->getValVar(funPtr)),funPtr);
                findPT(funPtrDpm);
            }
        }
        else if(const FunObjVar* fun = _svfg->isFunEntry(dpm.getLoc()))
        {
            CallInstSet csSet;
            /// use pre-analysis call graph to approximate all potential callsites
            _ander->getCallGraph()->getIndCallSitesInvokingCallee(fun,csSet);
            for(CallInstSet::const_iterator it = csSet.begin(), eit = csSet.end(); it!=eit; ++it)
            {
                NodeID funPtr = _pag->getFunPtr(*it);
                DPIm funPtrDpm(dpm);
                funPtrDpm.setLocVar(getDefSVFGNode(_pag->getValVar(funPtr)),funPtr);
                findPT(funPtrDpm);
            }
        }
    }
    /// Methods to be implemented in child class
    //@{
    /// Get variable ID (PAGNodeID) according to CVar
    virtual NodeID getPtrNodeID(const CVar& var) const = 0;
    /// ProcessGep node to generate field object nodes of a struct
    virtual CPtSet processGepPts(const GepStmt* gep, const CPtSet& srcPts) = 0;
    /// Handle an address statement to add proper points-to
    virtual void handleAddr(CPtSet& pts,const DPIm& dpm,const AddrStmt* addr) = 0;
    /// Get conservative points-to results when the query is out of budget
    virtual CPtSet getConservativeCPts(const DPIm& dpm) = 0;
    /// Handle condition for context or path analysis (backward analysis)
    virtual inline bool handleBKCondition(DPIm&, const VFEdge&)
    {
        return true;
    }
    /// Update call graph
    virtual inline void updateCallGraphAndSVFG(const DPIm&, const CallICFGNode*, NewEdges&) {}
    //@}

    ///Visited flags to avoid cycles
    //@{
    inline void markbkVisited(const DPIm& dpm)
    {
        backwardVisited.insert(dpm);
    }
    inline bool isbkVisited(const DPIm& dpm)
    {
        return backwardVisited.find(dpm)!=backwardVisited.end();
    }
    inline void clearbkVisited(const DPIm& dpm)
    {
        assert(backwardVisited.find(dpm)!=backwardVisited.end() && "dpm not found!");
        backwardVisited.erase(dpm);
    }
    //@}

    /// Points-to Caching for top-level pointers and address-taken objects
    //@{
    virtual inline const CPtSet& getCachedPointsTo(const DPIm& dpm)
    {
        if (isTopLevelPtrStmt(dpm.getLoc()))
            return getCachedTLPointsTo(dpm);
        else
            return getCachedADPointsTo(dpm);
    }
    virtual inline void updateCachedPointsTo(const DPIm& dpm, const CPtSet& pts)
    {
        if (unionDDAPts(dpm, pts))
        {
            DOSTAT(double start = DDAStat::getClk(true));
            reCompute(dpm);
            DOSTAT(ddaStat->_AnaTimeCyclePerQuery += DDAStat::getClk(true) - start);
        }
    }
    virtual inline const CPtSet& getCachedTLPointsTo(const DPIm& dpm)
    {
        return dpmToTLCPtSetMap[dpm];
    }
    virtual inline const CPtSet& getCachedADPointsTo(const DPIm& dpm)
    {
        return dpmToADCPtSetMap[dpm];
    }
    //@}

    /// Whether this is a top-level pointer statement
    inline bool isTopLevelPtrStmt(Loc stmt)
    {
        return !isStore(stmt) && !SVFG::isMRKind(getKind(stmt));
    }
    /// Return dpm with old context and path conditions
    virtual inline DPIm getDPImWithOldCond(const DPIm& oldDpm,const CVar& var, Loc loc)
    {
        DPIm dpm(oldDpm);
        dpm.setLocVar(loc,getPtrNodeID(var));

        if(isStore(loc))
            addLoadDpmAndCVar(dpm,getLoadDpm(oldDpm),var);

        if(isLoad(loc))
            addLoadDpmAndCVar(dpm,oldDpm,var);

        DOSTAT(ddaStat->_NumOfDPM++);
        return dpm;
    }
    /// Set callgraph
    inline void setCallGraph (CallGraph* cg)
    {
        _callGraph = cg;
    }
    /// Set callgraphSCC
    inline void setCallGraphSCC (CallGraphSCC* scc)
    {
        _callGraphSCC = scc;
    }
    /// Check heap and array object
    //@{
    virtual inline bool isHeapCondMemObj(const CVar& var, Loc)
    {
        const BaseObjVar* pVar = _pag->getBaseObject(getPtrNodeID(var));
        return pVar && SVFUtil::isa<HeapObjVar, DummyObjVar>(pVar);
    }

    inline bool isArrayCondMemObj(const CVar& var) const
    {
        const BaseObjVar* obj = _pag->getBaseObject(getPtrNodeID(var));
        assert(obj && "base object is null??");
        return obj->isArray();
    }
    inline bool isFieldInsenCondMemObj(const CVar& var) const
    {
        const BaseObjVar* baseObj = _pag->getBaseObject(getPtrNodeID(var));
        return baseObj->isFieldInsensitive();
    }
    //@}
private:
    /// Map a location to its dpms for handling value-flow cycles
    //@{
    inline const LocToDPMVecMap& getLocToDPMVecMap() const
    {
        return locToDpmSetMap;
    }
    inline void addDpmToLoc(const DPIm& dpm)
    {
        locToDpmSetMap[dpm.getLoc()].insert(dpm);
    }
    //@}
protected:
    /// LoadDpm for must-alias analysis
    //@{
    inline void addLoadDpmAndCVar(const DPIm& dpm,const DPIm& loadDpm,const CVar& loadVar)
    {
        addLoadCVar(dpm,loadVar);
        addLoadDpm(dpm,loadDpm);
    }
    /// Note that simply use "dpmToloadDpmMap[dpm]=loadDpm", requires DPIm have a default constructor
    inline void addLoadDpm(const DPIm& dpm,const DPIm& loadDpm)
    {
        typename DPMToDPMMap::iterator it = dpmToloadDpmMap.find(dpm);
        if(it!=dpmToloadDpmMap.end())
            it->second = loadDpm;
        else
            dpmToloadDpmMap.insert(std::make_pair(dpm,loadDpm));
    }
    inline const DPIm& getLoadDpm(const DPIm& dpm) const
    {
        typename DPMToDPMMap::const_iterator it = dpmToloadDpmMap.find(dpm);
        assert(it!=dpmToloadDpmMap.end() && "not found??");
        return it->second;
    }
    inline void addLoadCVar(const DPIm& dpm, const CVar& loadVar)
    {
        typename DPMToCVarMap::iterator it = loadToPTCVarMap.find(dpm);
        if(it!=loadToPTCVarMap.end())
            it->second = loadVar;
        else
            loadToPTCVarMap.insert(std::make_pair(dpm,loadVar));
    }
    inline const CVar& getLoadCVar(const DPIm& dpm) const
    {
        typename DPMToCVarMap::const_iterator it = loadToPTCVarMap.find(dpm);
        assert(it!=loadToPTCVarMap.end() && "not found??");
        return it->second;
    }
    //@}
    /// Return Andersen's analysis
    inline AndersenWaveDiff* getAndersenAnalysis() const
    {
        return _ander;
    }
    /// handle out-of-budget queries
    //@{
    /// Handle out-of-budget dpm
    inline void handleOutOfBudgetDpm(const DPIm& dpm) {}
    inline bool testOutOfBudget(const DPIm& dpm)
    {
        if(outOfBudgetQuery) return true;
        if(++ddaStat->_NumOfStep > DPIm::getMaxBudget())
            outOfBudgetQuery = true;
        return isOutOfBudgetDpm(dpm) || outOfBudgetQuery;
    }
    inline bool isOutOfBudgetQuery() const
    {
        return outOfBudgetQuery;
    }
    inline void addOutOfBudgetDpm(const DPIm& dpm)
    {
        outOfBudgetDpms.insert(dpm);
    }
    inline bool isOutOfBudgetDpm(const DPIm& dpm) const
    {
        return outOfBudgetDpms.find(dpm) != outOfBudgetDpms.end();
    }
    //@}

    /// Set DDAStat
    inline DDAStat* setDDAStat(DDAStat* s)
    {
        ddaStat = s;
        return ddaStat;
    }
    /// stat strong updates num
    inline void addSUStat(const DPIm& dpm, Loc node)
    {
        if (storeToDPMs[node].insert(dpm).second)
        {
            ddaStat->_NumOfStrongUpdates++;
            ddaStat->_StrongUpdateStores.set(node);
        }
    }
    /// remove strong updates num if the dpm goes to weak updates branch
    inline void rmSUStat(const DPIm& dpm, Loc node)
    {
        DPTItemSet& dpmSet = storeToDPMs[node];
        if (dpmSet.erase(dpm))
        {
            ddaStat->_NumOfStrongUpdates--;
            if(dpmSet.empty())
                ddaStat->_StrongUpdateStores.reset(node);
        }
    }

    bool outOfBudgetQuery;			///< Whether the current query is out of step limits
    PAG* _pag;						///< PAG
    std::unique_ptr<SVFG> _svfg;	///< pointer-only value-flow graph
    AndersenWaveDiff* _ander;		///< Andersen's analysis
    NodeBS candidateQueries;		///< candidate pointers;
    CallGraph* _callGraph;		///< PTACallGraph
    CallGraphSCC* _callGraphSCC;	///< SCC for PTACallGraph
    DPTItemSet backwardVisited;		///< visited map during backward traversing
    DPImToCPtSetMap dpmToTLCPtSetMap;	///< points-to caching map for top-level vars
    DPImToCPtSetMap dpmToADCPtSetMap;	///< points-to caching map for address-taken vars
    LocToDPMVecMap locToDpmSetMap;	///< map location to its dpms
    DPMToDPMMap dpmToloadDpmMap;		///< dpms at loads for may/must-alias analysis with stores
    DPMToCVarMap loadToPTCVarMap;	///< map a load dpm to its cvar pointed by its pointer operand
    DPTItemSet outOfBudgetDpms;		///< out of budget dpm set
    StoreToPMSetMap storeToDPMs;	///< map store to set of DPM which have been stong updated there
    DDAStat* ddaStat;				///< DDA stat
};

} // End namespace SVF

#endif /* VALUEFLOWDDA_H_ */
