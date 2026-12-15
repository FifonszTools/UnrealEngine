// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/AnsiString.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMisc.h"

class UObject;
class UWorld;
struct FFrame;

struct FVersePredictsNode
{
	static inline constexpr int32 InvalidID{-1};
	static inline constexpr int32 ServerID{0};

	static FVersePredictsNode Server() { return FVersePredictsNode{ServerID}; }

	int32 Value{InvalidID};

	FVersePredictsNode() = default;
	FVersePredictsNode(bool) = delete;

	explicit FVersePredictsNode(int32 InValue) : Value{InValue} {}
	operator int32() const { return Value; }

	bool operator==(const FVersePredictsNode&) const = default;
	bool IsValid() const { return Value >= 0; }
	bool IsServer() const { return FVersePredictsNode::IsServer(Value); }
	bool IsClient() const { return IsValid() && !IsServer(); }
	static bool IsServer(int32 Value) { return Value == ServerID; }
};
inline uint32 GetTypeHash(const FVersePredictsNode Node)
{
	const auto& [A] = Node;
	return GetTypeHash(A);
}

namespace verse
{

class FContentScopeGuard;

VERSENATIVE_API FVersePredictsNode& GetTLSPredictsClientContextNodeID();

/** Whether this thread is inside the server's run of a <predicts> handler (FScopedServerPredictsContext). */
VERSENATIVE_API bool IsInServerPredictsContext();

/**
 * Brackets the server's invocation of a <predicts> handler,
 * so native code the handler reaches can tell a predicted write from any other server write:
 * a transform written inside one travels with the frame's <predicts> payload (transform_component).
 * Brackets nest.
 * bEnter false brackets nothing.
 */
class FScopedServerPredictsContext
{
public:
	VERSENATIVE_API explicit FScopedServerPredictsContext(bool bEnter);
	VERSENATIVE_API ~FScopedServerPredictsContext();

	FScopedServerPredictsContext(const FScopedServerPredictsContext&) = delete;
	FScopedServerPredictsContext(FScopedServerPredictsContext&&) = delete;
	FScopedServerPredictsContext& operator=(const FScopedServerPredictsContext&) = delete;
	FScopedServerPredictsContext& operator=(FScopedServerPredictsContext&&) = delete;

private:
	bool bEntered = false;
};

class FScopedClientPredictsContext
{
public:
	// The content guard outlives this context so budget restoration precedes its exit-time check.
	VERSENATIVE_API explicit FScopedClientPredictsContext(FVersePredictsNode Node, FContentScopeGuard& ContentScopeGuard);
	VERSENATIVE_API ~FScopedClientPredictsContext();

	FScopedClientPredictsContext(const FScopedClientPredictsContext&) = delete;
	FScopedClientPredictsContext(FScopedClientPredictsContext&&) = delete;
	FScopedClientPredictsContext& operator=(const FScopedClientPredictsContext&) = delete;
	FScopedClientPredictsContext& operator=(FScopedClientPredictsContext&&) = delete;

	bool CanExecute() const { return bCanExecute; }
	VERSENATIVE_API bool PrepareNextCallInBatch();
#if WITH_VERSE_BPVM && !WITH_ENGINE
	/** Test-only: shifts the active client execution timer backward by Seconds without sleeping. */
	static VERSENATIVE_API void DebugAdvanceExecutionTime(double Seconds);
	/** Test-only: runs Callback with FScriptTimeLimiter at depth 0 (matching engine tick/input dispatch outside any outer content scope). */
	static VERSENATIVE_API void DebugRunWithZeroScriptTimerDepth(TFunctionRef<void()> Callback);
#endif

private:
	struct FBudgetSave
	{
		double StartingTime = 0.0;
		double TotalOverheadTime = 0.0;
		float HangDetectionThresholdSeconds = 0.0f;
		double ActiveHangThresholdSeconds = 0.0;
		bool bExcludeOverhead = false;
#if DO_BLUEPRINT_GUARD
		int32 MaxLoopIterations = 0;
#endif
		FFrame* OuterStackFrame = nullptr;
		bool bOuterFrameAbortingExecution = false;
		bool bRaiseRuntimeErrorOnExecutionTimeLimit = false;
	};

	static FBudgetSave ApplyBudget();
	static double RestoreBudget(FBudgetSave& Saved);
	bool CheckCallStalled(double CallStartingTime, double CallOverheadTime, double CallElapsed) const;

	FVersePredictsNode PreviousPredictsClientNodeID;
	FBudgetSave BudgetSave;
	double AccumulatedExecutionSeconds = 0.0;
	bool bEnteredTopLevel = false;
	bool bCanExecute = true;
};

#if WITH_VERSE_BPVM && !DO_BLUEPRINT_GUARD
/**
 * Aborts the client <predicts> call running on this thread once it is out of time, has made more of these checks than
 * Verse.Predicts.ClientCallMaxLoopIterations, or has nested Verse calls deeper than Verse.Predicts.ClientCallMaxRecursionDepth.
 * Does nothing outside such a call.
 */
VERSENATIVE_API void EnforceClientPredictsBudget(FFrame& Stack);
#endif

/** A client's circuit breaker as read now, for the systems that share its per-tick budget; reading it changes nothing. */
struct FClientCircuitBreakerState
{
	/** Verse.Predicts.ClientPerTickBudgetSeconds, what this tick has spent of it, and what is left (0 once tripped or once the tick's budget is spent). */
	double BudgetSeconds = 0.0;
	double SpentSeconds = 0.0;
	double RemainingSeconds = 0.0;
	/** The abort bucket leaked to now, the level that trips it (Verse.Predicts.CircuitBreakerCapacity) and its leak per second. */
	double Level = 0.0;
	double Capacity = 0.0;
	double LeakRate = 0.0;
	bool bAbortedThisFrame = false;
	bool bTripped = false;
};

struct FPredictsContextDelegates
{
	static VERSENATIVE_API TDelegate<bool(const UObject*)> IsRunnable;
	static VERSENATIVE_API TDelegate<bool(FVersePredictsNode)> CanClientExecute;
	static VERSENATIVE_API TDelegate<void(FVersePredictsNode, double)> EndClientExecution;
	/** Reports a top-level call that finished past the hang threshold; returns true if the client may continue executing. */
	static VERSENATIVE_API TDelegate<bool(FVersePredictsNode)> OnClientExecutionStalled;
	static VERSENATIVE_API TDelegate<bool(const UWorld*)> IsClientCircuitBreakerTripped;
	static VERSENATIVE_API TMulticastDelegate<void(const UWorld*)> OnClientCircuitBreakerChanged;
	/** The circuit breaker of the client bound to World; false with no such client (a server, a world without predicts). */
	static VERSENATIVE_API TDelegate<bool(const UWorld*, FClientCircuitBreakerState&)> GetClientCircuitBreakerState;
	static VERSENATIVE_API TMulticastDelegate<void()> OnTopLevelPredictsContextExited;
	static VERSENATIVE_API TDelegate<void(const UWorld*, UObject*, const FAnsiString&)> ServerMarkObjectFieldDirty;
	static VERSENATIVE_API TDelegate<bool(const UObject*)> ClientShouldAbortOnAccessOf;
	static VERSENATIVE_API TDelegate<void()> ClientAbortCurrentPredictsContext;
};

} // namespace verse
