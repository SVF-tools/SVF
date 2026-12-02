//===- GroupSVFG.cpp -- SVFG grouped by ICFG node ----------------------------//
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

#include "Graphs/GroupSVFG.h"
#include "Graphs/CallGraph.h"
#include "Graphs/SVFGEdge.h"
#include "Graphs/SVFGNode.h"
#include "MemoryModel/PointerAnalysisImpl.h"
#include "Util/Options.h"

#include <algorithm>
#include <tuple>

using namespace SVF;
using namespace SVFUtil;

namespace
{

const MemRegion* getMR(const VFGNode* n)
{
    if (const auto* x = dyn_cast<FormalINSVFGNode>(n))
        return x->getMRVer()->getMR();
    if (const auto* x = dyn_cast<FormalOUTSVFGNode>(n))
        return x->getMRVer()->getMR();
    if (const auto* x = dyn_cast<ActualINSVFGNode>(n))
        return x->getMRVer()->getMR();
    if (const auto* x = dyn_cast<ActualOUTSVFGNode>(n))
        return x->getMRVer()->getMR();
    if (const auto* x = dyn_cast<MSSAPHISVFGNode>(n))
        return x->getResVer()->getMR();
    return nullptr;
}

/// Identity of an SVFG node within its group (see GroupSVFG::getKey).
u32_t keyOf(const VFGNode* n)
{
    if (const MemRegion* mr = getMR(n))
        return mr->getMRID();
    if (const auto* x = dyn_cast<StmtVFGNode>(n))
        return x->getSVFStmt()->getEdgeID();
    if (const auto* x = dyn_cast<PHIVFGNode>(n))
        return x->getRes()->getId();
    if (const auto* x = dyn_cast<CmpVFGNode>(n))
        return x->getRes()->getId();
    if (const auto* x = dyn_cast<BinaryOPVFGNode>(n))
        return x->getRes()->getId();
    if (const auto* x = dyn_cast<UnaryOPVFGNode>(n))
        return x->getRes()->getId();
    if (const auto* x = dyn_cast<BranchVFGNode>(n))
        return x->getBranchStmt()->getEdgeID();
    if (const auto* x = dyn_cast<ActualParmVFGNode>(n))
        return x->getParam()->getId();
    if (const auto* x = dyn_cast<FormalParmVFGNode>(n))
        return x->getParam()->getId();
    if (const auto* x = dyn_cast<ActualRetVFGNode>(n))
        return x->getRev()->getId();
    if (const auto* x = dyn_cast<FormalRetVFGNode>(n))
        return x->getRet()->getId();
    return 0;
}

GroupSVFG::EdgeKind kindOf(const VFGEdge* e)
{
    switch (e->getEdgeKind())
    {
    case VFGEdge::IntraDirectVF:
        return GroupSVFG::IntraDir;
    case VFGEdge::CallDirVF:
        return GroupSVFG::CallDir;
    case VFGEdge::RetDirVF:
        return GroupSVFG::RetDir;
    case VFGEdge::IntraIndirectVF:
        return GroupSVFG::IntraInd;
    case VFGEdge::CallIndVF:
        return GroupSVFG::CallInd;
    case VFGEdge::RetIndVF:
        return GroupSVFG::RetInd;
    default:
        return GroupSVFG::MHPInd;
    }
}

CallSiteID csIdOf(const VFGEdge* e)
{
    if (const auto* x = dyn_cast<CallDirSVFGEdge>(e))
        return x->getCallSiteId();
    if (const auto* x = dyn_cast<RetDirSVFGEdge>(e))
        return x->getCallSiteId();
    if (const auto* x = dyn_cast<CallIndSVFGEdge>(e))
        return x->getCallSiteId();
    if (const auto* x = dyn_cast<RetIndSVFGEdge>(e))
        return x->getCallSiteId();
    return 0;
}

const NodeBS* labelOfEdge(const VFGEdge* e)
{
    if (const auto* x = dyn_cast<IndirectSVFGEdge>(e))
        return &x->getPointsTo();
    return nullptr;
}

u64_t hashBS(const NodeBS& bs)
{
    u64_t h = 1469598103934665603ULL;
    for (NodeID id : bs)
        h = (h ^ id) * 1099511628211ULL;
    return h;
}

} // namespace

GroupSVFG::GroupSVFG(const SVFG& svfg)
    : icfg(svfg.getPAG()->getICFG()), callGraph(svfg.getCallGraph())
{
    // Step 1: members, numbered by (group, kind, key, SVFG node ID).
    const u32_t noGroup = icfg->getTotalNodeNum();
    std::vector<Entry> entries;
    entries.reserve(svfg.getTotalNodeNum());
    NodeID maxId = 0;
    for (const auto& it : svfg)
    {
        const VFGNode* n = it.second;
        const ICFGNode* loc = n->getICFGNode();
        entries.push_back({loc ? loc->getId() : noGroup,
                           static_cast<u32_t>(n->getNodeKind()), keyOf(n),
                           n->getId(), n, nullptr});
        maxId = std::max(maxId, n->getId());
        if (const MemRegion* mr = getMR(n))
            registerMR(mr);
    }
    svfgToMember.assign(maxId + 1, NoMember);
    assignMembers(entries);
    for (u32_t m = 0; m < entries.size(); ++m)
        svfgToMember[entries[m].seq] = m;

    // Step 2: call bindings. A binding is a rule when the SVFG edges between
    // its two groups are exactly the rule's edges.
    Map<std::pair<u32_t, u32_t>, u32_t> callSeen, retSeen;
    for (const auto& it : svfg)
    {
        for (const VFGEdge* e : it.second->getOutEdges())
        {
            const EdgeKind k = kindOf(e);
            if (k != CallInd && k != RetInd)
                continue;
            const u32_t gs = getGroup(svfgToMember[e->getSrcID()]);
            const u32_t gd = getGroup(svfgToMember[e->getDstID()]);
            (k == CallInd ? callSeen : retSeen)[ {gs, gd}]++;
        }
    }
    Set<std::pair<u32_t, u32_t>> ruleCall, ruleRet;
    auto checkRule = [&](const std::pair<u32_t, u32_t>& b, u32_t seen, bool call) -> bool
    {
        const GNodeK srcK = call ? APIN : FPOUT;
        const GNodeK dstK = call ? FPIN : APOUT;
        if (b.first == noGroup || b.second == noGroup)
            return false;
        u32_t ruleEdges = 0;
        for (MemberID s = groupBegin(b.first); s < groupEnd(b.first); ++s)
        {
            if (getKind(s) != srcK)
                continue;
            for (MemberID d = groupBegin(b.second); d < groupEnd(b.second); ++d)
                if (getKind(d) == dstK && getMRPointsTo(s).intersects(getMRPointsTo(d)))
                    ruleEdges++;
        }
        return ruleEdges == seen;
    };
    for (const auto& [b, n] : callSeen)
        if (checkRule(b, n, true))
            ruleCall.insert(b);
    for (const auto& [b, n] : retSeen)
        if (checkRule(b, n, false))
            ruleRet.insert(b);
    // Every SVFG edge of a rule binding must match the rule (endpoint kinds,
    // label and call site); otherwise the binding is demoted.
    for (const auto& it : svfg)
    {
        for (const VFGEdge* e : it.second->getOutEdges())
        {
            const EdgeKind k = kindOf(e);
            if (k != CallInd && k != RetInd)
                continue;
            const MemberID s = svfgToMember[e->getSrcID()];
            const MemberID d = svfgToMember[e->getDstID()];
            const std::pair<u32_t, u32_t> b(getGroup(s), getGroup(d));
            Set<std::pair<u32_t, u32_t>>& rules = (k == CallInd) ? ruleCall : ruleRet;
            if (!rules.count(b))
                continue;
            const GNodeK srcK = (k == CallInd) ? APIN : FPOUT;
            const GNodeK dstK = (k == CallInd) ? FPIN : APOUT;
            bool ok = getKind(s) == srcK && getKind(d) == dstK &&
                      csIdOf(e) == deriveCallSiteID(k, b.first, b.second);
            if (ok)
            {
                NodeBS label = getMRPointsTo(s);
                label &= getMRPointsTo(d);
                ok = (label == *labelOfEdge(e));
            }
            if (!ok)
                rules.erase(b);
        }
    }
    for (const auto& b : ruleCall)
        callBindings.push_back(b);
    for (const auto& b : ruleRet)
        retBindings.push_back(b);
    sortBindings();

    // Step 3: explicit edges.
    std::vector<Rec> recs;
    std::vector<const NodeBS*> recLabels;
    Map<u64_t, std::vector<MRID>> mrByPts;
    for (MRID id = 0; id < mrPts.size(); ++id)
        if (mrPts[id])
            mrByPts[hashBS(*mrPts[id])].push_back(id);
    for (const auto& it : svfg)
    {
        const MemberID dst = svfgToMember[it.first];
        for (const VFGEdge* e : it.second->getInEdges())
        {
            const EdgeKind k = kindOf(e);
            const MemberID src = svfgToMember[e->getSrcID()];
            if (k == CallInd || k == RetInd)
            {
                const std::vector<Binding>& v = (k == CallInd) ? callBindings : retBindings;
                if (std::binary_search(v.begin(), v.end(), Binding(getGroup(src), getGroup(dst))))
                    continue;
            }
            assert(csIdOf(e) == deriveCallSiteID(k, getGroup(src), getGroup(dst)) &&
                   "call site ID is not derivable from the endpoint groups");
            u32_t label = 0;
            if (const NodeBS* l = labelOfEdge(e))
            {
                label = RecException | static_cast<u32_t>(recLabels.size());
                auto b = mrByPts.find(hashBS(*l));
                if (b != mrByPts.end())
                    for (MRID id : b->second)
                        if (*mrPts[id] == *l)
                            label = id;
                if (label & RecException)
                    recLabels.push_back(intern(*l));
            }
            recs.push_back(Rec{dst, src, label, static_cast<u32_t>(k)});
        }
    }
    finalizeEdges(recs, recLabels);
}

GroupSVFG::GroupSVFG(MemSSA& mssa, bool ptrOnlyGraph)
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
    std::vector<u32_t> defSeq(pag->getTotalNodeNum(), NoMember);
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

void GroupSVFG::registerMR(const MemRegion* mr)
{
    if (mrPts.size() <= mr->getMRID())
        mrPts.resize(mr->getMRID() + 1, nullptr);
    if (!mrPts[mr->getMRID()])
        mrPts[mr->getMRID()] = intern(mr->getPointsTo());
}

void GroupSVFG::assignMembers(std::vector<Entry>& entries)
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

void GroupSVFG::sortBindings()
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

void GroupSVFG::finalizeEdges(std::vector<Rec>& recs,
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

GroupSVFG::MemberID GroupSVFG::findMember(u32_t group, GNodeK kind, u32_t key) const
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

GroupSVFG::MemberID GroupSVFG::getDef(const ValVar* var) const
{
    auto it = std::lower_bound(valDefs.begin(), valDefs.end(),
                               std::pair<NodeID, MemberID>(var->getId(), 0));
    return (it != valDefs.end() && it->first == var->getId()) ? it->second : NoMember;
}

bool GroupSVFG::insertBinding(std::vector<Binding>& binds, std::vector<Binding>& rev,
                              u32_t from, u32_t to)
{
    auto it = std::lower_bound(binds.begin(), binds.end(), Binding(from, to));
    if (it != binds.end() && *it == Binding(from, to))
        return false;
    binds.insert(it, Binding(from, to));
    rev.insert(std::lower_bound(rev.begin(), rev.end(), Binding(to, from)), Binding(to, from));
    return true;
}

bool GroupSVFG::addMHPEdge(MemberID src, MemberID dst, const NodeBS& label)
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

void GroupSVFG::clearMHPEdges()
{
    mhpSuccs.clear();
    mhpPreds.clear();
    mhpLabels.clear();
}

bool GroupSVFG::addDynamicEdge(MemberID src, MemberID dst)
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

void GroupSVFG::connectCallerAndCallee(const CallICFGNode* cs, const FunObjVar* callee,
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

u32_t GroupSVFG::getGroup(MemberID m) const
{
    auto it = std::upper_bound(groupOffset.begin(), groupOffset.end(), m);
    return static_cast<u32_t>(it - groupOffset.begin()) - 1;
}

GroupSVFG::MemberID GroupSVFG::dstOfRecord(u32_t pos) const
{
    auto it = std::upper_bound(predOffset.begin(), predOffset.end(), pos);
    return static_cast<MemberID>(it - predOffset.begin()) - 1;
}

const NodeBS* GroupSVFG::labelOf(MemberID dst, u32_t tag) const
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

CallSiteID GroupSVFG::deriveCallSiteID(EdgeKind kind, u32_t srcGroup,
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

const NodeBS* GroupSVFG::intern(const NodeBS& bs)
{
    std::vector<const NodeBS*>& bucket = internIndex[hashBS(bs)];
    for (const NodeBS* p : bucket)
        if (*p == bs)
            return p;
    internPool.push_back(std::make_unique<NodeBS>(bs));
    bucket.push_back(internPool.back().get());
    return internPool.back().get();
}

size_t GroupSVFG::memoryBytes() const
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

void GroupSVFG::printStats() const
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
    SVFUtil::outs() << "GroupSVFG groups " << getGroupNum() << " (non-empty "
                    << nonEmpty << ", max members " << maxGroup << ")\n"
                    << "GroupSVFG members " << getMemberNum() << "\n"
                    << "GroupSVFG rule edges " << ruleEdges << " from "
                    << callBindings.size() << " call / " << retBindings.size()
                    << " ret bindings\n"
                    << "GroupSVFG explicit edges " << preds.size()
                    << " (IntraDir " << byKind[IntraDir] << ", CallDir "
                    << byKind[CallDir] << ", RetDir " << byKind[RetDir]
                    << ", IntraInd " << byKind[IntraInd] << ", CallInd "
                    << byKind[CallInd] << ", RetInd " << byKind[RetInd]
                    << ", MHPInd " << byKind[MHPInd] << ")\n"
                    << "GroupSVFG labels: MR sets " << internPool.size() - exceptions.size()
                    << ", exception sets " << exceptions.size() << "\n"
                    << "GroupSVFG bytes " << memoryBytes() << " (+ SVFG id map "
                    << idMapBytes() << ")\n";
}

u32_t GroupSVFG::validate(const SVFG& svfg) const
{
    typedef std::tuple<MemberID, MemberID, u32_t, CallSiteID> Key;
    u32_t bad = 0;
    u64_t checked = 0;

    // Map SVFG nodes to members: by the conversion table, or else by
    // (ICFG node, kind, key).
    const u32_t noGroup = icfg->getTotalNodeNum();
    NodeID maxId = 0;
    for (const auto& it : svfg)
        maxId = std::max(maxId, it.first);
    std::vector<MemberID> toMember(maxId + 1, NoMember);
    std::vector<u8_t> hit(getMemberNum(), 0);
    // Visit SVFG nodes in creation order, so that duplicate nodes (same group,
    // kind and key) map to duplicate members in the same order.
    std::vector<const VFGNode*> nodes;
    for (const auto& it : svfg)
        nodes.push_back(it.second);
    std::sort(nodes.begin(), nodes.end(), [](const VFGNode* a, const VFGNode* b)
    {
        return a->getId() < b->getId();
    });
    for (const VFGNode* n : nodes)
    {
        MemberID m = NoMember;
        if (!svfgToMember.empty())
            m = svfgToMember[n->getId()];
        else
        {
            const ICFGNode* loc = n->getICFGNode();
            m = findMember(loc ? loc->getId() : noGroup, n->getNodeKind(), keyOf(n));
            if (m != NoMember)
            {
                while (m > 0 && memberKind[m - 1] == memberKind[m] &&
                        memberKey[m - 1] == memberKey[m] && getGroup(m - 1) == getGroup(m))
                    --m;
                while (hit[m] && m + 1 < getMemberNum() && memberKind[m + 1] == memberKind[m] &&
                        memberKey[m + 1] == memberKey[m] && getGroup(m + 1) == getGroup(m))
                    ++m;
            }
        }
        if (m == NoMember || hit[m])
        {
            if (bad < 10)
                SVFUtil::errs() << "GroupSVFG: SVFG node " << n->getId() << " (" << n->toString()
                                << ") has " << (m == NoMember ? "no" : "a shared") << " member\n";
            bad++;
            continue;
        }
        hit[m] = 1;
        toMember[n->getId()] = m;
    }
    for (MemberID m = 0; m < getMemberNum(); ++m)
        if (!hit[m])
        {
            if (bad < 10)
                SVFUtil::errs() << "GroupSVFG: member " << m << " (kind " << (u32_t)memberKind[m]
                                << ", key " << memberKey[m] << ", group " << getGroup(m)
                                << ") has no SVFG node\n";
            bad++;
        }
    if (bad)
    {
        SVFUtil::outs() << "GroupSVFG validate: " << bad << " node mismatches\n";
        return bad;
    }

    for (const auto& it : svfg)
    {
        const MemberID m = toMember[it.first];
        for (int dir = 0; dir < 2; ++dir)
        {
            std::vector<std::pair<Key, NodeBS>> mine, theirs;
            auto collect = [&](const Edge& e)
            {
                mine.emplace_back(Key(e.src, e.dst, e.kind, e.csId),
                                  e.label ? *e.label : NodeBS());
            };
            if (dir == 0)
                forEachSucc(m, collect);
            else
                forEachPred(m, collect);
            const auto& edges = dir == 0 ? it.second->getOutEdges() : it.second->getInEdges();
            for (const VFGEdge* e : edges)
            {
                const NodeBS* l = labelOfEdge(e);
                theirs.emplace_back(Key(toMember[e->getSrcID()], toMember[e->getDstID()],
                                        kindOf(e), csIdOf(e)),
                                    l ? *l : NodeBS());
            }
            checked += theirs.size();
            auto byKey = [](const auto& a, const auto& b)
            {
                return a.first < b.first;
            };
            std::sort(mine.begin(), mine.end(), byKey);
            std::sort(theirs.begin(), theirs.end(), byKey);
            bool same = mine.size() == theirs.size();
            for (size_t i = 0; same && i < mine.size(); ++i)
                same = mine[i].first == theirs[i].first && mine[i].second == theirs[i].second;
            if (!same)
            {
                if (bad < 10)
                    SVFUtil::errs() << "GroupSVFG mismatch at SVFG node " << it.first << " ("
                                    << it.second->toString() << ")"
                                    << (dir == 0 ? " succ" : " pred") << ": "
                                    << mine.size() << " vs " << theirs.size() << "\n";
                bad++;
            }
        }
    }
    SVFUtil::outs() << "GroupSVFG validate: " << svfg.getTotalNodeNum() << " nodes, "
                    << checked << " edge ends checked, " << bad
                    << " mismatching node directions\n";
    return bad;
}
