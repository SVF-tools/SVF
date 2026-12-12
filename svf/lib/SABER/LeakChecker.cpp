//===- LeakChecker.cpp -- Memory leak detector ------------------------------//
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

#include "SABER/LeakChecker.h"
#include "SABER/SaberCheckerAPI.h"
#include "Util/Options.h"
#include "Graphs/CallGraph.h"

using namespace SVF;
using namespace SVFUtil;

bool LeakChecker::isSourceLikeFun(const FunObjVar* fun)
{
    return SaberCheckerAPI::getCheckerAPI()->isMemAlloc(fun);
}

bool LeakChecker::isSinkLikeFun(const FunObjVar* fun)
{
    return SaberCheckerAPI::getCheckerAPI()->isMemDealloc(fun);
}

/// LeakChecker::initSrcs
void LeakChecker::initSrcs()
{
    for (const auto& [ret, retVar] : pag->getCallSiteRets())
    {
        if (ret->getFun()->isUncalledFunction() || !ret->getType()->isPointerTy())
            continue;
        CallGraph::FunctionSet callees;
        getCallgraph()->getCallees(ret->getCallICFGNode(), callees);
        for (const FunObjVar* fun : callees)
        {
            if (!isSourceLikeFun(fun))
                continue;
            FIFOWorkList<const CallICFGNode*> worklist;
            NodeBS visited;
            worklist.push(ret->getCallICFGNode());
            while (!worklist.empty())
            {
                const CallICFGNode* cs = worklist.pop();
                const NodeID node = getDef(pag->getCallSiteRet(cs->getRetICFGNode()));
                if (visited.test(node))
                    continue;
                visited.set(node);
                CallSiteSet csSet;
                if (isInAWrapper(node, csSet))
                {
                    for (const CallICFGNode* c : csSet)
                        worklist.push(c);
                }
                else if (!cs->getFun()->isUncalledFunction() && !isExtCall(cs->getBB()->getParent()))
                {
                    addToSources(node);
                    srcToCS[node] = cs;
                }
            }
        }
    }
}

/// LeakChecker::initSnks
void LeakChecker::initSnks()
{
    for (const auto& [cs, args] : pag->getCallSiteArgsMap())
    {
        CallGraph::FunctionSet callees;
        getCallgraph()->getCallees(cs, callees);
        for (const FunObjVar* fun : callees)
        {
            if (!isSinkLikeFun(fun))
                continue;
            assert(!args.empty() && "no actual parameter at deallocation site?");
            for (const ValVar* arg : args)
            {
                if (!arg->isPointer())
                    continue;
                addToSinks(getActualParm(arg, cs));
                // Multi-level free (e.g. XFree(void**)): the dummy loaded from the argument.
                for (const SVFStmt* ld : const_cast<ValVar*>(arg)->getOutgoingEdges(SVFStmt::Load))
                    if (SVFUtil::isa<DummyValVar>(ld->getDstNode()))
                        addToSinks(getStmtNode(ld));
            }
        }
    }
}

void LeakChecker::reportBug()
{
    if (!isAllPathReachable() && !isSomePathReachable())
    {
        GenericBug::EventStack eventStack = {SVFBugEvent(SVFBugEvent::SourceInst, getSrcCSID(getSource()))};
        report.addSaberBug(GenericBug::NEVERFREE, eventStack);
    }
    else if (!isAllPathReachable() && isSomePathReachable())
    {
        GenericBug::EventStack eventStack;
        evalFinalCond2Event(eventStack);
        eventStack.push_back(SVFBugEvent(SVFBugEvent::SourceInst, getSrcCSID(getSource())));
        report.addSaberBug(GenericBug::PARTIALLEAK, eventStack);
    }
    if (Options::ValidateTests())
        testsValidation();
}

void LeakChecker::testsValidation()
{
    const FunObjVar* fun = getSrcCSID(getSource())->getCalledFunction();
    if (fun == nullptr)
        return;
    validateSuccessTests(fun);
    validateExpectedFailureTests(fun);
}

void LeakChecker::validateSuccessTests(const FunObjVar* fun)
{
    const NodeID src = getSource();
    const CallICFGNode* cs = getSrcCSID(src);
    const bool all = isAllPathReachable(), some = isSomePathReachable();
    bool success = false;
    const std::string& name = fun->getName();
    if (name == "SAFEMALLOC")
        success = all && some;
    else if (name == "NFRMALLOC" || name == "CLKMALLOC")
        success = !all && !some;
    else if (name == "PLKMALLOC")
        success = !all && some;
    else if (name == "NFRLEAKFP" || name == "PLKLEAKFP" || name == "LEAKFN")
        return;
    else
    {
        writeWrnMsg("\t can not validate, check function not found, please put it at the right place!!");
        return;
    }

    const std::string funName = getFun(src)->getName();
    if (success)
    {
        if (cs->hasLLVMValue())
            outs() << sucMsg("\t SUCCESS :") << funName << " check <src id:" << src
                   << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        else
            outs() << sucMsg("\t SUCCESS :") << funName << "\n";
    }
    else
    {
        if (cs->hasLLVMValue())
            SVFUtil::errs() << errMsg("\t FAILURE :") << funName << " check <src id:" << src
                            << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        else
            SVFUtil::errs() << errMsg("\t FAILURE :") << funName << "\n";
        assert(false && "test case failed!");
    }
}

void LeakChecker::validateExpectedFailureTests(const FunObjVar* fun)
{
    const NodeID src = getSource();
    const CallICFGNode* cs = getSrcCSID(src);
    const bool all = isAllPathReachable(), some = isSomePathReachable();
    bool expectedFailure = false;
    const std::string& name = fun->getName();
    if (name == "NFRLEAKFP")
        expectedFailure = !all && !some;
    else if (name == "PLKLEAKFP")
        expectedFailure = !all && some;
    else if (name == "LEAKFN")
        expectedFailure = all && some;
    else if (name == "SAFEMALLOC" || name == "NFRMALLOC" || name == "PLKMALLOC" || name == "CLKLEAKFN")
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
            outs() << sucMsg("\t EXPECTED-FAILURE :") << funName << "\n";
        else
            outs() << sucMsg("\t EXPECTED-FAILURE :") << funName << " check <src id:" << src
                   << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
    }
    else
    {
        if (!cs->hasLLVMValue())
            SVFUtil::errs() << errMsg("\t UNEXPECTED FAILURE :") << funName << "\n";
        else
            SVFUtil::errs() << errMsg("\t UNEXPECTED FAILURE :") << funName << " check <src id:" << src
                            << ", cs id:" << cs->valueOnlyToString() << "> at (" << cs->getSourceLoc() << ")\n";
        assert(false && "test case failed!");
    }
}
