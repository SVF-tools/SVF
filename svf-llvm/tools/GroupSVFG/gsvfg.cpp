//===- gsvfg.cpp -- Compare SVFG and GroupSVFG memory ------------------------//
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
 * Memory comparison of the full SVFG and the GroupSVFG.
 *
 *   -gsvfg-mode=old   build memory SSA and the SVFG (SVFGBuilder), then
 *                     convert the SVFG to a GroupSVFG
 *   -gsvfg-mode=new   build memory SSA, build the GroupSVFG directly from it,
 *                     and release the memory SSA; no SVFG is created
 *   -gsvfg-mode=check build memory SSA and the GroupSVFG from it, then build
 *                     the SVFG on the same memory SSA and compare them
 *
 * Heap numbers are bytes in use reported by the allocator; peak numbers are
 * the growth of the maximum resident set size over the analysis before
 * memory SSA is built.
 */

#include "Graphs/GroupSVFG.h"
#include "MSSA/SVFGBuilder.h"
#include "SVF-LLVM/LLVMUtil.h"
#include "SVF-LLVM/PAGBuilder.h"
#include "Util/CommandLine.h"
#include "Util/Options.h"
#include "WPA/Andersen.h"
#include "WPA/FlowSensitive.h"
#include "WPA/GroupFlowSensitive.h"
#include "WPA/GroupVersionedFlowSensitive.h"
#include "WPA/VersionedFlowSensitive.h"

#include <chrono>
#include <sys/resource.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#elif defined(__GLIBC__)
#include <malloc.h>
#endif

using namespace SVF;

static const Option<std::string> Mode("gsvfg-mode", "old, new, check, fs or vfs", "new");
static const Option<bool> Validate("gsvfg-validate",
                                   "In old mode, compare the converted GroupSVFG with the SVFG", false);
static const Option<bool> FSFirst("gsvfg-fs-first",
                                  "In fs mode, solve FlowSensitive before GroupFlowSensitive", false);
static const Option<bool> PtrOnly("gsvfg-ptr-only", "Build the pointer-only graph", false);
static const Option<bool> IndCall("gsvfg-ind-call",
                                  "Connect indirect calls resolved by Andersen's analysis "
                                  "(SVFG::updateCallGraph / GroupSVFG::connectCallerAndCallee)", false);

/// Connect every indirect call edge of the pre-analysis, as VFG::updateCallGraph.
static u32_t connectIndirectCalls(GroupSVFG& group, PointerAnalysis* pta)
{
    std::vector<GroupSVFG::NewEdge> edges;
    for (const auto& [cs, funs] : pta->getIndCallMap())
        for (const FunObjVar* fun : funs)
            group.connectCallerAndCallee(cs, fun, edges);
    return edges.size();
}

static size_t heapInUse()
{
#if defined(__APPLE__)
    malloc_statistics_t st;
    malloc_zone_statistics(nullptr, &st);
    return st.size_in_use;
#elif defined(__GLIBC__)
    struct mallinfo2 mi = mallinfo2();
    return mi.uordblks + mi.hblkhd;
#else
    return 0;
#endif
}

/// Maximum resident set size so far, in bytes.
static long long peakRSS()
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
#if defined(__APPLE__)
    return ru.ru_maxrss;
#else
    return ru.ru_maxrss * 1024LL;
#endif
}

static double mib(long long bytes)
{
    return bytes / 1048576.0;
}

/// SVFGBuilder that uses an already built memory SSA.
class ReuseMSSABuilder : public SVFGBuilder
{
public:
    std::unique_ptr<MemSSA> prebuilt;
    std::unique_ptr<MemSSA> buildMSSA(BVDataPTAImpl*, bool) override
    {
        return std::move(prebuilt);
    }
};

int main(int argc, char** argv)
{
    auto modules = OptionBase::parseOptions(argc, argv, "GroupSVFG memory comparison",
                                            "[options] <input-bitcode...>");
    LLVMModuleSet::buildSVFModule(modules);
    PAGBuilder builder;
    PAG* pag = builder.build();
    Andersen* ander = AndersenWaveDiff::createAndersenWaveDiff(pag);

    auto now = [] { return std::chrono::steady_clock::now(); };
    auto secs = [](auto a, auto b)
    {
        return std::chrono::duration<double>(b - a).count();
    };
    auto& out = SVFUtil::outs();
    out << "ICFG nodes " << pag->getICFG()->getTotalNodeNum() << "\n";

    const long long rss0 = peakRSS();
    const size_t h0 = heapInUse();
    auto t0 = now();
    int rc = 0;

    if (Mode() == "fs" || Mode() == "vfs")
    {
        const bool vfs = Mode() == "vfs";
        // Run FlowSensitive (SVFG) and GroupFlowSensitive on the same PAG and
        // compare the points-to sets of all top-level variables.
        auto ta = now();
        const long long r0 = peakRSS();
        // finalize() normalises points-to sets and removes redundant GepObjVars
        // from the PAG, which the other analysis (and the shared Andersen's
        // result) may still refer to. Build both graphs first, then solve both,
        // and compare before finalizing.
        GroupFlowSensitive* gfs = vfs ? new GroupVersionedFlowSensitive(pag) : new GroupFlowSensitive(pag);
        FlowSensitive* fs = vfs ? new VersionedFlowSensitive(pag) : new FlowSensitive(pag);
        gfs->initialize();
        fs->initialize();
        if (FSFirst())
            fs->solveConstraints();
        gfs->solveConstraints();
        auto tb = now();
        const long long r1 = peakRSS();
        if (!FSFirst())
            fs->solveConstraints();
        auto tc = now();
        const long long r2 = peakRSS();
        u32_t vars = 0, diff = 0, nonEmpty = 0;
        for (const auto& it : *pag)
        {
            if (!SVFUtil::isa<ValVar>(it.second))
                continue;
            vars++;
            // As BVDataPTAImpl::normalizePointsTo: a field of a base object
            // that became field-insensitive stands for the base object. Which
            // such fields exist depends on which analysis collapsed the base
            // first, as both share the PAG.
            auto normalize = [&](const PointsTo& pts)
            {
                PointsTo res;
                for (NodeID o : pts)
                {
                    const BaseObjVar* base = pag->getBaseObject(o);
                    res.set(SVFUtil::isa<GepObjVar>(pag->getSVFVar(o)) && base->isFieldInsensitive()
                            ? base->getId() : o);
                }
                return res;
            };
            const PointsTo a = normalize(fs->getPts(it.first));
            const PointsTo b = normalize(gfs->getPts(it.first));
            if (!a.empty())
                nonEmpty++;
            if (a != b)
            {
                if (diff < 10)
                {
                    out << "pts differ for var " << it.first << ": fs " << a.count()
                        << " objs, group " << b.count() << " objs; only fs:";
                    for (NodeID o : a)
                        if (!b.test(o))
                            out << " " << o;
                    out << "; only group:";
                    for (NodeID o : b)
                        if (!a.test(o))
                            out << " " << o << (pag->getBaseObject(o)->isFieldInsensitive() ? "(FI base)" : "")
                                << (SVFUtil::isa<GepObjVar>(pag->getSVFVar(o)) ? "(gep)" : "");
                    out << "\n";
                }
                diff++;
            }
        }
        out << "FS compare: " << vars << " top-level vars (" << nonEmpty << " non-empty), "
            << diff << " differ\n"
            << "Time: build both + " << gfs->PTAName() << " solve " << secs(ta, tb) << " s, " << fs->PTAName() << " solve " << secs(tb, tc) << " s\n"
            << "Peak: after " << gfs->PTAName() << " +" << mib(r1 - r0) << " MiB, after " << fs->PTAName() << " +"
            << mib(r2 - r0) << " MiB\n";
        rc = diff ? 1 : 0;
        delete gfs;
        delete fs;
    }
    else if (Mode() == "old")
    {
        SVFGBuilder* svfgBuilder = new SVFGBuilder();
        SVFG* svfg = PtrOnly() ? svfgBuilder->buildPTROnlySVFG(ander)
                     : svfgBuilder->buildFullSVFG(ander);
        auto t1 = now();
        const size_t h1 = heapInUse();
        const long long rss1 = peakRSS();
        GroupSVFG* group = new GroupSVFG(*svfg);
        auto t2 = now();
        const size_t h2 = heapInUse();
        u32_t edges = 0;
        for (const auto& it : *svfg)
            edges += it.second->getOutEdges().size();
        out << "SVFG nodes " << svfg->getTotalNodeNum() << ", SVFG edges " << edges << "\n";
        group->printStats();
        if (Validate() && group->validate(*svfg))
            rc = 1;
        const size_t h3 = heapInUse();
        svfg->clearMSSA();
        const size_t h4 = heapInUse();
        delete svfgBuilder;
        const size_t h5 = heapInUse();
        out << "Time: MSSA+SVFG build " << secs(t0, t1) << " s, conversion " << secs(t1, t2) << " s\n"
            << "Heap: MSSA+SVFG build " << mib((long long)h1 - h0) << " MiB\n"
            << "Heap: MemSSA " << mib((long long)h3 - h4) << " MiB\n"
            << "Heap: SVFG graph " << mib((long long)h4 - h5) << " MiB\n"
            << "Heap: GroupSVFG " << mib((long long)h2 - h1) << " MiB (self-count "
            << mib(group->memoryBytes()) << " MiB + id map " << mib(group->idMapBytes()) << " MiB)\n"
            << "Peak: MSSA+SVFG build +" << mib(rss1 - rss0) << " MiB, overall +"
            << mib(peakRSS() - rss0) << " MiB\n";
        delete group;
    }
    else
    {
        SVFGBuilder mssaBuilder;
        std::unique_ptr<MemSSA> mssa = mssaBuilder.buildMSSA(ander, PtrOnly());
        auto t1 = now();
        const size_t h1 = heapInUse();
        const long long rss1 = peakRSS();
        GroupSVFG* group = new GroupSVFG(*mssa, PtrOnly());
        auto t2 = now();
        const size_t h2 = heapInUse();
        const long long rss2 = peakRSS();
        group->printStats();
        if (Mode() == "check")
        {
            ReuseMSSABuilder svfgBuilder;
            svfgBuilder.prebuilt = std::move(mssa);
            SVFG* svfg = PtrOnly() ? svfgBuilder.buildPTROnlySVFG(ander)
                         : svfgBuilder.buildFullSVFG(ander);
            if (IndCall())
            {
                svfg->updateCallGraph(ander);
                out << "Connected indirect calls: " << connectIndirectCalls(*group, ander)
                    << " new GroupSVFG edges\n";
            }
            u32_t edges = 0;
            for (const auto& it : *svfg)
                edges += it.second->getOutEdges().size();
            out << "SVFG nodes " << svfg->getTotalNodeNum() << ", SVFG edges " << edges << "\n";
            if (group->validate(*svfg))
                rc = 1;
        }
        else
        {
            mssa.reset();
            const size_t h3 = heapInUse();
            out << "Time: MSSA build " << secs(t0, t1) << " s, GroupSVFG build "
                << secs(t1, t2) << " s\n"
                << "Heap: MemSSA " << mib((long long)h1 - h0) << " MiB\n"
                << "Heap: GroupSVFG " << mib((long long)h2 - h1) << " MiB (self-count "
                << mib(group->memoryBytes()) << " MiB), after releasing MemSSA "
                << mib((long long)h3 - h0) << " MiB\n"
                << "Peak: MSSA build +" << mib(rss1 - rss0) << " MiB, GroupSVFG build +"
                << mib(rss2 - rss0) << " MiB\n";
        }
        delete group;
    }
    LLVMModuleSet::releaseLLVMModuleSet();
    return rc;
}
