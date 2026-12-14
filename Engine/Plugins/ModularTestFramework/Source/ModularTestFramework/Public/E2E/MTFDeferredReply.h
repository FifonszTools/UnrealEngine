// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "E2E/MTFOpTrampoline.h"
#include "E2E/MTFRepeatUntilTrue.h"
#include "E2E/MTFWireMessages.h"
#include "IMessageContext.h"
#include "Templates/Function.h"
#include "UObject/WeakObjectPtrTemplates.h"

class UMTFEnv;
class UWorld;

namespace UE::MTF
{
	struct FMTFDeferOptions
	{
		// Wall-clock cap on the wait; 0 or less means no cap of its own (the test deadline still ends the wait).
		double TimeoutSeconds = 10.0;

		// Frame cap on the wait, counted in worker frames from the op body; 0 means no frame cap.
		int32 TimeoutFrames = 0;

		// The reply keeps only the failures of the latest predicate evaluation, with no count of the earlier failing ones. The body's failures stay either way.
		bool bLastEvalFailuresOnly = false;

		// Names the wait in timeout errors.
		FString Label;
	};

	/**
	 * Called from inside an op body (a UFUNCTION _Impl or a RunInline lambda): the op's reply is held until Predicate returns true, or until the timeout in Opts ends.
	 * The worker evaluates Predicate once per frame after the frame's work; the op's return value is the one the body produced, and state channels attach as of the frame the predicate held.
	 * One round trip for "do X, reply when Y".
	 *
	 * Rules for Predicate: capture handles or TWeakObjectPtr only, never raw object pointers. It may use MTF_EXPECT; those failures go into the reply after the body's: the latest failing evaluation's, plus one line counting the earlier failing ones. Only one deferral per op: a second call fails the op.
	 * InProcess (no wire): the call returns after the condition held, ticking the worlds meanwhile; a timeout is reported as an error and returns false. Inside a TickUntil predicate it logs an error and evaluates once.
	 *
	 * Returns true when the reply is deferred (wire) or the condition held (InProcess). Returns Predicate() evaluated once when deferred replies are off (MTF.E2E.DeferredReplies 0) or no executor exists.
	 * A timed out deferral replies with bSucceeded false and bDeferTimedOut set.
	 */
	MODULARTESTFRAMEWORK_API bool DeferReplyUntil(TFunction<bool()> Predicate, const FMTFDeferOptions& Opts = FMTFDeferOptions());

	/** Controller side: when ops dispatched while a FMTFScopedOpSchedule is alive run on the worker. */
	struct FMTFOpSchedule
	{
		// Absolute worker frame (GFrameCounter); 0 when unused.
		int64 AtFrame = 0;

		// Frames after the worker frame the op arrives on; 0 when unused. Ignored when AtFrame is set.
		int32 AfterFrames = 0;

		static FMTFOpSchedule MakeAtFrame(int64 Frame)
		{
			FMTFOpSchedule Result;
			Result.AtFrame = Frame;
			return Result;
		}

		static FMTFOpSchedule MakeAfterFrames(int32 Frames)
		{
			FMTFOpSchedule Result;
			Result.AfterFrames = Frames;
			return Result;
		}

		// Runs at the start of the next worker frame.
		static FMTFOpSchedule MakeNextFrame()
		{
			return MakeAfterFrames(1);
		}

		bool IsSet() const
		{
			return (AtFrame > 0) || (AfterFrames > 0);
		}
	};

	/**
	 * While alive, every op this thread dispatches carries Schedule: the worker runs it at the start of the target frame, before that frame's world tick, and its reply says which frame ran it.
	 * An op that arrives during or after its target frame runs on arrival, which can be after that frame's world tick; it counts as late only when it arrives after the target frame.
	 * InProcess: the constructor ticks the worlds until the target frame instead, so the next op runs before that frame's world tick.
	 * Scopes nest; the inner schedule wins. Game thread only.
	 */
	class FMTFScopedOpSchedule
	{
	public:
		MODULARTESTFRAMEWORK_API explicit FMTFScopedOpSchedule(const FMTFOpSchedule& Schedule);
		MODULARTESTFRAMEWORK_API ~FMTFScopedOpSchedule();

		FMTFScopedOpSchedule(const FMTFScopedOpSchedule&) = delete;
		FMTFScopedOpSchedule& operator=(const FMTFScopedOpSchedule&) = delete;

	private:
		FMTFOpSchedule PreviousSchedule;
	};

	/** Worker frames of the last op reply this process received (RanAtFrame, RepliedAtFrame); false before the first reply with frames. Ops run one at a time, so this is the last op's. */
	MODULARTESTFRAMEWORK_API bool GetLastOpFrames(int64& OutRanAtFrame, int64& OutRepliedAtFrame);

	/** The push message the last op reply this process received names (FMTFOpReply::AfterMessageSequence): its states wait for that message; a reply without states names it too. 0 when no push message existed yet. */
	MODULARTESTFRAMEWORK_API int64 GetLastOpReplyAfterMessageSequence();
}

namespace UE::MTF::Private
{
	/** Value of MTF.E2E.DeferredReplies. */
	MODULARTESTFRAMEWORK_API bool AreDeferredRepliesEnabled();

	/** Worker: collects the DeferReplyUntil call made while an op body runs. */
	class FMTFOpDeferScope
	{
	public:
		MODULARTESTFRAMEWORK_API FMTFOpDeferScope();
		MODULARTESTFRAMEWORK_API ~FMTFOpDeferScope();

		FMTFOpDeferScope(const FMTFOpDeferScope&) = delete;
		FMTFOpDeferScope& operator=(const FMTFOpDeferScope&) = delete;

		MODULARTESTFRAMEWORK_API static FMTFOpDeferScope* GetActive();

		// False and sets the error when a deferral was already registered.
		MODULARTESTFRAMEWORK_API bool Register(TFunction<bool()>&& InPredicate, const FMTFDeferOptions& InOptions);

		bool IsDeferred() const
		{
			return Predicate != nullptr;
		}

		bool HasError() const
		{
			return !ErrorText.IsEmpty();
		}

		const FString& GetErrorText() const
		{
			return ErrorText;
		}

		const FMTFDeferOptions& GetOptions() const
		{
			return Options;
		}

		MODULARTESTFRAMEWORK_API TFunction<bool()> TakePredicate();

		// Seconds left of the controller's test deadline when it sent the op (FMTFOpDispatch::DeferDeadlineSeconds); 0 = none.
		void SetDeadlineSeconds(double InDeadlineSeconds)
		{
			DeadlineSeconds = InDeadlineSeconds;
		}

		double GetDeadlineSeconds() const
		{
			return DeadlineSeconds;
		}

	private:
		TFunction<bool()> Predicate;
		FMTFDeferOptions Options;
		FString ErrorText;
		double DeadlineSeconds = 0.0;
		FMTFOpDeferScope* Previous = nullptr;
	};

	/** A reply held until its predicate holds. */
	struct FMTFPendingReply
	{
		int32 CorrelationId = 0;
		FMessageAddress Sender;
		FMTFOpReply Reply;
		TFunction<bool()> Predicate;
		FString Label;
		int64 StartFrame = 0;
		double StartSeconds = 0.0;
		double TimeoutSeconds = 0.0;
		bool bLastEvalFailuresOnly = false;
		// Set by AddPending: how many of Reply.Failures the op body made. Evaluations cut the failures back to it.
		int32 BodyFailureCount = 0;
		// Evaluations so far that failed, for the one-line summary of earlier ones.
		int32 FailingEvalCount = 0;
		int32 TimeoutFrames = 0;
		FName OpName;
		int32 ArgBytes = 0;
		double ReceiveSeconds = 0.0;
		double RunStartSeconds = 0.0;
		double BodySeconds = 0.0;
		// The op body's SkipReplySnapshot / ReplyOlderSnapshotsOnly, applied when the reply completes. Not on the wire.
		bool bSkipReplySnapshot = false;
		bool bReplyOlderOnly = false;
	};

	/**
	 * Worker bookkeeping for deferred replies and ops parked for a frame, with no engine dependency: callers pass the frame number and clock. Game thread only.
	 */
	class FMTFDeferredOpQueue
	{
	public:
		MODULARTESTFRAMEWORK_API void AddPending(FMTFPendingReply&& Entry);

		/** Parks Body for TargetFrame. When TargetFrame is at or before CurrentFrame the body runs now (counted late when before). Returns true when it ran now. */
		MODULARTESTFRAMEWORK_API bool Schedule(int64 TargetFrame, int32 CorrelationId, TFunction<void()> Body, int64 CurrentFrame);

		/** Runs the bodies whose target frame is reached, by target frame then dispatch order. Returns how many ran. */
		MODULARTESTFRAMEWORK_API int32 RunScheduled(int64 CurrentFrame);

		/**
		 * Evaluates every pending predicate (inside an op capture scope, so MTF_EXPECT failures land in the reply). Completes an entry when its predicate holds or its timeout ends:
		 * Reply.RepliedAtFrame is set, and a timeout also sets bSucceeded false, bDeferTimedOut and ErrorText. Returns how many completed.
		 */
		MODULARTESTFRAMEWORK_API int32 TickPending(int64 CurrentFrame, double NowSeconds, TFunctionRef<void(FMTFPendingReply&&)> Complete);

		/** Drops everything without replying; OnDropped gets each dropped correlation id. */
		MODULARTESTFRAMEWORK_API void DropAll(TFunctionRef<void(int32)> OnDropped);

		bool HasWork() const
		{
			return !Pending.IsEmpty() || !ScheduledBodies.IsEmpty();
		}

		int32 GetPendingCount() const
		{
			return Pending.Num();
		}

		int32 GetLateScheduledCount() const
		{
			return LateScheduledCount;
		}

		/** Target frame for a schedule that reached the worker on ArrivalFrame. */
		MODULARTESTFRAMEWORK_API static int64 ResolveTargetFrame(int64 AtFrame, int32 AfterFrames, int64 ArrivalFrame);

	private:
		struct FScheduledBody
		{
			int64 TargetFrame = 0;
			int32 CorrelationId = 0;
			int64 Order = 0;
			TFunction<void()> Body;
		};

		TArray<FMTFPendingReply> Pending;
		TArray<FScheduledBody> ScheduledBodies;
		int64 NextOrder = 0;
		int32 LateScheduledCount = 0;
	};

	/** Resend rule of the controller wire session: a record the worker acked as deferred is never resent. */
	MODULARTESTFRAMEWORK_API bool ShouldResendPendingOp(bool bDeferred, double NowSeconds, double LastSendSeconds, double ResendIntervalSeconds);

	/** Extra seconds the controller waits for a deferred record: its timeout plus slack for the reply to travel. */
	MODULARTESTFRAMEWORK_API double GetDeferExtraSeconds(double TimeoutSeconds);

	/** Largest extra wait of any deferred op this controller process waits on; 0 when none. Set by the wire session, read by the reply wait. */
	MODULARTESTFRAMEWORK_API void SetControllerDeferExtraSeconds(double Seconds);
	MODULARTESTFRAMEWORK_API double GetControllerDeferExtraSeconds();

	/** Controller: the schedule of the innermost live FMTFScopedOpSchedule on this thread. */
	MODULARTESTFRAMEWORK_API bool TryGetActiveOpSchedule(FMTFOpSchedule& OutSchedule);

	/** Controller: the wire session records the frames of each reply it completes. */
	MODULARTESTFRAMEWORK_API void SetLastOpFrames(int64 RanAtFrame, int64 RepliedAtFrame, int64 AfterMessageSequence);

	/** InProcess backend: waits for a condition by ticking the worlds. Returns whether Predicate held. */
	using FLocalDeferWaiter = TFunction<bool(TFunctionRef<bool()> Predicate, const FMTFDeferOptions& Options)>;

	/** InProcess backend: ticks the worlds until GFrameCounter reaches TargetFrame. */
	using FLocalFrameWaiter = TFunction<void(int64 TargetFrame)>;

	/** The waiters of one InProcess backend; Owner is any pointer unique to it. */
	struct FLocalWaiters
	{
		FLocalDeferWaiter Defer;
		FLocalFrameWaiter Frame;
		const void* Owner = nullptr;
	};

	/** Installs Waiters and returns the set it replaces, for the caller to put back. */
	MODULARTESTFRAMEWORK_API FLocalWaiters ExchangeLocalWaiters(FLocalWaiters Waiters);

	/** Clears the waiters when Owner installed them; waiters another owner installed stay. */
	MODULARTESTFRAMEWORK_API void ClearLocalWaiters(const void* Owner);

	MODULARTESTFRAMEWORK_API bool HasLocalDeferWaiter();

	/** InProcess backend: moves the count of TickUntil predicates running now. DeferReplyUntil called inside one logs an error and evaluates once. */
	MODULARTESTFRAMEWORK_API void AddLocalWaitPredicateDepth(int32 Delta);

	struct FScopedLocalWaitPredicate
	{
		FScopedLocalWaitPredicate()
		{
			AddLocalWaitPredicateDepth(1);
		}

		~FScopedLocalWaitPredicate()
		{
			AddLocalWaitPredicateDepth(-1);
		}

		FScopedLocalWaitPredicate(const FScopedLocalWaitPredicate&) = delete;
		FScopedLocalWaitPredicate& operator=(const FScopedLocalWaitPredicate&) = delete;
	};

	/** Game thread: moves the count of state channel fills running now. A local wait (DeferReplyUntil, InProcess op frame schedule) inside one logs an error and does not wait. */
	MODULARTESTFRAMEWORK_API void AddStateFillDepth(int32 Delta);

	struct FScopedStateChannelFill
	{
		FScopedStateChannelFill()
		{
			AddStateFillDepth(1);
		}

		~FScopedStateChannelFill()
		{
			AddStateFillDepth(-1);
		}

		FScopedStateChannelFill(const FScopedStateChannelFill&) = delete;
		FScopedStateChannelFill& operator=(const FScopedStateChannelFill&) = delete;
	};

	/** Controller: counts dispatches (not resends) sent to workers, so tests can compare round trips. Monotonic. */
	MODULARTESTFRAMEWORK_API void AddControllerOpDispatch();
	MODULARTESTFRAMEWORK_API int64 GetControllerOpDispatchCount();

	/**
	 * Worker: for an op that returned false, holds the reply and re-runs the op (Trampoline with the same ArgBytes) once per frame until it returns true.
	 * Reply.MarshalledReturn becomes true (the value of the run that held). Failures of runs that returned false, the first one in Reply included, are dropped, as the controller poll keeps only the last reply's.
	 * Returns false (reply goes out as it is) when the op did not return false, the reply is not a success, the op already deferred, or deferred replies are off.
	 * The wait ends at TimeoutSeconds (0 = no seconds cap, as the controller sends it when timeouts are suppressed) as a timed out deferral; the timed out reply carries the failures of the last run.
	 * A run that fails to execute ends the wait with a failed reply (bSucceeded false, the error in ErrorText), not true.
	 * GetWorld is called at each run, so the repeat follows the worker world across travel.
	 */
	MODULARTESTFRAMEWORK_API bool TryRegisterRepeatUntilTrue(FMTFOpDeferScope& Scope, FOpTrampolineFn Trampoline, TFunction<UWorld*()> GetWorld, const TArray<uint8>& ArgBytes, FMTFOpReply& Reply, double TimeoutSeconds);

	/** Controller: the env whose test deadline dispatches stamp (UMTFEnv::StartTest sets it). */
	MODULARTESTFRAMEWORK_API void SetDeferDeadlineEnv(UMTFEnv* Env);

	/** Controller: the deadline a dispatch stamps, seconds left of the test deadline (an active FMTFDeadlineScope included), at least 0.1. 0 when timeouts are suppressed, off the game thread, or no deadline is active. */
	MODULARTESTFRAMEWORK_API double GetDispatchDeferDeadlineSeconds();

	/**
	 * Worker: seconds cap of a parked reply. The wait's own cap (seconds or frames) wins; a wait with neither ends at the controller's stamped deadline (0 = no cap).
	 * SecondsSinceReceive is subtracted from a stamped deadline (an op that waited to be scheduled has less left), kept at least 0.001 since 0 means no cap.
	 */
	MODULARTESTFRAMEWORK_API double ResolveDeferTimeoutSeconds(double TimeoutSeconds, int32 TimeoutFrames, double DeadlineSeconds, double SecondsSinceReceive = 0.0);

#if !UE_BUILD_SHIPPING
	/** Worker test seam: the next Count repeat runs (TryRegisterRepeatUntilTrue) fail to execute. Game thread only. */
	MODULARTESTFRAMEWORK_API void ForceRepeatRunErrorsForTest(int32 Count);
#endif
}
