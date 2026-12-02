//===- DoubleFreeChecker.cpp -- Double free detector ------------------------//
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

#include "SABER/DoubleFreeChecker.h"
#include "SABER/SaberCheckerAPI.h"
#include "Util/Options.h"
#include "Graphs/CallGraph.h"

using namespace SVF;
using namespace SVFUtil;

void DoubleFreeChecker::reportBug()
{
    if (!isSatisfiableForPairs())
    {
        GenericBug::EventStack eventStack;
        evalFinalCond2Event(eventStack);
        eventStack.push_back(SVFBugEvent(SVFBugEvent::SourceInst, getSrcCSID(getSource())));
        report.addSaberBug(GenericBug::DOUBLEFREE, eventStack);
    }
    if (Options::ValidateTests())
        testsValidation();
}

void DoubleFreeChecker::testsValidation()
{
    const FunObjVar* fun = getSrcCSID(getSource())->getCalledFunction();
    if (fun == nullptr)
        return;
    validateSuccessTests(fun);
    validateExpectedFailureTests(fun);
}

void DoubleFreeChecker::validateSuccessTests(const FunObjVar* fun)
{
    const NodeID src = getSource();
    const CallICFGNode* cs = getSrcCSID(src);
    bool success = false;
    const std::string& name = fun->getName();
    if (name == "SAFEMALLOC")
        success = isSatisfiableForPairs();
    else if (name == "DOUBLEFREEMALLOC")
        success = !isSatisfiableForPairs();
    else if (name == "DOUBLEFREEMALLOCFN" || name == "SAFEMALLOCFP")
        return;
    else
    {
        writeWrnMsg("\t can not validate, check function not found, please put it at the right place!!");
        return;
    }

    const std::string funName = getFun(src)->getName();
    if (success)
    {
        if (!cs->hasLLVMValue())
        {
            outs() << sucMsg("\t SUCCESS :") << funName << "\n";
            return;
        }
        outs() << sucMsg("\t SUCCESS :") << funName << " check <src id:" << src
               << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        outs() << "\t\t double free path: \n" << evalFinalCond() << "\n";
    }
    else
    {
        if (!cs->hasLLVMValue())
        {
            SVFUtil::errs() << errMsg("\t FAILURE :") << funName << "\n";
            return;
        }
        SVFUtil::errs() << errMsg("\t FAILURE :") << funName << " check <src id:" << src
                        << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        SVFUtil::errs() << "\t\t double free path: \n" << evalFinalCond() << "\n";
        assert(false && "test case failed!");
    }
}

void DoubleFreeChecker::validateExpectedFailureTests(const FunObjVar* fun)
{
    const NodeID src = getSource();
    const CallICFGNode* cs = getSrcCSID(src);
    bool expectedFailure = false;
    const std::string& name = fun->getName();
    if (name == "DOUBLEFREEMALLOCFN")
        expectedFailure = isSatisfiableForPairs();
    else if (name == "SAFEMALLOCFP")
        expectedFailure = !isSatisfiableForPairs();
    else if (name == "SAFEMALLOC" || name == "DOUBLEFREEMALLOC")
        return;
    else
    {
        writeWrnMsg("\t can not validate, check function not found, please put it at the right place!!");
        return;
    }

    const std::string funName = getFun(src)->getName();
    if (expectedFailure)
    {
        if (!cs->hasLLVMValue())
        {
            outs() << sucMsg("\t EXPECTED-FAILURE :") << funName << "\n";
            return;
        }
        outs() << sucMsg("\t EXPECTED-FAILURE :") << funName << " check <src id:" << src
               << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        outs() << "\t\t double free path: \n" << evalFinalCond() << "\n";
    }
    else
    {
        if (!cs->hasLLVMValue())
        {
            SVFUtil::errs() << errMsg("\t UNEXPECTED FAILURE :") << funName << "\n";
            assert(false && "test case failed!");
            return;
        }
        SVFUtil::errs() << errMsg("\t UNEXPECTED FAILURE :") << funName
                        << " check <src id:" << src << ", cs id:" << cs->valueOnlyToString()
                        << "> at (" << cs->getSourceLoc() << ")\n";
        SVFUtil::errs() << "\t\t double free path: \n" << evalFinalCond() << "\n";
        assert(false && "test case failed!");
    }
}
