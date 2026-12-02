//===- FileChecker.cpp -- Open/close detector -------------------------------//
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

#include "SABER/FileChecker.h"
#include "SABER/SaberCheckerAPI.h"
#include "Util/Options.h"
#include "Graphs/CallGraph.h"

using namespace SVF;
using namespace SVFUtil;

bool FileChecker::isSourceLikeFun(const FunObjVar* fun)
{
    return SaberCheckerAPI::getCheckerAPI()->isFOpen(fun);
}

bool FileChecker::isSinkLikeFun(const FunObjVar* fun)
{
    return SaberCheckerAPI::getCheckerAPI()->isFClose(fun);
}

void FileChecker::reportBug()
{
    if (!isAllPathReachable() && !isSomePathReachable())
    {
        GenericBug::EventStack eventStack = {SVFBugEvent(SVFBugEvent::SourceInst, getSrcCSID(getSource()))};
        report.addSaberBug(GenericBug::FILENEVERCLOSE, eventStack);
    }
    else if (!isAllPathReachable() && isSomePathReachable())
    {
        GenericBug::EventStack eventStack;
        evalFinalCond2Event(eventStack);
        eventStack.push_back(SVFBugEvent(SVFBugEvent::SourceInst, getSrcCSID(getSource())));
        report.addSaberBug(GenericBug::FILEPARTIALCLOSE, eventStack);
    }
}
