//===- SVFG.cpp -- Sparse value-flow graph ----------------------------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2026>  <Yulei Sui>
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU Affero General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU Affero General Public License for more details.
//
// You should have received a copy of the GNU Affero General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.
//
//===----------------------------------------------------------------------===//

#include "Graphs/SVFG.h"
#include "Graphs/CallGraph.h"
#include "MemoryModel/PointerAnalysisImpl.h"
#include "Util/Options.h"
#include "Util/SVFStat.h"

#include <algorithm>
#include <fstream>
#include <tuple>

using namespace SVF;
using namespace SVFUtil;

namespace
{

u64_t hashBS(const NodeBS& bs)
{
    u64_t h = 1469598103934665603ULL;
    for (NodeID id : bs)
        h = (h ^ id) * 1099511628211ULL;
    return h;
}

} // namespace

SVFG::SVFG(MemSSA& mssa, bool ptrOnlyGraph)
    : icfg(PAG::getPAG()->getICFG()), callGraph(mssa.getPTA()->getCallGraph()),
      ptrOnly(ptrOnlyGraph)
{
    PAG* pag = PAG::getPAG();
    BVDataPTAImpl* pta = mssa.getPTA();
    ICFG* graph = pag->getICFG();
    CallGraph* cg = pta->getCallGraph();
    const u32_t noGroup = icfg->getTotalNodeNum();

    // Step 1: members, following VFG::addVFGNodes and
    // SVFG::addSVFGNodesForAddrTakenVars. defSeq maps a variable to the
    // creation index of its defining node (VFG::setDef).
    std::vector<Entry> entries;
    // PAG node IDs can exceed the node count (e.g. GEP variables added
    // after the IDs of other nodes were allocated).
    NodeID maxVarId = 0;
    for (const auto& item : *pag)
        maxVarId = std::max(maxVarId, item.first);
    std::vector<u32_t> defSeq(maxVarId + 1, NoMember);
    auto add = [&](const ICFGNode* loc, GNodeK k, u32_t key, const ValVar* def,
                   const void* obj, const void* aux)
    {
        const u32_t seq = entries.size();
        if (def)
        {
            assert((defSeq[def->getId()] == NoMember) && "a ValVar can only have unique definition");
            defSeq[def->getId()] = seq;
        }
        entries.push_back({loc ? loc->getId() : noGroup, static_cast<u32_t>(k), key, seq, obj, aux});
    };
    // VFG::getSVFStmtSet and VFG::isInterestedSVFVar.
    auto stmts = [&](SVFStmt::PEDGEK k) -> SVFStmt::SVFStmtSetTy&
    {
        return ptrOnly ? pag->getPTASVFStmtSet(k) : pag->getSVFStmtSet(k);
    };
    auto interested = [&](const SVFVar* v)
    {
        return isInterested(v);
    };
    const ICFGNode* global = graph->getGlobalICFGNode();

    const ValVar* nullVar = pag->getValVar(pag->getNullPtr());
    add(global, SVFValue::NPtr, 0, nullVar, nullVar, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Addr))
        add(s->getICFGNode(), SVFValue::Addr, s->getEdgeID(),
            SVFUtil::cast<ValVar>(SVFUtil::cast<AddrStmt>(s)->getLHSVar()), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Copy))
        add(s->getICFGNode(), SVFValue::Copy, s->getEdgeID(),
            SVFUtil::cast<CopyStmt>(s)->getLHSVar(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Gep))
        add(s->getICFGNode(), SVFValue::Gep, s->getEdgeID(),
            SVFUtil::cast<GepStmt>(s)->getLHSVar(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Load))
        add(s->getICFGNode(), SVFValue::Load, s->getEdgeID(),
            SVFUtil::cast<LoadStmt>(s)->getLHSVar(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Store))
        add(s->getICFGNode(), SVFValue::Store, s->getEdgeID(), nullptr, s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::ThreadFork))
    {
        const TDForkPE* fork = SVFUtil::cast<TDForkPE>(s);
        for (u32_t i = 0; i < fork->getOpVarNum(); i++)
            add(fork->getOpCallICFGNode(i), SVFValue::AParm, fork->getOpVar(i)->getId(),
                nullptr, fork->getOpVar(i), fork->getOpCallICFGNode(i));
    }
    for (const auto& [cs, args] : pag->getCallSiteArgsMap())
        for (const ValVar* arg : args)
            if (interested(arg))
                add(cs, SVFValue::AParm, arg->getId(), nullptr, arg, cs);
    for (const auto& [ret, var] : pag->getCallSiteRets())
    {
        if (!interested(var) || defSeq[var->getId()] != NoMember)
            continue;
        add(ret, SVFValue::ARet, var->getId(), var, var,
            ret->getCallICFGNode());
    }
    auto hasBlackHoleConstObjAddrAsDef = [&](const ValVar* var) -> bool
    {
        const u32_t seq = defSeq[var->getId()];
        if (seq == NoMember)
            return false;
        const Entry& e = entries[seq];
        const SVFStmt* s = static_cast<const SVFStmt*>(e.obj);
        if (e.kind == SVFValue::Addr)
            return pag->isBlkObjOrConstantObj(s->getSrcID());
        if (e.kind == SVFValue::Copy)
            return pag->isNullPtr(s->getSrcID());
        return false;
    };
    for (const auto& [fun, params] : pag->getFunArgsMap())
    {
        const ICFGNode* entry = graph->getFunEntryICFGNode(fun);
        for (const ValVar* param : params)
        {
            if (!interested(param) || hasBlackHoleConstObjAddrAsDef(param))
                continue;
            add(entry, SVFValue::FParm, param->getId(), param, param,
                pag->getCallPEForFormalParm(param));
        }
        if (fun->isVarArg())
        {
            const ValVar* varParam = pag->getValVar(pag->getVarargNode(fun));
            if (!interested(varParam) || hasBlackHoleConstObjAddrAsDef(varParam))
                continue;
            add(entry, SVFValue::FParm, varParam->getId(), varParam, varParam,
                pag->getCallPEForFormalParm(varParam));
        }
    }
    for (const auto& [fun, ret] : pag->getFunRets())
        if (interested(ret))
            add(graph->getFunExitICFGNode(fun), SVFValue::FRet, ret->getId(),
            pag->isPhiNode(ret) ? nullptr : ret, ret, fun);
    for (const SVFStmt* s : stmts(SVFStmt::Phi))
        if (interested(SVFUtil::cast<MultiOpndStmt>(s)->getRes()))
            add(s->getICFGNode(), SVFValue::TIntraPhi, SVFUtil::cast<MultiOpndStmt>(s)->getRes()->getId(),
            SVFUtil::cast<MultiOpndStmt>(s)->getRes(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Select))
        if (interested(SVFUtil::cast<MultiOpndStmt>(s)->getRes()))
            add(s->getICFGNode(), SVFValue::TIntraPhi, SVFUtil::cast<MultiOpndStmt>(s)->getRes()->getId(),
            SVFUtil::cast<MultiOpndStmt>(s)->getRes(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::BinaryOp))
        if (interested(SVFUtil::cast<BinaryOPStmt>(s)->getRes()))
            add(s->getICFGNode(), SVFValue::BinaryOp, SVFUtil::cast<BinaryOPStmt>(s)->getRes()->getId(),
            SVFUtil::cast<BinaryOPStmt>(s)->getRes(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::UnaryOp))
        if (interested(SVFUtil::cast<UnaryOPStmt>(s)->getRes()))
            add(s->getICFGNode(), SVFValue::UnaryOp, SVFUtil::cast<UnaryOPStmt>(s)->getRes()->getId(),
            SVFUtil::cast<UnaryOPStmt>(s)->getRes(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Branch))
        if (interested(SVFUtil::cast<BranchStmt>(s)->getBranchInst()))
            add(s->getICFGNode(), SVFValue::Branch, s->getEdgeID(),
            SVFUtil::cast<BranchStmt>(s)->getBranchInst(), s, nullptr);
    for (const SVFStmt* s : stmts(SVFStmt::Cmp))
        if (interested(SVFUtil::cast<CmpStmt>(s)->getRes()))
            add(s->getICFGNode(), SVFValue::Cmp, SVFUtil::cast<CmpStmt>(s)->getRes()->getId(),
            SVFUtil::cast<CmpStmt>(s)->getRes(), s, nullptr);

    for (const auto& [bb, phis] : mssa.getBBToPhiSetMap())
        for (const MemSSA::PHI* phi : phis)
        {
            registerMR(phi->getResVer()->getMR());
            add(phi->getBasicBlock()->front(), MIntraPhi, phi->getResVer()->getMR()->getMRID(),
                nullptr, phi, nullptr);
        }
    for (const auto& [fun, chis] : mssa.getFunToEntryChiSetMap())
        for (const MemSSA::CHI* chi : chis)
        {
            registerMR(chi->getMR());
            add(graph->getFunEntryICFGNode(SVFUtil::cast<MemSSA::ENTRYCHI>(chi)->getFunction()),
                FPIN, chi->getMR()->getMRID(), nullptr, chi, nullptr);
        }
    for (const auto& [fun, mus] : mssa.getFunToRetMuSetMap())
        for (const MemSSA::MU* mu : mus)
        {
            registerMR(mu->getMR());
            add(graph->getFunExitICFGNode(SVFUtil::cast<MemSSA::RETMU>(mu)->getFunction()),
                FPOUT, mu->getMR()->getMRID(), nullptr, mu, nullptr);
        }
    for (const auto& [cs, mus] : mssa.getCallSiteToMuSetMap())
        for (const MemSSA::MU* mu : mus)
        {
            registerMR(mu->getMR());
            add(SVFUtil::cast<MemSSA::CALLMU>(mu)->getCallSite(), APIN,
                mu->getMR()->getMRID(), nullptr, mu, nullptr);
        }
    for (const auto& [cs, chis] : mssa.getCallSiteToChiSetMap())
        for (const MemSSA::CHI* chi : chis)
        {
            registerMR(chi->getMR());
            add(SVFUtil::cast<MemSSA::CALLCHI>(chi)->getCallSite()->getRetICFGNode(), APOUT,
                chi->getMR()->getMRID(), nullptr, chi, nullptr);
        }

    assignMembers(entries);
    memberObj.resize(entries.size());
    for (MemberID m = 0; m < entries.size(); ++m)
        memberObj[m] = isMRKind(static_cast<GNodeK>(entries[m].kind)) ? nullptr : entries[m].obj;
    // Translate creation indices to members.
    std::vector<MemberID> seqToMember(entries.size());
    for (MemberID m = 0; m < entries.size(); ++m)
        seqToMember[entries[m].seq] = m;
    for (u32_t& d : defSeq)
        if (d != NoMember)
            d = seqToMember[d];
    std::vector<MemberID>().swap(seqToMember);
    std::vector<u32_t>& defMember = defSeq;

    auto defOf = [&](const SVFVar* var) -> MemberID
    {
        const MemberID m = defMember[var->getId()];
        assert(m != NoMember && "ValVar does not have a definition??");
        return m;
    };
    // Defining member of a memory SSA version (SVFG::getDef(MRVer)).
    auto defOfVer = [&](const MRVer* ver) -> MemberID
    {
        const MemSSA::MDEF* def = ver->getDef();
        const MRID mr = ver->getMR()->getMRID();
        MemberID m = NoMember;
        switch (def->getType())
        {
        case MemSSA::MDEF::StoreMSSACHI:
        {
            const StoreStmt* st = SVFUtil::cast<MemSSA::STORECHI>(def)->getStoreStmt();
            m = findMember(st->getICFGNode()->getId(), SVFValue::Store, st->getEdgeID());
            break;
        }
        case MemSSA::MDEF::EntryMSSACHI:
            m = findMember(graph->getFunEntryICFGNode(SVFUtil::cast<MemSSA::ENTRYCHI>(def)->getFunction())->getId(),
                           FPIN, mr);
            break;
        case MemSSA::MDEF::CallMSSACHI:
            m = findMember(SVFUtil::cast<MemSSA::CALLCHI>(def)->getCallSite()->getRetICFGNode()->getId(),
                           APOUT, mr);
            break;
        case MemSSA::MDEF::SSAPHI:
            m = findMember(SVFUtil::cast<MemSSA::PHI>(def)->getBasicBlock()->front()->getId(),
                           MIntraPhi, mr);
            break;
        default:
            break;
        }
        assert(m != NoMember && "memory SSA version has no definition");
        return m;
    };

    // Step 2: explicit edges, following VFG::connectDirectVFGEdges and
    // SVFG::connectIndirectSVFGEdges.
    std::vector<Rec> recs;
    std::vector<const NodeBS*> recLabels;
    auto dir = [&](MemberID src, MemberID dst, EdgeKind k)
    {
        if (k != IntraDir || src != dst)
            recs.push_back(Rec{dst, src, 0, static_cast<u32_t>(k)});
    };
    auto ind = [&](MemberID src, MemberID dst, const MRVer* ver)
    {
        registerMR(ver->getMR());
        recs.push_back(Rec{dst, src, ver->getMR()->getMRID(), IntraInd});
    };
    auto notConst = [](const SVFVar* v)
    {
        return !v->isConstDataOrAggDataButNotNullPtr();
    };
    for (MemberID m = 0; m < entries.size(); ++m)
    {
        const Entry& e = entries[m];
        const SVFStmt* stmt = static_cast<const SVFStmt*>(e.obj);
        switch (e.kind)
        {
        case SVFValue::Copy:
        case SVFValue::Gep:
        case SVFValue::Load:
        case SVFValue::Store:
        {
            if (notConst(stmt->getSrcNode()) && interested(stmt->getSrcNode()))
                dir(defOf(stmt->getSrcNode()), m, IntraDir);
            if (const GepStmt* gep = SVFUtil::dyn_cast<GepStmt>(stmt))
                for (const auto& varType : gep->getOffsetVarAndGepTypePairVec())
                    if (notConst(varType.first) && interested(varType.first))
                        dir(defOf(varType.first), m, IntraDir);
            if (e.kind == SVFValue::Store && notConst(stmt->getDstNode()))
                dir(defOf(stmt->getDstNode()), m, IntraDir);
            if (e.kind == SVFValue::Load)
                for (const MemSSA::MU* mu : mssa.getMUSet(SVFUtil::cast<LoadStmt>(stmt)))
                    if (SVFUtil::isa<MemSSA::LOADMU>(mu))
                        ind(defOfVer(mu->getMRVer()), m, mu->getMRVer());
            if (e.kind == SVFValue::Store)
                for (const MemSSA::CHI* chi : mssa.getCHISet(SVFUtil::cast<StoreStmt>(stmt)))
                    if (SVFUtil::isa<MemSSA::STORECHI>(chi))
                        ind(defOfVer(chi->getOpVer()), m, chi->getOpVer());
            break;
        }
        case SVFValue::TIntraPhi:
        case SVFValue::BinaryOp:
        case SVFValue::Cmp:
            for (const ValVar* op : SVFUtil::cast<MultiOpndStmt>(stmt)->getOpndVars())
                if (notConst(op))
                    dir(defOf(op), m, IntraDir);
            break;
        case SVFValue::UnaryOp:
            if (notConst(SVFUtil::cast<UnaryOPStmt>(stmt)->getOpVar()))
                dir(defOf(SVFUtil::cast<UnaryOPStmt>(stmt)->getOpVar()), m, IntraDir);
            break;
        case SVFValue::Branch:
            if (notConst(SVFUtil::cast<BranchStmt>(stmt)->getCondition()))
                dir(defOf(SVFUtil::cast<BranchStmt>(stmt)->getCondition()), m, IntraDir);
            break;
        case SVFValue::AParm:
            if (notConst(static_cast<const ValVar*>(e.obj)))
                dir(defOf(static_cast<const ValVar*>(e.obj)), m, IntraDir);
            break;
        case SVFValue::FParm:
            if (const CallPE* callPE = static_cast<const CallPE*>(e.aux))
                for (u32_t i = 0; i < callPE->getOpVarNum(); i++)
                {
                    if (!interested(callPE->getOpVar(i)))
                        continue;
                    const MemberID ap = findMember(callPE->getOpCallICFGNode(i)->getId(),
                                                   SVFValue::AParm, callPE->getOpVar(i)->getId());
                    assert(ap != NoMember && "actual parameter node not found");
                    dir(ap, m, CallDir);
                }
            break;
        case SVFValue::FRet:
        {
            const ValVar* ret = static_cast<const ValVar*>(e.obj);
            dir(defOf(ret), m, IntraDir);
            if (ret->hasOutgoingEdges(SVFStmt::Ret))
                for (auto it = ret->getOutgoingEdgesBegin(SVFStmt::Ret),
                        eit = ret->getOutgoingEdgesEnd(SVFStmt::Ret); it != eit; ++it)
                {
                    const RetPE* retPE = SVFUtil::cast<RetPE>(*it);
                    if (!interested(retPE->getLHSVar()))
                        continue;
                    const MemberID ar = findMember(retPE->getCallSite()->getRetICFGNode()->getId(),
                                                   SVFValue::ARet, retPE->getLHSVar()->getId());
                    assert(ar != NoMember && "actual return node not found");
                    dir(m, ar, RetDir);
                }
            break;
        }
        case FPOUT:
            ind(defOfVer(static_cast<const MemSSA::MU*>(e.obj)->getMRVer()), m,
                static_cast<const MemSSA::MU*>(e.obj)->getMRVer());
            break;
        case APIN:
            ind(defOfVer(static_cast<const MemSSA::MU*>(e.obj)->getMRVer()), m,
                static_cast<const MemSSA::MU*>(e.obj)->getMRVer());
            break;
        case MIntraPhi:
        {
            const MemSSA::PHI* phi = static_cast<const MemSSA::PHI*>(e.obj);
            for (auto it = phi->opVerBegin(), eit = phi->opVerEnd(); it != eit; ++it)
                ind(defOfVer(it->second), m, it->second);
            break;
        }
        default:
            break;
        }
    }

    // Thread fork/join parameter passing (VFG::connectDirectVFGEdges).
    if (Options::EnableThreadCallGraph())
    {
        for (const SVFStmt* s : stmts(SVFStmt::ThreadFork))
        {
            const TDForkPE* fork = SVFUtil::cast<TDForkPE>(s);
            const MemberID fp = defMember[fork->getRes()->getId()];
            assert(fp != NoMember && getKind(fp) == SVFValue::FParm && "formal parameter not found");
            for (u32_t i = 0; i < fork->getOpVarNum(); i++)
            {
                if (!interested(fork->getOpVar(i)))
                    continue;
                const MemberID ap = findMember(fork->getOpCallICFGNode(i)->getId(),
                                               SVFValue::AParm, fork->getOpVar(i)->getId());
                dir(ap, fp, CallDir);
            }
        }
        for (const SVFStmt* s : stmts(SVFStmt::ThreadJoin))
        {
            const TDJoinPE* join = SVFUtil::cast<TDJoinPE>(s);
            const ValVar* calleeRet = join->getRHSVar();
            const MemberID fr = findMember(graph->getFunExitICFGNode(calleeRet->getFunction())->getId(),
                                           SVFValue::FRet, calleeRet->getId());
            assert(fr != NoMember && "formal return not found");
            dir(fr, defOf(join->getLHSVar()), RetDir);
        }
    }

    // Global stores flow to the program entry's formal-ins
    // (SVFG::connectFromGlobalToProgEntry).
    if (const FunObjVar* mainFunc = SVFUtil::getProgEntryFunction())
    {
        const u32_t entry = graph->getFunEntryICFGNode(mainFunc)->getId();
        for (const SVFStmt* s : stmts(SVFStmt::Store))
        {
            if (s->getICFGNode()->getFun())
                continue;
            const MemberID store = findMember(s->getICFGNode()->getId(), SVFValue::Store, s->getEdgeID());
            const NodeBS storePts = pta->getPts(s->getDstID()).toNodeBS();
            for (MemberID fi = groupBegin(entry); fi < groupEnd(entry); ++fi)
            {
                if (getKind(fi) != FPIN)
                    continue;
                NodeBS pts = getMRPointsTo(fi);
                pts &= storePts;
                if (pts.empty())
                    continue;
                recs.push_back(Rec{fi, store, RecException | static_cast<u32_t>(recLabels.size()),
                                   IntraInd});
                recLabels.push_back(intern(pts));
            }
        }
    }

    // Step 3: call bindings (SVFG::connectIndirectSVFGEdges for formal-in and
    // formal-out nodes).
    for (const auto& [fun, chis] : mssa.getFunToEntryChiSetMap())
    {
        if (chis.empty())
            continue;
        CallGraphEdge::CallInstSet callSites;
        cg->getDirCallSitesInvokingCallee(fun, callSites);
        for (const CallICFGNode* cs : callSites)
            if (mssa.hasMU(cs))
                callBindings.emplace_back(cs->getId(), graph->getFunEntryICFGNode(fun)->getId());
    }
    for (const auto& [fun, mus] : mssa.getFunToRetMuSetMap())
    {
        if (mus.empty())
            continue;
        CallGraphEdge::CallInstSet callSites;
        cg->getDirCallSitesInvokingCallee(fun, callSites);
        for (const CallICFGNode* cs : callSites)
            if (mssa.hasCHI(cs))
                retBindings.emplace_back(graph->getFunExitICFGNode(fun)->getId(),
                                         cs->getRetICFGNode()->getId());
    }
    sortBindings();

    std::vector<Entry>().swap(entries);
    for (NodeID var = 0; var < defMember.size(); ++var)
        if (defMember[var] != NoMember)
            valDefs.emplace_back(var, defMember[var]);
    std::vector<u32_t>().swap(defSeq);
    finalizeEdges(recs, recLabels);
}

void SVFG::registerMR(const MemRegion* mr)
{
    if (mrPts.size() <= mr->getMRID())
        mrPts.resize(mr->getMRID() + 1, nullptr);
    if (!mrPts[mr->getMRID()])
        mrPts[mr->getMRID()] = intern(mr->getPointsTo());
}

void SVFG::assignMembers(std::vector<Entry>& entries)
{
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b)
    {
        return std::tie(a.group, a.kind, a.key, a.seq) <
               std::tie(b.group, b.kind, b.key, b.seq);
    });
    const u32_t M = entries.size();
    const u32_t groups = icfg->getTotalNodeNum() + 1;
    groupOffset.assign(groups + 1, 0);
    memberKind.resize(M);
    memberKey.resize(M);
    for (u32_t m = 0; m < M; ++m)
    {
        const Entry& e = entries[m];
        assert(e.kind < 256 && "node kind does not fit in a byte");
        groupOffset[e.group + 1]++;
        memberKind[m] = static_cast<u8_t>(e.kind);
        memberKey[m] = e.key;
    }
    for (u32_t g = 0; g < groups; ++g)
        groupOffset[g + 1] += groupOffset[g];
}

void SVFG::sortBindings()
{
    for (std::vector<Binding>* v : {&callBindings, &retBindings})
    {
        std::sort(v->begin(), v->end());
        v->erase(std::unique(v->begin(), v->end()), v->end());
        v->shrink_to_fit();
    }
    callBindingsRev.clear();
    retBindingsRev.clear();
    for (const Binding& b : callBindings)
        callBindingsRev.emplace_back(b.second, b.first);
    for (const Binding& b : retBindings)
        retBindingsRev.emplace_back(b.second, b.first);
    std::sort(callBindingsRev.begin(), callBindingsRev.end());
    std::sort(retBindingsRev.begin(), retBindingsRev.end());
}

void SVFG::finalizeEdges(std::vector<Rec>& recs,
                              const std::vector<const NodeBS*>& recLabels)
{
    // Merge duplicates: the SVFG keeps one edge per (src, dst, kind) and
    // unions the labels of indirect edges.
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b)
    {
        return std::tie(a.dst, a.src, a.kind, a.label) < std::tie(b.dst, b.src, b.kind, b.label);
    });
    Map<u64_t, std::vector<MRID>> mrByPts;
    for (MRID id = 0; id < mrPts.size(); ++id)
        if (mrPts[id])
            mrByPts[hashBS(*mrPts[id])].push_back(id);
    auto labelSet = [&](u32_t label) -> const NodeBS&
    {
        return (label & RecException) ? *recLabels[label & ~RecException] : *mrPts[label];
    };

    const u32_t M = getMemberNum();
    predOffset.assign(M + 1, 0);
    succOffset.assign(M + 1, 0);
    preds.clear();
    for (size_t i = 0; i < recs.size();)
    {
        size_t j = i + 1;
        while (j < recs.size() && recs[j].dst == recs[i].dst && recs[j].src == recs[i].src &&
                recs[j].kind == recs[i].kind)
            ++j;
        const Rec& r = recs[i];
        const EdgeKind k = static_cast<EdgeKind>(r.kind);
        u32_t ref = 0;
        if (k == IntraInd || k == CallInd || k == RetInd || k == MHPInd)
        {
            NodeBS label = labelSet(r.label);
            for (size_t x = i + 1; x < j; ++x)
                label |= labelSet(recs[x].label);
            if (isMRKind(getKind(r.dst)) && label == getMRPointsTo(r.dst))
                ref = 0;
            else
            {
                ref = NoMember;
                auto b = mrByPts.find(hashBS(label));
                if (b != mrByPts.end())
                    for (MRID id : b->second)
                        if (*mrPts[id] == label)
                            ref = id;
                if (ref == NoMember)
                {
                    ref = ExceptionBase + exceptions.size();
                    exceptions.push_back(intern(label));
                }
            }
            assert(ref <= LabelMask && "label reference overflow");
        }
        preds.push_back(PredRecord{r.src, (static_cast<u32_t>(k) << KindShift) | ref});
        predOffset[r.dst + 1]++;
        succOffset[r.src + 1]++;
        i = j;
    }
    std::vector<Rec>().swap(recs);
    preds.shrink_to_fit();
    for (u32_t m = 0; m < M; ++m)
    {
        predOffset[m + 1] += predOffset[m];
        succOffset[m + 1] += succOffset[m];
    }
    succs.resize(preds.size());
    std::vector<u32_t> fill(succOffset.begin(), succOffset.end() - 1);
    for (u32_t pos = 0; pos < preds.size(); ++pos)
        succs[fill[preds[pos].src]++] = pos;
    internIndex.clear();
    exceptions.shrink_to_fit();
}

SVFG::MemberID SVFG::findMember(u32_t group, GNodeK kind, u32_t key) const
{
    if (group + 1 >= groupOffset.size())
        return NoMember;
    const std::pair<u32_t, u32_t> target(kind, key);
    MemberID lo = groupBegin(group), hi = groupEnd(group);
    // Last member with (kind, key) <= target.
    while (lo < hi)
    {
        const MemberID mid = lo + (hi - lo) / 2;
        if (std::pair<u32_t, u32_t>(memberKind[mid], memberKey[mid]) <= target)
            lo = mid + 1;
        else
            hi = mid;
    }
    if (lo == groupBegin(group))
        return NoMember;
    const MemberID m = lo - 1;
    return (memberKind[m] == static_cast<u32_t>(kind) && memberKey[m] == key) ? m : NoMember;
}

SVFG::MemberID SVFG::getDef(const ValVar* var) const
{
    auto it = std::lower_bound(valDefs.begin(), valDefs.end(),
                               std::pair<NodeID, MemberID>(var->getId(), 0));
    return (it != valDefs.end() && it->first == var->getId()) ? it->second : NoMember;
}

const ICFGNode* SVFG::getICFGNode(MemberID m) const
{
    const u32_t g = getGroup(m);
    return g < icfg->getTotalNodeNum() ? icfg->getICFGNode(g) : nullptr;
}

const FunObjVar* SVFG::getFun(MemberID m) const
{
    const ICFGNode* n = getICFGNode(m);
    return n ? n->getFun() : nullptr;
}

const SVFVar* SVFG::getValue(MemberID m) const
{
    switch (getKind(m))
    {
    case SVFValue::Addr:
    case SVFValue::Copy:
    case SVFValue::Gep:
    case SVFValue::Load:
    case SVFValue::Store:
        return getStmt(m)->getValue();
    case SVFValue::TPhi:
    case SVFValue::TIntraPhi:
    case SVFValue::TInterPhi:
    case SVFValue::Cmp:
    case SVFValue::BinaryOp:
        return cast<MultiOpndStmt>(getStmt(m))->getRes();
    case SVFValue::AParm:
    case SVFValue::FParm:
    case SVFValue::ARet:
    case SVFValue::FRet:
        return getParamVar(m);
    default:
        return nullptr;
    }
}

const SVFVar* SVFG::getLHSTopLevPtr(MemberID m) const
{
    switch (getKind(m))
    {
    case SVFValue::Addr:
    case SVFValue::Copy:
    case SVFValue::Gep:
    case SVFValue::Load:
        return cast<AssignStmt>(getStmt(m))->getLHSVar();
    case SVFValue::TPhi:
    case SVFValue::TIntraPhi:
    case SVFValue::TInterPhi:
    case SVFValue::Cmp:
    case SVFValue::BinaryOp:
        return cast<MultiOpndStmt>(getStmt(m))->getRes();
    case SVFValue::UnaryOp:
        return cast<UnaryOPStmt>(getStmt(m))->getRes();
    case SVFValue::AParm:
    case SVFValue::FParm:
    case SVFValue::ARet:
    case SVFValue::FRet:
    case SVFValue::NPtr:
        return getParamVar(m);
    default:
        assert(false && "unexpected node kind!");
        return nullptr;
    }
}

const FunObjVar* SVFG::isFunEntry(MemberID m) const
{
    const GNodeK k = getKind(m);
    return (k == SVFValue::FParm || k == FPIN) ? getFun(m) : nullptr;
}

const CallICFGNode* SVFG::isCallSiteRet(MemberID m) const
{
    const GNodeK k = getKind(m);
    if (k != SVFValue::ARet && k != APOUT)
        return nullptr;
    return cast<RetICFGNode>(getICFGNode(m))->getCallICFGNode();
}

const CallICFGNode* SVFG::getEdgeCallSite(const Edge& e) const
{
    const ICFGNode* callSide = nullptr;
    if (isCallEdge(e.kind))
        callSide = getICFGNode(e.src);
    else if (isRetEdge(e.kind))
        callSide = getICFGNode(e.dst);
    if (callSide == nullptr)
        return nullptr;
    if (const auto* call = dyn_cast<CallICFGNode>(callSide))
        return call;
    if (const auto* ret = dyn_cast<RetICFGNode>(callSide))
        return ret->getCallICFGNode();
    return nullptr;
}

bool SVFG::insertBinding(std::vector<Binding>& binds, std::vector<Binding>& rev,
                              u32_t from, u32_t to)
{
    auto it = std::lower_bound(binds.begin(), binds.end(), Binding(from, to));
    if (it != binds.end() && *it == Binding(from, to))
        return false;
    binds.insert(it, Binding(from, to));
    rev.insert(std::lower_bound(rev.begin(), rev.end(), Binding(to, from)), Binding(to, from));
    return true;
}

bool SVFG::addMHPEdge(MemberID src, MemberID dst, const NodeBS& label)
{
    std::vector<std::pair<MemberID, u32_t>>& out = mhpSuccs[src];
    for (const auto& [d, l] : out)
        if (d == dst)
            return mhpLabels[l] |= label;
    const u32_t l = mhpLabels.size();
    mhpLabels.push_back(label);
    out.emplace_back(dst, l);
    mhpPreds[dst].emplace_back(src, l);
    return true;
}

void SVFG::clearMHPEdges()
{
    mhpSuccs.clear();
    mhpPreds.clear();
    mhpLabels.clear();
}

bool SVFG::addDynamicEdge(MemberID src, MemberID dst)
{
    bool exists = false;
    forEachSucc(src, [&](const Edge& e)
    {
        if (e.dst == dst && (e.kind == CallDir || e.kind == RetDir))
            exists = true;
    });
    if (exists)
        return false;
    dynSuccs[src].push_back(dst);
    dynPreds[dst].push_back(src);
    return true;
}

void SVFG::connectCallerAndCallee(const CallICFGNode* cs, const FunObjVar* callee,
                                       std::vector<NewEdge>& edges)
{
    PAG* pag = PAG::getPAG();
    const RetICFGNode* ret = cs->getRetICFGNode();
    // A declaration has no entry/exit node and no formal parameter, return
    // or memory region node, so it gets no edges (as in the SVFG).
    if (callee->isDeclaration())
        return;
    const u32_t entry = pag->getICFG()->getFunEntryICFGNode(callee)->getId();
    const u32_t exit = pag->getICFG()->getFunExitICFGNode(callee)->getId();

    // VFG::connectCallerAndCallee: actual/formal parameters and returns.
    auto connectParam = [&](const ValVar* csArg, const ValVar* funArg)
    {
        const MemberID ap = findMember(cs->getId(), SVFValue::AParm, csArg->getId());
        const MemberID fp = findMember(entry, SVFValue::FParm, funArg->getId());
        assert(ap != NoMember && fp != NoMember && "parameter node not found");
        if (addDynamicEdge(ap, fp))
            edges.push_back(NewEdge{ap, fp, CallDir, NodeBS()});
    };
    if (pag->hasCallSiteArgsMap(cs) && pag->hasFunArgsList(callee) &&
            SVFUtil::matchArgs(cs, callee))
    {
        const PAG::ValVarList& csArgs = pag->getCallSiteArgsList(cs);
        const PAG::ValVarList& funArgs = pag->getFunArgsList(callee);
        auto csIt = csArgs.begin();
        auto funIt = funArgs.begin();
        for (; funIt != funArgs.end() && csIt != csArgs.end(); ++funIt, ++csIt)
            if (isInterested(*csIt) && isInterested(*funIt))
                connectParam(*csIt, *funIt);
        assert(funIt == funArgs.end() && "function has more arguments than call site");
        if (callee->isVarArg())
        {
            const ValVar* varArg = pag->getValVar(pag->getVarargNode(callee));
            if (isInterested(varArg))
                for (; csIt != csArgs.end(); ++csIt)
                    if (isInterested(*csIt))
                        connectParam(*csIt, varArg);
        }
    }
    if (pag->funHasRet(callee) && pag->callsiteHasRet(ret))
    {
        const ValVar* csRet = pag->getCallSiteRet(ret);
        const ValVar* funRet = pag->getFunRet(callee);
        if (isInterested(csRet) && isInterested(funRet))
        {
            const MemberID fr = findMember(exit, SVFValue::FRet, funRet->getId());
            const MemberID ar = findMember(ret->getId(), SVFValue::ARet, csRet->getId());
            assert(fr != NoMember && ar != NoMember && "return node not found");
            if (addDynamicEdge(fr, ar))
                edges.push_back(NewEdge{fr, ar, RetDir, NodeBS()});
        }
    }

    // SVFG::connectCallerAndCallee: actual-in -> formal-in and
    // formal-out -> actual-out, as call/return bindings.
    auto hasKind = [&](u32_t g, GNodeK k)
    {
        for (MemberID m = groupBegin(g); m < groupEnd(g); ++m)
            if (getKind(m) == k)
                return true;
        return false;
    };
    auto report = [&](u32_t fromGroup, GNodeK fromKind, u32_t toGroup, GNodeK toKind, EdgeKind ek)
    {
        for (MemberID s = groupBegin(fromGroup); s < groupEnd(fromGroup); ++s)
        {
            if (getKind(s) != fromKind)
                continue;
            for (MemberID d = groupBegin(toGroup); d < groupEnd(toGroup); ++d)
            {
                if (getKind(d) != toKind)
                    continue;
                NodeBS label = getMRPointsTo(s);
                label &= getMRPointsTo(d);
                if (!label.empty())
                    edges.push_back(NewEdge{s, d, ek, label});
            }
        }
    };
    if (hasKind(entry, FPIN) && hasKind(cs->getId(), APIN) &&
            insertBinding(callBindings, callBindingsRev, cs->getId(), entry))
        report(cs->getId(), APIN, entry, FPIN, CallInd);
    if (hasKind(exit, FPOUT) && hasKind(ret->getId(), APOUT) &&
            insertBinding(retBindings, retBindingsRev, exit, ret->getId()))
        report(exit, FPOUT, ret->getId(), APOUT, RetInd);
}

u32_t SVFG::getGroup(MemberID m) const
{
    auto it = std::upper_bound(groupOffset.begin(), groupOffset.end(), m);
    return static_cast<u32_t>(it - groupOffset.begin()) - 1;
}

SVFG::MemberID SVFG::dstOfRecord(u32_t pos) const
{
    auto it = std::upper_bound(predOffset.begin(), predOffset.end(), pos);
    return static_cast<MemberID>(it - predOffset.begin()) - 1;
}

const NodeBS* SVFG::labelOf(MemberID dst, u32_t tag) const
{
    const EdgeKind k = static_cast<EdgeKind>(tag >> KindShift);
    if (k == IntraDir || k == CallDir || k == RetDir)
        return nullptr;
    const u32_t ref = tag & LabelMask;
    if (ref == 0)
        return &getMRPointsTo(dst);
    if (ref < ExceptionBase)
        return mrPts[ref];
    return exceptions[ref - ExceptionBase];
}

CallSiteID SVFG::deriveCallSiteID(EdgeKind kind, u32_t srcGroup,
                                       u32_t dstGroup) const
{
    if (srcGroup >= icfg->getTotalNodeNum() || dstGroup >= icfg->getTotalNodeNum())
        return 0;
    const ICFGNode* callSide = nullptr;
    const ICFGNode* calleeSide = nullptr;
    if (kind == CallDir || kind == CallInd)
        callSide = icfg->getICFGNode(srcGroup), calleeSide = icfg->getICFGNode(dstGroup);
    else if (kind == RetDir || kind == RetInd)
        callSide = icfg->getICFGNode(dstGroup), calleeSide = icfg->getICFGNode(srcGroup);
    else
        return 0;
    const CallICFGNode* cs = nullptr;
    if (const auto* call = dyn_cast<CallICFGNode>(callSide))
        cs = call;
    else if (const auto* ret = dyn_cast<RetICFGNode>(callSide))
        cs = ret->getCallICFGNode();
    if (!cs || !callGraph->hasCallSiteID(cs, calleeSide->getFun()))
        return 0;
    return callGraph->getCallSiteID(cs, calleeSide->getFun());
}

const NodeBS* SVFG::intern(const NodeBS& bs)
{
    std::vector<const NodeBS*>& bucket = internIndex[hashBS(bs)];
    for (const NodeBS* p : bucket)
        if (*p == bs)
            return p;
    internPool.push_back(std::make_unique<NodeBS>(bs));
    bucket.push_back(internPool.back().get());
    return internPool.back().get();
}

size_t SVFG::memoryBytes() const
{
    size_t bytes = groupOffset.capacity() * sizeof(u32_t) +
                   memberKind.capacity() * sizeof(u8_t) +
                   memberKey.capacity() * sizeof(u32_t) +
                   memberObj.capacity() * sizeof(const void*) +
                   mrPts.capacity() * sizeof(const NodeBS*) +
                   predOffset.capacity() * sizeof(u32_t) +
                   preds.capacity() * sizeof(PredRecord) +
                   succOffset.capacity() * sizeof(u32_t) +
                   succs.capacity() * sizeof(u32_t) +
                   (callBindings.capacity() + callBindingsRev.capacity() +
                    retBindings.capacity() + retBindingsRev.capacity()) * sizeof(Binding) +
                   exceptions.capacity() * sizeof(const NodeBS*) +
                   valDefs.capacity() * sizeof(std::pair<NodeID, MemberID>) +
                   internPool.capacity() * sizeof(std::unique_ptr<NodeBS>);
    // SparseBitVector: list node per 128-bit element plus the list header.
    for (const auto& bs : internPool)
    {
        size_t elems = 0;
        NodeID last = ~0u;
        for (NodeID id : *bs)
        {
            if (last == ~0u || id / 128 != last / 128)
                elems++;
            last = id;
        }
        bytes += sizeof(NodeBS) + elems * (sizeof(NodeID) + 16 + 2 * sizeof(void*));
    }
    return bytes;
}

void SVFG::printStats() const
{
    u32_t nonEmpty = 0, maxGroup = 0;
    for (u32_t g = 0; g < getGroupNum(); ++g)
    {
        const u32_t sz = groupEnd(g) - groupBegin(g);
        if (sz)
            nonEmpty++;
        maxGroup = std::max(maxGroup, sz);
    }
    u32_t ruleEdges = 0;
    auto count = [&ruleEdges](const Edge&)
    {
        ruleEdges++;
    };
    for (MemberID m = 0; m < getMemberNum(); ++m)
        forEachRuleSucc(m, count);
    u32_t byKind[7] = {0};
    for (const PredRecord& r : preds)
        byKind[r.tag >> KindShift]++;
    SVFUtil::outs() << "SVFG groups " << getGroupNum() << " (non-empty "
                    << nonEmpty << ", max members " << maxGroup << ")\n"
                    << "SVFG members " << getMemberNum() << "\n"
                    << "SVFG rule edges " << ruleEdges << " from "
                    << callBindings.size() << " call / " << retBindings.size()
                    << " ret bindings\n"
                    << "SVFG explicit edges " << preds.size()
                    << " (IntraDir " << byKind[IntraDir] << ", CallDir "
                    << byKind[CallDir] << ", RetDir " << byKind[RetDir]
                    << ", IntraInd " << byKind[IntraInd] << ", CallInd "
                    << byKind[CallInd] << ", RetInd " << byKind[RetInd]
                    << ", MHPInd " << byKind[MHPInd] << ")\n"
                    << "SVFG labels: MR sets " << internPool.size() - exceptions.size()
                    << ", exception sets " << exceptions.size() << "\n"
                    << "SVFG bytes " << memoryBytes() << "\n";
}

namespace
{
inline bool isStmtMemberKind(SVFValue::GNodeK k)
{
    switch (k)
    {
    case SVFValue::Addr:
    case SVFValue::Copy:
    case SVFValue::Gep:
    case SVFValue::Load:
    case SVFValue::Store:
    case SVFValue::TPhi:
    case SVFValue::TIntraPhi:
    case SVFValue::TInterPhi:
    case SVFValue::Cmp:
    case SVFValue::BinaryOp:
    case SVFValue::UnaryOp:
    case SVFValue::Branch:
        return true;
    default:
        return false;
    }
}
inline bool isVarMemberKind(SVFValue::GNodeK k)
{
    return k == SVFValue::AParm || k == SVFValue::FParm || k == SVFValue::ARet ||
           k == SVFValue::FRet || k == SVFValue::NPtr;
}
} // namespace

// Format: whitespace-separated numbers in sections
//   SVFG 1 <ptrOnly>
//   groups <n+1> <offset>...
//   members <n> {<kind> <key> <stmt edge ID or variable ID, or -1>}...
//   mrs <n> {<MR ID> <size> <object>...}...
//   exceptions <n> {<size> <object>...}...
//   edges <n> {<dst> <src> <tag>}...
//   bindings <call n> {<call group> <entry group>}... <ret n> {<exit> <ret>}...
//   defs <n> {<variable> <member>}...
void SVFG::writeToFile(const std::string& filename) const
{
    SVFUtil::outs() << "Writing SVFG analysis to '" << filename << "'...";
    std::ofstream f(filename);
    if (!f.good())
    {
        SVFUtil::outs() << "  error opening file for writing!\n";
        return;
    }
    auto writeBS = [&f](const NodeBS& bs)
    {
        f << bs.count();
        for (NodeID o : bs)
            f << ' ' << o;
        f << '\n';
    };
    f << "SVFG 1 " << ptrOnly << '\n';
    f << "groups " << groupOffset.size();
    for (u32_t o : groupOffset)
        f << ' ' << o;
    f << "\nmembers " << getMemberNum() << '\n';
    for (MemberID m = 0; m < getMemberNum(); ++m)
    {
        long long obj = -1;
        if (memberObj[m] && isStmtMemberKind(getKind(m)))
            obj = getStmt(m)->getEdgeID();
        else if (memberObj[m] && isVarMemberKind(getKind(m)))
            obj = getParamVar(m)->getId();
        f << static_cast<u32_t>(memberKind[m]) << ' ' << memberKey[m] << ' ' << obj << '\n';
    }
    u32_t mrs = 0;
    for (const NodeBS* p : mrPts)
        mrs += p != nullptr;
    f << "mrs " << mrs << '\n';
    for (u32_t id = 0; id < mrPts.size(); ++id)
        if (mrPts[id])
        {
            f << id << ' ';
            writeBS(*mrPts[id]);
        }
    f << "exceptions " << exceptions.size() << '\n';
    for (const NodeBS* e : exceptions)
        writeBS(*e);
    f << "edges " << preds.size() << '\n';
    for (MemberID m = 0; m < getMemberNum(); ++m)
        for (u32_t pos = predOffset[m]; pos < predOffset[m + 1]; ++pos)
            f << m << ' ' << preds[pos].src << ' ' << preds[pos].tag << '\n';
    f << "bindings " << callBindings.size() << '\n';
    for (const Binding& b : callBindings)
        f << b.first << ' ' << b.second << '\n';
    f << retBindings.size() << '\n';
    for (const Binding& b : retBindings)
        f << b.first << ' ' << b.second << '\n';
    f << "defs " << valDefs.size() << '\n';
    for (const auto& [var, m] : valDefs)
        f << var << ' ' << m << '\n';
    f.close();
    if (f.good())
        SVFUtil::outs() << "\n";
    else
        SVFUtil::outs() << "  error writing file!\n";
}

std::unique_ptr<SVFG> SVFG::readFromFile(const std::string& filename, BVDataPTAImpl* pta)
{
    SVFUtil::outs() << "Loading SVFG analysis results from '" << filename << "'...";
    std::ifstream f(filename);
    if (!f.good())
    {
        SVFUtil::outs() << "  error opening file for reading!\n";
        assert(false && "cannot read the SVFG file");
        return nullptr;
    }
    PAG* pag = PAG::getPAG();
    std::unique_ptr<SVFG> g(new SVFG());
    g->icfg = pag->getICFG();
    g->callGraph = pta->getCallGraph();

    // Statements by edge ID.
    Map<u32_t, const SVFStmt*> stmtById;
    for (const auto& item : *pag)
        for (const SVFStmt* s : item.second->getOutEdges())
            stmtById[s->getEdgeID()] = s;

    std::string word;
    u32_t version = 0, n = 0;
    auto expect = [&](const char* w)
    {
        f >> word;
        assert(word == w && "malformed SVFG file");
        (void)w;
    };
    auto readBS = [&f]()
    {
        NodeBS bs;
        u32_t c = 0;
        f >> c;
        for (u32_t i = 0; i < c; ++i)
        {
            NodeID o;
            f >> o;
            bs.set(o);
        }
        return bs;
    };
    expect("SVFG");
    f >> version >> g->ptrOnly;
    assert(version == 1 && "unsupported SVFG file version");
    expect("groups");
    f >> n;
    g->groupOffset.resize(n);
    for (u32_t& o : g->groupOffset)
        f >> o;
    assert(g->groupOffset.size() == g->icfg->getTotalNodeNum() + 2 && "SVFG file is for another program");
    expect("members");
    f >> n;
    g->memberKind.resize(n);
    g->memberKey.resize(n);
    g->memberObj.resize(n, nullptr);
    for (MemberID m = 0; m < n; ++m)
    {
        u32_t kind;
        long long obj;
        f >> kind >> g->memberKey[m] >> obj;
        g->memberKind[m] = static_cast<u8_t>(kind);
        if (obj < 0)
            continue;
        if (isStmtMemberKind(g->getKind(m)))
        {
            auto it = stmtById.find(static_cast<u32_t>(obj));
            assert(it != stmtById.end() && "statement not found");
            g->memberObj[m] = it->second;
        }
        else
            g->memberObj[m] = pag->getValVar(static_cast<NodeID>(obj));
    }
    expect("mrs");
    f >> n;
    for (u32_t i = 0; i < n; ++i)
    {
        u32_t id;
        f >> id;
        if (g->mrPts.size() <= id)
            g->mrPts.resize(id + 1, nullptr);
        g->mrPts[id] = g->intern(readBS());
    }
    expect("exceptions");
    f >> n;
    for (u32_t i = 0; i < n; ++i)
        g->exceptions.push_back(g->intern(readBS()));
    expect("edges");
    f >> n;
    const u32_t M = g->getMemberNum();
    g->predOffset.assign(M + 1, 0);
    g->succOffset.assign(M + 1, 0);
    g->preds.resize(n);
    for (u32_t pos = 0; pos < n; ++pos)
    {
        MemberID dst;
        f >> dst >> g->preds[pos].src >> g->preds[pos].tag;
        g->predOffset[dst + 1]++;
        g->succOffset[g->preds[pos].src + 1]++;
    }
    for (u32_t m = 0; m < M; ++m)
    {
        g->predOffset[m + 1] += g->predOffset[m];
        g->succOffset[m + 1] += g->succOffset[m];
    }
    g->succs.resize(n);
    std::vector<u32_t> fill(g->succOffset.begin(), g->succOffset.end() - 1);
    for (u32_t pos = 0; pos < n; ++pos)
        g->succs[fill[g->preds[pos].src]++] = pos;
    expect("bindings");
    f >> n;
    g->callBindings.resize(n);
    for (Binding& b : g->callBindings)
        f >> b.first >> b.second;
    f >> n;
    g->retBindings.resize(n);
    for (Binding& b : g->retBindings)
        f >> b.first >> b.second;
    g->sortBindings();
    expect("defs");
    f >> n;
    g->valDefs.resize(n);
    for (auto& d : g->valDefs)
        f >> d.first >> d.second;
    assert(!f.fail() && "malformed SVFG file");
    g->internIndex.clear();
    SVFUtil::outs() << "\n";
    return g;
}

void SVFG::dump(const std::string& file) const
{
    static const char* edgeNames[] = {"IntraDir", "CallDir", "RetDir", "IntraInd",
                                      "CallInd", "RetInd", "MHPInd"
                                     };
    auto kindName = [](GNodeK k) -> const char*
    {
        switch (k)
        {
        case SVFValue::Addr: return "Addr";
        case SVFValue::Copy: return "Copy";
        case SVFValue::Gep: return "Gep";
        case SVFValue::Load: return "Load";
        case SVFValue::Store: return "Store";
        case SVFValue::TPhi:
        case SVFValue::TIntraPhi:
        case SVFValue::TInterPhi: return "PHI";
        case SVFValue::Cmp: return "Cmp";
        case SVFValue::BinaryOp: return "BinaryOp";
        case SVFValue::UnaryOp: return "UnaryOp";
        case SVFValue::Branch: return "Branch";
        case SVFValue::NPtr: return "NullPtr";
        case SVFValue::AParm: return "ActualParm";
        case SVFValue::FParm: return "FormalParm";
        case SVFValue::ARet: return "ActualRet";
        case SVFValue::FRet: return "FormalRet";
        case FPIN: return "FormalIN";
        case FPOUT: return "FormalOUT";
        case APIN: return "ActualIN";
        case APOUT: return "ActualOUT";
        case MPhi:
        case MIntraPhi:
        case MInterPhi: return "MSSAPHI";
        default: return "Node";
        }
    };
    const std::string filename = file + ".dot";
    SVFUtil::outs() << "Writing '" << filename << "'...";
    std::ofstream f(filename);
    if (!f.good())
    {
        SVFUtil::outs() << "  error opening file for writing!\n";
        return;
    }
    f << "digraph \"SVFG\" {\n";
    for (MemberID m = 0; m < getMemberNum(); ++m)
    {
        f << "  n" << m << " [shape=record,label=\"" << m << " " << kindName(getKind(m))
          << " | ICFG " << getGroup(m);
        if (isMRKind(getKind(m)))
        {
            f << " | MR " << getKey(m) << " pts\\{";
            for (NodeID o : getMRPointsTo(m))
                f << o << " ";
            f << "\\}";
        }
        else if (const SVFVar* v = memberObj[m] ? getValue(m) : nullptr)
            f << " | var " << v->getId();
        f << "\"];\n";
    }
    for (MemberID m = 0; m < getMemberNum(); ++m)
        forEachSucc(m, [&](const Edge& e)
    {
        f << "  n" << e.src << " -> n" << e.dst << " [label=\"" << edgeNames[e.kind];
        if (e.csId)
            f << " cs" << e.csId;
        if (e.label)
        {
            f << " \\{";
            for (NodeID o : *e.label)
                f << o << " ";
            f << "\\}";
        }
        f << "\"" << (isDirectEdge(e.kind) ? "" : ",style=dashed") << "];\n";
    });
    f << "}\n";
    SVFUtil::outs() << "\n";
}

namespace
{
/// SVFGStat's numbers, printed under the same section name.
class SVFGStat : public SVFStat
{
public:
    void set(const char* key, u32_t n)
    {
        PTNumStatMap[key] = n;
    }
    void setTime(const char* key, double n)
    {
        timeStatMap[key] = n;
    }
    void print()
    {
        SVFStat::printStat("SVFG Statistics");
    }
    void performStat() override {}
};
} // namespace

void SVFG::performStat() const
{
    u32_t kinds[8] = {0}; // FormalIn/Out/Param/Ret, ActualIn/Out/Param/Ret
    u32_t addr = 0, copy = 0, gep = 0, load = 0, store = 0, phi = 0, mphi = 0;
    u32_t totalIn = 0, totalOut = 0, totalIndIn = 0, totalIndOut = 0;
    u32_t maxIn = 0, maxOut = 0, maxIndIn = 0, maxIndOut = 0;
    u32_t hasIndIn = 0, hasIndOut = 0;
    u64_t weight = 0;
    u32_t dirCall = 0, indCall = 0, dirRet = 0, indRet = 0;
    for (MemberID m = 0; m < getMemberNum(); ++m)
    {
        switch (getKind(m))
        {
        case FPIN: kinds[0]++; break;
        case FPOUT: kinds[1]++; break;
        case SVFValue::FParm: kinds[2]++; break;
        case SVFValue::FRet: kinds[3]++; break;
        case APIN: kinds[4]++; break;
        case APOUT: kinds[5]++; break;
        case SVFValue::AParm: kinds[6]++; break;
        case SVFValue::ARet: kinds[7]++; break;
        case SVFValue::Addr: addr++; break;
        case SVFValue::Copy: copy++; break;
        case SVFValue::Gep: gep++; break;
        case SVFValue::Load: load++; break;
        case SVFValue::Store: store++; break;
        case SVFValue::TPhi:
        case SVFValue::TIntraPhi:
        case SVFValue::TInterPhi: phi++; break;
        case MPhi:
        case MIntraPhi:
        case MInterPhi: mphi++; break;
        default: break;
        }
        u32_t in = 0, indIn = 0, out = 0, indOut = 0;
        forEachPred(m, [&](const Edge& e)
        {
            in++;
            if (!isDirectEdge(e.kind))
            {
                indIn++;
                weight += e.label->count();
            }
            if (e.kind == CallDir) dirCall++;
            else if (e.kind == CallInd) indCall++;
            else if (e.kind == RetDir) dirRet++;
            else if (e.kind == RetInd) indRet++;
        });
        forEachSucc(m, [&](const Edge& e)
        {
            out++;
            if (!isDirectEdge(e.kind))
                indOut++;
        });
        totalIn += in;
        totalOut += out;
        totalIndIn += indIn;
        totalIndOut += indOut;
        maxIn = std::max(maxIn, in);
        maxOut = std::max(maxOut, out);
        maxIndIn = std::max(maxIndIn, indIn);
        maxIndOut = std::max(maxIndOut, indOut);
        hasIndIn += indIn > 0;
        hasIndOut += indOut > 0;
    }
    const u32_t nodes = getMemberNum();
    SVFGStat stat;
    stat.set("TotalNode", nodes);
    stat.set("FormalIn", kinds[0]);
    stat.set("FormalOut", kinds[1]);
    stat.set("FormalParam", kinds[2]);
    stat.set("FormalRet", kinds[3]);
    stat.set("ActualIn", kinds[4]);
    stat.set("ActualOut", kinds[5]);
    stat.set("ActualParam", kinds[6]);
    stat.set("ActualRet", kinds[7]);
    stat.set("Addr", addr);
    stat.set("Copy", copy);
    stat.set("Gep", gep);
    stat.set("Store", store);
    stat.set("Load", load);
    stat.set("PHI", phi);
    stat.set("MSSAPhi", mphi);
    stat.setTime("AvgWeight", totalIndIn == 0 ? 0 : (double)weight / totalIndIn);
    stat.set("TotalEdge", totalIn);
    stat.set("DirectEdge", totalIn - totalIndIn);
    stat.set("IndirectEdge", totalIndIn);
    stat.set("IndirectEdgeLabels", weight);
    stat.set("IndCallEdge", indCall);
    stat.set("IndRetEdge", indRet);
    stat.set("DirectCallEdge", dirCall);
    stat.set("DirectRetEdge", dirRet);
    stat.set("AvgInDegree", nodes ? totalIn / nodes : 0);
    stat.set("AvgOutDegree", nodes ? totalOut / nodes : 0);
    stat.set("MaxInDegree", maxIn);
    stat.set("MaxOutDegree", maxOut);
    stat.set("AvgIndInDeg", hasIndIn ? totalIndIn / hasIndIn : 0);
    stat.set("AvgIndOutDeg", hasIndOut ? totalIndOut / hasIndOut : 0);
    stat.set("MaxIndInDeg", maxIndIn);
    stat.set("MaxIndOutDeg", maxIndOut);
    stat.print();
}
