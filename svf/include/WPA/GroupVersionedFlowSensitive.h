//===- GroupVersionedFlowSensitive.h -- VFS on GroupSVFG ---------------------//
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
 * GroupVersionedFlowSensitive.h
 *
 * VersionedFlowSensitive (Barbar et al., CGO'21) run on a pointer-only
 * GroupSVFG. Versions are computed by meld labelling over the indirect edges
 * of the GroupSVFG; solving then follows direct edges only and propagates
 * object versions through the version reliance map. Locations are GroupSVFG
 * member IDs.
 *
 * Selected with "wpa -vfspta -fs-group-svfg".
 */

#ifndef INCLUDE_WPA_GROUPVERSIONEDFLOWSENSITIVE_H_
#define INCLUDE_WPA_GROUPVERSIONEDFLOWSENSITIVE_H_

#include "WPA/GroupFlowSensitive.h"

namespace SVF
{

class GroupVersionedFlowSensitive : public GroupFlowSensitive
{
public:
    typedef Map<NodeID, Version> ObjToVersionMap;
    typedef std::vector<ObjToVersionMap> LocVersionMap;

    /// If this version appears, there has been an error.
    static constexpr Version invalidVersion = 0;

    explicit GroupVersionedFlowSensitive(PAG* pag);

    void initialize() override;
    void finalize() override;

    const std::string PTAName() const override
    {
        return "GroupVersionedFlowSensitive";
    }

    /// Consumed / yielded version of o at l, or invalidVersion.
    Version getConsume(MemberID l, NodeID o) const;
    Version getYield(MemberID l, NodeID o) const;

protected:
    void processNode(MemberID m) override;
    bool processLoad(MemberID m) override;
    bool processStore(MemberID m) override;
    /// Indirect edges carry no points-to sets; versions are propagated
    /// through the reliance map instead.
    bool propAlongEdge(const GroupSVFG::Edge& edge) override;
    bool followInSCC(const GroupSVFG::Edge& edge) const override
    {
        return !isIndirect(edge.kind);
    }
    void initWorklist() override;
    void updateConnectedNodes(const std::vector<GroupSVFG::NewEdge>& edges) override;

private:
    static inline bool isIndirect(GroupSVFG::EdgeKind k)
    {
        return k >= GroupSVFG::IntraInd;
    }
    static inline VersionedVar atKey(NodeID o, Version v)
    {
        assert(v != invalidVersion && "using an invalid version");
        return std::make_pair(o, v);
    }
    bool isMR(MemberID m) const;
    inline bool isStore(MemberID m) const
    {
        return graph->getKind(m) == SVFValue::Store;
    }
    inline bool isLoad(MemberID m) const
    {
        return graph->getKind(m) == SVFValue::Load;
    }
    inline bool delta(MemberID m) const
    {
        return deltaMap[m];
    }
    inline bool deltaSource(MemberID m) const
    {
        return deltaSourceMap[m];
    }

    void buildDeltaMaps();
    void prelabel();
    void meldLabel();

    /// Per-thread scratch arrays over all members, reset only where touched.
    struct SCCScratch
    {
        std::vector<int> partOf, index, low;
        std::vector<bool> onStack;
        std::vector<MemberID> touched;
    };
    /// Tarjan over the indirect edges labelled with o, from the starting
    /// members; edges into delta and store members are recorded in the
    /// footprint but not followed. Fills s.partOf for the visited members
    /// (listed in s.touched). Returns the number of SCCs.
    u32_t detectSCCs(NodeID o, const std::vector<MemberID>& starts, SCCScratch& s,
                     std::vector<u64_t>& footprint) const;

    void propagateVersion(NodeID o, Version v);
    void propagateVersion(NodeID o, Version v, Version vp);

    Version getVersion(MemberID l, NodeID o, const LocVersionMap& lvm) const;
    void setConsume(MemberID l, NodeID o, Version v);
    void setYield(MemberID l, NodeID o, Version v);
    std::vector<Version>& getReliantVersions(NodeID o, Version v);
    NodeBS& getStmtReliance(NodeID o, Version v);

    LocVersionMap consume;
    LocVersionMap yield;
    Map<NodeID, Map<Version, std::vector<Version>>> versionReliance;
    Map<NodeID, Map<Version, NodeBS>> stmtReliance;
    /// o -> the object with the same footprint whose versions o shares.
    Map<NodeID, NodeID> equivalentObject;

    /// Version propagations queued on the worklist as IDs past the members
    /// (VersionedFlowSensitive's DummyVersionPropSVFGNode).
    std::vector<VersionedVar> propItems;
    Map<VersionedVar, u32_t> propItemOf;

    std::vector<MemberID> prelabeled;
    Set<NodeID> prelabeledObjects;
    std::vector<bool> deltaMap;
    std::vector<bool> deltaSourceMap;

    BVDataPTAImpl::VersionedPTDataTy* vPtD = nullptr;

    double prelabelTime = 0;
    double meldTime = 0;
    u32_t numPrelabeled = 0;
};

} // End namespace SVF

#endif /* INCLUDE_WPA_GROUPVERSIONEDFLOWSENSITIVE_H_ */
