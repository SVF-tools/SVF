//===- GroupVersionedFlowSensitive.cpp -- VFS on GroupSVFG -------------------//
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

#include "WPA/GroupVersionedFlowSensitive.h"
#include "Graphs/CallGraph.h"
#include "Util/CoreBitVector.h"
#include "Util/Options.h"
#include "WPA/Andersen.h"

#include <chrono>
#include <mutex>
#include <queue>
#include <thread>

using namespace SVF;
using namespace SVFUtil;

namespace
{
typedef CoreBitVector MeldVersion;

double secondsSince(std::chrono::steady_clock::time_point t)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}
} // namespace

GroupVersionedFlowSensitive::GroupVersionedFlowSensitive(PAG* pag)
    : GroupFlowSensitive(pag, PTATY::VFS_WPA)
{
}

void GroupVersionedFlowSensitive::initialize()
{
    assert(!Options::OPTSVFG() && "GroupVersionedFlowSensitive: -opt-svfg is not supported");
    GroupFlowSensitive::initialize();
    vPtD = getVersionedPTDataTy();

    const u32_t n = graph->getMemberNum();
    consume.resize(n);
    yield.resize(n);
    buildDeltaMaps();

    auto start = std::chrono::steady_clock::now();
    prelabel();
    prelabelTime = secondsSince(start);
    start = std::chrono::steady_clock::now();
    meldLabel();
    meldTime = secondsSince(start);
}

void GroupVersionedFlowSensitive::finalize()
{
    if (print_stat)
        SVFUtil::outs() << PTAName() << ": prelabelled " << numPrelabeled << ", prelabel "
                        << prelabelTime << " s, meld " << meldTime << " s, objects "
                        << prelabeledObjects.size() << "\n";
    GroupFlowSensitive::finalize();
}

bool GroupVersionedFlowSensitive::isMR(MemberID m) const
{
    switch (graph->getKind(m))
    {
    case SVFValue::FPIN:
    case SVFValue::FPOUT:
    case SVFValue::APIN:
    case SVFValue::APOUT:
    case SVFValue::MPhi:
    case SVFValue::MIntraPhi:
    case SVFValue::MInterPhi:
        return true;
    default:
        return false;
    }
}

/// VersionedFlowSensitive::buildDeltaMaps. Without SVFG optimisation the
/// function entry members are formal params and formal-ins, and the callsite
/// return members are actual returns and actual-outs.
void GroupVersionedFlowSensitive::buildDeltaMaps()
{
    const u32_t n = graph->getMemberNum();
    const ICFG* icfg = pag->getICFG();
    const u32_t noGroup = icfg->getTotalNodeNum();
    deltaMap.assign(n, false);
    Set<const CallICFGNode*> deltaCBNs;
    for (MemberID m = 0; m < n; ++m)
    {
        const SVFValue::GNodeK k = graph->getKind(m);
        assert(k != SVFValue::TInterPhi && k != SVFValue::MInterPhi && "unexpected inter-procedural phi");
        if (k != SVFValue::FParm && k != SVFValue::FPIN && k != SVFValue::ARet && k != SVFValue::APOUT)
            continue;
        const u32_t g = graph->getGroup(m);
        assert(g < noGroup && "parameter member without an ICFG node");
        const ICFGNode* node = icfg->getICFGNode(g);
        if (k == SVFValue::FParm || k == SVFValue::FPIN)
        {
            CallGraphEdge::CallInstSet callsites;
            // The pre-analysis call graph over-approximates the callsites.
            ander->getCallGraph()->getIndCallSitesInvokingCallee(node->getFun(), callsites);
            deltaMap[m] = !callsites.empty();
            deltaCBNs.insert(callsites.begin(), callsites.end());
        }
        else
        {
            const CallICFGNode* cbn = SVFUtil::cast<RetICFGNode>(node)->getCallICFGNode();
            deltaMap[m] = cbn->isIndirectCall();
            if (deltaMap[m])
                deltaCBNs.insert(cbn);
        }
    }

    deltaSourceMap.assign(n, false);
    for (MemberID m = 0; m < n; ++m)
    {
        const u32_t g = graph->getGroup(m);
        if (g < noGroup)
            if (const CallICFGNode* cbn = SVFUtil::dyn_cast<CallICFGNode>(icfg->getICFGNode(g)))
                if (deltaCBNs.count(cbn))
                    deltaSourceMap[m] = true;
        // Over-approximation, as in VersionedFlowSensitive.
        if (graph->getKind(m) == SVFValue::FPOUT)
            deltaSourceMap[m] = true;
    }
}

/// Stores yield a new version of what their pointer may point to; delta
/// members consume a new version of what their region holds.
void GroupVersionedFlowSensitive::prelabel()
{
    for (MemberID m = 0; m < graph->getMemberNum(); ++m)
    {
        if (isStore(m))
        {
            const PointsTo& pts = ander->getPts(graph->getStmt(m)->getDstID());
            for (NodeID o : pts)
                prelabeledObjects.insert(o);
            prelabeled.push_back(m);
            if (!pts.empty())
                ++numPrelabeled;
        }
        else if (delta(m) && isMR(m))
        {
            const NodeBS& pts = graph->getMRPointsTo(m);
            for (NodeID o : pts)
                prelabeledObjects.insert(o);
            prelabeled.push_back(m);
            if (!pts.empty())
                ++numPrelabeled;
        }
    }
}

u32_t GroupVersionedFlowSensitive::detectSCCs(NodeID o, const std::vector<MemberID>& starts,
        SCCScratch& s, std::vector<u64_t>& footprint) const
{
    const u32_t n = graph->getMemberNum();
    if (s.partOf.size() != n)
    {
        s.partOf.assign(n, -1);
        s.index.assign(n, -1);
        s.low.assign(n, -1);
        s.onStack.assign(n, false);
    }
    for (MemberID m : s.touched)
        s.partOf[m] = s.index[m] = s.low[m] = -1;
    s.touched.clear();
    footprint.clear();

    std::vector<int>& partOf = s.partOf;
    std::vector<int>& index = s.index;
    std::vector<int>& low = s.low;
    std::vector<bool>& onStack = s.onStack;
    std::vector<MemberID> stack;
    struct Frame
    {
        MemberID v;
        std::vector<MemberID> succs;
        u32_t next;
    };
    std::vector<Frame> frames;
    int counter = 0;
    int currentSCC = 0;

    auto open = [&](MemberID v)
    {
        index[v] = low[v] = counter++;
        s.touched.push_back(v);
        stack.push_back(v);
        onStack[v] = true;
        std::vector<MemberID> succs;
        graph->forEachIndSuccOn(v, o, [&](MemberID w)
        {
            // Edges into delta and store members still propagate o.
            footprint.push_back((u64_t(v) << 32) | w);
            // Delta members are prelabelled and stores yield a new version,
            // so neither joins another member's SCC.
            if (!delta(w) && !isStore(w))
                succs.push_back(w);
        });
        frames.push_back(Frame{v, std::move(succs), 0});
    };

    for (MemberID root : starts)
    {
        if (index[root] != -1)
            continue;
        open(root);
        while (!frames.empty())
        {
            Frame& f = frames.back();
            if (f.next < f.succs.size())
            {
                const MemberID v = f.v;
                const MemberID w = f.succs[f.next++];
                if (index[w] == -1)
                    open(w);
                else if (onStack[w])
                    low[v] = std::min(low[v], index[w]);
                continue;
            }
            const MemberID v = f.v;
            frames.pop_back();
            if (!frames.empty())
            {
                const MemberID parent = frames.back().v;
                low[parent] = std::min(low[parent], low[v]);
            }
            if (low[v] != index[v])
                continue;
            MemberID w;
            do
            {
                w = stack.back();
                stack.pop_back();
                onStack[w] = false;
                partOf[w] = currentSCC;
            }
            while (w != v);
            ++currentSCC;
        }
    }

    // Footprints with the same edges compare and hash equal.
    std::sort(footprint.begin(), footprint.end());
    return currentSCC;
}

/// VersionedFlowSensitive::meldLabel.
void GroupVersionedFlowSensitive::meldLabel()
{
    assert(Options::VersioningThreads() > 0 && "number of versioning threads must be > 0");
    const u32_t n = graph->getMemberNum();

    std::vector<bool> isPrelabeled(n, false);
    // Andersen's points-to set of a store's pointer, or null for MR members.
    std::vector<std::pair<MemberID, const PointsTo*>> prelabeledNodes;
    for (MemberID m : prelabeled)
    {
        isPrelabeled[m] = true;
        prelabeledNodes.emplace_back(m, isStore(m) ? &ander->getPts(graph->getStmt(m)->getDstID()) : nullptr);
    }

    // Members which need versions while solving.
    std::vector<bool> needVersion(n, false);
    for (MemberID m = 0; m < n; ++m)
        needVersion[m] = delta(m) || deltaSource(m) || isStore(m) || isLoad(m);
    // Striped locks on the members' version maps.
    constexpr u32_t numLocks = 1024;
    std::unique_ptr<std::mutex[]> versionMutexes(new std::mutex[numLocks]);

    Map<std::vector<u64_t>, NodeID> footprintOwner;
    std::queue<NodeID> objectQueue;
    for (NodeID o : prelabeledObjects)
    {
        // Touch the maps so the workers do not insert into them concurrently.
        versionReliance[o];
        stmtReliance[o];
        objectQueue.push(o);
    }
    std::mutex objectQueueMutex, footprintOwnerMutex;

    auto worker = [&]()
    {
        SCCScratch scratch;
        const std::vector<int>& partOf = scratch.partOf;
        std::vector<u64_t> footprint;
        while (true)
        {
            NodeID o;
            {
                std::lock_guard<std::mutex> guard(objectQueueMutex);
                if (objectQueue.empty())
                    return;
                o = objectQueue.front();
                objectQueue.pop();
            }

            // 1. SCCs of the overlay of o, from the members prelabelled for o.
            std::vector<MemberID> starts;
            for (const auto& [m, pts] : prelabeledNodes)
                if (pts ? pts->test(o) : graph->getMRPointsTo(m).test(o))
                    starts.push_back(m);
            const u32_t numSCCs = detectSCCs(o, starts, scratch, footprint);

            // 2. Objects with the same footprint share versions.
            {
                std::lock_guard<std::mutex> guard(footprintOwnerMutex);
                auto owner = footprintOwner.find(footprint);
                if (owner == footprintOwner.end())
                {
                    equivalentObject[o] = o;
                    footprintOwner[footprint] = o;
                }
                else
                {
                    equivalentObject[o] = owner->second;
                    versionReliance.at(o) = versionReliance.at(owner->second);
                    stmtReliance.at(o) = stmtReliance.at(owner->second);
                    continue;
                }
            }

            // 3. Initial meld versions of the prelabelled SCCs, and the
            //    reachable members in topological order.
            std::vector<MeldVersion> sccToMeldVersion(numSCCs);
            Map<MemberID, MeldVersion> storesYieldedMeldVersion;
            Set<MemberID> reachable(starts.begin(), starts.end());
            for (u64_t e : footprint)
            {
                reachable.insert(static_cast<MemberID>(e >> 32));
                reachable.insert(static_cast<MemberID>(e));
            }
            std::vector<MemberID> todo;
            unsigned bit = 0;
            for (MemberID m : reachable)
            {
                if (isPrelabeled[m])
                {
                    if (isStore(m))
                        storesYieldedMeldVersion[m].set(bit);
                    else
                        sccToMeldVersion[partOf[m]].set(bit);
                    ++bit;
                }
                todo.push_back(m);
            }
            std::sort(todo.begin(), todo.end(), [&](MemberID a, MemberID b)
            {
                return partOf[a] > partOf[b];
            });

            // 4. Meld along the edges labelled with o, and record which SCCs
            //    rely on which.
            std::vector<Set<int>> sccReliance(numSCCs);
            std::vector<int> storeSCC(numSCCs, -1);
            for (MemberID m : todo)
            {
                const bool mIsStore = isStore(m);
                const int mSCC = partOf[m];
                if (mIsStore)
                    storeSCC[mSCC] = m;
                const MeldVersion& mv = mIsStore ? storesYieldedMeldVersion[m] : sccToMeldVersion[mSCC];
                graph->forEachIndSuccOn(m, o, [&](MemberID d)
                {
                    const int dSCC = partOf[d];
                    sccReliance[mSCC].insert(dSCC);
                    // Delta members keep their prelabel. A store's self loop
                    // propagates its yield into its consume.
                    if (!delta(d) && (mSCC != dSCC || mIsStore))
                        sccToMeldVersion[dSCC] |= mv;
                });
            }

            // 5. Meld versions to versions.
            Map<MeldVersion, Version> mvv;
            std::vector<Version> sccToVersion(numSCCs, invalidVersion);
            Version cur = 0;
            for (u32_t scc = 0; scc < numSCCs; ++scc)
            {
                auto it = mvv.find(sccToMeldVersion[scc]);
                sccToVersion[scc] = it == mvv.end() ? mvv[sccToMeldVersion[scc]] = ++cur : it->second;
            }
            std::vector<MeldVersion>().swap(sccToMeldVersion);
            Map<MemberID, Version> storesYieldedVersion;
            for (const auto& [m, mv] : storesYieldedMeldVersion)
            {
                auto it = mvv.find(mv);
                storesYieldedVersion[m] = it == mvv.end() ? mvv[mv] = ++cur : it->second;
            }

            // 6. Version reliance from SCC reliance.
            Map<Version, std::vector<Version>>& osVersionReliance = versionReliance.at(o);
            for (u32_t scc = 0; scc < numSCCs; ++scc)
            {
                if (sccReliance[scc].empty())
                    continue;
                const Version v = storeSCC[scc] != -1 ? storesYieldedVersion[storeSCC[scc]] : sccToVersion[scc];
                std::vector<Version>& reliant = osVersionReliance[v];
                for (int r : sccReliance[scc])
                    if (sccToVersion[r] != v)
                        reliant.push_back(sccToVersion[r]);
            }

            // 7. Versions of the members which need them, and statement reliance.
            Map<Version, NodeBS>& osStmtReliance = stmtReliance.at(o);
            // The members with an SCC are exactly the visited ones.
            for (MemberID m : scratch.touched)
            {
                if (!needVersion[m])
                    continue;
                const int scc = partOf[m];
                std::lock_guard<std::mutex> guard(versionMutexes[m % numLocks]);
                const Version c = sccToVersion[scc];
                if (c != invalidVersion)
                {
                    setConsume(m, o, c);
                    if (isStore(m) || isLoad(m))
                        osStmtReliance[c].set(m);
                }
                if (isStore(m))
                {
                    auto y = storesYieldedVersion.find(m);
                    if (y != storesYieldedVersion.end())
                        setYield(m, o, y->second);
                }
            }
        }
    };

    std::vector<std::thread> workers;
    for (u32_t i = 0; i < Options::VersioningThreads(); ++i)
        workers.emplace_back(worker);
    for (std::thread& w : workers)
        w.join();
}

Version GroupVersionedFlowSensitive::getVersion(MemberID l, NodeID o, const LocVersionMap& lvm) const
{
    auto canon = equivalentObject.find(o);
    const NodeID op = canon == equivalentObject.end() ? o : canon->second;
    const ObjToVersionMap& ovm = lvm[l];
    auto it = ovm.find(op);
    return it == ovm.end() ? invalidVersion : it->second;
}

Version GroupVersionedFlowSensitive::getConsume(MemberID l, NodeID o) const
{
    return getVersion(l, o, consume);
}

Version GroupVersionedFlowSensitive::getYield(MemberID l, NodeID o) const
{
    // Non-store: consume == yield.
    return getVersion(l, o, isStore(l) ? yield : consume);
}

void GroupVersionedFlowSensitive::setConsume(MemberID l, NodeID o, Version v)
{
    consume[l][o] = v;
}

void GroupVersionedFlowSensitive::setYield(MemberID l, NodeID o, Version v)
{
    (isStore(l) ? yield : consume)[l][o] = v;
}

std::vector<Version>& GroupVersionedFlowSensitive::getReliantVersions(NodeID o, Version v)
{
    return versionReliance[o][v];
}

NodeBS& GroupVersionedFlowSensitive::getStmtReliance(NodeID o, Version v)
{
    return stmtReliance[o][v];
}

void GroupVersionedFlowSensitive::propagateVersion(NodeID o, Version v)
{
    for (Version r : getReliantVersions(o, v))
        propagateVersion(o, v, r);
}

void GroupVersionedFlowSensitive::propagateVersion(NodeID o, Version v, Version vp)
{
    const VersionedVar dstVar = atKey(o, vp);
    if (!vPtD->unionPts(dstVar, atKey(o, v)))
        return;
    // o:vp changed: queue its own propagation, and the statements using it.
    auto it = propItemOf.find(dstVar);
    u32_t item;
    if (it == propItemOf.end())
    {
        item = propItems.size();
        propItems.push_back(dstVar);
        propItemOf[dstVar] = item;
    }
    else
        item = it->second;
    worklist.push(graph->getMemberNum() + item);
    for (NodeID s : getStmtReliance(o, vp))
        worklist.push(s);
}

void GroupVersionedFlowSensitive::initWorklist()
{
    GroupFlowSensitive::initWorklist();
    // The propagation nodes have no edges and the highest IDs.
    for (u32_t i = 0; i < propItems.size(); ++i)
        worklist.push(graph->getMemberNum() + i);
}

void GroupVersionedFlowSensitive::processNode(MemberID m)
{
    if (m >= graph->getMemberNum())
    {
        const VersionedVar& vv = propItems[m - graph->getMemberNum()];
        propagateVersion(vv.first, vv.second);
        return;
    }
    numOfProcessed++;
    if (processMember(m))
        propagate(m);
}

bool GroupVersionedFlowSensitive::propAlongEdge(const GroupSVFG::Edge& edge)
{
    if (isIndirect(edge.kind))
        return false;
    return GroupFlowSensitive::propAlongEdge(edge);
}

bool GroupVersionedFlowSensitive::processLoad(MemberID l)
{
    const LoadStmt* load = SVFUtil::cast<LoadStmt>(graph->getStmt(l));
    if (!load->getLHSVar()->isPointer())
        return false;
    const NodeID p = graph->getStmt(l)->getDstID();
    bool changed = false;
    for (NodeID o : getPts(graph->getStmt(l)->getSrcID()))
    {
        if (pag->isConstantObj(o))
            continue;
        const Version c = getConsume(l, o);
        if (c != invalidVersion && vPtD->unionPts(p, atKey(o, c)))
            changed = true;
        if (isFieldInsensitive(o))
            for (NodeID of : getAllFieldsObjVars(o))
            {
                const Version fc = getConsume(l, of);
                if (fc != invalidVersion && vPtD->unionPts(p, atKey(of, fc)))
                    changed = true;
            }
    }
    return changed;
}

bool GroupVersionedFlowSensitive::processStore(MemberID l)
{
    const StoreStmt* store = SVFUtil::cast<StoreStmt>(graph->getStmt(l));
    const PointsTo& ppt = getPts(graph->getStmt(l)->getDstID());
    if (ppt.empty())
        return false;
    const NodeID q = graph->getStmt(l)->getSrcID();

    bool changed = false;
    NodeBS changedObjects;
    if (!getPts(q).empty() && store->getRHSVar()->isPointer())
    {
        for (NodeID o : ppt)
        {
            if (pag->isConstantObj(o))
                continue;
            const Version y = getYield(l, o);
            if (y != invalidVersion && vPtD->unionPts(atKey(o, y), q))
            {
                changed = true;
                changedObjects.set(o);
            }
        }
    }

    NodeID singleton = 0;
    const bool isSU = isStrongUpdate(l, singleton);
    if (isSU)
        hasSU.set(l);
    else
        hasSU.reset(l);

    // pts(o:y) |= pts(o:c), except for a strongly updated o.
    for (const auto& [o, c] : consume[l])
    {
        if (isSU && o == singleton)
            continue;
        const Version y = getYield(l, o);
        if (y != invalidVersion && vPtD->unionPts(atKey(o, y), atKey(o, c)))
        {
            changed = true;
            changedObjects.set(o);
        }
    }

    for (NodeID o : changedObjects)
    {
        const Version y = getYield(l, o);
        propagateVersion(o, y);
        for (NodeID s : getStmtReliance(o, y))
            worklist.push(s);
    }
    return changed;
}

/// VersionedFlowSensitive::updateConnectedNodes
void GroupVersionedFlowSensitive::updateConnectedNodes(const std::vector<GroupSVFG::NewEdge>& edges)
{
    for (const GroupSVFG::NewEdge& e : edges)
    {
        const SVFValue::GNodeK dstKind = graph->getKind(e.dst);
        if (dstKind == SVFValue::TIntraPhi || dstKind == SVFValue::TInterPhi ||
                dstKind == SVFValue::FParm || dstKind == SVFValue::ARet)
        {
            worklist.push(e.dst);
            continue;
        }
        assert((dstKind == SVFValue::FPIN || dstKind == SVFValue::APOUT) && "unexpected new edge");
        assert(delta(e.dst) && "new edges should be to delta members");
        assert(deltaSource(e.src) && "new indirect edges should be from delta-source members");
        for (NodeID o : e.label)
        {
            const Version srcY = getYield(e.src, o);
            if (srcY == invalidVersion)
                continue;
            const Version dstC = getConsume(e.dst, o);
            if (dstC == invalidVersion)
                continue;
            std::vector<Version>& reliant = getReliantVersions(o, srcY);
            if (std::find(reliant.begin(), reliant.end(), dstC) == reliant.end())
            {
                reliant.push_back(dstC);
                propagateVersion(o, srcY, dstC);
            }
        }
    }
}
