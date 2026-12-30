//===- PAGBuilder.h -- Building PAG ------------------------------------------//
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
 * PAGBuilder.h
 *
 *  Created on: Nov 1, 2013
 *      Author: Yulei Sui
 *  Refactored on: Jan 25, 2024
 *      Author: Xiao Cheng, Yulei Sui
 */

#ifndef PAGBUILDER_H_
#define PAGBUILDER_H_

#include "Graphs/PAG.h"
#include "SVF-LLVM/BasicTypes.h"
#include "SVF-LLVM/ICFGBuilder.h"
#include "SVF-LLVM/LLVMModule.h"
#include "SVF-LLVM/LLVMUtil.h"

#include <optional>

namespace SVF
{

/*!
 *  PAG Builder to create SVF variables and statements and PAG
 */
class PAGBuilder: public llvm::InstVisitor<PAGBuilder>
{
    friend class GraphDBSVFIRBuilder;

private:
    PAG* pag;
    const SVFBasicBlock* curBB;	///< Current basic block during PAG construction when visiting the module
    const Value* curVal;	///< Current Value during PAG construction when visiting the module


    /// Zero-based indices through nested structs, arrays or fixed vector lanes.
    /// For {i32, {ptr, ptr}}, {1, 0} selects the first pointer in the inner struct.
    /// An empty path denotes a scalar pointer leaf during dependency traversal.
    using AggregateField = std::vector<unsigned>;
    /// Identify a field by its LLVM value and path, rather than by its type alone.
    using AggregateFieldKey = std::pair<const Value*, AggregateField>;
    /// Reuse the same scalar PAG node for repeated requests for a field.
    Map<AggregateFieldKey, NodeID> aggregateFieldNodes;

    bool getAggregateFieldOperands(const AggregateFieldKey& field,
                                   std::vector<AggregateFieldKey>& operands);
    bool getAggregateFieldNode(const Value* aggregate, const AggregateField& indices,
                               NodeID& node);
    /// Decode a pointer extraction; unsupported instructions have no field.
    static std::optional<AggregateFieldKey>
    getExtractedField(const Instruction& inst);
    void addExtractedFieldCopy(Instruction& inst);

    /*!
     * Carry a pointer field from a returned aggregate to its extraction.
     * C example (Clang 21, x86-64 Linux, -O1; noinline preserves the call):
     *   struct Pair { int *first, *second; };
     *   __attribute__((noinline))
     *   struct Pair make(int *p, int *q) { return (struct Pair){p, q}; }
     *   int *first(int *p, int *q)
     *   {
     *       struct Pair a = make(p, q);
     *       return a.first;
     *   }
     * Corresponding LLVM IR (names simplified, attributes omitted):
     *   define {ptr, ptr} @make(ptr %p, ptr %q) {
     *     %r0 = insertvalue {ptr, ptr} poison, ptr %p, 0
     *     %r1 = insertvalue {ptr, ptr} %r0, ptr %q, 1
     *     ret {ptr, ptr} %r1
     *   }
     *   define ptr @first(ptr %p, ptr %q) {
     *     %a = tail call {ptr, ptr} @make(ptr %p, ptr %q)
     *     %x = extractvalue {ptr, ptr} %a, 0
     *     ret ptr %x
     *   }
     * Only field {0} is extracted. For this call, the field uses three
     * distinct PAG nodes:
     *   obj: a pointer-sized DummyObjVar, called the return slot. This is
     *        synthetic storage, not the Pair object or an LLVM alloca.
     *   A:   a DummyValVar pointing to obj, passed to make.
     *   V:   a DummyValVar holding the pointer loaded from obj after the
     *        call; later uses read V without reloading obj.
     * Each static callsite has its own obj/A/V for each demanded field.
     * make also gets a synthetic output ArgValVar, named out_obj below.
     * Using symbolic node names, the field transport is shown below; ordinary
     * argument/return edges and whole-aggregate fallback edges are omitted:
     *   first's call:  A = Addr(obj)
     *   make's entry:  CallPE(A, out_obj)
     *   make's %r0:    F0 = Copy(%p)
     *   make's %r1:    F1 = Copy(F0)
     *   make's return: Store(F1, out_obj)
     *   first's %x:    V = Load(A); %x = Copy(V)
     * insertvalue creates a new aggregate: %r0 = {%p, poison},
     * %r1 = {%p, %q}. The second insertion preserves field {0}.
     * F0 models (%r0, {0}) and F1 models (%r1, {0}); field {1} is not
     * extracted here, so it needs no separate field node.
     * The snapshot load precedes the extraction copy at the same continuation.
     * aggregateReturnParams[make][{0}] holds out_obj.
     * aggregateCallArgs[%a][{0}] holds A, and
     * aggregateFieldNodes[(%a, {0})] holds V. obj, Addr(obj) and
     * Load(A) are created before instructions are visited; V is loaded at %x,
     * the instruction after the call.
     * All calls to make append their own A to match out_obj, even with unused
     * results. More demanded fields follow field-path order. These additions
     * affect only PAG; the LLVM signatures above do not change.
     */
    /// Output parameters of each modeled callee, in field-path order.
    Map<const Function*, std::map<AggregateField, NodeID>> aggregateReturnParams;
    /// Slot addresses that each call to a modeled callee passes as output
    /// arguments, in field-path order, including calls with unused results.
    /// visitCallSite appends them after the call's ordinary arguments.
    Map<const CallInst*, std::map<AggregateField, NodeID>> aggregateCallArgs;

    /// Field paths extracted from each callee's returned aggregate.
    using AggregateReturnFields =
        Map<const Function*, std::set<AggregateField>>;

    void initialiseAggregateReturns();
    AggregateReturnFields discoverAggregateReturnFields();
    void createAggregateReturnParams(const Function* fun,
                                     const std::set<AggregateField>& fields,
                                     const SVFType* pointerType);
    void createAggregateCallSlots(const Function* fun,
                                  const SVFType* pointerType);
    void addAggregateCallFields(const CallInst* call);
    void addAggregateReturnStores(ReturnInst& inst);

public:
    /// Constructor
    PAGBuilder(): pag(PAG::getPAG()), curBB(nullptr),curVal(nullptr)
    {
    }
    /// Destructor
    virtual ~PAGBuilder()
    {
    }

    /// Start building PAG here
    virtual PAG* build();

    /// Return PAG
    PAG* getPAG() const
    {
        return pag;
    }

    void createFunObjVars();
    void initFunObjVar();

    /// Initialize nodes and edges
    //@{
    void initialiseNodes();
    void initialiseBaseObjVars();
    void initialiseValVars();

    void initSVFBasicBlock(const Function* func);

    void initDomTree(FunObjVar* func, const Function* f);

    void addEdge(NodeID src, NodeID dst, SVFStmt::PEDGEK kind,
                 APOffset offset = 0, Instruction* cs = nullptr);
    // @}

    /// Sanity check for PAG
    void sanityCheck();

    /// Get different kinds of node
    //@{
    // GetValNode - Return the value node according to a LLVM Value.
    NodeID getValueNode(const Value* V)
    {
        // first handle gep edge if val if a constant expression
        processCE(V);

        // strip off the constant cast and return the value node
        return llvmModuleSet()->getValueNode(V);
    }

    /// GetObject - Return the object node (stack/global/heap/function) according to a LLVM Value
    inline NodeID getObjectNode(const Value* V)
    {
        return llvmModuleSet()->getObjectNode(V);
    }

    /// getReturnNode - Return the node representing the unique return value of a function.
    inline NodeID getReturnNode(const FunObjVar *func)
    {
        return pag->getReturnNode(func);
    }

    /// getVarargNode - Return the node representing the unique variadic argument of a function.
    inline NodeID getVarargNode(const FunObjVar *func)
    {
        return pag->getVarargNode(func);
    }
    //@}


    /// Our visit overrides.
    //@{
    // Instructions that cannot be folded away.
    virtual void visitAllocaInst(AllocaInst &AI);
    void visitPHINode(PHINode &I);
    void visitStoreInst(StoreInst &I);
    void visitLoadInst(LoadInst &I);
    void visitGetElementPtrInst(GetElementPtrInst &I);
    void visitCallInst(CallInst &I);
    void visitInvokeInst(InvokeInst &II);
    void visitCallBrInst(CallBrInst &I);
    void visitCallSite(CallBase* cs);
    void visitReturnInst(ReturnInst &I);
    void visitCastInst(CastInst &I);
    void visitSelectInst(SelectInst &I);
    void visitExtractValueInst(ExtractValueInst  &EVI);
    void visitBranchInst(BranchInst &I);
    void visitSwitchInst(SwitchInst &I);
    /// Keep the whole aggregate defined for full-SVFG consumers.
    /// getAggregateFieldNode models demanded pointer fields separately;
    /// those definitions do not read this fallback.
    void visitInsertValueInst(InsertValueInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }
    // TerminatorInst and UnwindInst have been removed since llvm-8.0.0
    // void visitTerminatorInst(TerminatorInst &TI) {}
    // void visitUnwindInst(UnwindInst &I) { /*returns void*/}

    void visitBinaryOperator(BinaryOperator &I);
    void visitUnaryOperator(UnaryOperator &I);
    void visitCmpInst(CmpInst &I);

    /// TODO: var arguments need to be handled.
    /// https://llvm.org/docs/LangRef.html#id1911
    void visitVAArgInst(VAArgInst&);
    void visitVACopyInst(VACopyInst&) {}
    void visitVAEndInst(VAEndInst&) {}
    void visitVAStartInst(VAStartInst&) {}

    /// <result> = freeze ty <val>
    /// If <val> is undef or poison, ‘freeze’ returns an arbitrary, but fixed value of type `ty`
    /// Otherwise, this instruction is a no-op and returns the input <val>
    void visitFreezeInst(FreezeInst& I);

    void visitExtractElementInst(ExtractElementInst &I);

    /// Keep the whole vector defined for full-SVFG consumers.
    /// getAggregateFieldNode models supported pointer lanes separately;
    /// those definitions do not read this fallback.
    void visitInsertElementInst(InsertElementInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }
    void visitShuffleVectorInst(ShuffleVectorInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }
    void visitLandingPadInst(LandingPadInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }

    /// Instruction not that often
    void visitResumeInst(ResumeInst&)   /*returns void*/
    {
    }
    void visitUnreachableInst(UnreachableInst&)   /*returns void*/
    {
    }
    void visitFenceInst(FenceInst &I)   /*returns void*/
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }
    void visitAtomicCmpXchgInst(AtomicCmpXchgInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }
    void visitAtomicRMWInst(AtomicRMWInst &I)
    {
        addBlackHoleAddrEdge(getValueNode(&I));
    }

    /// Provide base case for our instruction visit.
    inline void visitInstruction(Instruction&)
    {
        // If a new instruction is added to LLVM that we don't handle.
        // TODO: ignore here:
    }
    //}@

    /// connect PAG edges based on callgraph
    void updateCallGraph(CallGraph* callgraph);

protected:
    /// Handle globals including (global variable and functions)
    //@{
    void visitGlobal();
    void InitialGlobal(const GlobalVariable *gvar, Constant *C,
                       u32_t offset);
    NodeID getGlobalVarField(const GlobalVariable *gvar, u32_t offset, SVFType* tpy);
    //@}

    /// Process constant expression
    void processCE(const Value* val);

    /// Infer field index from byteoffset.
    u32_t inferFieldIdxFromByteOffset(const llvm::GEPOperator* gepOp, DataLayout *dl, AccessPath& ap, APOffset idx);

    /// Compute offset of a gep instruction or gep constant expression
    bool computeGepOffset(const User *V, AccessPath& ap);

    /// Get the base value of (i8* src and i8* dst) for external argument (e.g. memcpy(i8* dst, i8* src, int size))
    const Value* getBaseValueForExtArg(const Value* V);

    /// Handle direct call
    void handleDirectCall(CallBase* cs, const Function *F);

    /// Handle indirect call
    void handleIndCall(CallBase* cs);

    /// Handle external call
    //@{
    virtual const Type *getBaseTypeAndFlattenedFields(const Value *V, std::vector<AccessPath> &fields, const Value* szValue);
    virtual void addComplexConsForExt(Value *D, Value *S, const Value* sz);
    virtual void handleNondetArgStoreAtExtCall(const CallBase* cs, const CallICFGNode* callICFGNode);
    virtual void handleExtCall(const CallBase* cs, const Function* callee);
    //@}

    /// Set current basic block in order to keep track of control flow information
    inline void setCurrentLocation(const Value* val, const BasicBlock* bb)
    {
        curBB = (bb == nullptr? nullptr : llvmModuleSet()->getSVFBasicBlock(bb));
        curVal = (val == nullptr ? nullptr: val);
    }
    inline void setCurrentLocation(const Value* val, const SVFBasicBlock* bb)
    {
        curBB = bb;
        curVal = val;
    }
    inline const Value* getCurrentValue() const
    {
        return curVal;
    }
    inline const SVFBasicBlock* getCurrentBB() const
    {
        return curBB;
    }

    /// Add global black hole Address edge
    void addGlobalBlackHoleAddrEdge(NodeID node, const ConstantExpr *int2Ptrce)
    {
        const Value* cval = getCurrentValue();
        const SVFBasicBlock* cbb = getCurrentBB();
        setCurrentLocation(int2Ptrce,(SVFBasicBlock*) nullptr);
        addBlackHoleAddrEdge(node);
        setCurrentLocation(cval,cbb);
    }

    /// Add NullPtr PAGNode
    inline NodeID addNullPtrNode()
    {
        LLVMContext& cxt = llvmModuleSet()->getContext();
        ConstantPointerNull* constNull = ConstantPointerNull::get(PointerType::getUnqual(cxt));
        NodeID nullPtr = pag->addConstantNullPtrValNode(pag->getNullPtr(), nullptr, llvmModuleSet()->getSVFType(constNull->getType()));
        llvmModuleSet()->addToSVFVar2LLVMValueMap(constNull, pag->getGNode(pag->getNullPtr()));
        setCurrentLocation(constNull, (SVFBasicBlock*) nullptr);
        addBlackHoleAddrEdge(pag->getBlkPtr());
        return nullPtr;
    }

    NodeID getGepValVar(const Value* val, const AccessPath& ap, const SVFType* elementType);

    NodeID getDirectAccessFieldZeroValVar(const Value* ptr, const Type* accessTy);

    void setCurrentBBAndValueForPAGEdge(PAGEdge* edge);

    inline void addBlackHoleAddrEdge(NodeID node)
    {
        if(PAGEdge *edge = pag->addBlackHoleAddrStmt(node))
            setCurrentBBAndValueForPAGEdge(edge);
    }

    /// Add Address edge
    inline AddrStmt* addAddrEdge(NodeID src, NodeID dst)
    {
        if(AddrStmt *edge = pag->addAddrStmt(src, dst))
        {
            setCurrentBBAndValueForPAGEdge(edge);
            return edge;
        }
        return nullptr;
    }

    /// Add Address edge from allocinst with arraysize like "%4 = alloca i8, i64 3"
    inline AddrStmt* addAddrWithStackArraySz(NodeID src, NodeID dst, llvm::AllocaInst& inst)
    {
        AddrStmt* edge = addAddrEdge(src, dst);
        if (inst.getArraySize())
        {
            edge->addArrSize(pag->getGNode(getValueNode(inst.getArraySize())));
        }
        return edge;
    }

    /// Add Address edge from ext call with args like "%5 = call i8* @malloc(i64 noundef 5)"
    inline AddrStmt* addAddrWithHeapSz(NodeID src, NodeID dst, const CallBase* cs)
    {
        // get name of called function
        AddrStmt* edge = addAddrEdge(src, dst);

        llvm::Function* calledFunc = cs->getCalledFunction();
        std::string functionName;
        if (calledFunc)
        {
            functionName = calledFunc->getName().str();
        }
        else
        {
            SVFUtil::writeWrnMsg("not support indirect call to add AddrStmt.\n");
        }
        if (functionName == "malloc")
        {
            if (cs->arg_size() > 0)
            {
                const llvm::Value* val = cs->getArgOperand(0);
                edge->addArrSize(pag->getGNode(getValueNode(val)));
            }
        }
        // Check if the function called is 'calloc' and process its arguments.
        // e.g. "%5 = call i8* @calloc(1, 8)", edge should add two SVFValue (1 and 8)
        else if (functionName == "calloc")
        {
            if (cs->arg_size() > 1)
            {
                edge->addArrSize(
                    pag->getGNode(getValueNode(cs->getArgOperand(0))));
                edge->addArrSize(
                    pag->getGNode(getValueNode(cs->getArgOperand(1))));
            }
        }
        else
        {
            if (cs->arg_size() > 0)
            {
                const llvm::Value* val = cs->getArgOperand(0);
                edge->addArrSize(pag->getGNode(getValueNode(val)));
            }
        }
        return edge;
    }

    inline CopyStmt* addCopyEdge(NodeID src, NodeID dst, CopyStmt::CopyKind kind)
    {
        if(CopyStmt *edge = pag->addCopyStmt(src, dst, kind))
        {
            setCurrentBBAndValueForPAGEdge(edge);
            return edge;
        }
        return nullptr;
    }

    inline CopyStmt::CopyKind getCopyKind(const Value* val)
    {
        // COPYVAL, ZEXT, SEXT, BITCAST, FPTRUNC, FPTOUI, FPTOSI, UITOFP, SITOFP, INTTOPTR, PTRTOINT
        if (const Instruction* inst = SVFUtil::dyn_cast<Instruction>(val))
        {
            switch (inst->getOpcode())
            {
            case Instruction::ZExt:
                return CopyStmt::ZEXT;
            case Instruction::SExt:
                return CopyStmt::SEXT;
            case Instruction::BitCast:
                return CopyStmt::BITCAST;
            case Instruction ::Trunc:
                return CopyStmt::TRUNC;
            case Instruction::FPTrunc:
                return CopyStmt::FPTRUNC;
            case Instruction::FPToUI:
                return CopyStmt::FPTOUI;
            case Instruction::FPToSI:
                return CopyStmt::FPTOSI;
            case Instruction::UIToFP:
                return CopyStmt::UITOFP;
            case Instruction::SIToFP:
                return CopyStmt::SITOFP;
            case Instruction::IntToPtr:
                return CopyStmt::INTTOPTR;
            case Instruction::PtrToInt:
                return CopyStmt::PTRTOINT;
            default:
                return CopyStmt::COPYVAL;
            }
        }
        assert (false && "Unknown cast inst!");
        abort();
    }

    /// Match LLVM's opcode by name, because its number depends on the LLVM
    /// version: Add is 13 up to LLVM 22 and 14 in LLVM 23.
    inline BinaryOPStmt::OpCode getBinaryOpcode(const BinaryOperator& inst)
    {
        switch (inst.getOpcode())
        {
        case Instruction::Add:
            return BinaryOPStmt::Add;
        case Instruction::FAdd:
            return BinaryOPStmt::FAdd;
        case Instruction::Sub:
            return BinaryOPStmt::Sub;
        case Instruction::FSub:
            return BinaryOPStmt::FSub;
        case Instruction::Mul:
            return BinaryOPStmt::Mul;
        case Instruction::FMul:
            return BinaryOPStmt::FMul;
        case Instruction::UDiv:
            return BinaryOPStmt::UDiv;
        case Instruction::SDiv:
            return BinaryOPStmt::SDiv;
        case Instruction::FDiv:
            return BinaryOPStmt::FDiv;
        case Instruction::URem:
            return BinaryOPStmt::URem;
        case Instruction::SRem:
            return BinaryOPStmt::SRem;
        case Instruction::FRem:
            return BinaryOPStmt::FRem;
        case Instruction::Shl:
            return BinaryOPStmt::Shl;
        case Instruction::LShr:
            return BinaryOPStmt::LShr;
        case Instruction::AShr:
            return BinaryOPStmt::AShr;
        case Instruction::And:
            return BinaryOPStmt::And;
        case Instruction::Or:
            return BinaryOPStmt::Or;
        case Instruction::Xor:
            return BinaryOPStmt::Xor;
        default:
            assert (false && "Unknown binary operator!");
            abort();
        }
    }

    /// Add Copy edge
    inline void addPhiStmt(NodeID res, NodeID opnd, const ICFGNode* pred)
    {
        /// If we already added this phi node, then skip this adding
        if(PhiStmt *edge = pag->addPhiStmt(res,opnd,pred))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add SelectStmt
    inline void addSelectStmt(NodeID res, NodeID op1, NodeID op2, NodeID cond)
    {
        if(SelectStmt *edge = pag->addSelectStmt(res,op1,op2,cond))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Copy edge
    inline void addCmpEdge(NodeID op1, NodeID op2, NodeID dst, u32_t predict)
    {
        if(CmpStmt *edge = pag->addCmpStmt(op1, op2, dst, predict))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Copy edge
    inline void addBinaryOPEdge(NodeID op1, NodeID op2, NodeID dst, u32_t opcode)
    {
        if(BinaryOPStmt *edge = pag->addBinaryOPStmt(op1, op2, dst, opcode))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Unary edge
    inline void addUnaryOPEdge(NodeID src, NodeID dst, u32_t opcode)
    {
        if(UnaryOPStmt *edge = pag->addUnaryOPStmt(src, dst, opcode))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Branch statement
    inline void addBranchStmt(NodeID br, NodeID cond, const BranchStmt::SuccAndCondPairVec& succs)
    {
        if(BranchStmt *edge = pag->addBranchStmt(br, cond, succs))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Load edge
    inline void addLoadEdge(NodeID src, NodeID dst)
    {
        if(LoadStmt *edge = pag->addLoadStmt(src, dst))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Store edge
    inline void addStoreEdge(NodeID src, NodeID dst)
    {
        ICFGNode* node;
        if (const Instruction* inst = SVFUtil::dyn_cast<Instruction>(curVal))
            node = llvmModuleSet()->getICFGNode(
                       SVFUtil::cast<Instruction>(inst));
        else
            node = nullptr;
        if (StoreStmt* edge = pag->addStoreStmt(src, dst, node))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Call edge
    inline void addCallEdge(NodeID src, NodeID dst, const CallICFGNode* cs, const FunEntryICFGNode* entry)
    {
        if (CallPE* edge = pag->addCallPE(src, dst, cs, entry))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Return edge
    inline void addRetEdge(NodeID src, NodeID dst, const CallICFGNode* cs, const FunExitICFGNode* exit)
    {
        if (RetPE* edge = pag->addRetPE(src, dst, cs, exit))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Gep edge
    inline void addGepEdge(NodeID src, NodeID dst, const AccessPath& ap, bool constGep)
    {
        if (GepStmt* edge = pag->addGepStmt(src, dst, ap, constGep))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Offset(Gep) edge
    inline void addNormalGepEdge(NodeID src, NodeID dst, const AccessPath& ap)
    {
        if (GepStmt* edge = pag->addNormalGepStmt(src, dst, ap))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Variant(Gep) edge
    inline void addVariantGepEdge(NodeID src, NodeID dst, const AccessPath& ap)
    {
        if (GepStmt* edge = pag->addVariantGepStmt(src, dst, ap))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Thread fork edge for parameter passing
    inline void addThreadForkEdge(NodeID src, NodeID dst, const CallICFGNode* cs, const FunEntryICFGNode* entry)
    {
        if (TDForkPE* edge = pag->addThreadForkPE(src, dst, cs, entry))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    /// Add Thread join edge for parameter passing
    inline void addThreadJoinEdge(NodeID src, NodeID dst, const CallICFGNode* cs, const FunExitICFGNode* exit)
    {
        if (TDJoinPE* edge = pag->addThreadJoinPE(src, dst, cs, exit))
            setCurrentBBAndValueForPAGEdge(edge);
    }
    //@}

    AccessPath getAccessPathFromBaseNode(NodeID nodeId);

private:
    LLVMModuleSet* llvmModuleSet()
    {
        return LLVMModuleSet::getLLVMModuleSet();
    }
};

} // End namespace SVF

#endif /* PAGBUILDER_H_ */
