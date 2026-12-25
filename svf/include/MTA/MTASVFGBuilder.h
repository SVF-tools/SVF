//===- MTASVFGBuilder.h -- Thread-aware SVFG builder for FSAM -----------===//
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
 * MTASVFGBuilder.h
 *
 *      Author: Jiawei Yang
 */

#ifndef INCLUDE_MTA_MTASVFGBUILDER_H_
#define INCLUDE_MTA_MTASVFGBUILDER_H_

#include "MSSA/SVFGBuilder.h"
#include "MTA/MHP.h"
#include "MTA/LockAnalysis.h"
#include <utility>
#include <vector>

namespace SVF
{

/*!
 * SVFG builder for MTA: the memory SSA carries the FSAM fork/join side
 * effects (ThreadMRG). Join edges and thread interference (MHP) edges are
 * added by ThreadAwareVFG.
 */
class MTASVFGBuilder : public SVFGBuilder
{
public:
    MTASVFGBuilder() : SVFGBuilder() {}
    ~MTASVFGBuilder() override = default;

    /// A candidate thread-aware value-flow edge (source store, destination
    /// load/store), as SVFG member IDs.
    struct ThreadVFCandidate
    {
        ThreadVFCandidate(NodeID sourceNodeId, NodeID destinationNodeId)
            : sourceNodeId(sourceNodeId), destinationNodeId(destinationNodeId)
        {
        }

        bool operator<(const ThreadVFCandidate& other) const
        {
            return sourceNodeId < other.sourceNodeId ||
            (sourceNodeId == other.sourceNodeId &&
             destinationNodeId < other.destinationNodeId);
        }

        bool operator==(const ThreadVFCandidate& other) const
        {
            return sourceNodeId == other.sourceNodeId &&
            destinationNodeId == other.destinationNodeId;
        }

        NodeID sourceNodeId;
        NodeID destinationNodeId;
    };
    using ThreadVFCandidateList = std::vector<ThreadVFCandidate>;

protected:
    /// Inject a thread-aware MRGenerator so the MemSSA mod-ref carries the FSAM
    /// fork/join side effects (relocated here from core MemRegion).
    std::unique_ptr<MRGenerator> createMRGenerator(BVDataPTAImpl* pta, bool ptrOnlyMSSA) override;
};

} // End namespace SVF

#endif /* INCLUDE_MTA_MTASVFGBUILDER_H_ */
