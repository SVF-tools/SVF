//===- saber.cpp -- Source-sink bug checker------------------------------------//
//
//                     SVF: Static Value-Flow Analysis
//
// Copyright (C) <2013-2017>  <Yulei Sui>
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
//===-----------------------------------------------------------------------===//

/*
 // Saber: Software Bug Check.
 //
 // Author: Yulei Sui,
 */

#include "SVF-LLVM/LLVMUtil.h"
#include "SVF-LLVM/PAGBuilder.h"
#include "SABER/LeakChecker.h"
#include "SABER/FileChecker.h"
#include "SABER/DoubleFreeChecker.h"
#include "SABER/GroupSaber.h"
#include "Util/CommandLine.h"
#include "Util/Options.h"
#include "Util/Z3Expr.h"


#include <algorithm>
#include <fstream>

using namespace llvm;
using namespace SVF;

static const Option<std::string> DumpBugs(
    "saber-dump-bugs", "Write the reported bugs to this file, one sorted line per bug", "");

/// One line per bug (type, then each event's description and location, the
/// events sorted), sorted, so that reports can be compared across runs and
/// graphs: the order of branch events follows condition variable numbering.
static void dumpBugs(const SVFBugReport& report)
{
    if (DumpBugs().empty())
        return;
    std::vector<std::string> lines;
    for (const GenericBug* bug : report.getBugSet())
    {
        std::vector<std::string> events;
        for (const SVFBugEvent& e : bug->getEventStack())
        {
            std::string loc = e.getEventLoc();
            // Without debug information the location is empty: name the event's
            // ICFG node and function instead.
            if (loc.empty() || loc == "CallICFGNode: ")
                loc += "[" + e.getFuncName() + "]";
            events.push_back(e.getEventDescription() + " @ " + loc);
        }
        std::sort(events.begin(), events.end());
        std::string line = GenericBug::BugType2Str.at(bug->getBugType());
        for (const std::string& e : events)
            line += " | " + e;
        lines.push_back(line);
    }
    std::sort(lines.begin(), lines.end());
    std::ofstream out(DumpBugs());
    for (const std::string& l : lines)
        out << l << "\n";
}

int main(int argc, char ** argv)
{

    std::vector<std::string> moduleNameVec;
    moduleNameVec = OptionBase::parseOptions(
                        argc, argv, "Source-Sink Bug Detector", "[options] <input-bitcode...>"
                    );

    LLVMModuleSet::buildSVFModule(moduleNameVec);
    PAGBuilder builder;
    PAG* pag = builder.build();


    if (Options::SaberGroupSVFG())
    {
        std::unique_ptr<GroupSrcSnkDDA> gsaber;
        if (Options::MemoryLeakCheck())
            gsaber = std::make_unique<GroupLeakChecker>();
        else if (Options::FileCheck())
            gsaber = std::make_unique<GroupFileChecker>();
        else if (Options::DFreeCheck())
            gsaber = std::make_unique<GroupDoubleFreeChecker>();
        else
            gsaber = std::make_unique<GroupLeakChecker>();
        gsaber->runOnModule(pag);
        dumpBugs(gsaber->getBugReport());
        LLVMModuleSet::releaseLLVMModuleSet();
        return 0;
    }

    std::unique_ptr<LeakChecker> saber;

    if(Options::MemoryLeakCheck())
        saber = std::make_unique<LeakChecker>();
    else if(Options::FileCheck())
        saber = std::make_unique<FileChecker>();
    else if(Options::DFreeCheck())
        saber = std::make_unique<DoubleFreeChecker>();
    else
        saber = std::make_unique<LeakChecker>();  // if no checker is specified, we use leak checker as the default one.

    saber->runOnModule(pag);
    dumpBugs(saber->getBugReport());
    LLVMModuleSet::releaseLLVMModuleSet();


    return 0;

}

