//===- PAGBuilder.cpp -- PAG builder------------------------------------------//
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
//===----------------------------------------------------------------------===//

/*
 * PAGBuilder.cpp
 *
 *  Created on: Nov 1, 2013
 *      Author: Yulei Sui
 *  Refactored on: Jan 25, 2024
 *      Author: Xiao Cheng, Yulei Sui
 */

#include "SVF-LLVM/PAGBuilder.h"
#include "SVF-LLVM/BasicTypes.h"
#include "SVF-LLVM/CHGBuilder.h"
#include "SVF-LLVM/CppUtil.h"
#include "SVF-LLVM/LLVMLoopAnalysis.h"
#include "SVF-LLVM/LLVMUtil.h"
#include "SVF-LLVM/ObjTypeInference.h"
#include "SVF-LLVM/SymbolTableBuilder.h"
#include "Graphs/PAGBuilderFromFile.h"
#include "Util/CallGraphBuilder.h"
#include "Graphs/CallGraph.h"
#include "Util/Options.h"
#include "Util/SVFUtil.h"

using namespace std;
using namespace SVF;
using namespace SVFUtil;
using namespace LLVMUtil;


/*!
 * Start building PAG here
 */
PAG* PAGBuilder::build()
{
    double startTime = SVFStat::getClk(true);

    DBOUT(DGENERAL, outs() << pasMsg("\t Building PAG ...\n"));

    // If the PAG has been built before, then we return the unique PAG of the program
    if(pag->getNodeNumAfterPAGBuild() > 1)
        return pag;


    createFunObjVars();

    /// build icfg
    ICFGBuilder icfgbuilder;
    pag->icfg = icfgbuilder.build();

    /// initial external library information
    /// initial PAG nodes
    initialiseNodes();
    initialiseAggregateReturns();
    /// initial PAG edges:
    ///// handle globals
    visitGlobal();
    ///// collect exception vals in the program



    /// build callgraph
    CallGraphBuilder callGraphBuilder;
    std::vector<const FunObjVar*> funset;
    for (const auto& item: llvmModuleSet()->getFunctionSet())
    {
        funset.push_back(llvmModuleSet()->getFunObjVar(item));
    }
    pag->callGraph = callGraphBuilder.buildPAGCallGraph(funset);

    CHGraph* chg = new CHGraph();
    CHGBuilder chgbuilder(chg);
    chgbuilder.buildCHG();
    pag->setCHG(chg);

    /// handle functions
    for (Module& M : llvmModuleSet()->getLLVMModules())
    {
        for (Module::const_iterator F = M.begin(), E = M.end(); F != E; ++F)
        {
            const Function& fun = *F;
            const FunObjVar* svffun = llvmModuleSet()->getFunObjVar(&fun);
            /// collect return node of function fun
            if(!fun.isDeclaration())
            {
                /// Return PAG node will not be created for function which can not
                /// reach the return instruction due to call to abort(), exit(),
                /// etc. In 176.gcc of SPEC 2000, function build_objc_string() from
                /// c-lang.c shows an example when fun.doesNotReturn() evaluates
                /// to TRUE because of abort().
                if (fun.doesNotReturn() == false &&
                        fun.getReturnType()->isVoidTy() == false)
                {
                    pag->addFunRet(svffun,
                                   pag->getValVar(pag->getReturnNode(svffun)));
                }

                /// To be noted, we do not record arguments which are in declared function without body
                /// TODO: what about external functions with PAG imported by commandline?
                for (Function::const_arg_iterator I = fun.arg_begin(), E = fun.arg_end();
                        I != E; ++I)
                {
                    setCurrentLocation(&*I,&fun.getEntryBlock());
                    NodeID argValNodeId = llvmModuleSet()->getValueNode(&*I);
                    // if this is the function does not have caller (e.g. main)
                    // or a dead function, shall we create a black hole address edge for it?
                    // it is (1) too conservative, and (2) make FormalParmVFGNode defined at blackhole address PAGEdge.
                    // if(SVFUtil::ArgInNoCallerFunction(&*I)) {
                    //    if(I->getType()->isPointerTy())
                    //        addBlackHoleAddrEdge(argValNodeId);
                    //}
                    pag->addFunArgs(svffun,pag->getValVar(argValNodeId));
                }
                auto returns = aggregateReturnParams.find(&fun);
                if (returns != aggregateReturnParams.end())
                    for (const auto& field : returns->second)
                        pag->addFunArgs(svffun, pag->getValVar(field.second));
            }
            for (Function::const_iterator bit = fun.begin(), ebit = fun.end();
                    bit != ebit; ++bit)
            {
                const BasicBlock& bb = *bit;
                for (BasicBlock::const_iterator it = bb.begin(), eit = bb.end();
                        it != eit; ++it)
                {
                    const Instruction& inst = *it;
                    setCurrentLocation(&inst,&bb);
                    visit(const_cast<Instruction&>(inst));
                }
            }
        }
    }

    sanityCheck();

    pag->initialiseCandidatePointers();

    pag->setNodeNumAfterPAGBuild(pag->getTotalNodeNum());

    // dump PAG
    if (Options::PAGDotGraph())
        pag->dump("pag_initial");

    // print to command line of the PAG graph
    if (Options::PAGPrint())
        pag->print();

    // dump ICFG
    if (Options::DumpICFG())
        pag->getICFG()->dump("icfg_initial");

    if (Options::LoopAnalysis())
    {
        LLVMLoopAnalysis loopAnalysis;
        loopAnalysis.build(pag->getICFG());
    }

    // dump PAG as JSON
    if (!Options::DumpJson().empty())
    {
        assert(false && "please implement PAGWriter::writeJsonToPath");
    }

    double endTime = SVFStat::getClk(true);
    SVFStat::timeOfBuildingPAG = (endTime - startTime) / TIMEINTERVAL;

    return pag;
}

void PAGBuilder::initFunObjVar()
{
    for (Module& mod : llvmModuleSet()->getLLVMModules())
    {
        /// Function
        for (const Function& f : mod.functions())
        {
            FunObjVar* svffun = const_cast<FunObjVar*>(llvmModuleSet()->getFunObjVar(&f));
            initSVFBasicBlock(&f);

            if (!LLVMUtil::isExtCall(&f))
            {
                initDomTree(svffun, &f);
            }
            /// set realDefFun for all functions
            const Function *realfun = llvmModuleSet()->getRealDefFun(&f);
            svffun->setRelDefFun(realfun == nullptr ? nullptr : llvmModuleSet()->getFunObjVar(realfun));
        }
    }

    // Store annotations of functions in extapi.bc
    for (const auto& pair : llvmModuleSet()->ExtFun2Annotations)
    {
        ExtAPI::getExtAPI()->setExtFuncAnnotations(llvmModuleSet()->getFunObjVar(pair.first), pair.second);
    }

}

void PAGBuilder::initSVFBasicBlock(const Function* func)
{
    FunObjVar *svfFun = const_cast<FunObjVar *>(llvmModuleSet()->getFunObjVar(func));
    for (Function::const_iterator bit = func->begin(), ebit = func->end(); bit != ebit; ++bit)
    {
        const BasicBlock* bb = &*bit;
        SVFBasicBlock* svfbb = llvmModuleSet()->getSVFBasicBlock(bb);
        for (succ_const_iterator succ_it = succ_begin(bb); succ_it != succ_end(bb); succ_it++)
        {
            const SVFBasicBlock* svf_scc_bb = llvmModuleSet()->getSVFBasicBlock(*succ_it);
            svfbb->addSuccBasicBlock(svf_scc_bb);
        }
        for (const_pred_iterator pred_it = pred_begin(bb); pred_it != pred_end(bb); pred_it++)
        {
            const SVFBasicBlock* svf_pred_bb = llvmModuleSet()->getSVFBasicBlock(*pred_it);
            svfbb->addPredBasicBlock(svf_pred_bb);
        }

        /// set exit block: exit basic block must have no successors and have a return instruction
        if (svfbb->getSuccessors().empty())
        {
            if (LLVMUtil::basicBlockHasRetInst(bb))
            {
                assert((LLVMUtil::functionDoesNotRet(func) ||
                        SVFUtil::isa<ReturnInst>(bb->back())) &&
                       "last inst must be return inst");
                svfFun->setExitBlock(svfbb);
            }
        }
    }
    // For no return functions, we set the last block as exit BB
    // This ensures that each function that has definition must have an exit BB
    if (svfFun->hasBasicBlock() && svfFun->exitBlock == nullptr)
    {
        SVFBasicBlock* retBB = const_cast<SVFBasicBlock*>(svfFun->back());
        assert((LLVMUtil::functionDoesNotRet(func) ||
                SVFUtil::isa<ReturnInst>(&func->back().back())) &&
               "last inst must be return inst");
        svfFun->setExitBlock(retBB);
    }
}


void PAGBuilder::initDomTree(FunObjVar* svffun, const Function* fun)
{
    if (fun->isDeclaration())
        return;
    //process and stored dt & df
    DominanceFrontier df;
    DominatorTree& dt = llvmModuleSet()->getDomTree(fun);
    df.analyze(dt);
    LoopInfo loopInfo = LoopInfo(dt);
    PostDominatorTree pdt = PostDominatorTree(const_cast<Function&>(*fun));
    SVFLoopAndDomInfo* ld = svffun->getLoopAndDomInfo();

    Map<const SVFBasicBlock*,Set<const SVFBasicBlock*>> & dfBBsMap = ld->getDomFrontierMap();
    for (DominanceFrontierBase::const_iterator dfIter = df.begin(), eDfIter = df.end(); dfIter != eDfIter; dfIter++)
    {
        const BasicBlock* keyBB = dfIter->first;
        const llvm::SetVector<llvm::BasicBlock* >& domSet = dfIter->second;
        Set<const SVFBasicBlock*>& valueBasicBlocks = dfBBsMap[llvmModuleSet()->getSVFBasicBlock(keyBB)];
        for (const BasicBlock* bbValue:domSet)
        {
            valueBasicBlocks.insert(llvmModuleSet()->getSVFBasicBlock(bbValue));
        }
    }
    std::vector<const SVFBasicBlock*> reachableBBs;
    LLVMUtil::getFunReachableBBs(fun, reachableBBs);
    ld->setReachableBBs(reachableBBs);

    for (Function::const_iterator bit = fun->begin(), beit = fun->end(); bit!=beit; ++bit)
    {
        const BasicBlock &bb = *bit;
        SVFBasicBlock* svfBB = llvmModuleSet()->getSVFBasicBlock(&bb);
        if (DomTreeNode* dtNode = dt.getNode(&bb))
        {
            SVFLoopAndDomInfo::BBSet& bbSet = ld->getDomTreeMap()[svfBB];
            for (const auto domBB : *dtNode)
            {
                const auto* domSVFBB = llvmModuleSet()->getSVFBasicBlock(domBB->getBlock());
                bbSet.insert(domSVFBB);
            }
        }

        if (DomTreeNode* pdtNode = pdt.getNode(&bb))
        {
            u32_t level = pdtNode->getLevel();
            ld->getBBPDomLevel()[svfBB] = level;
            BasicBlock* idomBB = pdtNode->getIDom()->getBlock();
            const SVFBasicBlock* idom = idomBB == NULL ? NULL: llvmModuleSet()->getSVFBasicBlock(idomBB);
            ld->getBB2PIdom()[svfBB] = idom;

            SVFLoopAndDomInfo::BBSet& bbSet = ld->getPostDomTreeMap()[svfBB];
            for (const auto domBB : *pdtNode)
            {
                const auto* domSVFBB = llvmModuleSet()->getSVFBasicBlock(domBB->getBlock());
                bbSet.insert(domSVFBB);
            }
        }

        if (const Loop* loop = loopInfo.getLoopFor(&bb))
        {
            for (const BasicBlock* loopBlock : loop->getBlocks())
            {
                const SVFBasicBlock* loopbb = llvmModuleSet()->getSVFBasicBlock(loopBlock);
                ld->addToBB2LoopMap(svfBB, loopbb);
            }
        }
    }
}

void PAGBuilder::createFunObjVars()
{
    std::vector<FunObjVar*> funset;
    // Iterate over all object symbols in the symbol table
    for (const auto* fun: llvmModuleSet()->getFunctionSet())
    {
        u32_t id = llvmModuleSet()->objSyms()[fun];
        // Debug output for adding object node
        DBOUT(DPAGBuild, outs() << "add obj node " << id << "\n");

        // Check if the value is a function and add a function object node
        pag->addFunObjNode(id, pag->getObjTypeInfo(id), nullptr);
        llvmModuleSet()->LLVMFun2FunObjVar[fun] = cast<FunObjVar>(pag->getGNode(id));

        FunObjVar *funObjVar = SVFUtil::cast<FunObjVar>(pag->getGNode(id));
        funset.push_back(funObjVar);

        funObjVar->initFunObjVar(fun->isDeclaration(), LLVMUtil::isIntrinsicFun(fun), fun->hasAddressTaken(),
                                 LLVMUtil::isUncalledFunction(fun), LLVMUtil::functionDoesNotRet(fun), fun->isVarArg(),
                                 SVFUtil::cast<SVFFunctionType>(llvmModuleSet()->getSVFType(fun->getFunctionType())),
                                 new SVFLoopAndDomInfo, nullptr, nullptr,
                                 {}, nullptr);
        BasicBlockGraph* bbGraph = new BasicBlockGraph();
        funObjVar->setBasicBlockGraph(bbGraph);


        for (const BasicBlock& bb : *fun)
        {
            llvmModuleSet()->addBasicBlock(funObjVar, &bb);
        }

        /// set fun in bb
        for (auto& bb: *funObjVar->bbGraph)
        {
            bb.second->setFun(funObjVar);
        }
        llvmModuleSet()->addToSVFVar2LLVMValueMap(fun, pag->getGNode(id));
    }

    initFunObjVar();
}

void PAGBuilder::initialiseBaseObjVars()
{
    // Iterate over all object symbols in the symbol table
    for (LLVMModuleSet::ValueToIDMapTy::iterator iter =
                llvmModuleSet()->objSyms().begin(); iter != llvmModuleSet()->objSyms().end();
            ++iter)
    {
        // Debug output for adding object node
        DBOUT(DPAGBuild, outs() << "add obj node " << iter->second << "\n");

        // Skip blackhole and constant symbols
        if(iter->second == pag->blackholeSymID() || iter->second == pag->constantSymID())
            continue;

        // Get the LLVM value corresponding to the symbol
        const Value* llvmValue = iter->first;

        const ICFGNode* icfgNode = nullptr;
        if (const Instruction* inst = SVFUtil::dyn_cast<Instruction>(llvmValue))
        {
            if(llvmModuleSet()->hasICFGNode(inst))
                icfgNode = llvmModuleSet()->getICFGNode(inst);
        }

        // Check if the value is a function and add a function object node
        if (SVFUtil::dyn_cast<Function>(llvmValue))
        {
            // already one
        }
        // Check if the value is a heap object and add a heap object node
        else if (LLVMUtil::isHeapObj(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addHeapObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        // Check if the value is an alloca instruction and add a stack object node
        else if (LLVMUtil::isStackObj(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addStackObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        else if (auto fpValue = SVFUtil::dyn_cast<ConstantFP>(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addConstantFPObjNode(iter->second, pag->getObjTypeInfo(id),  LLVMUtil::getDoubleValue(fpValue), icfgNode);
        }
        else if (auto intValue = SVFUtil::dyn_cast<ConstantInt>(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addConstantIntObjNode(iter->second, pag->getObjTypeInfo(id), LLVMUtil::getIntegerValue(intValue), icfgNode);
        }
        else if (SVFUtil::isa<ConstantPointerNull>(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addConstantNullPtrObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        else if (SVFUtil::isa<GlobalValue>(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addGlobalObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        else if (SVFUtil::isa<ConstantData, ConstantExpr, MetadataAsValue, BlockAddress, ConstantAggregate>(llvmValue))
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addConstantDataObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        // Add a generic object node for other types of values
        else
        {
            NodeID id = llvmModuleSet()->getObjectNode(iter->first);
            pag->addObjNode(iter->second, pag->getObjTypeInfo(id), icfgNode);
        }
        llvmModuleSet()->addToSVFVar2LLVMValueMap(llvmValue, pag->getGNode(iter->second));
    }

}

void PAGBuilder::initialiseValVars()
{
    // Iterate over all value symbols in the symbol table
    for (LLVMModuleSet::ValueToIDMapTy::iterator iter =
                llvmModuleSet()->valSyms().begin(); iter != llvmModuleSet()->valSyms().end();
            ++iter)
    {
        // Debug output for adding value node
        DBOUT(DPAGBuild, outs() << "add val node " << iter->second << "\n");

        // Skip blackhole and null pointer symbols
        if(iter->second == pag->blkPtrSymID() || iter->second == pag->nullPtrSymID())
            continue;

        const ICFGNode* icfgNode = nullptr;
        auto llvmValue = iter->first;

        // Check if the value is a function and get its call graph node
        if (const Function* func = SVFUtil::dyn_cast<Function>(llvmValue))
        {
            pag->addFunValNode(iter->second, icfgNode, llvmModuleSet()->getFunObjVar(func), llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (auto argval = SVFUtil::dyn_cast<Argument>(llvmValue))
        {
            // Formal params are defined at FunEntryICFGNode (where CallPE copies actual args).
            // External (declaration-only) functions have no entry node, so keep nullptr.
            const FunObjVar* funObj = llvmModuleSet()->getFunObjVar(argval->getParent());
            const ICFGNode* entryNode = funObj->isDeclaration() ? nullptr : pag->getICFG()->getFunEntryICFGNode(funObj);
            pag->addArgValNode(
                iter->second, argval->getArgNo(), entryNode,
                funObj, llvmModuleSet()->getSVFType(llvmValue->getType()));
            if (!argval->hasName())
                pag->getGNode(iter->second)->setName("arg_" + std::to_string(argval->getArgNo()));
        }
        else if (auto fpValue = SVFUtil::dyn_cast<ConstantFP>(llvmValue))
        {
            pag->addConstantFPValNode(iter->second, LLVMUtil::getDoubleValue(fpValue), icfgNode, llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (auto intValue = SVFUtil::dyn_cast<ConstantInt>(llvmValue))
        {
            pag->addConstantIntValNode(iter->second, LLVMUtil::getIntegerValue(intValue), icfgNode, llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (SVFUtil::isa<ConstantPointerNull>(llvmValue))
        {
            pag->addConstantNullPtrValNode(iter->second, icfgNode, llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (SVFUtil::isa<GlobalValue>(llvmValue))
        {
            // Global variables are defined at the global ICFG node.
            pag->addGlobalValNode(iter->second, pag->getICFG()->getGlobalICFGNode(),
                                  llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (SVFUtil::isa<ConstantData, ConstantExpr, MetadataAsValue, BlockAddress, ConstantAggregate>(llvmValue))
        {
            pag->addConstantDataValNode(iter->second, icfgNode, llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (SVFUtil::isa<InlineAsm>(llvmValue) ||
                 SVFUtil::isa<DSOLocalEquivalent>(llvmValue) ||
                 SVFUtil::isa<NoCFIValue>(llvmValue))
        {
            pag->addAsmPCValNode(iter->second, llvmModuleSet()->getSVFType(llvmValue->getType()));
        }
        else if (const Instruction* inst = SVFUtil::dyn_cast<Instruction>(llvmValue))
        {
            if (LLVMUtil::isIntrinsicInst(inst))
                pag->addIntrinsicValNode(iter->second, llvmModuleSet()->getSVFType(llvmValue->getType()));
            else
            {
                assert(llvmModuleSet()->hasICFGNode(inst) && "LLVM instruction is not associated with an ICFGNode");
                icfgNode = llvmModuleSet()->getICFGNode(inst);
                pag->addValNode(iter->second, llvmModuleSet()->getSVFType(llvmValue->getType()), icfgNode);
            }
        }
        llvmModuleSet()->addToSVFVar2LLVMValueMap(llvmValue,
                pag->getGNode(iter->second));
    }
}


/*
 * Initial all the nodes from symbol table
 */
void PAGBuilder::initialiseNodes()
{
    DBOUT(DPAGBuild, outs() << "Initialise PAG Nodes ...\n");


    pag->addBlackholeObjNode();
    pag->addConstantObjNode();
    pag->addBlackholePtrNode();
    addNullPtrNode();

    initialiseBaseObjVars();
    initialiseValVars();

    for (LLVMModuleSet::FunToIDMapTy::iterator iter =
                llvmModuleSet()->retSyms().begin(); iter != llvmModuleSet()->retSyms().end();
            ++iter)
    {
        const Value* llvmValue = iter->first;
        // retSyms keys are Function*, not Instruction, so dyn_cast<Instruction> always fails.
        // RetValPN represents the callee's return value, defined at FunExitICFGNode.
        // External functions have no exit node, so keep nullptr.
        const FunObjVar* funObjVar = llvmModuleSet()->getFunObjVar(SVFUtil::cast<Function>(llvmValue));
        const ICFGNode* icfgNode = funObjVar->isDeclaration() ? nullptr : pag->getICFG()->getFunExitICFGNode(funObjVar);
        DBOUT(DPAGBuild, outs() << "add ret node " << iter->second << "\n");
        pag->addRetNode(iter->second,
                        funObjVar,
                        llvmModuleSet()->getSVFType(iter->first->getType()), icfgNode);
        llvmModuleSet()->addToSVFVar2LLVMValueMap(llvmValue, pag->getGNode(iter->second));
        pag->returnFunObjSymMap[funObjVar] = iter->second;
    }

    for (LLVMModuleSet::FunToIDMapTy::iterator iter =
                llvmModuleSet()->varargSyms().begin();
            iter != llvmModuleSet()->varargSyms().end(); ++iter)
    {
        const Value* llvmValue = iter->first;
        // varargSyms keys are Function*, not Instruction.
        // Variadic arguments are received at the function entry point.
        // External functions have no entry node, so keep nullptr.
        const FunObjVar* funObjVar = llvmModuleSet()->getFunObjVar(SVFUtil::cast<Function>(llvmValue));
        const ICFGNode* icfgNode = funObjVar->isDeclaration() ? nullptr : pag->getICFG()->getFunEntryICFGNode(funObjVar);
        DBOUT(DPAGBuild, outs() << "add vararg node " << iter->second << "\n");
        pag->addVarargNode(iter->second,
                           funObjVar,
                           llvmModuleSet()->getSVFType(iter->first->getType()), icfgNode);
        llvmModuleSet()->addToSVFVar2LLVMValueMap(llvmValue, pag->getGNode(iter->second));
        pag->varargFunObjSymMap[funObjVar] = iter->second;
    }

    /// add address edges for constant nodes.
    for (LLVMModuleSet::ValueToIDMapTy::iterator iter =
                llvmModuleSet()->objSyms().begin(); iter != llvmModuleSet()->objSyms().end(); ++iter)
    {
        DBOUT(DPAGBuild, outs() << "add address edges for constant node " << iter->second << "\n");
        const Value* val = iter->first;
        if (isConstantObjSym(val))
        {
            NodeID ptr = llvmModuleSet()->getValueNode(val);
            if(ptr!= pag->getBlkPtr() && ptr!= pag->getNullPtr())
            {
                setCurrentLocation(val, (SVFBasicBlock*) nullptr);
                addAddrEdge(iter->second, ptr);
            }
        }
    }

    assert(pag->getTotalNodeNum() >= pag->getTotalSymNum()
           && "not all node have been initialized!!!");

    /// add argvalvar for svffunctions
    for (auto& fun: llvmModuleSet()->getFunctionSet())
    {
        for (const Argument& arg : fun->args())
        {
            const_cast<FunObjVar*>(llvmModuleSet()->getFunObjVar(fun))->addArgument(SVFUtil::cast<ArgValVar>(
                        pag->getGNode(llvmModuleSet()->getValueNode(&arg))));
        }
    }

}

/*!
 * Return the object node offset according to GEP insn (V).
 * Given a gep edge p = q + i, if "i" is a constant then we return its offset size
 * otherwise if "i" is a variable determined by runtime, then it is a variant offset
 * Return TRUE if the offset of this GEP insn is a constant.
 */
bool PAGBuilder::computeGepOffset(const User *V, AccessPath& ap)
{
    assert(V);

    const llvm::GEPOperator *gepOp = SVFUtil::dyn_cast<const llvm::GEPOperator>(V);
    DataLayout * dataLayout = getDataLayout(llvmModuleSet()->getMainLLVMModule());
    llvm::APInt byteOffset(dataLayout->getIndexSizeInBits(gepOp->getPointerAddressSpace()),0,true);
    if(gepOp && dataLayout && gepOp->accumulateConstantOffset(*dataLayout,byteOffset))
    {
        //s32_t bo = byteOffset.getSExtValue();
    }

    bool isConst = true;

    bool prevPtrOperand = false;
    for (bridge_gep_iterator gi = bridge_gep_begin(*V), ge = bridge_gep_end(*V);
            gi != ge; ++gi)
    {
        const Type* gepTy = *gi;
        const SVFType* svfGepTy = llvmModuleSet()->getSVFType(gepTy);

        assert((prevPtrOperand && svfGepTy->isPointerTy()) == false &&
               "Expect no more than one gep operand to be of a pointer type");
        if(!prevPtrOperand && svfGepTy->isPointerTy()) prevPtrOperand = true;
        const Value* offsetVal = gi.getOperand();
        assert(gepTy != offsetVal->getType() && "iteration and operand have the same type?");

        const ArrayType* inferredPtrArrayTy = nullptr;
        const SVFType* idxGepTy = svfGepTy;
        if (svfGepTy->isPointerTy() && gepOp->getSourceElementType()->isSingleValueType())
        {
            const Type* baseObjType =
                LLVMModuleSet::getLLVMModuleSet()->getTypeInference()->inferObjType(gepOp->getPointerOperand());
            if (const auto* arrTy = SVFUtil::dyn_cast<ArrayType>(baseObjType))
            {
                if (arrTy->getElementType()->isPointerTy())
                {
                    inferredPtrArrayTy = arrTy;
                    idxGepTy = llvmModuleSet()->getSVFType(arrTy);
                }
            }
        }

        ap.addOffsetVarAndGepTypePair(getPAG()->getValVar(llvmModuleSet()->getValueNode(offsetVal)), idxGepTy);

        //The int value of the current index operand
        const ConstantInt* op = SVFUtil::dyn_cast<ConstantInt>(offsetVal);

        // if Options::ModelConsts() is disabled. We will treat whole array as one,
        // but we can distinguish different field of an array of struct, e.g. s[1].f1 is different from s[0].f2
        if(const ArrayType* arrTy = SVFUtil::dyn_cast<ArrayType>(gepTy))
        {
            if (!Options::ModelArrays() && arrTy->getElementType()->isPointerTy())
                continue;
            if(!op || (arrTy->getArrayNumElements() <= (u32_t)LLVMUtil::getIntegerValue(op).first))
                continue;
            APOffset idx = (u32_t)LLVMUtil::getIntegerValue(op).first;
            u32_t offset = pag->getFlattenedElemIdx(llvmModuleSet()->getSVFType(arrTy), idx);
            ap.setFldIdx(ap.getConstantStructFldIdx() + offset);
        }
        else if (const StructType *ST = SVFUtil::dyn_cast<StructType>(gepTy))
        {
            assert(op && "non-const offset accessing a struct");
            // guard against negative or out-of-bounds struct indices
            // (e.g. rust hashbrown bucket back-offset: gep { ... }, ptr %p, i64 -1)
            // a negative i64 wraps to a huge uint64_t that overflows u32_t,
            // creating an invalid field index that severs points-to tracking
            uint64_t rawIdx = LLVMUtil::getIntegerValue(op).first;
            if (rawIdx >= ST->getNumElements())
            {
                isConst = false;
                continue;
            }
            APOffset idx = (u32_t)rawIdx;
            u32_t offset = pag->getFlattenedElemIdx(llvmModuleSet()->getSVFType(ST), idx);
            ap.setFldIdx(ap.getConstantStructFldIdx() + offset);
        }
        else if (gepTy->isSingleValueType())
        {
            if (inferredPtrArrayTy)
            {
                if (!op || (inferredPtrArrayTy->getArrayNumElements() <= (u32_t)LLVMUtil::getIntegerValue(op).first))
                    continue;
                APOffset idx = (u32_t)LLVMUtil::getIntegerValue(op).first;
                u32_t offset = pag->getFlattenedElemIdx(llvmModuleSet()->getSVFType(inferredPtrArrayTy), idx);
                ap.setFldIdx(ap.getConstantStructFldIdx() + offset);
                continue;
            }
            // If it's a non-constant offset access
            // If its point-to target is struct or array, it's likely an array accessing (%result = gep %struct.A* %a, i32 %non-const-index)
            // If its point-to target is single value (pointer arithmetic), then it's a variant gep (%result = gep i8* %p, i32 %non-const-index)
            if(!op && gepTy->isPointerTy() && gepOp->getSourceElementType()->isSingleValueType())
            {
                isConst = false;
            }

            // A constant first index is not added here: the byte offset it gives is mapped to a
            // field, when it can be, by computeConstFirstIdxGepOffset.
        }
    }
    return isConst;
}

/// Whether a GEP's first index is a non-zero constant, which computeGepOffset ignores:
/// `getelementptr i8, ptr %a, i64 8` gets the field of its remaining indices (none), field 0.
static bool hasNonZeroConstFirstIdx(const llvm::GEPOperator* gep)
{
    if (gep->getNumIndices() == 0)
        return false;
    const ConstantInt* idx = SVFUtil::dyn_cast<ConstantInt>(gep->idx_begin()->get());
    return idx && !idx->isZero();
}

/*!
 * The stack or global object and byte offset a pointer is, if it is reached from the object
 * through GEPs with constant indices only, and the field a points-to analysis gives it. For
 * %S = type { ptr, ptr } and %a = alloca %S:
 *   %a                                     -> {%a, 0, field 0}
 *   %b = getelementptr i8, ptr %a, i64 8   -> {%a, 8, field 1}
 *   %c = getelementptr i8, ptr %a, i64 4   -> {%a, 4, no field}
 *   %d = getelementptr i8, ptr %c, i64 4   -> {%a, 8, field 1}
 *   %e = getelementptr %S, ptr %a, i32 0, i32 1 -> {%a, 8, field 1}
 *   %f = getelementptr i8, ptr %a, i64 16  -> std::nullopt (outside the object)
 *   %g = getelementptr i8, ptr %arg, i64 8 -> std::nullopt (no stack or global object)
 * A GEP whose first index is not a non-zero constant keeps the field computeGepOffset gives it,
 * which need not be the field at its offset when its source type is not the type there.
 */
std::optional<PAGBuilder::RootedOffset> PAGBuilder::getRootedOffset(const Value* ptr)
{
    auto it = rootedOffsets.find(ptr);
    if (it != rootedOffsets.end())
        return it->second;
    // A GEP may use itself in unreachable code; the entry ends such a cycle.
    rootedOffsets[ptr] = std::nullopt;
    std::optional<RootedOffset> result = computeRootedOffset(ptr);
    rootedOffsets[ptr] = result;
    return result;
}

std::optional<PAGBuilder::RootedOffset> PAGBuilder::computeRootedOffset(const Value* ptr)
{
    if (const AllocaInst* alloca = SVFUtil::dyn_cast<AllocaInst>(ptr))
    {
        if (alloca->isArrayAllocation() || !alloca->getAllocatedType()->isSized())
            return std::nullopt;
        return RootedOffset{alloca, 0, 0};
    }
    if (const GlobalVariable* global = SVFUtil::dyn_cast<GlobalVariable>(ptr))
    {
        if (!global->getValueType()->isSized())
            return std::nullopt;
        return RootedOffset{global, 0, 0};
    }
    const llvm::GEPOperator* gep = SVFUtil::dyn_cast<llvm::GEPOperator>(ptr);
    if (!gep || gep->getType()->isVectorTy())
        return std::nullopt;
    std::optional<RootedOffset> base = getRootedOffset(gep->getPointerOperand());
    if (!base)
        return std::nullopt;

    // The GEP's address is the object's start plus base->offset plus its own constant offset,
    // modulo the index width. A defined access through it lies at that offset in the object.
    const DataLayout& dl = *getDataLayout(llvmModuleSet()->getMainLLVMModule());
    const Type* objTy = SVFUtil::isa<AllocaInst>(base->root)
                        ? SVFUtil::cast<AllocaInst>(base->root)->getAllocatedType()
                        : SVFUtil::cast<GlobalVariable>(base->root)->getValueType();
    llvm::TypeSize objSize = dl.getTypeAllocSize(const_cast<Type*>(objTy));
    llvm::APInt offset(dl.getIndexSizeInBits(gep->getPointerAddressSpace()), base->offset);
    if (objSize.isScalable() || !gep->accumulateConstantOffset(dl, offset) ||
            offset.uge(objSize.getFixedValue()))
        return std::nullopt;

    // Field indices are known only for an object with at most Options::MaxFieldLimit() fields:
    // a points-to analysis reduces the indices of a larger one (PAGBase::getModulusOffset).
    const SVFType* objSVFTy = llvmModuleSet()->getSVFType(objTy);
    APOffset numOfFields = pag->getNumOfFlattenElements(objSVFTy);
    std::optional<APOffset> field;
    if (!base->field || numOfFields > (APOffset)Options::MaxFieldLimit())
        field = std::nullopt;
    else if (hasNonZeroConstFirstIdx(gep))
    {
        // computeConstFirstIdxGepOffset gives such a GEP the field at its offset, if there is one
        field = pag->getFieldAtByteOffset(objSVFTy, offset.getZExtValue());
    }
    else
    {
        // The field computeGepOffset gives the GEP, unless the sum leaves the object's fields
        AccessPath ap(0, llvmModuleSet()->getSVFType(gep->getSourceElementType()));
        if (computeGepOffset(gep, ap) && *base->field + ap.getConstantStructFldIdx() < numOfFields)
            field = *base->field + ap.getConstantStructFldIdx();
    }
    return RootedOffset{base->root, offset.getZExtValue(), field};
}

/*!
 * Offset of a GEP whose first index is a non-zero constant. computeGepOffset ignores that index,
 * so `getelementptr i8, ptr %a, i64 8` on %a = alloca { ptr, ptr } would get field 0, although
 * every defined access through it is in field 1.
 * - When the GEP is a stack or global object plus a constant offset at the start of a field,
 *   and its base's field is known (getRootedOffset), it gets that field minus its base's. The
 *   difference can be negative: the sum a points-to analysis forms is the field.
 * - Otherwise its field depends on the object its base points into. When its indices are
 *   constant, it is a variant GEP that carries its byte offset (AccessPath::setByteOffset): a
 *   points-to analysis adds that offset to each object (SVFIR::getFieldsAtByteOffset), and makes
 *   an object field-insensitive only when the offset does not lead to a field start in it.
 * - Otherwise it is variant, which makes every object its base points to field-insensitive.
 * Returns whether the GEP has one field.
 */
bool PAGBuilder::computeConstFirstIdxGepOffset(const llvm::GEPOperator* gep, AccessPath& ap)
{
    std::optional<RootedOffset> rooted = getRootedOffset(gep);
    if (rooted && rooted->field)
    {
        std::optional<RootedOffset> base = getRootedOffset(gep->getPointerOperand());
        assert(base && base->field && "a GEP with a field has a base with one");
        ap.setFldIdx(*rooted->field - *base->field);
        return true;
    }
    const DataLayout& dl = *getDataLayout(llvmModuleSet()->getMainLLVMModule());
    llvm::APInt offset(dl.getIndexSizeInBits(gep->getPointerAddressSpace()), 0);
    if (!gep->getType()->isVectorTy() && gep->accumulateConstantOffset(dl, offset) &&
            offset.getSignificantBits() <= 32)
    {
        // A GEP whose source element type is an aggregate steps over whole elements with its
        // first index; the field computeGepOffset gives it from the other indices is kept for
        // objects whose layout is not known, as for any such GEP.
        ap.setByteOffset(offset.getSExtValue(), gep->getSourceElementType()->isAggregateType());
    }
    return false;
}

/*!
 * Handle constant expression, and connect the gep edge
 */
void PAGBuilder::processCE(const Value* val)
{
    if (const Constant* ref = SVFUtil::dyn_cast<Constant>(val))
    {
        if (const ConstantExpr* gepce = isGepConstantExpr(ref))
        {
            DBOUT(DPAGBuild, outs() << "handle gep constant expression "
                  << LLVMUtil::dumpValue(ref) << "\n");
            const Constant* opnd = gepce->getOperand(0);
            // handle recursive constant express case (gep (bitcast (gep X 1)) 1)
            processCE(opnd);
            auto &GEPOp = llvm::cast<llvm::GEPOperator>(*gepce);
            Type *pType = GEPOp.getSourceElementType();
            AccessPath ap(0, llvmModuleSet()->getSVFType(pType));
            bool constGep = computeGepOffset(gepce, ap);
            if (hasNonZeroConstFirstIdx(&GEPOp))
                constGep = computeConstFirstIdxGepOffset(&GEPOp, ap);
            // must invoke pag methods here, otherwise it will be a dead recursion cycle
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(gepce, (SVFBasicBlock*) nullptr);
            /*
             * The gep edge created are like constexpr (same edge may appear at multiple callsites)
             * so bb/inst of this edge may be rewritten several times, we treat it as global here.
             */
            addGepEdge(llvmModuleSet()->getValueNode(opnd), llvmModuleSet()->getValueNode(gepce), ap, constGep);
            setCurrentLocation(cval, cbb);
        }
        else if (const ConstantExpr* castce = isCastConstantExpr(ref))
        {
            DBOUT(DPAGBuild, outs() << "handle cast constant expression "
                  << LLVMUtil::dumpValue(ref) << "\n");
            const Constant* opnd = castce->getOperand(0);
            processCE(opnd);
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(castce, (SVFBasicBlock*) nullptr);
            addCopyEdge(llvmModuleSet()->getValueNode(opnd), llvmModuleSet()->getValueNode(castce), CopyStmt::BITCAST);
            setCurrentLocation(cval, cbb);
        }
        else if (const ConstantExpr* selectce = isSelectConstantExpr(ref))
        {
            DBOUT(DPAGBuild, outs() << "handle select constant expression "
                  << LLVMUtil::dumpValue(ref) << "\n");
            const Constant* src1 = selectce->getOperand(1);
            const Constant* src2 = selectce->getOperand(2);
            processCE(src1);
            processCE(src2);
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(selectce, (SVFBasicBlock*) nullptr);
            NodeID cond = llvmModuleSet()->getValueNode(selectce->getOperand(0));
            NodeID nsrc1 = llvmModuleSet()->getValueNode(src1);
            NodeID nsrc2 = llvmModuleSet()->getValueNode(src2);
            NodeID nres = llvmModuleSet()->getValueNode(selectce);
            addSelectStmt(nres,nsrc1, nsrc2, cond);
            setCurrentLocation(cval, cbb);
        }
        // if we meet a int2ptr, then it points-to black hole
        else if (const ConstantExpr* int2Ptrce = isInt2PtrConstantExpr(ref))
        {
            const Constant* opnd = int2Ptrce->getOperand(0);
            processCE(opnd);
            const SVFBasicBlock* cbb = getCurrentBB();
            const Value* cval = getCurrentValue();
            setCurrentLocation(int2Ptrce, (SVFBasicBlock*) nullptr);
            addCopyEdge(llvmModuleSet()->getValueNode(opnd), llvmModuleSet()->getValueNode(int2Ptrce), CopyStmt::INTTOPTR);
            setCurrentLocation(cval, cbb);
        }
        else if (const ConstantExpr* ptr2Intce = isPtr2IntConstantExpr(ref))
        {
            const Constant* opnd = ptr2Intce->getOperand(0);
            processCE(opnd);
            const SVFBasicBlock* cbb = getCurrentBB();
            const Value* cval = getCurrentValue();
            setCurrentLocation(ptr2Intce, (SVFBasicBlock*) nullptr);
            addCopyEdge(llvmModuleSet()->getValueNode(opnd), llvmModuleSet()->getValueNode(ptr2Intce), CopyStmt::PTRTOINT);
            setCurrentLocation(cval, cbb);
        }
        else if(isTruncConstantExpr(ref) || isCmpConstantExpr(ref))
        {
            // we don't handle trunc and cmp instruction for now
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(ref, (SVFBasicBlock*) nullptr);
            NodeID dst = llvmModuleSet()->getValueNode(ref);
            addBlackHoleAddrEdge(dst);
            setCurrentLocation(cval, cbb);
        }
        else if (isBinaryConstantExpr(ref))
        {
            // we don't handle binary constant expression like add(x,y) now
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(ref, (SVFBasicBlock*) nullptr);
            NodeID dst = llvmModuleSet()->getValueNode(ref);
            addBlackHoleAddrEdge(dst);
            setCurrentLocation(cval, cbb);
        }
        else if (isUnaryConstantExpr(ref))
        {
            // we don't handle unary constant expression like fneg(x) now
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(ref, (SVFBasicBlock*) nullptr);
            NodeID dst = llvmModuleSet()->getValueNode(ref);
            addBlackHoleAddrEdge(dst);
            setCurrentLocation(cval, cbb);
        }
        else if (SVFUtil::isa<ConstantAggregate>(ref))
        {
            // we don't handle constant aggregate like constant vectors
        }
        else if (SVFUtil::isa<BlockAddress>(ref))
        {
            // blockaddress instruction (e.g. i8* blockaddress(@run_vm, %182))
            // is treated as constant data object for now, see LLVMUtil.h:397, SymbolTableInfo.cpp:674 and PAGBuilder.cpp:183-194
            const Value* cval = getCurrentValue();
            const SVFBasicBlock* cbb = getCurrentBB();
            setCurrentLocation(ref, (SVFBasicBlock*) nullptr);
            NodeID dst = llvmModuleSet()->getValueNode(ref);
            addAddrEdge(pag->getConstantNode(), dst);
            setCurrentLocation(cval, cbb);
        }
        else
        {
            if(SVFUtil::isa<ConstantExpr>(val))
                assert(false && "we don't handle all other constant expression for now!");
        }
    }
}
/*!
 * Get the field of the global variable node
 * FIXME:Here we only get the field that actually used in the program
 * We ignore the initialization of global variable field that not used in the program
 */
NodeID PAGBuilder::getGlobalVarField(const GlobalVariable *gvar, u32_t offset, SVFType* tpy)
{

    // if the global variable do not have any field needs to be initialized
    if (offset == 0 && gvar->getInitializer()->getType()->isSingleValueType())
    {
        return getValueNode(gvar);
    }
    /// if we did not find the constant expression in the program,
    /// then we need to create a gep node for this field
    else
    {
        return getGepValVar(gvar, AccessPath(offset), tpy);
    }
}

/*For global variable initialization
 * Give a simple global variable
 * int x = 10;     // store 10 x  (constant, non pointer)                                      |
 * int *y = &x;    // store x y   (pointer type)
 * Given a struct
 * struct Z { int s; int *t;};
 * Global initialization:
 * struct Z z = {10,&x}; // store x z.t  (struct type)
 * struct Z *m = &z;       // store z m  (pointer type)
 * struct Z n = {10,&z.s}; // store z.s n ,  &z.s constant expression (constant expression)
 */
void PAGBuilder::InitialGlobal(const GlobalVariable *gvar, Constant *C,
                               u32_t offset)
{
    DBOUT(DPAGBuild, outs() << "global " << LLVMUtil::dumpValue(gvar)
          << " constant initializer: "
          << LLVMUtil::dumpValue(C) << "\n");
    if (C->getType()->isSingleValueType())
    {
        NodeID src = getValueNode(C);
        // get the field value if it is available, otherwise we create a dummy field node.
        setCurrentLocation(gvar, (SVFBasicBlock*) nullptr);
        NodeID field = getGlobalVarField(gvar, offset, llvmModuleSet()->getSVFType(C->getType()));

        if (SVFUtil::isa<GlobalVariable, Function>(C))
        {
            setCurrentLocation(C, (SVFBasicBlock*) nullptr);
            addStoreEdge(src, field);
        }
        else if (SVFUtil::isa<ConstantExpr>(C))
        {
            // add gep edge of C1 itself is a constant expression
            processCE(C);
            setCurrentLocation(C, (SVFBasicBlock*) nullptr);
            addStoreEdge(src, field);
        }
        else if (SVFUtil::isa<BlockAddress>(C))
        {
            // blockaddress instruction (e.g. i8* blockaddress(@run_vm, %182))
            // is treated as constant data object for now, see LLVMUtil.h:397, SymbolTableInfo.cpp:674 and PAGBuilder.cpp:183-194
            processCE(C);
            setCurrentLocation(C, (SVFBasicBlock*) nullptr);
            addAddrEdge(pag->getConstantNode(), src);
        }
        else
        {
            setCurrentLocation(C, (SVFBasicBlock*) nullptr);
            addStoreEdge(src, field);
            /// src should not point to anything yet
            if (C->getType()->isPtrOrPtrVectorTy() && src != pag->getNullPtr())
                addCopyEdge(pag->getNullPtr(), src, CopyStmt::COPYVAL);
        }
    }
    else if (SVFUtil::isa<ConstantArray, ConstantStruct>(C))
    {
        if(cppUtil::isValVtbl(gvar) && !Options::VtableInPAG())
            return;
        for (u32_t i = 0, e = C->getNumOperands(); i != e; i++)
        {
            u32_t off = pag->getFlattenedElemIdx(llvmModuleSet()->getSVFType(C->getType()), i);
            InitialGlobal(gvar, SVFUtil::cast<Constant>(C->getOperand(i)), offset + off);
        }
    }
    else if(ConstantData* data = SVFUtil::dyn_cast<ConstantData>(C))
    {
        if(Options::ModelConsts())
        {
            if(ConstantDataSequential* seq = SVFUtil::dyn_cast<ConstantDataSequential>(data))
            {
                for(u32_t i = 0; i < seq->getNumElements(); i++)
                {
                    u32_t off = pag->getFlattenedElemIdx(llvmModuleSet()->getSVFType(C->getType()), i);
                    Constant* ct = seq->getElementAsConstant(i);
                    InitialGlobal(gvar, ct, offset + off);
                }
            }
            else
            {
                assert((SVFUtil::isa<ConstantAggregateZero, UndefValue>(data)) && "Single value type data should have been handled!");
            }
        }
    }
    else
    {
        //TODO:assert(SVFUtil::isa<ConstantVector>(C),"what else do we have");
    }
}

/*!
 *  Visit global variables for building PAG
 */
void PAGBuilder::visitGlobal()
{

    /// initialize global variable
    for (Module &M : llvmModuleSet()->getLLVMModules())
    {
        for (Module::global_iterator I = M.global_begin(), E = M.global_end(); I != E; ++I)
        {
            GlobalVariable *gvar = &*I;
            NodeID idx = getValueNode(gvar);
            NodeID obj = getObjectNode(gvar);

            setCurrentLocation(gvar, (SVFBasicBlock*) nullptr);
            addAddrEdge(obj, idx);

            if (gvar->hasInitializer())
            {
                Constant *C = gvar->getInitializer();
                DBOUT(DPAGBuild, outs() << "add global var node "
                      << LLVMUtil::dumpValue(gvar) << "\n");
                InitialGlobal(gvar, C, 0);
            }
        }


        /// initialize global functions
        for (Module::const_iterator I = M.begin(), E = M.end(); I != E; ++I)
        {
            const Function* fun = &*I;
            NodeID idx = getValueNode(fun);
            NodeID obj = getObjectNode(fun);

            DBOUT(DPAGBuild, outs() << "add global function node " << fun->getName().str() << "\n");
            setCurrentLocation(fun, (SVFBasicBlock*) nullptr);
            addAddrEdge(obj, idx);
        }

        // Handle global aliases (due to linkage of multiple bc files), e.g., @x = internal alias @y. We need to add a copy from y to x.
        for (Module::alias_iterator I = M.alias_begin(), E = M.alias_end(); I != E; I++)
        {
            const GlobalAlias* alias = &*I;
            NodeID dst = llvmModuleSet()->getValueNode(alias);
            NodeID src = llvmModuleSet()->getValueNode(alias->getAliasee());
            processCE(alias->getAliasee());
            setCurrentLocation(alias, (SVFBasicBlock*) nullptr);
            addCopyEdge(src, dst, CopyStmt::COPYVAL);
        }
    }
}

/*!
 * Visit alloca instructions
 * Add edge V (dst) <-- O (src), V here is a value node on PAG, O is object node on PAG
 */
void PAGBuilder::visitAllocaInst(AllocaInst &inst)
{

    // AllocaInst should always be a pointer type
    assert(SVFUtil::isa<PointerType>(inst.getType()));

    DBOUT(DPAGBuild,
          outs() << "process alloca " << LLVMUtil::dumpValue(&inst) << "\n");
    NodeID dst = getValueNode(&inst);

    NodeID src = getObjectNode(&inst);

    addAddrWithStackArraySz(src, dst, inst);

}

/*!
 * Visit phi instructions
 */
void PAGBuilder::visitPHINode(PHINode &inst)
{

    DBOUT(DPAGBuild,
          outs() << "process phi " << LLVMUtil::dumpValue(&inst) << "\n");

    NodeID dst = getValueNode(&inst);

    for (u32_t i = 0; i < inst.getNumIncomingValues(); ++i)
    {
        const Value* val = inst.getIncomingValue(i);
        const Instruction* incomingInst = SVFUtil::dyn_cast<Instruction>(val);
        bool matched = (incomingInst == nullptr ||
                        incomingInst->getFunction() == inst.getFunction());
        (void) matched; // Suppress warning of unused variable under release build
        assert(matched && "incomingInst's Function incorrect");
        const Instruction* predInst = &inst.getIncomingBlock(i)->back();
        const ICFGNode* icfgNode = llvmModuleSet()->getICFGNode(predInst);
        NodeID src = getValueNode(val);
        addPhiStmt(dst,src,icfgNode);
    }
}

/*
 * Visit load instructions
 */
void PAGBuilder::visitLoadInst(LoadInst &inst)
{
    DBOUT(DPAGBuild,
          outs() << "process load " << LLVMUtil::dumpValue(&inst) << "\n");

    NodeID dst = getValueNode(&inst);

    NodeID src = getValueNode(inst.getPointerOperand());
    const Type* loadedTy = inst.getType();
    if (NodeID fieldZero = getDirectAccessFieldZeroValVar(inst.getPointerOperand(), loadedTy))
        src = fieldZero;

    addLoadEdge(src, dst);
}

/*!
 * Visit store instructions
 */
void PAGBuilder::visitStoreInst(StoreInst &inst)
{
    // StoreInst itself should always not be a pointer type
    assert(!SVFUtil::isa<PointerType>(inst.getType()));

    DBOUT(DPAGBuild,
          outs() << "process store " << LLVMUtil::dumpValue(&inst) << "\n");

    NodeID dst = getValueNode(inst.getPointerOperand());
    const Type* storedTy = inst.getValueOperand()->getType();
    if (NodeID fieldZero = getDirectAccessFieldZeroValVar(inst.getPointerOperand(), storedTy))
        dst = fieldZero;

    NodeID src = getValueNode(inst.getValueOperand());

    addStoreEdge(src, dst);

}

/*!
 * Visit getelementptr instructions
 */
void PAGBuilder::visitGetElementPtrInst(GetElementPtrInst &inst)
{

    NodeID dst = getValueNode(&inst);
    // GetElementPtrInst should always be a pointer or a vector contains pointers
    // for now we don't handle vector type here
    if(SVFUtil::isa<VectorType>(inst.getType()))
    {
        addBlackHoleAddrEdge(dst);
        return;
    }

    assert(SVFUtil::isa<PointerType>(inst.getType()));

    DBOUT(DPAGBuild,
          outs() << "process gep " << LLVMUtil::dumpValue(&inst) << "\n");

    NodeID src = getValueNode(inst.getPointerOperand());

    AccessPath ap(0, llvmModuleSet()->getSVFType(inst.getSourceElementType()));
    bool constGep = computeGepOffset(&inst, ap);
    const llvm::GEPOperator* gepOp = SVFUtil::cast<llvm::GEPOperator>(&inst);
    if (hasNonZeroConstFirstIdx(gepOp))
        constGep = computeConstFirstIdxGepOffset(gepOp, ap);
    if (constGep && ap.getConstantStructFldIdx() == 0 && !Options::ModelArrays())
    {
        const Type* baseObjType =
            LLVMModuleSet::getLLVMModuleSet()->getTypeInference()->inferObjType(inst.getPointerOperand());
        if (const auto* arrTy = SVFUtil::dyn_cast<ArrayType>(baseObjType))
        {
            if (arrTy->getElementType()->isPointerTy())
            {
                addCopyEdge(src, dst, CopyStmt::COPYVAL);
                return;
            }
        }
    }
    addGepEdge(src, dst, ap, constGep);
}

/*
 * Visit cast instructions
 */
void PAGBuilder::visitCastInst(CastInst &inst)
{

    DBOUT(DPAGBuild,
          outs() << "process cast " << LLVMUtil::dumpValue(&inst) << "\n");
    NodeID dst = getValueNode(&inst);

    const Value* opnd = inst.getOperand(0);
    NodeID src = getValueNode(opnd);
    addCopyEdge(src, dst, getCopyKind(&inst));
}

/*!
 * Visit Binary Operator
 */
void PAGBuilder::visitBinaryOperator(BinaryOperator &inst)
{
    NodeID dst = getValueNode(&inst);
    assert(inst.getNumOperands() == 2 && "not two operands for BinaryOperator?");
    Value* op1 = inst.getOperand(0);
    NodeID op1Node = getValueNode(op1);
    Value* op2 = inst.getOperand(1);
    NodeID op2Node = getValueNode(op2);
    u32_t opcode = inst.getOpcode();
    addBinaryOPEdge(op1Node, op2Node, dst, opcode);
}

/*!
 * Visit Unary Operator
 */
void PAGBuilder::visitUnaryOperator(UnaryOperator &inst)
{
    NodeID dst = getValueNode(&inst);
    assert(inst.getNumOperands() == 1 && "not one operand for Unary instruction?");
    Value* opnd = inst.getOperand(0);
    NodeID src = getValueNode(opnd);
    u32_t opcode = inst.getOpcode();
    addUnaryOPEdge(src, dst, opcode);
}

/*!
 * Visit compare instruction
 */
void PAGBuilder::visitCmpInst(CmpInst &inst)
{
    NodeID dst = getValueNode(&inst);
    assert(inst.getNumOperands() == 2 && "not two operands for compare instruction?");
    Value* op1 = inst.getOperand(0);
    NodeID op1Node = getValueNode(op1);
    Value* op2 = inst.getOperand(1);
    NodeID op2Node = getValueNode(op2);
    u32_t predicate = inst.getPredicate();
    addCmpEdge(op1Node, op2Node, dst, predicate);
}


/*!
 * Visit select instructions
 */
void PAGBuilder::visitSelectInst(SelectInst &inst)
{

    DBOUT(DPAGBuild,
          outs() << "process select " << LLVMUtil::dumpValue(&inst) << "\n");

    NodeID dst = getValueNode(&inst);
    NodeID src1 = getValueNode(inst.getTrueValue());
    NodeID src2 = getValueNode(inst.getFalseValue());
    NodeID cond = getValueNode(inst.getCondition());
    /// Two operands have same incoming basic block, both are the current BB
    addSelectStmt(dst,src1,src2, cond);
}

void PAGBuilder::visitCallInst(CallInst &i)
{
    visitCallSite(&i);
}

void PAGBuilder::visitInvokeInst(InvokeInst &i)
{
    visitCallSite(&i);
}

void PAGBuilder::visitCallBrInst(CallBrInst &i)
{
    visitCallSite(&i);
}

/*
 * Visit callsites
 */
void PAGBuilder::visitCallSite(CallBase* cs)
{

    // skip llvm intrinsics
    if(isIntrinsicInst(cs))
        return;

    DBOUT(DPAGBuild,
          outs() << "process callsite " << LLVMUtil::dumpValue(cs) << "\n");

    CallICFGNode* callBlockNode = llvmModuleSet()->getCallICFGNode(cs);
    RetICFGNode* retBlockNode = llvmModuleSet()->getRetICFGNode(cs);

    pag->addCallSite(callBlockNode);

    /// Collect callsite arguments and returns
    for (u32_t i = 0; i < cs->arg_size(); i++)
        pag->addCallSiteArgs(
            callBlockNode,
            pag->getValVar(getValueNode(cs->getArgOperand(i))));

    if(!cs->getType()->isVoidTy())
        pag->addCallSiteRets(retBlockNode,pag->getValVar(getValueNode(cs)));

    if (const auto* call = SVFUtil::dyn_cast<CallInst>(cs))
        addAggregateCallFields(call);

    if (callBlockNode->isVirtualCall())
    {
        const Value* value = cppUtil::getVCallVtblPtr(cs);
        callBlockNode->setVtablePtr(pag->getGNode(getValueNode(value)));
    }
    if (const Function *callee = LLVMUtil::getCallee(cs))
    {
        if (LLVMUtil::isExtCall(callee))
        {
            handleExtCall(cs, callee);
        }
        else
        {
            handleDirectCall(cs, callee);
        }
    }
    else
    {
        //If the callee was not identified as a function (null F), this is indirect.
        handleIndCall(cs);
    }
}

/*!
 * Visit return instructions of a function
 */
void PAGBuilder::visitReturnInst(ReturnInst &inst)
{

    // ReturnInst itself should always not be a pointer type
    assert(!SVFUtil::isa<PointerType>(inst.getType()));

    DBOUT(DPAGBuild,
          outs() << "process return " << LLVMUtil::dumpValue(&inst) << "\n");

    addAggregateReturnStores(inst);

    if(Value* src = inst.getReturnValue())
    {
        const FunObjVar *F = llvmModuleSet()->getFunObjVar(inst.getParent()->getParent());

        NodeID rnF = getReturnNode(F);
        NodeID vnS = getValueNode(src);
        const ICFGNode* icfgNode = llvmModuleSet()->getICFGNode(&inst);
        //vnS may be null if src is a null ptr
        addPhiStmt(rnF,vnS,icfgNode);
    }
}


/// Return the type at a constant aggregate path, including fixed vector lanes.
static const Type* getAggregateFieldType(const Type* type,
        const std::vector<unsigned>& indices)
{
    for (unsigned index : indices)
    {
        if (const auto* structure = SVFUtil::dyn_cast<StructType>(type))
        {
            if (index >= structure->getNumElements())
                return nullptr;
            type = structure->getElementType(index);
        }
        else if (const auto* array = SVFUtil::dyn_cast<ArrayType>(type))
        {
            if (index >= array->getNumElements())
                return nullptr;
            type = array->getElementType();
        }
        else if (const auto* vector = SVFUtil::dyn_cast<llvm::FixedVectorType>(type))
        {
            if (index >= vector->getNumElements())
                return nullptr;
            type = vector->getElementType();
        }
        else
            return nullptr;
    }
    return type;
}

/// Return the selected fixed-vector lane, or no lane for other vector types,
/// variable indices and out-of-range indices.
static std::optional<unsigned> getFixedVectorLane(const Type* type,
        const Value* index)
{
    const auto* vector = SVFUtil::dyn_cast<llvm::FixedVectorType>(type);
    const auto* constant = SVFUtil::dyn_cast<ConstantInt>(index);
    if (!vector || !constant ||
            constant->getValue().uge(vector->getNumElements()))
        return std::nullopt;
    return static_cast<unsigned>(constant->getZExtValue());
}

/// Describe one field definition without emitting any PAG statements.
bool PAGBuilder::getAggregateFieldOperands(const AggregateFieldKey& field,
        std::vector<AggregateFieldKey>& operands)
{
    const Value* value = field.first;
    const AggregateField& path = field.second;
    if (path.empty())
        return value->getType()->isPointerTy() && !SVFUtil::isa<ConstantExpr>(value) &&
               !SVFUtil::isa<UndefValue>(value) && llvmModuleSet()->hasValueNode(value);
    // insertvalue and insertelement replace one field. For example, in
    //   %b = insertvalue {ptr, ptr} %a, ptr %q, 1
    // field {1} of %b is %q, and field {0} of %b is field {0} of %a.
    const Value* original = nullptr;
    const Value* inserted = nullptr;
    AggregateField insertedPath;
    if (const auto* insert = SVFUtil::dyn_cast<InsertValueInst>(value))
    {
        original = insert->getAggregateOperand();
        inserted = insert->getInsertedValueOperand();
        insertedPath.assign(insert->idx_begin(), insert->idx_end());
    }
    else if (const auto* insert = SVFUtil::dyn_cast<InsertElementInst>(value))
    {
        const auto lane = getFixedVectorLane(insert->getType(),
                                             insert->getOperand(2));
        if (!lane)
            return false;
        original = insert->getOperand(0);
        inserted = insert->getOperand(1);
        insertedPath = {*lane};
    }

    if (inserted)
    {
        const size_t commonLength = std::min(insertedPath.size(), path.size());
        if (!std::equal(insertedPath.begin(), insertedPath.begin() + commonLength, path.begin()))
            operands.emplace_back(original, path);
        else if (insertedPath.size() <= path.size())
            operands.emplace_back(inserted,
                                  AggregateField(path.begin() + insertedPath.size(), path.end()));
        else
            return false;
    }
    else if (const auto* extract = SVFUtil::dyn_cast<ExtractValueInst>(value))
    {
        AggregateField outer(extract->idx_begin(), extract->idx_end());
        outer.insert(outer.end(), path.begin(), path.end());
        operands.emplace_back(extract->getAggregateOperand(), std::move(outer));
    }
    else if (const auto* phi = SVFUtil::dyn_cast<PHINode>(value))
    {
        for (const Value* incoming : phi->incoming_values())
            operands.emplace_back(incoming, path);
    }
    else if (const auto* select = SVFUtil::dyn_cast<SelectInst>(value))
    {
        if (!select->getCondition()->getType()->isIntegerTy(1))
            return false;
        operands.emplace_back(select->getTrueValue(), path);
        operands.emplace_back(select->getFalseValue(), path);
    }
    else if (const auto* freeze = SVFUtil::dyn_cast<FreezeInst>(value))
        operands.emplace_back(freeze->getOperand(0), path);
    else if (const auto* shuffle = SVFUtil::dyn_cast<ShuffleVectorInst>(value))
    {
        const auto* vector = SVFUtil::dyn_cast<llvm::FixedVectorType>(shuffle->getOperand(0)->getType());
        if (!vector || path.size() != 1)
            return false;
        int index = shuffle->getMaskValue(path.front());
        if (index < 0)
            return false;
        unsigned width = vector->getNumElements();
        operands.emplace_back(shuffle->getOperand(static_cast<unsigned>(index) / width),
                              AggregateField{static_cast<unsigned>(index) % width});
    }
    else if (const auto* constant = SVFUtil::dyn_cast<Constant>(value))
    {
        for (unsigned index : path)
        {
            constant = constant->getAggregateElement(index);
            if (!constant)
                return false;
        }
        operands.emplace_back(constant, AggregateField{});
    }
    else
        // Aggregate arguments, calls and loads need their own field interfaces.
        return false;
    return !operands.empty();
}

/*!
 * Return the node for (aggregate, indices), reusing cached fields.
 * Unsupported dependencies return false without changing PAG or node.
 *
 * Here, the field node for (%a, {0}) copies %p; %x copies that node:
 *   define ptr @field(ptr %p) {
 *     %a = insertvalue { ptr } poison, ptr %p, 0
 *     %x = extractvalue { ptr } %a, 0
 *     ret ptr %x
 *   }
 */
bool PAGBuilder::getAggregateFieldNode(const Value* aggregate,
                                       const AggregateField& indices, NodeID& node)
{
    const AggregateFieldKey root{aggregate, indices};
    // Discovery order keeps field NodeIDs stable across -write-ander and
    // -read-ander runs; Value-pointer hash order can swap their points-to sets.
    std::vector<std::pair<AggregateFieldKey, std::vector<AggregateFieldKey>>>
    definitions;
    Set<AggregateFieldKey> discovered;
    std::vector<AggregateFieldKey> worklist{root};
    while (!worklist.empty())
    {
        AggregateFieldKey field = std::move(worklist.back());
        worklist.pop_back();
        if (aggregateFieldNodes.count(field) ||
                !discovered.insert(field).second)
            continue;
        const Type* type = getAggregateFieldType(field.first->getType(), field.second);
        if (!type || !type->isPointerTy())
            return false;
        definitions.emplace_back(field, std::vector<AggregateFieldKey>());
        auto& operands = definitions.back().second;
        if (!getAggregateFieldOperands(field, operands))
            return false;
        worklist.insert(worklist.end(), operands.begin(), operands.end());
    }

    // Validate the entire dependency graph before changing PAG. Allocate every
    // field before wiring definitions, including loop-carried Phi/Select cycles.
    for (const auto& definition : definitions)
    {
        const AggregateFieldKey& field = definition.first;
        NodeID id;
        if (field.second.empty())
            id = getValueNode(field.first);
        else if (SVFUtil::isa<Constant>(field.first))
            id = getValueNode(definition.second.front().first);
        else
        {
            const auto* producer = SVFUtil::cast<Instruction>(field.first);
            const Type* type = getAggregateFieldType(producer->getType(), field.second);
            id = NodeIDAllocator::get()->allocateValueId();
            pag->addValNode(id, llvmModuleSet()->getSVFType(type),
                            llvmModuleSet()->getICFGNode(producer));
            llvmModuleSet()->addToSVFVar2LLVMValueMap(producer, pag->getGNode(id));
        }
        aggregateFieldNodes.emplace(field, id);
    }

    const Value* savedValue = curVal;
    const SVFBasicBlock* savedBB = curBB;
    for (const auto& definition : definitions)
    {
        const AggregateFieldKey& field = definition.first;
        if (field.second.empty() || SVFUtil::isa<Constant>(field.first))
            continue;
        const auto* producer = SVFUtil::cast<Instruction>(field.first);
        const auto& operands = definition.second;
        NodeID dst = aggregateFieldNodes.at(field);
        setCurrentLocation(producer, producer->getParent());
        if (const auto* phi = SVFUtil::dyn_cast<PHINode>(producer))
        {
            for (unsigned i = 0; i < operands.size(); ++i)
                addPhiStmt(dst, aggregateFieldNodes.at(operands[i]),
                           llvmModuleSet()->getICFGNode(phi->getIncomingBlock(i)->getTerminator()));
        }
        else if (const auto* select = SVFUtil::dyn_cast<SelectInst>(producer))
            addSelectStmt(dst, aggregateFieldNodes.at(operands[0]),
                          aggregateFieldNodes.at(operands[1]), getValueNode(select->getCondition()));
        else
            addCopyEdge(aggregateFieldNodes.at(operands.front()), dst, CopyStmt::COPYVAL);
    }
    setCurrentLocation(savedValue, savedBB);
    node = aggregateFieldNodes.at(root);
    return true;
}

/// Require a returning, nonvariadic definition whose uses are all ordinary
/// direct calls with matching types, so each call can pass the output pointers.
static bool canModelAggregateReturn(const Function* fun)
{
    if (!fun || LLVMUtil::isExtCall(fun) || fun->isVarArg() ||
            fun->doesNotReturn() || !fun->getReturnType()->isAggregateType() ||
            fun->hasAddressTaken())
        return false;
    for (const User* user : fun->users())
    {
        const auto* call = SVFUtil::dyn_cast<CallInst>(user);
        if (!call || call->getCalledFunction() != fun ||
                call->getFunctionType() != fun->getFunctionType())
            return false;
    }
    return true;
}

/// Discover demanded fields and preallocate output parameters, slots and
/// snapshots before visiting instructions. See the aggregate return example
/// in PAGBuilder.h.
void PAGBuilder::initialiseAggregateReturns()
{
    const auto demands = discoverAggregateReturnFields();
    const SVFType* pointerType = llvmModuleSet()->getSVFType(
                                     PointerType::getUnqual(llvmModuleSet()->getContext()));
    // Serialized points-to sets use NodeIDs. Allocate in function order,
    // independent of pointer-keyed hash table iteration.
    for (const Function* fun : llvmModuleSet()->getFunctionSet())
    {
        auto found = demands.find(fun);
        if (found == demands.end())
            continue;
        createAggregateReturnParams(fun, found->second, pointerType);
        createAggregateCallSlots(fun, pointerType);
    }
}

/// Find the fields of each callee's returned aggregate that callers extract,
/// such as field {0} of make in the aggregate return example. Paths that
/// getAggregateFieldOperands cannot follow are skipped; getAggregateFieldNode
/// later decides which extracted fields are modeled.
PAGBuilder::AggregateReturnFields
PAGBuilder::discoverAggregateReturnFields()
{
    std::vector<AggregateFieldKey> worklist;
    for (Module& module : llvmModuleSet()->getLLVMModules())
        for (const Function& fun : module)
            for (const BasicBlock& bb : fun)
                for (const Instruction& inst : bb)
                {
                    if (auto field = getExtractedField(inst))
                        worklist.push_back(std::move(*field));
                }

    // Discover callee demands without materializing local field definitions.
    // Calls cross into return operands; other producers use the shared grammar.
    AggregateReturnFields demands;
    Set<AggregateFieldKey> visited;
    while (!worklist.empty())
    {
        AggregateFieldKey field = std::move(worklist.back());
        worklist.pop_back();
        if (!visited.insert(field).second || field.second.empty())
            continue;
        if (const auto* call = SVFUtil::dyn_cast<CallInst>(field.first))
        {
            const Function* callee = call->getCalledFunction();
            if (!canModelAggregateReturn(callee) ||
                    !demands[callee].insert(field.second).second)
                continue;
            for (const BasicBlock& bb : *callee)
                if (const auto* ret = SVFUtil::dyn_cast<ReturnInst>(bb.getTerminator()))
                    if (ret->getReturnValue())
                        worklist.emplace_back(ret->getReturnValue(), field.second);
        }
        else
        {
            std::vector<AggregateFieldKey> operands;
            if (getAggregateFieldOperands(field, operands))
                worklist.insert(worklist.end(), operands.begin(), operands.end());
        }
    }
    return demands;
}

/// Add one output parameter to fun for each demanded field, in field-path
/// order (out_obj in the aggregate return example). The LLVM signature does
/// not change.
void PAGBuilder::createAggregateReturnParams(const Function* fun,
        const std::set<AggregateField>& fields, const SVFType* pointerType)
{
    FunObjVar* svfFun =
        const_cast<FunObjVar*>(llvmModuleSet()->getFunObjVar(fun));
    const FunEntryICFGNode* entry = pag->getICFG()->getFunEntryICFGNode(svfFun);
    auto& params = aggregateReturnParams[fun];
    for (const AggregateField& field : fields)
    {
        NodeID id = NodeIDAllocator::get()->allocateValueId();
        pag->addArgValNode(id, svfFun->arg_size(), entry, svfFun, pointerType);
        auto* arg = SVFUtil::cast<ArgValVar>(pag->getGNode(id));
        svfFun->addArgument(arg);
        // Like RetValPN, the synthetic parameter uses its function as a
        // diagnostic source; it does not add or replace an LLVM argument.
        llvmModuleSet()->addToSVFVar2LLVMValueMap(fun, arg);
        arg->setName("aggregate_return_" + std::to_string(arg->getArgNo()));
        params.emplace(field, id);
    }
}

/// At every call to fun, create a slot, its address and its snapshot for each
/// output parameter (obj, A and V in the aggregate return example). The
/// address is defined at the call, and the snapshot is loaded at the
/// instruction after the call.
void PAGBuilder::createAggregateCallSlots(const Function* fun,
        const SVFType* pointerType)
{
    const auto& params = aggregateReturnParams.at(fun);
    // LLVM use-list order can change on bitcode reload. Order calls by
    // their ICFG IDs so each call receives the same slot IDs on readback.
    std::vector<const CallInst*> calls;
    for (const User* user : fun->users())
        calls.push_back(SVFUtil::cast<CallInst>(user));
    std::sort(calls.begin(), calls.end(), [this](const CallInst* lhs,
              const CallInst* rhs)
    {
        return llvmModuleSet()->getCallICFGNode(lhs)->getId() <
               llvmModuleSet()->getCallICFGNode(rhs)->getId();
    });
    const Value* savedValue = curVal;
    const SVFBasicBlock* savedBB = curBB;
    // Include calls with unused results to keep actual/formal lists aligned.
    for (const CallInst* call : calls)
    {
        std::vector<const Instruction*> next;
        LLVMUtil::getNextInsts(call, next);
        assert(next.size() == 1 && "ordinary call must have one continuation");
        const Instruction* continuation = next.front();
        auto& args = aggregateCallArgs[call];
        ICFGNode* callNode = llvmModuleSet()->getCallICFGNode(call);
        ICFGNode* resumeNode = llvmModuleSet()->getICFGNode(continuation);
        for (const auto& param : params)
        {
            // DummyObjVar keeps the static slot nonlocal to the callee
            // in MemSSA. Later extracts read the SSA snapshot rather
            // than the reused slot contents.
            NodeID object = pag->addDummyObjNode(pointerType);
            pag->getAllFieldsObjVars(object).set(object);
            pag->getObjTypeInfo(object)->setNumOfElements(1);
            pag->getObjTypeInfo(object)->setByteSizeOfObj(
                pointerType->getByteSize());
            NodeID address = pag->addDummyValNode(
                                 NodeIDAllocator::get()->allocateValueId(), callNode);
            NodeID value = pag->addDummyValNode(
                               NodeIDAllocator::get()->allocateValueId(), resumeNode);
            args.emplace(param.first, address);
            // Call fields use the same identity as local aggregate fields.
            assert(!aggregateFieldNodes.count({call, param.first}) &&
                   "call field registered twice");
            aggregateFieldNodes.emplace(
                AggregateFieldKey{call, param.first}, value);
            setCurrentLocation(call, call->getParent());
            addAddrEdge(object, address);
            // Snapshots must precede field statements at the continuation,
            // even when LLVM block order differs from dominance order.
            setCurrentLocation(continuation, continuation->getParent());
            addLoadEdge(address, value);
        }
    }
    setCurrentLocation(savedValue, savedBB);
}

/// Append the slot addresses of call as actual output arguments and pass each
/// to the callee's output parameter. createAggregateCallSlots has already
/// created the slots, their addresses and the snapshot loads.
void PAGBuilder::addAggregateCallFields(const CallInst* call)
{
    auto found = aggregateCallArgs.find(call);
    if (found == aggregateCallArgs.end())
        return;
    CallICFGNode* callNode = llvmModuleSet()->getCallICFGNode(call);
    const FunObjVar* callee = llvmModuleSet()->getFunObjVar(call->getCalledFunction());
    FunEntryICFGNode* entry = pag->getICFG()->getFunEntryICFGNode(callee);
    const auto& params = aggregateReturnParams.at(call->getCalledFunction());
    for (const auto& arg : found->second)
    {
        pag->addCallSiteArgs(callNode, pag->getValVar(arg.second));
        addCallEdge(arg.second, params.at(arg.first), callNode, entry);
    }
}

/// Store shared field nodes into the callee's output parameters. An unsupported
/// field gets its own fallback; supported siblings keep their shared definitions.
void PAGBuilder::addAggregateReturnStores(ReturnInst& inst)
{
    auto found = aggregateReturnParams.find(inst.getFunction());
    if (found == aggregateReturnParams.end() || !inst.getReturnValue())
        return;
    // Keep each store on its own return path, before the shared function exit.
    ICFGNode* location = llvmModuleSet()->getICFGNode(&inst);
    for (const auto& field : found->second)
    {
        NodeID value;
        if (!getAggregateFieldNode(inst.getReturnValue(), field.first, value))
        {
            value = pag->addDummyValNode(NodeIDAllocator::get()->allocateValueId(), location);
            addBlackHoleAddrEdge(value);
        }
        addStoreEdge(value, field.second);
    }
}

/// Get the aggregate and field path that a pointer extractvalue, or a pointer
/// extractelement with a constant index, reads. For example,
///   %x = extractvalue {ptr, ptr} %a, 0
/// reads field {0} of %a.
std::optional<PAGBuilder::AggregateFieldKey>
PAGBuilder::getExtractedField(const Instruction& inst)
{
    if (!inst.getType()->isPointerTy())
        return std::nullopt;
    if (const auto* extract = SVFUtil::dyn_cast<ExtractValueInst>(&inst))
    {
        return AggregateFieldKey
        {
            extract->getAggregateOperand(),
            AggregateField(extract->idx_begin(), extract->idx_end())};
    }
    const auto* extract = SVFUtil::dyn_cast<ExtractElementInst>(&inst);
    if (!extract)
        return std::nullopt;
    const auto lane = getFixedVectorLane(extract->getVectorOperandType(),
                                         extract->getIndexOperand());
    if (!lane)
        return std::nullopt;
    return AggregateFieldKey{extract->getVectorOperand(),
                             AggregateField{*lane}};
}

/// Copy an extracted pointer from its shared field definition. Unsupported
/// fields keep the existing black-hole fallback.
void PAGBuilder::addExtractedFieldCopy(Instruction& inst)
{
    NodeID dst = getValueNode(&inst);
    const auto field = getExtractedField(inst);
    NodeID src;
    if (field && getAggregateFieldNode(field->first, field->second, src))
        addCopyEdge(src, dst, CopyStmt::COPYVAL);
    else
        addBlackHoleAddrEdge(dst);
}

/*!
 * Extract a pointer from a register aggregate using its shared field definition.
 * For example:
 *   %a = insertvalue {ptr} poison, ptr %p, 0
 *   %b = insertvalue {ptr} poison, ptr %q, 0
 *   %s = select i1 %cond, {ptr} %a, {ptr} %b
 *   %r = extractvalue {ptr} %s, 0
 *
 * getAggregateFieldNode(%s, {0}, field) creates field copies at %a and %b and
 * a SelectStmt with %cond at %s. This visitor adds one CopyStmt from field to
 * %r. Further extracts of %s's field 0 reuse that definition. Unsupported
 * fields keep the existing black-hole fallback.
 */
void PAGBuilder::visitExtractValueInst(ExtractValueInst &inst)
{
    addExtractedFieldCopy(inst);
}

/*!
 * Extract a constant pointer lane using the same field model as extractvalue.
 * For example:
 *   %a = insertelement <2 x ptr> poison, ptr %p, i32 0
 *   %b = insertelement <2 x ptr> poison, ptr %q, i32 0
 *   %s = select i1 %cond, <2 x ptr> %a, <2 x ptr> %b
 *   %r = extractelement <2 x ptr> %s, i32 0
 *
 * Lane 0 is AggregateField{0}: its copies and conditional SelectStmt are defined
 * at %a, %b and %s, then this visitor copies the lane into %r. Dynamic indices,
 * scalable vectors and unsupported lane definitions keep the existing fallback.
 */
void PAGBuilder::visitExtractElementInst(ExtractElementInst &inst)
{
    addExtractedFieldCopy(inst);
}

/*!
 * Branch and switch instructions are treated as UnaryOP
 * br %cmp label %if.then, label %if.else
 */
void PAGBuilder::visitBranchInst(BranchInst &inst)
{
    NodeID brinst = getValueNode(&inst);
    NodeID cond;
    if (inst.isConditional())
        cond = getValueNode(inst.getCondition());
    else
        cond = pag->getNullPtr();

    assert(inst.getNumSuccessors() <= 2 && "if/else has more than two branches?");

    BranchStmt::SuccAndCondPairVec successors;
    std::vector<const Instruction*> nextInsts;
    LLVMUtil::getNextInsts(&inst, nextInsts);
    u32_t branchID = 0;
    for (const Instruction* succInst : nextInsts)
    {
        assert(branchID <= 1 && "if/else has more than two branches?");
        const ICFGNode* icfgNode = llvmModuleSet()->getICFGNode(succInst);
        successors.push_back(std::make_pair(icfgNode, 1-branchID));
        branchID++;
    }
    addBranchStmt(brinst, cond, successors);
    /// set conditional svf var
    if (inst.isConditional())
    {
        for (auto& edge : llvmModuleSet()->getICFGNode(&inst)->getOutEdges())
        {
            if (IntraCFGEdge* intraEdge = SVFUtil::dyn_cast<IntraCFGEdge>(edge))
            {
                intraEdge->setConditionVar(pag->getGNode(cond));
            }
        }
    }
}


/**
 * See more: https://github.com/SVF-tools/SVF/pull/1191
 *
 * Given the code:
 *
 * switch (a) {
 *   case 0: printf("0\n"); break;
 *   case 1:
 *   case 2:
 *   case 3: printf("a >=1 && a <= 3\n"); break;
 *   case 4:
 *   case 6:
 *   case 7:  printf("a >= 4 && a <=7\n"); break;
 *   default: printf("a < 0 || a > 7"); break;
 * }
 *
 * Generate the IR:
 *
 * switch i32 %0, label %sw.default [
 *  i32 0, label %sw.bb
 *  i32 1, label %sw.bb1
 *  i32 2, label %sw.bb1
 *  i32 3, label %sw.bb1
 *  i32 4, label %sw.bb3
 *  i32 6, label %sw.bb3
 *  i32 7, label %sw.bb3
 * ]
 *
 * We can get every case basic block and related case value:
 * [
 *   {%sw.default, -1},
 *   {%sw.bb, 0},
 *   {%sw.bb1, 1},
 *   {%sw.bb1, 2},
 *   {%sw.bb1, 3},
 *   {%sw.bb3, 4},
 *   {%sw.bb3, 6},
 *   {%sw.bb3, 7},
 * ]
 * Note: default case value is nullptr
 */
/// Preserve LLVM switch destinations and case values in BranchStmt.
void PAGBuilder::visitSwitchInst(SwitchInst &inst)
{
    NodeID brinst = getValueNode(&inst);
    NodeID cond = getValueNode(inst.getCondition());

    BranchStmt::SuccAndCondPairVec successors;
    std::vector<const Instruction*> nextInsts;
    // Resolve each LLVM successor to its first non-intrinsic instruction.
    LLVMUtil::getNextInsts(&inst, nextInsts);

    // Record default first and -1 is the getSuccessorCondValue(default iter, usually 0)
    successors.emplace_back(llvmModuleSet()->getICFGNode(nextInsts.front()), -1);

    // switch (x) {
    // case 1:
    // case 2: work(); break;
    // default: other(); break;
    // }
    // Both cases jump to the same call instruction, work(). Keep two records
    // for that call's ICFG node: one with case value 1, one with case value 2.
    // findCaseDest() returns nullptr for a block shared by multiple cases.
    // Read the value from each case, not from its destination block.
    for (const auto& switchCase : inst.cases())
    {
        const ConstantInt* condVal = switchCase.getCaseValue();
        s64_t val = -1;
        if (condVal->getBitWidth() <= 64)
            val = LLVMUtil::getIntegerValue(condVal).first;
        // In the example, both cases resolve to the same call to work().
        const Instruction* succInst = nextInsts[switchCase.getSuccessorIndex()];
        const ICFGNode* icfgNode = llvmModuleSet()->getICFGNode(succInst);
        successors.push_back(std::make_pair(icfgNode, val));
    }
    addBranchStmt(brinst, cond, successors);
    /// set conditional svf var
    for (auto& edge : llvmModuleSet()->getICFGNode(&inst)->getOutEdges())
    {
        if (IntraCFGEdge* intraEdge = SVFUtil::dyn_cast<IntraCFGEdge>(edge))
        {
            intraEdge->setConditionVar(pag->getGNode(cond));
        }
    }
}


///   %ap = alloca %struct.va_list
///  %ap2 = bitcast %struct.va_list* %ap to i8*
/// ; Read a single integer argument from %ap2
/// %tmp = va_arg i8* %ap2, i32 (VAArgInst)
/// TODO: for now, create a copy edge from %ap2 to %tmp, we assume here %tmp should point to the n-th argument of the var_args
void PAGBuilder::visitVAArgInst(VAArgInst &inst)
{
    NodeID dst = getValueNode(&inst);
    Value* opnd = inst.getPointerOperand();
    NodeID src = getValueNode(opnd);
    addCopyEdge(src, dst, CopyStmt::COPYVAL);
}

/// <result> = freeze ty <val>
/// If <val> is undef or poison, ‘freeze’ returns an arbitrary, but fixed value of type `ty`
/// Otherwise, this instruction is a no-op and returns the input <val>
/// For now, we assume <val> is never a poison or undef.
void PAGBuilder::visitFreezeInst(FreezeInst &inst)
{
    NodeID dst = getValueNode(&inst);
    for (u32_t i = 0; i < inst.getNumOperands(); i++)
    {
        Value* opnd = inst.getOperand(i);
        NodeID src = getValueNode(opnd);
        addCopyEdge(src, dst, CopyStmt::COPYVAL);
    }
}


/*!
 * Add the constraints for a direct, non-external call.
 */
void PAGBuilder::handleDirectCall(CallBase* cs, const Function *F)
{

    assert(F);
    CallICFGNode* callICFGNode = llvmModuleSet()->getCallICFGNode(cs);
    const FunObjVar* svffun = llvmModuleSet()->getFunObjVar(F);
    DBOUT(DPAGBuild, outs() << "handle direct call " << LLVMUtil::dumpValue(cs)
          << " callee " << F->getName().str() << "\n");

    //Only handle the ret.val. if it's used as a ptr.
    NodeID dstrec = getValueNode(cs);
    //Does it actually return a ptr?
    if (!cs->getType()->isVoidTy())
    {
        NodeID srcret = getReturnNode(svffun);
        FunExitICFGNode* exitICFGNode = pag->getICFG()->getFunExitICFGNode(svffun);
        addRetEdge(srcret, dstrec,callICFGNode, exitICFGNode);
    }
    //Iterators for the actual and formal parameters
    u32_t itA = 0, ieA = cs->arg_size();
    Function::const_arg_iterator itF = F->arg_begin(), ieF = F->arg_end();
    //Go through the fixed parameters.
    DBOUT(DPAGBuild, outs() << "      args:");
    for (; itF != ieF; ++itA, ++itF)
    {
        //Some programs (e.g. Linux kernel) leave unneeded parameters empty.
        if (itA == ieA)
        {
            DBOUT(DPAGBuild, outs() << " !! not enough args\n");
            break;
        }
        const Value* AA = cs->getArgOperand(itA), *FA = &*itF; //current actual/formal arg

        DBOUT(DPAGBuild, outs() << "process actual parm "
              << LLVMUtil::dumpValue(AA) << "\n");

        NodeID dstFA = getValueNode(FA);
        NodeID srcAA = getValueNode(AA);
        FunEntryICFGNode* entry = pag->getICFG()->getFunEntryICFGNode(svffun);
        addCallEdge(srcAA, dstFA, callICFGNode, entry);
    }
    //Any remaining actual args must be varargs.
    if (F->isVarArg())
    {
        NodeID vaF = getVarargNode(svffun);
        DBOUT(DPAGBuild, outs() << "\n      varargs:");
        for (; itA != ieA; ++itA)
        {
            const Value* AA = cs->getArgOperand(itA);
            NodeID vnAA = getValueNode(AA);
            FunEntryICFGNode* entry = pag->getICFG()->getFunEntryICFGNode(svffun);
            addCallEdge(vnAA,vaF, callICFGNode,entry);
        }
    }
    if(itA != ieA)
    {
        /// FIXME: this assertion should be placed for correct checking except
        /// bug program like 188.ammp, 300.twolf
        writeWrnMsg("too many args to non-vararg func.");
        writeWrnMsg("(" + callICFGNode->getSourceLoc() + ")");

    }
}

/*!
 * Example 1:

    %0 = getelementptr inbounds %struct.outer, %struct.inner %base, i32 0, i32 0
    call void @llvm.memcpy(ptr %inner, ptr %0, i64 24, i1 false)
    The base value for %0 is %base.
    Note: the %base is recognized as the base value if the offset (field index) is 0

 * Example 2:
 *     https://github.com/SVF-tools/SVF/issues/1650
       https://github.com/SVF-tools/SVF/pull/1652

    @i1 = dso_local global %struct.inner { i32 0, ptr @f1, ptr @f2 }
    @n1 = dso_local global %struct.outer { i32 0, ptr @i1 }

    %inner = alloca %struct.inner
    %0 = load ptr, ptr getelementptr inbounds (%struct.outer, ptr @n1, i32 0, i32 1)
    call void @llvm.memcpy(ptr %inner, ptr %0, i64 24, i1 false)

    The base value for %0 is @i1

  * Example 3:
  *
    @conststruct = internal global <{ [40 x i8], [4 x i8], [4 x i8], [2512 x i8] }>
        <{ [40 x i8] undef, [4 x i8] zeroinitializer, [4 x i8] undef, [2512 x i8] zeroinitializer }>, align 8

    %0 = load ptr, ptr getelementptr inbounds (<{ [40 x i8], [4 x i8], [4 x i8], [2512 x i8] }>,
         ptr @conststruct, i64 0, i32 0, i64 16)

    The base value for %0 is still %0
 */
const Value* PAGBuilder::getBaseValueForExtArg(const Value* V)
{
    const Value*  value = stripAllCasts(V);
    assert(value && "null ptr?");
    auto getGlobalFieldFromByteOffset =
        [this](const GlobalVariable* glob, int64_t byteOffset) -> const Value*
    {
        if (!glob || !glob->hasInitializer())
            return nullptr;

        auto* initializer = SVFUtil::dyn_cast<ConstantStruct>(glob->getInitializer());
        auto* structType = SVFUtil::dyn_cast<StructType>(glob->getValueType());
        if (!initializer || !structType)
            return nullptr;

        DataLayout* dataLayout = getDataLayout(llvmModuleSet()->getMainLLVMModule());
        const StructLayout* layout =
        dataLayout->getStructLayout(const_cast<StructType*>(structType));
        for (u32_t fieldIdx = 0; fieldIdx < initializer->getNumOperands(); ++fieldIdx)
        {
            if (layout->getElementOffset(fieldIdx) != static_cast<uint64_t>(byteOffset))
                continue;
            if (auto* ptrValue =
                    SVFUtil::dyn_cast<llvm::GlobalVariable>(initializer->getOperand(fieldIdx)))
                return ptrValue;
            return nullptr;
        }
        return nullptr;
    };

    if(const GetElementPtrInst* gep = SVFUtil::dyn_cast<GetElementPtrInst>(value))
    {
        APOffset totalidx = 0;
        for (bridge_gep_iterator gi = bridge_gep_begin(gep), ge = bridge_gep_end(gep); gi != ge; ++gi)
        {
            if(const ConstantInt* op = SVFUtil::dyn_cast<ConstantInt>(gi.getOperand()))
                totalidx += LLVMUtil::getIntegerValue(op).first;
        }
        if(totalidx == 0 && !SVFUtil::isa<StructType>(value->getType()))
            value = gep->getPointerOperand();
    }
    else if (const LoadInst* load = SVFUtil::dyn_cast<LoadInst>(value))
    {
        const Value* loadP = load->getPointerOperand();
        if (const GetElementPtrInst* gep = SVFUtil::dyn_cast<GetElementPtrInst>(loadP))
        {
            DataLayout* dataLayout = getDataLayout(llvmModuleSet()->getMainLLVMModule());
            llvm::APInt byteOffset(dataLayout->getIndexSizeInBits(gep->getPointerAddressSpace()), 0, true);
            const bool hasByteOffset = dataLayout && gep->accumulateConstantOffset(*dataLayout, byteOffset);

            const Value * pointer_operand = gep->getPointerOperand();
            if (auto *glob = SVFUtil::dyn_cast<GlobalVariable>(pointer_operand))
            {
                if (hasByteOffset)
                {
                    if (const Value* ptrValue = getGlobalFieldFromByteOffset(glob, byteOffset.getSExtValue()))
                        return ptrValue;
                }
            }
            else if (hasByteOffset && !byteOffset.isNegative() &&
                     SVFUtil::isa<AllocaInst>(pointer_operand) && load->getType()->isPointerTy())
            {
                const u64_t offset = byteOffset.getZExtValue();
                const u64_t accessBytes = dataLayout->getPointerSize(gep->getPointerAddressSpace());

                auto isCoveredByMemcpy = [offset, accessBytes](const CallBase* cs) -> bool
                {
                    if (cs->arg_size() < 3)
                        return false;

                    const auto* copySize = SVFUtil::dyn_cast<ConstantInt>(cs->getArgOperand(2));
                    if (!copySize)
                    {
                        return false;
                    }

                    const u64_t copyBytes = copySize->getZExtValue();
                    return copyBytes >= accessBytes && copyBytes - accessBytes >= offset;
                };

                auto hasInterveningWrite = [load](const Instruction* from) -> bool
                {
                    if (from->getParent() != load->getParent() || !from->comesBefore(load))
                        return true;

                    auto it = from->getIterator();
                    const auto end = load->getIterator();
                    while (++it != end)
                    {
                        if (it->mayWriteToMemory())
                            return true;
                    }
                    return false;
                };

                for (const auto& use : pointer_operand->users())
                {
                    const auto* cs = SVFUtil::dyn_cast<CallBase>(use);
                    if (!cs || cs->getParent() != load->getParent() ||
                            cs->arg_size() < 1 ||
                            stripAllCasts(cs->getArgOperand(0)) != pointer_operand)
                        continue;

                    const Function* calledFun = cs->getCalledFunction();
                    if (!LLVMUtil::isMemcpyExtFun(calledFun) || !isCoveredByMemcpy(cs) ||
                            hasInterveningWrite(cs))
                        continue;

                    const Value* copiedFrom = getBaseValueForExtArg(cs->getArgOperand(1));
                    if (const auto* copiedGlob = SVFUtil::dyn_cast<GlobalVariable>(copiedFrom))
                    {
                        if (const Value* ptrValue =
                                    getGlobalFieldFromByteOffset(copiedGlob, byteOffset.getSExtValue()))
                            return ptrValue;
                    }
                }
            }
        }
    }

    return value;
}

/*!
 * Indirect call is resolved on-the-fly during pointer analysis
 */
void PAGBuilder::handleIndCall(CallBase* cs)
{
    const CallICFGNode* cbn = llvmModuleSet()->getCallICFGNode(cs);
    NodeID indFunPtrId = llvmModuleSet()->getValueNode(cs->getCalledOperand());
    const_cast<CallICFGNode*>(cbn)->setIndFunPtr(pag->getGNode(indFunPtrId));
    pag->addIndirectCallsites(cbn,indFunPtrId);
}

void PAGBuilder::updateCallGraph(CallGraph* callgraph)
{
    CallGraph::CallEdgeMap::const_iterator iter = callgraph->getIndCallMap().begin();
    CallGraph::CallEdgeMap::const_iterator eiter = callgraph->getIndCallMap().end();
    for (; iter != eiter; iter++)
    {
        const CallICFGNode* callBlock = iter->first;
        const CallBase* callbase = SVFUtil::cast<CallBase>(llvmModuleSet()->getLLVMValue(callBlock));
        assert(callBlock->isIndirectCall() && "this is not an indirect call?");
        const CallGraph::FunctionSet& functions = iter->second;
        for (CallGraph::FunctionSet::const_iterator func_iter = functions.begin(); func_iter != functions.end(); func_iter++)
        {
            const Function* callee = SVFUtil::cast<Function>(llvmModuleSet()->getLLVMValue(*func_iter));

            if (isExtCall(*func_iter))
            {
                setCurrentLocation(callee, callee->empty() ? nullptr : &callee->getEntryBlock());
                handleExtCall(callbase, callee);
            }
            else
            {
                setCurrentLocation(llvmModuleSet()->getLLVMValue(callBlock), callBlock->getBB());
                handleDirectCall(const_cast<CallBase*>(callbase), callee);
            }
        }
    }

    // dump PAG
    if (Options::PAGDotGraph())
        pag->dump("pag_final");
}

/*
 * TODO: more sanity checks might be needed here
 */
void PAGBuilder::sanityCheck()
{
    for (PAG::iterator nIter = pag->begin(); nIter != pag->end(); ++nIter)
    {
        (void) pag->getGNode(nIter->first);
        //TODO::
        // (1)  every source(root) node of a pag tree should be object node
        //       if a node has no incoming edge, but has outgoing edges
        //       then it has to be an object node.
        // (2)  make sure every variable should be initialized
        //      otherwise it causes the a null pointer, the aliasing relation may not be captured
        //      when loading a pointer value should make sure
        //      some value has been store into this pointer before
        //      q = load p, some value should stored into p first like store w p;
        // (3)  make sure PAGNode should not have a const expr value (pointer should have unique def)
        // (4)  look closely into addComplexConsForExt, make sure program locations(e.g.,inst bb)
        //      are set correctly for dummy gepval node
        // (5)  reduce unnecessary copy edge (const casts) and ensure correctness.
    }
}


/*!
 * Add a temp field value node according to base value and offset
 * this node is after the initial node method, it is out of scope of symInfo table
 */
NodeID PAGBuilder::getGepValVar(const Value* val, const AccessPath& ap, const SVFType* elementType)
{
    NodeID base = getValueNode(val);
    NodeID gepval = pag->getGepValVar(llvmModuleSet()->getValueNode(curVal), base, ap);
    if (gepval==UINT_MAX)
    {
        assert(((int) UINT_MAX)==-1 && "maximum limit of unsigned int is not -1?");
        /*
         * getGepValVar can only be called from two places:
         * 1. PAGBuilder::addComplexConsForExt to handle external calls
         * 2. PAGBuilder::getGlobalVarField to initialize global variable
         * so curVal can only be
         * 1. Instruction
         * 2. GlobalVariable
         */
        assert(
            (SVFUtil::isa<Instruction>(curVal) || SVFUtil::isa<GlobalVariable>(curVal)) && "curVal not an instruction or a globalvariable?");

        // We assume every GepValNode and its GepEdge to the baseNode are unique across the whole program
        // We preserve the current BB information to restore it after creating the gepNode
        const Value* cval = getCurrentValue();
        const SVFBasicBlock* cbb = getCurrentBB();
        setCurrentLocation(curVal, (SVFBasicBlock*) nullptr);
        LLVMModuleSet* llvmmodule = llvmModuleSet();
        const ICFGNode* node = nullptr;
        if (const Instruction* inst = SVFUtil::dyn_cast<Instruction>(curVal))
        {
            if (llvmmodule->hasICFGNode(inst))
            {
                node = llvmmodule->getICFGNode(inst);
            }
        }
        else if (SVFUtil::isa<GlobalVariable>(curVal))
        {
            // GEP on a global variable: the resulting GepValVar belongs to the global ICFG node.
            node = pag->getICFG()->getGlobalICFGNode();
        }
        NodeID gepNode = pag->addGepValNode(llvmModuleSet()->getValueNode(curVal), cast<ValVar>(pag->getGNode(getValueNode(val))), ap,
                                            NodeIDAllocator::get()->allocateValueId(),
                                            llvmmodule->getSVFType(PointerType::getUnqual(llvmmodule->getContext())), node);
        addGepEdge(base, gepNode, ap, true);
        setCurrentLocation(cval, cbb);
        return gepNode;
    }
    else
        return gepval;
}

NodeID PAGBuilder::getDirectAccessFieldZeroValVar(const Value* ptr, const Type* accessTy)
{
    if (!Options::ModelArrays() || SVFUtil::isa<llvm::GEPOperator>(ptr))
        return 0;

    const Type* objTy =
        LLVMModuleSet::getLLVMModuleSet()->getTypeInference()->inferObjType(ptr);
    const ArrayType* arrTy = SVFUtil::dyn_cast<ArrayType>(objTy);
    if (!arrTy || !arrTy->getElementType()->isPointerTy() ||
            arrTy->getElementType() != accessTy)
        return 0;

    AccessPath ap(0, llvmModuleSet()->getSVFType(arrTy));
    return getGepValVar(ptr, ap, llvmModuleSet()->getSVFType(accessTy));
}


/*
 * curVal   <-------->  PAGEdge
 * Instruction          Any Edge
 * Argument             CopyEdge  (PAG::addFormalParamBlackHoleAddrEdge)
 * ConstantExpr         CopyEdge  (Int2PtrConstantExpr   CastConstantExpr  PAGBuilder::processCE)
 *                      GepEdge   (GepConstantExpr   PAGBuilder::processCE)
 * ConstantPointerNull  CopyEdge  (3-->2 NullPtr-->BlkPtr PAG::addNullPtrNode)
 *  				    AddrEdge  (0-->2 BlkObj-->BlkPtr PAG::addNullPtrNode)
 * GlobalVariable       AddrEdge  (PAGBuilder::visitGlobal)
 *                      GepEdge   (PAGBuilder::getGlobalVarField)
 * Function             AddrEdge  (PAGBuilder::visitGlobal)
 * Constant             StoreEdge (PAGBuilder::InitialGlobal)
 */
void PAGBuilder::setCurrentBBAndValueForPAGEdge(PAGEdge* edge)
{
    if (PAG::pagReadFromTXT())
        return;

    assert(curVal && "current Val is nullptr?");
    edge->setBB(curBB!=nullptr ? curBB : nullptr);
    edge->setValue(pag->getGNode(llvmModuleSet()->getValueNode(curVal)));
    ICFGNode* icfgNode = pag->getICFG()->getGlobalICFGNode();
    LLVMModuleSet* llvmMS = llvmModuleSet();
    if (const Instruction* curInst = SVFUtil::dyn_cast<Instruction>(curVal))
    {
        const FunObjVar* srcFun = edge->getSrcNode()->getFunction();
        const FunObjVar* dstFun = edge->getDstNode()->getFunction();
        if(srcFun!=nullptr && !SVFUtil::isa<RetPE>(edge) && !SVFUtil::isa<FunValVar>(edge->getSrcNode()) && !SVFUtil::isa<FunObjVar>(edge->getSrcNode()))
        {
            assert(srcFun==llvmMS->getFunObjVar(curInst->getFunction()) && "SrcNode of the PAGEdge not in the same function?");
        }
        if(dstFun!=nullptr && !SVFUtil::isa<CallPE>(edge) && !SVFUtil::isa<RetValPN>(edge->getDstNode()))
        {
            assert(dstFun==llvmMS->getFunObjVar(curInst->getFunction()) && "DstNode of the PAGEdge not in the same function?");
        }

        /// We assume every GepValVar and its GepStmt are unique across whole program
        if (!(SVFUtil::isa<GepStmt>(edge) && SVFUtil::isa<GepValVar>(edge->getDstNode())))
            assert(curBB && "instruction does not have a basic block??");

        /// Only the return-value Phi merges at the shared function exit.
        /// Aggregate field stores, fallback addresses and a snapshot load before
        /// an immediate return belong to the individual return instruction.
        if(SVFUtil::isa<ReturnInst>(curInst) && SVFUtil::isa<PhiStmt>(edge))
        {
            icfgNode = pag->getICFG()->getFunExitICFGNode(llvmMS->getFunObjVar(curInst->getFunction()));
        }
        else if(const CallPE* callPE = SVFUtil::dyn_cast<CallPE>(edge))
        {
            /// CallPE is placed at FunEntryICFGNode (phi-like merging of actual params)
            icfgNode = const_cast<FunEntryICFGNode*>(callPE->getFunEntryICFGNode());
        }
        else if(SVFUtil::isa<RetPE>(edge))
        {
            icfgNode = llvmMS->getRetICFGNode(SVFUtil::cast<Instruction>(curInst));
        }
        else
        {
            icfgNode = llvmMS->getICFGNode(SVFUtil::cast<Instruction>(curInst));
        }
    }
    else if (const Argument* arg = SVFUtil::dyn_cast<Argument>(curVal))
    {
        assert(curBB && (curBB->getParent()->getEntryBlock() == curBB));
        icfgNode = pag->getICFG()->getFunEntryICFGNode(
                       llvmModuleSet()->getFunObjVar(SVFUtil::cast<Function>(arg->getParent())));
    }
    else if (SVFUtil::isa<Constant>(curVal) ||
             SVFUtil::isa<Function>(curVal) ||
             SVFUtil::isa<MetadataAsValue>(curVal))
    {
        if (!curBB)
            pag->addGlobalPAGEdge(edge);
        else
        {
            icfgNode = const_cast<ICFGNode*>(curBB->front());
        }
    }
    else
    {
        assert(false && "what else value can we have?");
    }

    pag->addToSVFStmtList(icfgNode,edge);
    icfgNode->addSVFStmt(edge);
    if(const CallPE* callPE = SVFUtil::dyn_cast<CallPE>(edge))
    {
        /// CallPE is phi-like at FunEntryICFGNode. Collect it on each CallCFGEdge
        /// whose call site appears as an operand, so the edge knows which params are passed.
        FunEntryICFGNode* entryNode = const_cast<FunEntryICFGNode*>(callPE->getFunEntryICFGNode());
        for(u32_t i = 0; i < callPE->getOpVarNum(); i++)
        {
            CallICFGNode* callNode = const_cast<CallICFGNode*>(callPE->getOpCallICFGNode(i));
            if(ICFGEdge* icfgEdge = pag->getICFG()->hasInterICFGEdge(callNode, entryNode, ICFGEdge::CallCF))
                SVFUtil::cast<CallCFGEdge>(icfgEdge)->addCallPE(callPE);
        }
    }
    else if(const RetPE* retPE = SVFUtil::dyn_cast<RetPE>(edge))
    {
        RetICFGNode* retNode = const_cast<RetICFGNode*>(retPE->getCallSite()->getRetICFGNode());
        FunExitICFGNode* exitNode = const_cast<FunExitICFGNode*>(retPE->getFunExitICFGNode());
        if(ICFGEdge* edge = pag->getICFG()->hasInterICFGEdge(exitNode, retNode, ICFGEdge::RetCF))
            SVFUtil::cast<RetCFGEdge>(edge)->addRetPE(retPE);
    }
}


/*!
 * Get a base SVFVar given a pointer
 * Return the source node of its connected normal gep edge
 * Otherwise return the node id itself
 * s32_t offset : gep offset
 */
AccessPath PAGBuilder::getAccessPathFromBaseNode(NodeID nodeId)
{
    SVFVar* node  = pag->getGNode(nodeId);
    SVFStmt::SVFStmtSetTy& geps = node->getIncomingEdges(SVFStmt::Gep);
    /// if this node is already a base node
    if(geps.empty())
        return AccessPath(0);

    assert(geps.size()==1 && "one node can only be connected by at most one gep edge!");
    SVFVar::iterator it = geps.begin();
    const GepStmt* gepEdge = SVFUtil::cast<GepStmt>(*it);
    if(gepEdge->isVariantFieldGep())
        return AccessPath(0);
    else
        return gepEdge->getAccessPath();
}
