// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestHelpers.h"
#include "VerseVM/VVMBytecodeAnalysis.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMProcedure.h"
#include "uLang/Common/Common.h"

ULANG_THIRD_PARTY_INCLUDES_START
#include "Misc/AutomationTest.h"
ULANG_THIRD_PARTY_INCLUDES_END

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
BEGIN_DEFINE_SPEC(FVerseVMBytecodeAnalysisTestFixture,
	"VerseVMBytecodeAnalysisTests",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FVerseVMBytecodeAnalysisTestFixture)

auto TurnOffRegAlloc()
{
	return TGuardConsoleVariable{
		Verse::CVarBytecodeRegisterAllocation.AsVariable(),
		static_cast<int32>(Verse::BytecodeRegisterAllocation::Off)};
}

auto TurnOnRegAlloc()
{
	return TGuardConsoleVariable{
		Verse::CVarBytecodeRegisterAllocation.AsVariable(),
		static_cast<int32>(Verse::BytecodeRegisterAllocation::AllocateRegisters)};
}

auto TurnOnSetLiveRanges()
{
	return TGuardConsoleVariable{
		Verse::CVarBytecodeRegisterAllocation.AsVariable(),
		static_cast<int32>(Verse::BytecodeRegisterAllocation::SetLiveRanges)};
}

void FVerseVMBytecodeAnalysisTestFixture::Define()
{
	using namespace Verse;
	using namespace Verse::BytecodeAnalysis;

	auto LiveIn = [](VProcedure& Procedure, uint32 BytecodeOffset, FLiveness& Liveness) -> FLiveSet {
		FBasicBlock* Block = nullptr;
		for (auto& MaybeBlock : Liveness.CFG->Blocks)
		{
			if (MaybeBlock->Contains(BytecodeOffset))
			{
				Block = MaybeBlock.Get();
				break;
			}
		}
		V_DIE_UNLESS(Block);

		FLiveness::FLocalCalc LocalCalc(&Liveness, Block, Procedure);
		for (uint32 InstOffset : ReverseIterate(Block->Bytecodes))
		{
			FOp* Op = Procedure.GetPCForOffset(InstOffset);
			LocalCalc.Step(Op);
			if (InstOffset == BytecodeOffset)
			{
				return LocalCalc.Live;
			}
		}
		VERSE_UNREACHABLE();
	};

	Describe("Liveness Analysis Tests", [&] {
		It("Basic Liveness", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOffRegAllocGuard = TurnOffRegAlloc();
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FOpEmitter::FLabel FirstInst = Emitter.AllocateAndBindLabel();

				const FRegisterIndex ArgumentRegister = Emitter.Argument(0);
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FOpEmitter::FLabel BeforeMove = Emitter.AllocateAndBindLabel();
				const FRegisterIndex RHSRegister = Emitter.AllocateRegister();
				Emitter.Move(RHSRegister, ArgumentRegister);
				const FOpEmitter::FLabel BeforeAddAndAllocation = Emitter.AllocateAndBindLabel();
				const FRegisterIndex ResultRegister = Emitter.AllocateRegister();
				const FOpEmitter::FLabel BeforeAdd = Emitter.AllocateAndBindLabel();
				Emitter.Add(ResultRegister, OneConstant, RHSRegister);
				const FOpEmitter::FLabel BeforeReturn = Emitter.AllocateAndBindLabel();
				Emitter.Return(ResultRegister);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				TUniquePtr<FCFG> CFG = MakeBytecodeCFG(Procedure);
				TUniquePtr<FLiveness> Liveness = ComputeBytecodeLiveness(*CFG, Procedure);

				FLiveSet LiveAtRoot = LiveIn(Procedure, Emitter.GetOffsetForLabel(FirstInst), *Liveness);
				V_DIE_UNLESS(LiveAtRoot[ArgumentRegister]);
				V_DIE_IF(LiveAtRoot[RHSRegister]);
				V_DIE_IF(LiveAtRoot[ResultRegister]);

				FLiveSet LiveBeforeMove = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeMove), *Liveness);
				V_DIE_UNLESS(LiveBeforeMove[ArgumentRegister]);
				V_DIE_IF(LiveBeforeMove[RHSRegister]);
				V_DIE_IF(LiveBeforeMove[ResultRegister]);

				FLiveSet LiveBeforeAddAndAllocation = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeAddAndAllocation), *Liveness);
				V_DIE_IF(LiveBeforeAddAndAllocation[ArgumentRegister]);
				V_DIE_UNLESS(LiveBeforeAddAndAllocation[RHSRegister]);
				V_DIE_IF(LiveBeforeAddAndAllocation[ResultRegister]);

				FLiveSet LiveBeforeAdd = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeAdd), *Liveness);
				V_DIE_IF(LiveBeforeAdd[ArgumentRegister]);
				V_DIE_UNLESS(LiveBeforeAdd[RHSRegister]);
				V_DIE_IF(LiveBeforeAdd[ResultRegister]); // Not live because Add clobbers its destination

				FLiveSet LiveBeforeReturn = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeReturn), *Liveness);
				V_DIE_IF(LiveBeforeReturn[ArgumentRegister]);
				V_DIE_IF(LiveBeforeReturn[RHSRegister]);
				V_DIE_UNLESS(LiveBeforeReturn[ResultRegister]);
			});
		});

		It("FailureContext Liveness", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOffRegAllocGuard = TurnOffRegAlloc();
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				const FOpEmitter::FLabel FirstInst = Emitter.AllocateAndBindLabel();

				const FRegisterIndex Arg = Emitter.Argument(0);
				const FRegisterIndex ArgCopy = Emitter.AllocateRegister();
				const FConstantIndex OneConstant = Emitter.AllocateConstant(VInt(1));

				const FOpEmitter::FLabel BeforeMove = Emitter.AllocateAndBindLabel();
				Emitter.Move(ArgCopy, Arg);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				const FOpEmitter::FLabel BeforeBeginFailureContext = Emitter.AllocateAndBindLabel();
				Emitter.BeginFailureContext(OnFail, Id);
				const FOpEmitter::FLabel BeforeTest = Emitter.AllocateAndBindLabel();
				Emitter.Unify(Arg, OneConstant);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Jump(DoneLabel);

				Emitter.BindLabel(OnFail);
				Emitter.Return(ArgCopy);

				Emitter.BindLabel(DoneLabel);
				Emitter.Return(Arg);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				TUniquePtr<FCFG> CFG = MakeBytecodeCFG(Procedure);
				TUniquePtr<FLiveness> Liveness = ComputeBytecodeLiveness(*CFG, Procedure);

				FLiveSet LiveAtRoot = LiveIn(Procedure, Emitter.GetOffsetForLabel(FirstInst), *Liveness);
				V_DIE_UNLESS(LiveAtRoot[Arg]);
				V_DIE_IF(LiveAtRoot[ArgCopy]);

				FLiveSet LiveBeforeMove = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeMove), *Liveness);
				V_DIE_UNLESS(LiveBeforeMove[Arg]);
				V_DIE_IF(LiveBeforeMove[ArgCopy]); // Not live because Move clobbers its destination

				FLiveSet LiveBeforeFailureContext = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeBeginFailureContext), *Liveness);
				V_DIE_UNLESS(LiveBeforeFailureContext[Arg]);
				V_DIE_UNLESS(LiveBeforeFailureContext[ArgCopy]);

				FLiveSet LiveBeforeTest = LiveIn(Procedure, Emitter.GetOffsetForLabel(BeforeTest), *Liveness);
				V_DIE_UNLESS(LiveBeforeTest[Arg]);
				V_DIE_UNLESS(LiveBeforeTest[ArgCopy]);
			});
		});
	});

	Describe("Register Allocation Tests", [&] {
		It("does not coalesce ClobberDef before EndFailureContext with else-only register", [&] {
			WithRunningContextAndFrankenGC([&](FRunningContext Context) {
				auto TurnOnRegAllocGuard = TurnOnRegAlloc();

				FEmptyLocationOpEmitter FailingCalleeEmitter(Context, 0, 0);
				FailingCalleeEmitter.Fail();
				FailingCalleeEmitter.Return(FailingCalleeEmitter.AllocateConstant(GlobalFalse()));
				VFunction& FailingCallee = MakeFunction(Context, FailingCalleeEmitter);

				FEmptyLocationOpEmitter Emitter(Context, 1, 0);
				const FRegisterIndex Arg = Emitter.Argument(0);
				const FRegisterIndex ElseOnly = Emitter.AllocateRegisterNoReset();
				const FRegisterIndex CallDest = Emitter.AllocateRegisterNoReset();
				const FConstantIndex CalleeConst = Emitter.AllocateConstant(FailingCallee);

				Emitter.Move(ElseOnly, Arg);

				FFailureContextId Id = Emitter.GetNextFailureContextId();
				const FOpEmitter::FLabel OnFail = Emitter.AllocateLabel();
				const FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				Emitter.BeginFailureContext(OnFail, Id);
				const FOpEmitter::FLabel CallLabel = Emitter.AllocateAndBindLabel();
				Emitter.Call(CallDest, CalleeConst, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ false);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.Return(CallDest);

				Emitter.BindLabel(OnFail);
				const FOpEmitter::FLabel ReturnElseLabel = Emitter.AllocateAndBindLabel();
				Emitter.Return(ElseOnly);

				Emitter.BindLabel(DoneLabel);
				Emitter.Return(Arg);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOpCall* CallOp = static_cast<FOpCall*>(Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(CallLabel)));
				FOpReturn* ReturnElseOp = static_cast<FOpReturn*>(Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ReturnElseLabel)));
				V_DIE_IF(CallOp->Dest == ReturnElseOp->Value.AsRegister());

				VFunction& Function = VFunction::New(Context, Procedure, GlobalFalse());
				FOpResult Result = TransactThenInvoke(Context, Function, VValue::FromInt32(42));
				V_DIE_UNLESS(Result.IsReturn());
				V_DIE_UNLESS(Result.Value == VValue::FromInt32(42));
			});
		});
	});

	Describe("Reset transform", [&] {
		It("rewrites Reset to ResetNonTrailed if no resumptions", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local = Emitter.AllocateRegister(); // Emits `Reset`.
				Emitter.Unify(Local, Arg);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::ResetNonTrailed);
			});
		});

		It("does not rewrite Reset to ResetNonTrailed if a reaching resumption in the live range", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel ReturnLabel = Emitter.AllocateLabel();
				Emitter.JumpIfInitialized(Local, ReturnLabel);
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Unify(Local, Arg);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(ReturnLabel);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::Reset);
			});
		});

		It("rewrites Reset to ResetNonTrailed based on the post-register-allocation live range", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOnRegAllocGuard = TurnOnRegAlloc();
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local0 = Emitter.AllocateRegisterNoReset();
				FRegisterIndex Local1 = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel ResetLabel0 = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local0);
				Emitter.Unify(Local0, Arg);
				FOpEmitter::FLabel ResetLabel1 = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local1);
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				Emitter.Unify(Local1, Arg);
				Emitter.JumpIfInitialized(Local1, LoopLabel);
				Emitter.Return(Arg);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* Reset0Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel0));
				V_DIE_UNLESS(Reset0Op->Opcode == EOpcode::Reset);
				FOp* Reset1Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel1));
				V_DIE_UNLESS(Reset1Op->Opcode == EOpcode::ResetNonTrailed);
				V_DIE_UNLESS(static_cast<FOpReset*>(Reset0Op)->Dest == static_cast<FOpResetNonTrailed*>(Reset1Op)->Dest);
			});
		});

		It("rewrites Reset to ResetNonTrailed if a reaching resumption is not in the live range", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOnSetLiveRangesGuard = TurnOnSetLiveRanges();
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Unify(Local, Arg);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::ResetNonTrailed);
			});
		});

		It("does not rewrite Reset to ResetNonTrailed if live ranges are too pessimistic", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOffRegAllocGuard = TurnOffRegAlloc();
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Unify(Local, Arg);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::Reset);
			});
		});

		It("considers subsequent Yields to kill the resumption point", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				auto TurnOnSetLiveRangesGuard = TurnOnSetLiveRanges();
				FEmptyLocationOpEmitter Emitter(Context, 2, 0);

				FRegisterIndex Arg0 = Emitter.Argument(0);
				FRegisterIndex Arg1 = Emitter.Argument(1);
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel AfterLabel = Emitter.AllocateLabel();
				Emitter.JumpIfInitialized(Local, AfterLabel);
				{
					FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
					Emitter.Yield(ResumeLabel);
					Emitter.BindLabel(ResumeLabel);
				}
				Emitter.Unify(Local, Arg0);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(AfterLabel);
				{
					FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
					Emitter.Yield(ResumeLabel);
					Emitter.BindLabel(ResumeLabel);
				}
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Return(Arg1);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::ResetNonTrailed);
			});
		});

		It("does not consider subsequent suspending Calls to kill the resumption point", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 2, 0);

				FRegisterIndex Arg0 = Emitter.Argument(0);
				FRegisterIndex Arg1 = Emitter.Argument(1);
				FConstantIndex Function = Emitter.AllocateConstant(VValue{});
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel AfterLabel = Emitter.AllocateLabel();
				Emitter.JumpIfInitialized(Local, AfterLabel);
				{
					FRegisterIndex Result = Emitter.AllocateRegister();
					Emitter.Call(Result, Function, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ true);
				}
				Emitter.Unify(Local, Arg0);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(AfterLabel);
				{
					FRegisterIndex Result = Emitter.AllocateRegister();
					Emitter.Call(Result, Function, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ true);
				}
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Return(Arg1);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::Reset);
			});
		});

		It("rewrites Reset to ResetNonTrailed if dominated by another Reset", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 0, 0);

				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				Emitter.Reset(Local);
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.JumpIfInitialized(Local, LoopLabel);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::ResetNonTrailed);
			});
		});

		It("does not rewrite Reset to ResetNonTrailed if dominated by another Reset of an outer failure context", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 0, 0);

				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FOpEmitter::FLabel Reset0Label = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				Emitter.BeginFailureContext(DoneLabel, Id);
				FOpEmitter::FLabel Reset1Label = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.BindLabel(DoneLabel);
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				Emitter.JumpIfInitialized(Local, LoopLabel);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* Reset0Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(Reset0Label));
				V_DIE_UNLESS(Reset0Op->Opcode == EOpcode::Reset);
				FOp* Reset1Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(Reset1Label));
				V_DIE_UNLESS(Reset1Op->Opcode == EOpcode::Reset);
			});
		});

		It("does rewrite Reset to ResetNonTrailed if dominated by another Reset of an inner failure context", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 0, 0);

				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FFailureContextId Id = Emitter.GetNextFailureContextId();
				FOpEmitter::FLabel FailureLabel = Emitter.AllocateLabel();
				Emitter.BeginFailureContext(FailureLabel, Id);
				FOpEmitter::FLabel Reset0Label = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				FOpEmitter::FLabel DoneLabel = Emitter.AllocateLabel();
				Emitter.EndFailureContext(DoneLabel, Id);
				Emitter.BindLabel(DoneLabel);
				FOpEmitter::FLabel Reset1Label = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.BindLabel(FailureLabel);
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				Emitter.JumpIfInitialized(Local, LoopLabel);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* Reset0Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(Reset0Label));
				V_DIE_UNLESS(Reset0Op->Opcode == EOpcode::Reset);
				FOp* Reset1Op = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(Reset1Label));
				V_DIE_UNLESS(Reset1Op->Opcode == EOpcode::ResetNonTrailed);
			});
		});

		It("does not rewrite Reset to ResetNonTrailed if a resumption point after the dominating Reset", [&] {
			FRunningContext::Create([&](FRunningContext Context) {
				FEmptyLocationOpEmitter Emitter(Context, 1, 0);

				FRegisterIndex Arg = Emitter.Argument(0);
				FConstantIndex Function = Emitter.AllocateConstant(VValue{});
				FOpEmitter::FLabel LoopLabel = Emitter.AllocateAndBindLabel();
				FRegisterIndex Local = Emitter.AllocateRegisterNoReset();
				FOpEmitter::FLabel ReturnLabel = Emitter.AllocateLabel();
				Emitter.JumpIfInitialized(Local, ReturnLabel);
				FOpEmitter::FLabel ResumeLabel = Emitter.AllocateLabel();
				Emitter.Yield(ResumeLabel);
				Emitter.BindLabel(ResumeLabel);
				Emitter.Reset(Local);
				{
					FRegisterIndex Result = Emitter.AllocateRegister();
					Emitter.Call(Result, Function, TArray<FValueOperand>{}, TArray<TWriteBarrier<VUniqueString>>{}, TArray<FValueOperand>{}, /*bSuspends*/ true);
				}
				FOpEmitter::FLabel ResetLabel = Emitter.AllocateAndBindLabel();
				Emitter.Reset(Local);
				Emitter.Unify(Local, Arg);
				Emitter.Jump(LoopLabel);
				Emitter.BindLabel(ReturnLabel);
				Emitter.Return(Local);

				VProcedure& Procedure = Emitter.MakeProcedure(Context);

				FOp* ResetOp = Procedure.GetPCForOffset(Emitter.GetOffsetForLabel(ResetLabel));
				V_DIE_UNLESS(ResetOp->Opcode == EOpcode::Reset);
			});
		});
	});
}
#endif
