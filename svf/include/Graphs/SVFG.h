//===- SVFG.h -- Sparse value-flow graph ------------------------------------//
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

/*
 * SVFG.h
 *
 * Sparse value-flow graph. Its nodes (members) are grouped by ICFG node:
 * each ICFG node holds the value-flow nodes located there, in the same way
 * an ICFGNode holds SVFStmts, so the graph has ICFG-node scale.
 *
 * Members are numbered contiguously per group, so a member ID is
 * groupOffset[icfgID] + slot. Edges are stored in three tiers:
 *
 *  - Rule tier (no per-edge storage): CallInd/RetInd edges of a call binding.
 *    For a binding (call site cs, callee f), every ActualIN at cs is
 *    connected to every FormalIN at f's entry whose memory-region points-to
 *    sets intersect, labelled with the intersection (and likewise
 *    FormalOUT -> ActualOUT). Only the binding (two group IDs) is stored.
 *  - Explicit tier: every other edge is one 8-byte record {src member, tag}
 *    in the destination's predecessor list; the tag encodes the edge kind
 *    and a label reference (the destination's memory region, another memory
 *    region, or an interned exception set). Call site IDs are derived from
 *    the call/return ICFG node of the endpoint groups.
 *  - Successor index: one 4-byte position per explicit edge.
 *
 * The graph is built from the PAG and memory SSA (full, or pointer-only for
 * the flow-sensitive analyses). Indirect calls resolved later are added
 * with connectCallerAndCallee (call/return bindings plus a small store of
 * dynamic direct edges). Clients may also remove explicit in-edges (SABER)
 * and add thread interference edges as a replaceable overlay (MTA).
 */

#ifndef INCLUDE_GRAPHS_SVFG_H_
#define INCLUDE_GRAPHS_SVFG_H_

#include "Graphs/ICFG.h"
#include "MSSA/MemSSA.h"

#include <memory>
#include <vector>

namespace SVF
{

class SVFG
{
public:
    typedef u32_t MemberID;
    typedef SVFValue::GNodeK GNodeK;
    static constexpr GNodeK FPIN = SVFValue::FPIN;
    static constexpr GNodeK FPOUT = SVFValue::FPOUT;
    static constexpr GNodeK APIN = SVFValue::APIN;
    static constexpr GNodeK APOUT = SVFValue::APOUT;
    static constexpr GNodeK MPhi = SVFValue::MPhi;
    static constexpr GNodeK MIntraPhi = SVFValue::MIntraPhi;
    static constexpr GNodeK MInterPhi = SVFValue::MInterPhi;

    enum EdgeKind : u8_t
    {
        IntraDir,
        CallDir,
        RetDir,
        IntraInd,
        CallInd,
        RetInd,
        MHPInd
    };

    /// A value-flow edge between two members, materialised on demand.
    /// label is null for direct edges; it may point to a temporary that is
    /// only valid during the callback.
    struct Edge
    {
        MemberID src;
        MemberID dst;
        EdgeKind kind;
        CallSiteID csId;
        const NodeBS* label;
    };

    static constexpr MemberID NoMember = ~0u;

    /// Build from the PAG and memory SSA. With ptrOnly, only pointer values
    /// get members; mssa must then be pointer-only.
    /// The memory SSA is not referenced after construction.
    explicit SVFG(MemSSA& mssa, bool ptrOnly = false);
    SVFG(const SVFG&) = delete;
    SVFG& operator=(const SVFG&) = delete;

    /// Groups: one per ICFG node, plus one trailing group for SVFG nodes
    /// without an ICFG node.
    inline u32_t getGroupNum() const
    {
        return groupOffset.size() - 1;
    }
    inline MemberID groupBegin(u32_t group) const
    {
        return groupOffset[group];
    }
    inline MemberID groupEnd(u32_t group) const
    {
        return groupOffset[group + 1];
    }
    inline u32_t getMemberNum() const
    {
        return memberKind.size();
    }
    /// Group (ICFG node ID) of a member.
    u32_t getGroup(MemberID m) const;
    /// SVFG node kind of a member.
    inline GNodeK getKind(MemberID m) const
    {
        return static_cast<GNodeK>(memberKind[m]);
    }
    /// Memory region ID for memory-region members, otherwise the ID of the
    /// defining SVFStmt or SVFVar.
    inline u32_t getKey(MemberID m) const
    {
        return memberKey[m];
    }
    /// Points-to set of a memory-region member.
    inline const NodeBS& getMRPointsTo(MemberID m) const
    {
        return *mrPts[memberKey[m]];
    }
    /// The member with the given kind and key in a group, or NoMember. If the
    /// SVFG created several such nodes, this is the last one created.
    MemberID findMember(u32_t group, GNodeK kind, u32_t key) const;
    /// Defining member of a top-level variable, or NoMember.
    MemberID getDef(const ValVar* var) const;
    /// SVFStmt of a statement member (Addr, Copy, Gep, Load, Store, phi,
    /// unary/binary op, Cmp, Branch). Only for graphs built from memory SSA.
    inline const SVFStmt* getStmt(MemberID m) const
    {
        return static_cast<const SVFStmt*>(memberObj[m]);
    }
    /// Variable of a parameter/return member (AParm, FParm, ARet, FRet,
    /// NPtr). Only for graphs built from memory SSA.
    inline const ValVar* getParamVar(MemberID m) const
    {
        return static_cast<const ValVar*>(memberObj[m]);
    }
    inline bool isPtrOnly() const
    {
        return ptrOnly;
    }

    /// Node queries
    //@{
    /// ICFG node of a member's group (null for the trailing group).
    const ICFGNode* getICFGNode(MemberID m) const;
    /// Function of a member's ICFG node (null if none).
    const FunObjVar* getFun(MemberID m) const;
    /// The variable of a statement, phi or parameter
    /// member (null for memory-region members).
    const SVFVar* getValue(MemberID m) const;
    /// The top-level variable a member defines.
    const SVFVar* getLHSTopLevPtr(MemberID m) const;
    /// The function of a formal parameter or
    /// formal-in member, otherwise null.
    const FunObjVar* isFunEntry(MemberID m) const;
    /// The call site of an actual return or
    /// actual-out member, otherwise null.
    const CallICFGNode* isCallSiteRet(MemberID m) const;
    /// Call site of a call or return edge, from its endpoint groups.
    const CallICFGNode* getEdgeCallSite(const Edge& e) const;
    /// Whether a member kind is a memory-region member
    static inline bool isMRKind(GNodeK k)
    {
        return k == FPIN || k == FPOUT || k == APIN || k == APOUT ||
               k == MPhi || k == MIntraPhi || k == MInterPhi;
    }
    static inline bool isDirectEdge(EdgeKind k)
    {
        return k == IntraDir || k == CallDir || k == RetDir;
    }
    static inline bool isCallEdge(EdgeKind k)
    {
        return k == CallDir || k == CallInd;
    }
    static inline bool isRetEdge(EdgeKind k)
    {
        return k == RetDir || k == RetInd;
    }
    //@}

    /// An edge added by connectCallerAndCallee.
    struct NewEdge
    {
        MemberID src;
        MemberID dst;
        EdgeKind kind;
        NodeBS label; ///< empty for direct edges
    };
    /// Connect a call site to a callee discovered at run time (an indirect
    /// call): actual/formal parameter
    /// and return edges, and the call/return binding for memory regions.
    /// Appends the edges that did not exist before to edges.
    void connectCallerAndCallee(const CallICFGNode* cs, const FunObjVar* callee,
                                std::vector<NewEdge>& edges);

    /// Visit all outgoing / incoming edges of a member.
    template <typename F> void forEachSucc(MemberID m, F f) const;
    /// Destinations of m's indirect out-edges whose label contains o, without
    /// materialising labels or call site IDs.
    template <typename F> void forEachIndSuccOn(MemberID m, NodeID o, F f) const;

    /// Add a return binding (exit group of a function -> return group of a
    /// call site), e.g. a thread join treated as a return of the start
    /// routine. Returns false if it exists.
    bool addRetBinding(u32_t exitGroup, u32_t retGroup)
    {
        return insertBinding(retBindings, retBindingsRev, exitGroup, retGroup);
    }

    /// Thread MHP (interference) edges, kept apart from the base graph so
    /// they can be replaced. addMHPEdge merges the label into an existing
    /// edge; it returns whether the edge or its label changed.
    //@{
    bool addMHPEdge(MemberID src, MemberID dst, const NodeBS& label);
    void clearMHPEdges();
    inline u32_t getMHPEdgeNum() const
    {
        return mhpLabels.size();
    }
    //@}

    /// Remove the explicit in-edges of dst for which shouldRemove(edge)
    /// holds (call/ret rule edges and dynamic edges are not removable).
    /// Returns the number of edges removed.
    template <typename F> u32_t removeInEdges(MemberID dst, F shouldRemove);
    template <typename F> void forEachPred(MemberID m, F f) const;

    /// Bytes owned by this graph.
    size_t memoryBytes() const;
    void printStats() const;
    /// Write the graph (members, memory regions, explicit edges, bindings
    /// and definitions) to a file. Dynamic and MHP edges are not written.
    void writeToFile(const std::string& filename) const;
    /// Read a graph written by writeToFile for the same program.
    static std::unique_ptr<SVFG> readFromFile(const std::string& filename, BVDataPTAImpl* pta);

    /// Write the graph as <file>.dot.
    void dump(const std::string& file) const;

    /// Print "SVFG Statistics" (node kinds, edges, degrees, label weight)
    /// as SVFGStat::performStat does.
    void performStat() const;

private:
    SVFG() = default;

    static constexpr u32_t KindShift = 29;
    static constexpr u32_t LabelMask = (1u << KindShift) - 1;
    static constexpr u32_t ExceptionBase = 1u << 28;

    struct PredRecord
    {
        MemberID src;
        u32_t tag; ///< kind << KindShift | label reference
    };
    typedef std::pair<u32_t, u32_t> Binding; ///< (source group, target group)

    /// Build-time member: an SVFG node before numbering.
    struct Entry
    {
        u32_t group;
        u32_t kind;
        u32_t key;
        u32_t seq;     ///< creation order
        const void* obj;
        const void* aux;
    };
    /// Build-time explicit edge. label is an MR ID, or RecException | index
    /// into recLabels for a set that is not an MR's points-to set.
    struct Rec
    {
        MemberID dst;
        MemberID src;
        u32_t label;
        u32_t kind;
    };
    static constexpr u32_t RecException = 1u << 31;

    MemberID dstOfRecord(u32_t pos) const;
    const NodeBS* labelOf(MemberID dst, u32_t tag) const;
    CallSiteID deriveCallSiteID(EdgeKind kind, u32_t srcGroup,
                                u32_t dstGroup) const;
    const NodeBS* intern(const NodeBS& bs);
    void registerMR(const MemRegion* mr);
    /// Number the entries (sorted by group, kind, key, creation order).
    void assignMembers(std::vector<Entry>& entries);
    /// Merge duplicate edges, resolve labels and build the CSR arrays.
    void finalizeEdges(std::vector<Rec>& recs, const std::vector<const NodeBS*>& recLabels);
    void sortBindings();
    bool insertBinding(std::vector<Binding>& binds, std::vector<Binding>& rev,
                       u32_t from, u32_t to);
    bool addDynamicEdge(MemberID src, MemberID dst);
    inline bool isInterested(const SVFVar* v) const
    {
        return !ptrOnly || v->isPointer();
    }
    template <typename F>
    void forEachRuleSucc(MemberID m, F& f) const;
    template <typename F>
    void forEachRulePred(MemberID m, F& f) const;

    const ICFG* icfg;
    const CallGraph* callGraph;
    bool ptrOnly = false;

    std::vector<u32_t> groupOffset;   ///< per ICFG node (+1)
    std::vector<u8_t> memberKind;     ///< per member
    std::vector<u32_t> memberKey;     ///< per member
    std::vector<const void*> memberObj; ///< per member: SVFStmt or ValVar
    std::vector<const NodeBS*> mrPts; ///< per memory region ID

    std::vector<u32_t> predOffset;    ///< per member (+1)
    std::vector<PredRecord> preds;    ///< explicit edges, grouped by dst
    std::vector<u32_t> succOffset;    ///< per member (+1)
    std::vector<u32_t> succs;         ///< positions in preds, grouped by src

    std::vector<Binding> callBindings;    ///< (call group, entry group), sorted
    std::vector<Binding> callBindingsRev; ///< (entry group, call group), sorted
    std::vector<Binding> retBindings;     ///< (exit group, ret group), sorted
    std::vector<Binding> retBindingsRev;  ///< (ret group, exit group), sorted

    std::vector<const NodeBS*> exceptions; ///< labels that are no MR's set
    std::vector<std::unique_ptr<NodeBS>> internPool;
    Map<u64_t, std::vector<const NodeBS*>> internIndex;

    std::vector<std::pair<NodeID, MemberID>> valDefs; ///< sorted by variable

    /// MHP edges: (other end, index into mhpLabels).
    Map<MemberID, std::vector<std::pair<MemberID, u32_t>>> mhpSuccs, mhpPreds;
    std::vector<NodeBS> mhpLabels;

    /// Explicit records removed by removeInEdges (empty if none).
    std::vector<bool> removedRec;
    inline bool isRemoved(u32_t pos) const
    {
        return !removedRec.empty() && removedRec[pos];
    }

    /// Direct edges added at run time (parameter passing at indirect calls).
    Map<MemberID, std::vector<MemberID>> dynSuccs, dynPreds;
};

template <typename F>
void SVFG::forEachRuleSucc(MemberID m, F& f) const
{
    const GNodeK k = getKind(m);
    if (k != APIN && k != FPOUT)
        return;
    const u32_t g = getGroup(m);
    const std::vector<Binding>& binds = (k == APIN) ? callBindings : retBindings;
    const GNodeK target = (k == APIN) ? FPIN : APOUT;
    const EdgeKind ek = (k == APIN) ? CallInd : RetInd;
    auto it = std::lower_bound(binds.begin(), binds.end(), Binding(g, 0));
    for (; it != binds.end() && it->first == g; ++it)
    {
        const CallSiteID cs = deriveCallSiteID(ek, g, it->second);
        for (MemberID d = groupBegin(it->second); d < groupEnd(it->second); ++d)
        {
            if (getKind(d) != target)
                continue;
            NodeBS label = getMRPointsTo(m);
            label &= getMRPointsTo(d);
            if (!label.empty())
                f(Edge{m, d, ek, cs, &label});
        }
    }
}

template <typename F>
void SVFG::forEachRulePred(MemberID m, F& f) const
{
    const GNodeK k = getKind(m);
    if (k != FPIN && k != APOUT)
        return;
    const u32_t g = getGroup(m);
    const std::vector<Binding>& binds = (k == FPIN) ? callBindingsRev : retBindingsRev;
    const GNodeK source = (k == FPIN) ? APIN : FPOUT;
    const EdgeKind ek = (k == FPIN) ? CallInd : RetInd;
    auto it = std::lower_bound(binds.begin(), binds.end(), Binding(g, 0));
    for (; it != binds.end() && it->first == g; ++it)
    {
        const CallSiteID cs = deriveCallSiteID(ek, it->second, g);
        for (MemberID s = groupBegin(it->second); s < groupEnd(it->second); ++s)
        {
            if (getKind(s) != source)
                continue;
            NodeBS label = getMRPointsTo(s);
            label &= getMRPointsTo(m);
            if (!label.empty())
                f(Edge{s, m, ek, cs, &label});
        }
    }
}

template <typename F>
void SVFG::forEachSucc(MemberID m, F f) const
{
    for (u32_t i = succOffset[m]; i < succOffset[m + 1]; ++i)
    {
        const u32_t pos = succs[i];
        if (isRemoved(pos))
            continue;
        const PredRecord& r = preds[pos];
        const MemberID dst = dstOfRecord(pos);
        const EdgeKind ek = static_cast<EdgeKind>(r.tag >> KindShift);
        f(Edge{m, dst, ek, deriveCallSiteID(ek, getGroup(m), getGroup(dst)),
               labelOf(dst, r.tag)});
    }
    if (!dynSuccs.empty())
    {
        auto it = dynSuccs.find(m);
        if (it != dynSuccs.end())
            for (MemberID dst : it->second)
            {
                const EdgeKind ek = getKind(m) == SVFValue::FRet ? RetDir : CallDir;
                f(Edge{m, dst, ek, deriveCallSiteID(ek, getGroup(m), getGroup(dst)), nullptr});
            }
    }
    if (!mhpSuccs.empty())
    {
        auto it = mhpSuccs.find(m);
        if (it != mhpSuccs.end())
            for (const auto& [dst, l] : it->second)
                f(Edge{m, dst, MHPInd, 0, &mhpLabels[l]});
    }
    forEachRuleSucc(m, f);
}

template <typename F>
void SVFG::forEachIndSuccOn(MemberID m, NodeID o, F f) const
{
    for (u32_t i = succOffset[m]; i < succOffset[m + 1]; ++i)
    {
        const u32_t pos = succs[i];
        if (isRemoved(pos))
            continue;
        const u32_t tag = preds[pos].tag;
        if (static_cast<EdgeKind>(tag >> KindShift) < IntraInd)
            continue;
        const MemberID dst = dstOfRecord(pos);
        if (labelOf(dst, tag)->test(o))
            f(dst);
    }
    if (!mhpSuccs.empty())
    {
        auto it = mhpSuccs.find(m);
        if (it != mhpSuccs.end())
            for (const auto& [dst, l] : it->second)
                if (mhpLabels[l].test(o))
                    f(dst);
    }
    // Rule edges: the label is the intersection of both regions.
    const GNodeK k = getKind(m);
    if ((k != APIN && k != FPOUT) || !getMRPointsTo(m).test(o))
        return;
    const u32_t g = getGroup(m);
    const std::vector<Binding>& binds = (k == APIN) ? callBindings : retBindings;
    const GNodeK target = (k == APIN) ? FPIN : APOUT;
    for (auto it = std::lower_bound(binds.begin(), binds.end(), Binding(g, 0));
            it != binds.end() && it->first == g; ++it)
        for (MemberID d = groupBegin(it->second); d < groupEnd(it->second); ++d)
            if (getKind(d) == target && getMRPointsTo(d).test(o))
                f(d);
}

template <typename F>
u32_t SVFG::removeInEdges(MemberID dst, F shouldRemove)
{
    u32_t n = 0;
    for (u32_t pos = predOffset[dst]; pos < predOffset[dst + 1]; ++pos)
    {
        if (isRemoved(pos))
            continue;
        const PredRecord& r = preds[pos];
        const EdgeKind ek = static_cast<EdgeKind>(r.tag >> KindShift);
        if (!shouldRemove(Edge{r.src, dst, ek, deriveCallSiteID(ek, getGroup(r.src), getGroup(dst)),
                               labelOf(dst, r.tag)}))
            continue;
        if (removedRec.empty())
            removedRec.assign(preds.size(), false);
        removedRec[pos] = true;
        n++;
    }
    return n;
}

template <typename F>
void SVFG::forEachPred(MemberID m, F f) const
{
    for (u32_t pos = predOffset[m]; pos < predOffset[m + 1]; ++pos)
    {
        if (isRemoved(pos))
            continue;
        const PredRecord& r = preds[pos];
        const EdgeKind ek = static_cast<EdgeKind>(r.tag >> KindShift);
        f(Edge{r.src, m, ek, deriveCallSiteID(ek, getGroup(r.src), getGroup(m)),
               labelOf(m, r.tag)});
    }
    if (!dynPreds.empty())
    {
        auto it = dynPreds.find(m);
        if (it != dynPreds.end())
            for (MemberID src : it->second)
            {
                const EdgeKind ek = getKind(src) == SVFValue::FRet ? RetDir : CallDir;
                f(Edge{src, m, ek, deriveCallSiteID(ek, getGroup(src), getGroup(m)), nullptr});
            }
    }
    if (!mhpPreds.empty())
    {
        auto it = mhpPreds.find(m);
        if (it != mhpPreds.end())
            for (const auto& [src, l] : it->second)
                f(Edge{src, m, MHPInd, 0, &mhpLabels[l]});
    }
    forEachRulePred(m, f);
}

} // End namespace SVF

#endif /* INCLUDE_GRAPHS_SVFG_H_ */
