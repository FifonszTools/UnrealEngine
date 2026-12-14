// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsContext.h"

#if WITH_VERSE_BPVM
#include "HAL/PlatformTime.h"
#include "Math/NumericLimits.h"
#include "UObject/Script.h"
#include "UObject/ScriptTimeLimiter.h"
#include "UObject/Stack.h"
#include "VerseNativeCVars.h"
#include "VerseVM/VVMContentScope.h"
#include "VerseVM/VVMVerseHangDetection.h"
#endif

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
#include "Blueprint/BlueprintExceptionInfo.h"
#include "VerseStm.h"
#endif

namespace verse
{

FVersePredictsNode& GetTLSPredictsClientContextNodeID()
{
	thread_local FVersePredictsNode TLSPredictsClientContextNodeID;
	return TLSPredictsClientContextNodeID;
}

static int32& GetTLSServerPredictsContextDepth()
{
	thread_local int32 TLSServerPredictsContextDepth = 0;
	return TLSServerPredictsContextDepth;
}

#if WITH_VERSE_BPVM
static bool& GetTLSCurrentCallRunawayAborted()
{
	thread_local bool bTLSCurrentCallRunawayAborted = false;
	return bTLSCurrentCallRunawayAborted;
}

void NoteClientPredictsRunawayAbort()
{
	GetTLSCurrentCallRunawayAborted() = true;
}
#endif

bool IsInServerPredictsContext()
{
	return GetTLSServerPredictsContextDepth() > 0;
}

FScopedServerPredictsContext::FScopedServerPredictsContext(bool bEnter)
	: bEntered(bEnter)
{
	if (bEntered)
	{
		++GetTLSServerPredictsContextDepth();
	}
}

FScopedServerPredictsContext::~FScopedServerPredictsContext()
{
	if (bEntered)
	{
		--GetTLSServerPredictsContextDepth();
	}
}

TDelegate<bool(const UObject*)> FPredictsContextDelegates::IsRunnable;
TDelegate<bool(FVersePredictsNode)> FPredictsContextDelegates::CanClientExecute;
TDelegate<void(FVersePredictsNode, double)> FPredictsContextDelegates::EndClientExecution;
TDelegate<bool(FVersePredictsNode)> FPredictsContextDelegates::OnClientExecutionStalled;
TDelegate<bool(const UWorld*)> FPredictsContextDelegates::IsClientCircuitBreakerTripped;
TMulticastDelegate<void(const UWorld*)> FPredictsContextDelegates::OnClientCircuitBreakerChanged;
TDelegate<bool(const UWorld*, FClientCircuitBreakerState&)> FPredictsContextDelegates::GetClientCircuitBreakerState;
TMulticastDelegate<void()> FPredictsContextDelegates::OnTopLevelPredictsContextExited;
TDelegate<void(const UWorld*, UObject*, const FAnsiString&)> FPredictsContextDelegates::ServerMarkObjectFieldDirty;
TDelegate<bool(const UObject*)> FPredictsContextDelegates::ClientShouldAbortOnAccessOf;
TDelegate<void()> FPredictsContextDelegates::ClientAbortCurrentPredictsContext;

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
static int32& GetTLSClientPredictsCallChecks()
{
	thread_local int32 TLSClientPredictsCallChecks = 0;
	return TLSClientPredictsCallChecks;
}

void EnforceClientPredictsBudget(FFrame& Stack)
{
	if (!GetTLSPredictsClientContextNodeID().IsClient())
	{
		return;
	}

	// ApplyBudget has pointed FScriptTimeLimiter at Verse.Predicts.ClientHangThresholdSeconds.
	constexpr int32 ChecksPerClockRead = 256;
	const int32 Checks = ++GetTLSClientPredictsCallChecks();
	const bool bTooManyChecks = Checks > Verse::GPredictsClientCallMaxLoopIterations;
	const bool bTooDeep = Verse::Stm::StmFrameDepth() > Verse::GPredictsClientCallMaxRecursionDepth;
	const bool bOutOfTime = Checks % ChecksPerClockRead == 0 && UE::FScriptTimeLimiter::Get().HasExceededTimeLimit();
	if (bTooManyChecks || bTooDeep || bOutOfTime)
	{
		// FVerseNativeModule::HandleBlueprintException aborts Stack and rolls VerseSTM back.
		FBlueprintCoreDelegates::ThrowScriptException(Stack.Object, Stack, FBlueprintExceptionInfo(
			EBlueprintExceptionType::InfiniteLoop,
			INVTEXT("Client <predicts> call exceeded its execution budget")));
	}
}
#endif

FScopedClientPredictsContext::FBudgetSave FScopedClientPredictsContext::ApplyBudget()
{
#if WITH_VERSE_BPVM
	FBudgetSave Saved;
	// Pin FScriptTimeLimiter above depth 0 so refreshing a terminated FContentScopeGuard mid-batch preserves StartingTime.
	UE::FScriptTimeLimiter::Get().StartTimer();
	Saved.StartingTime = FPlatformTime::Seconds();
	Saved.TotalOverheadTime = 0.0;
	UE::FScriptTimeLimiter::Get().SwapTimerState(Saved.StartingTime, Saved.TotalOverheadTime);

	Saved.HangDetectionThresholdSeconds = Verse::GPredictsClientHangThresholdSeconds;
	VerseHangDetection::SwapVerseHangThreshold(Saved.HangDetectionThresholdSeconds);
	Saved.ActiveHangThresholdSeconds = static_cast<double>(VerseHangDetection::VerseHangThreshold());
	Saved.bExcludeOverhead = VerseHangDetection::ShouldExcludeOverhead();

	Saved.OuterStackFrame = FFrame::GetThreadLocalTopStackFrame();
	Saved.bOuterFrameAbortingExecution = Saved.OuterStackFrame && Saved.OuterStackFrame->bAbortingExecution;

	Saved.bRaiseRuntimeErrorOnExecutionTimeLimit = false;
	FContentScopeGuard::SwapRaiseRuntimeErrorOnExecutionTimeLimit(Saved.bRaiseRuntimeErrorOnExecutionTimeLimit);

#if DO_BLUEPRINT_GUARD
	Saved.MaxLoopIterations = Verse::GPredictsClientCallMaxLoopIterations;
	FBlueprintCoreDelegates::SwapScriptMaximumLoopIterations(Saved.MaxLoopIterations);
	FBlueprintContextTracker::Get().ResetRunaway();
#else
	GetTLSClientPredictsCallChecks() = 0;
#endif

	return Saved;
#else
	unimplemented();
	return {};
#endif
}

double FScopedClientPredictsContext::RestoreBudget(FBudgetSave& Saved)
{
#if WITH_VERSE_BPVM
	const double EndTime = FPlatformTime::Seconds();
	UE::FScriptTimeLimiter::Get().SwapTimerState(Saved.StartingTime, Saved.TotalOverheadTime);
	UE::FScriptTimeLimiter::Get().StopTimer();
	VerseHangDetection::SwapVerseHangThreshold(Saved.HangDetectionThresholdSeconds);
	FContentScopeGuard::SwapRaiseRuntimeErrorOnExecutionTimeLimit(Saved.bRaiseRuntimeErrorOnExecutionTimeLimit);

#if DO_BLUEPRINT_GUARD
	FBlueprintCoreDelegates::SwapScriptMaximumLoopIterations(Saved.MaxLoopIterations);
	FBlueprintContextTracker::Get().ResetRunaway();
#endif

	// ~FFrame propagates bAbortingExecution into Saved.OuterStackFrame when the top-level <predicts> frame unwinds.
	if (Saved.OuterStackFrame)
	{
		Saved.OuterStackFrame->bAbortingExecution = Saved.bOuterFrameAbortingExecution;
	}

	const double OverheadTime = Saved.bExcludeOverhead ? Saved.TotalOverheadTime : 0.0;
	return EndTime - Saved.StartingTime - OverheadTime;
#else
	unimplemented();
	return 0.0;
#endif
}

FScopedClientPredictsContext::FScopedClientPredictsContext(FVersePredictsNode Node, FContentScopeGuard&)
{
	if (!Node.IsClient())
	{
		return;
	}

	PreviousPredictsClientNodeID = verse::GetTLSPredictsClientContextNodeID();
	if (PreviousPredictsClientNodeID.IsClient())
	{
		ensure(PreviousPredictsClientNodeID == Node);
		return;
	}

	if (!FPredictsContextDelegates::CanClientExecute.IsBound() || !FPredictsContextDelegates::CanClientExecute.Execute(Node))
	{
		bCanExecute = false;
		return;
	}

	verse::GetTLSPredictsClientContextNodeID() = Node;
	BudgetSave = ApplyBudget();
#if WITH_VERSE_BPVM
	GetTLSCurrentCallRunawayAborted() = false;
#endif
	bEnteredTopLevel = true;
}

bool FScopedClientPredictsContext::CheckCallStalled(double CallStartingTime, double CallOverheadTime, double CallElapsed) const
{
#if WITH_VERSE_BPVM
	return CallElapsed >= BudgetSave.ActiveHangThresholdSeconds
		&& VerseHangDetection::IsComputationLimitExceeded(CallStartingTime, BudgetSave.ActiveHangThresholdSeconds + CallOverheadTime);
#else
	unimplemented();
	return false;
#endif
}

bool FScopedClientPredictsContext::PrepareNextCallInBatch()
{
#if WITH_VERSE_BPVM
	if (!bCanExecute)
	{
		return false;
	}

	if (!bEnteredTopLevel)
	{
		const FFrame* TopFrame = FFrame::GetThreadLocalTopStackFrame();
		return !TopFrame || !TopFrame->bAbortingExecution;
	}

	const bool bRunawayAborted = GetTLSCurrentCallRunawayAborted();
	GetTLSCurrentCallRunawayAborted() = false;

	const double Now = FPlatformTime::Seconds();
	double CallStartingTime = Now;
	double CallOverheadTime = 0.0;
	UE::FScriptTimeLimiter::Get().SwapTimerState(CallStartingTime, CallOverheadTime);
	const double OverheadTime = BudgetSave.bExcludeOverhead ? CallOverheadTime : 0.0;
	const double CallElapsed = Now - CallStartingTime - OverheadTime;
	AccumulatedExecutionSeconds += CallElapsed;

	if (!bRunawayAborted && CheckCallStalled(CallStartingTime, OverheadTime, CallElapsed))
	{
		const FVersePredictsNode Node = verse::GetTLSPredictsClientContextNodeID();
		if (FPredictsContextDelegates::OnClientExecutionStalled.IsBound()
			&& !FPredictsContextDelegates::OnClientExecutionStalled.Execute(Node))
		{
			bCanExecute = false;
			return false;
		}
	}

#if DO_BLUEPRINT_GUARD
	FBlueprintContextTracker::Get().ResetRunaway();
#else
	GetTLSClientPredictsCallChecks() = 0;
#endif
	if (BudgetSave.OuterStackFrame)
	{
		BudgetSave.OuterStackFrame->bAbortingExecution = BudgetSave.bOuterFrameAbortingExecution;
	}

	return true;
#else
	unimplemented();
	return false;
#endif
}

#if WITH_VERSE_BPVM && !WITH_ENGINE
void FScopedClientPredictsContext::DebugAdvanceExecutionTime(double Seconds)
{
	check(GetTLSPredictsClientContextNodeID().IsClient());
	UE::FScriptTimeLimiter& TimeLimiter = UE::FScriptTimeLimiter::Get();
	double StartingTime = 0.0;
	double TotalOverheadTime = 0.0;
	TimeLimiter.SwapTimerState(StartingTime, TotalOverheadTime);
	StartingTime -= Seconds;
	if (StartingTime == 0.0)
	{
		StartingTime = -TNumericLimits<double>::Min();
	}
	TimeLimiter.SwapTimerState(StartingTime, TotalOverheadTime);
}

void FScopedClientPredictsContext::DebugRunWithZeroScriptTimerDepth(TFunctionRef<void()> Callback)
{
	UE::FScriptTimeLimiter& TimeLimiter = UE::FScriptTimeLimiter::Get();
	// FContentScopeGuard::OnInactive runs just before ~FContentScopeGuard calls StopTimer(), so depth is 1 here.
	double SavedStartingTime = 0.0;
	double SavedTotalOverheadTime = 0.0;
	TimeLimiter.SwapTimerState(SavedStartingTime, SavedTotalOverheadTime);
	TimeLimiter.StopTimer();
	Callback();
	TimeLimiter.StartTimer();
	TimeLimiter.SwapTimerState(SavedStartingTime, SavedTotalOverheadTime);
}
#endif

FScopedClientPredictsContext::~FScopedClientPredictsContext()
{
	if (!bEnteredTopLevel)
	{
		return;
	}

	const FVersePredictsNode Node = verse::GetTLSPredictsClientContextNodeID();
#if WITH_VERSE_BPVM
	const bool bRunawayAborted = GetTLSCurrentCallRunawayAborted();
	GetTLSCurrentCallRunawayAborted() = false;
#else
	const bool bRunawayAborted = false;
#endif
	const double LastCallElapsed = RestoreBudget(BudgetSave);
	const double LastCallOverhead = BudgetSave.bExcludeOverhead ? BudgetSave.TotalOverheadTime : 0.0;
	const bool bStalled = !bRunawayAborted && CheckCallStalled(BudgetSave.StartingTime, LastCallOverhead, LastCallElapsed);

	FPredictsContextDelegates::EndClientExecution.ExecuteIfBound(Node, AccumulatedExecutionSeconds + LastCallElapsed);
	if (bStalled && FPredictsContextDelegates::OnClientExecutionStalled.IsBound())
	{
		FPredictsContextDelegates::OnClientExecutionStalled.Execute(Node);
	}
	verse::GetTLSPredictsClientContextNodeID() = PreviousPredictsClientNodeID;
	FPredictsContextDelegates::OnTopLevelPredictsContextExited.Broadcast();
}

} // namespace verse
