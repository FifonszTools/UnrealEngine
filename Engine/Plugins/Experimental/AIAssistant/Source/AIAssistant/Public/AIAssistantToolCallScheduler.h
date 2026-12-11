// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Misc/NotNull.h"
#include "Misc/Optional.h"
#include "Templates/ValueOrError.h"
#include "UObject/NameTypes.h"

#include "ToolsetRegistry/ToolAccessMode.h"
#include "ToolsetRegistry/ToolCallContext.h"

#include "AIAssistantConversationTypes.h"

namespace UE::AIAssistant
{
	/**
	 * Where one tool call is, between the engine accepting it and the agent being
	 * answered. Backgrounded and Canceling are both "answered but still running".
	 */
	enum class EToolCallState : uint8
	{
		Pending,
		Running,
		Backgrounded,
		Canceling,
		Completed,
		Canceled,
		Skipped,
	};

	/** Whether State is one a call can never leave. */
	bool IsTerminalToolCallState(EToolCallState State);

	const TCHAR* LexToString(EToolCallState State);

	/** One tool call the scheduler has accepted and not yet finished with. */
	struct FToolCallRecord
	{
		/** Identity fields are names: they are only ever compared, never parsed. */
		FName ToolCallId;
		FName ConversationId;
		/** The agent message this call arrived in. Failure and write ordering are per round. */
		FName RoundId;
		FString ToolName;
		FString ArgumentsRawJson;
		TOptional<FString> Model;
		/** The blocking window the call set for itself, in milliseconds. */
		TOptional<double> BlockingWindowMs;
		/**
		 * What the tool does to the editor, as the sink classified it when the call was
		 * accepted. A tool the sink cannot classify is Execute. A read is classified again
		 * just before it starts, as the registry can replace its toolset while it waits.
		 */
		EToolAccessMode AccessMode = EToolAccessMode::Execute;
		EToolCallState State = EToolCallState::Pending;
		bool bAnswered = false;
		/**
		 * Set once the call's blocking window has answered it, which is narrower than the
		 * window elapsing: a call stopped inside its window was answered by the stop, and
		 * this stays false however long its tool then runs.
		 *
		 * The call keeps running from here: the slot it held is given up for the next one,
		 * and the record stays until the tool itself settles so a stop can still reach it.
		 * Survives the move to Canceling, which is what keeps a stop from taking the slot
		 * back - and why a call stopped inside its window, which still owes its slot, must
		 * not have this set.
		 */
		bool bWindowExpired = false;
		/**
		 * Set once a stop has been asked for, whoever asked. A stopped call that settles with
		 * an error does not fail its round, unless it also reached its time limit. A tripped
		 * CancellationSource is not the same signal: the sink also trips it for a call that
		 * outlasted its time limit, and that call failed.
		 */
		bool bCancelRequested = false;
		/**
		 * Set once the sink reports the call outlasted its time limit. Such a call failed
		 * however it was asked to stop before then, as its tool may still be editing.
		 */
		bool bReachedTimeLimit = false;
		/** Set once the tool settles, whether it succeeded or failed. */
		TOptional<TValueOrError<FString, FString>> Result;
		/**
		 * Trips to ask the running tool to stop. Minted at dispatch, so a call that was
		 * cancelled before it started has none: there is no tool to ask.
		 *
		 * Cancellation is cooperative. Tripping this asks; a tool that never polls runs
		 * to completion regardless.
		 */
		TOptional<UE::ToolsetRegistry::FToolCancellationSource> CancellationSource;
	};

	/**
	 * Everything the scheduler needs the outside world to do. Substituted in tests.
	 *
	 * The implementer owns the scheduler it is passed to, so it always outlives it.
	 * Dispatch, Answer and ReportOutcome are called on the game thread, and may be called
	 * re-entrantly: a synchronous tool settles inside Dispatch, before Dispatch has
	 * returned. The record is taken by value because re-entering can retire or rehash the
	 * scheduler's own.
	 */
	class IToolCallSink
	{
	public:
		virtual ~IToolCallSink() = default;

		/** Start the tool. The record is Running. */
		virtual void Dispatch(FToolCallRecord Record) = 0;

		/**
		 * Post this call's one and only answer to the agent. The record's state says
		 * which answer is owed: Completed carries the tool's result, Backgrounded says
		 * the work continues, Canceling and Canceled abort at the user's request, and
		 * Skipped aborts because an earlier call in the round failed.
		 */
		virtual void Answer(FToolCallRecord Record) = 0;

		/** Report a settled tool that was already answered, as context for the agent. */
		virtual void ReportOutcome(FToolCallRecord Record) = 0;

		/**
		 * How much authority a tool exercises over the editor. Asked as the call is accepted,
		 * and again just before a read starts.
		 *
		 * @param ToolName The fully-qualified name the agent called the tool by.
		 * @return The tool's access mode, or Execute when the tool cannot be classified, so a
		 *         call counts as a write unless its tool is known only to read.
		 */
		virtual EToolAccessMode GetToolAccessMode(const FString& ToolName) = 0;
	};

	/**
	 * Owns every in-flight tool call and the state machine each one moves through.
	 *
	 * Tool calls arrive a round at a time and are dispatched as concurrency allows.
	 * Futures do not chain: whoever owns a tool's completion, its blocking window, or
	 * the user's stop gesture reports it here as one event, and this decides what that
	 * means. Every accepted call is answered exactly once and reaches a terminal state.
	 *
	 * The owner must Drain() before dropping the scheduler; see the destructor for why
	 * this cannot be done for it.
	 *
	 * Game thread only, and unsynchronized. Report an event that settled on another
	 * thread from a game-thread continuation.
	 */
	class FToolCallScheduler
	{
	public:
		/** How many calls may be Running at once until SetMaxConcurrentCalls says otherwise. */
		static constexpr int32 DefaultMaxConcurrentCalls = 10;

		/**
		 * @param InSink The owner, which must outlive this scheduler. Borrowed, not owned:
		 *        a shared pointer would close a cycle back onto its own owner.
		 */
		explicit FToolCallScheduler(TNotNull<IToolCallSink*> InSink);

		/**
		 * Reports calls the owner left unanswered rather than answering them: the sink is
		 * the owner, and by the time a member destructor runs the owner is already partway
		 * through its own, so calling back into it is not safe. Drain() while alive.
		 */
		~FToolCallScheduler();

		FToolCallScheduler(const FToolCallScheduler&) = delete;
		FToolCallScheduler& operator=(const FToolCallScheduler&) = delete;

		/**
		 * Accept one agent message's tool calls and dispatch what policy allows.
		 *
		 * Reads start whenever concurrency allows. A call that is not a read waits until every
		 * earlier call in its round that is not a read has finished, so a round's writes
		 * finish in the order the agent sent them. A write the agent was told is still running
		 * in the background no longer holds the order, as it no longer holds a slot. When a
		 * call that is not a read fails, the round's pending calls that are not reads are
		 * skipped: the agent sent them to follow the one that failed. Reads are never skipped.
		 *
		 * @param RoundId The message the calls arrived in. Write ordering and skipping on
		 *        failure are scoped to it.
		 * @param ConversationId The conversation to answer, and the unit a stop gesture cancels.
		 * @param Calls The calls, in the order they must run. Consumed, so the caller must
		 *        move them in. A call with no id, or an id already known, is dropped rather
		 *        than dispatched.
		 */
		void EnqueueRound(FName RoundId, FName ConversationId, TArray<FToolCallContent>&& Calls);

		/** The tool finished, however it finished. Answers the call, or reports it late. */
		void NotifyToolSettled(FName ToolCallId, TValueOrError<FString, FString> Result);

		/** The blocking window elapsed with the tool still running. */
		void NotifyWindowExpired(FName ToolCallId);

		/** A cancelled tool gave up rather than running to completion. */
		void NotifyCancelAcknowledged(FName ToolCallId);

		/**
		 * The call outlasted its time limit. Report it before the limit's error settles the
		 * call, so that error fails the round even for a call that was asked to stop.
		 * Unknown ids are ignored.
		 */
		void NotifyTimeLimitReached(FName ToolCallId);

		/** Cancel one call. Unknown ids and terminal calls are ignored. */
		void RequestCancel(FName ToolCallId);

		/**
		 * Stop the generation this conversation is in: cancel the calls it is still waiting
		 * on, which is every one not yet answered.
		 *
		 * Backgrounded calls are left running. They were answered when their window
		 * expired, so the conversation is not waiting on them and may be several turns
		 * past; stopping one is the agent's to ask for, through its own tools.
		 */
		void RequestStopGeneration(FName ConversationId);

		/** Force every call terminal, answering any that were not. For teardown. */
		void Drain();

		/** The call's state, or unset when no record is held for that id. */
		TOptional<EToolCallState> GetState(FName ToolCallId) const;

		/** Ids of this conversation's calls that have not reached a terminal state. */
		TArray<FName> GetActiveToolCallIds(FName ConversationId) const;

		/** The conversation the call belongs to, or unset when no record is held for that id. */
		TOptional<FName> GetConversationId(FName ToolCallId) const;

		/** One in-flight call, as much of it as something outside the scheduler needs. */
		struct FActiveToolCall
		{
			FName ToolCallId;
			/** The agent message the call arrived in, so callers can tell siblings apart. */
			FName RoundId;
			FString ToolName;
			EToolCallState State = EToolCallState::Pending;
		};

		/** This conversation's calls that have not reached a terminal state, in dispatch order. */
		TArray<FActiveToolCall> GetActiveCalls(FName ConversationId) const;

		/** How many calls may be Running at once. Defaults to DefaultMaxConcurrentCalls. */
		void SetMaxConcurrentCalls(int32 InMaxConcurrentCalls);

	private:
		/** Move Record to To if that edge is legal. Logs and ignores it if not. */
		bool Transition(FToolCallRecord& Record, EToolCallState To);

		/** Post the record's answer. At most once per call, ever. */
		void Answer(FToolCallRecord& Record);

		/** Signal cancellation, answering the call if it had not been answered yet. */
		void CancelRecord(FToolCallRecord& Record);

		/** Dispatch pending calls while concurrency and round policy allow, then evict. */
		void Pump();
		void PumpOnce();
		void SkipCall(FName ToolCallId);
		void DispatchCall(FName ToolCallId);

		/** Rounds holding a failed call that is not a read, so their pending writes are skipped. */
		TSet<FName> GatherFailedRounds() const;

		/** Drop records for rounds whose every call is terminal. */
		void EvictFinishedRounds();

		/**
		 * How many calls hold a concurrency slot. A cancelled call keeps its slot until its
		 * tool settles: cancellation is cooperative, so the tool may still be editing, and
		 * starting the next one beside it would run two staging scopes over the same edits.
		 *
		 * A backgrounded call holds nothing: letting the next one start is what backgrounding
		 * is for. A stop reaches calls in both states, so Canceling on its own does not say
		 * whether a slot is still owed; bWindowExpired is what separates a call stopped
		 * inside its blocking window, which keeps its slot, from a backgrounded call that
		 * gave its slot up before the stop arrived and must not take one back.
		 */
		int32 CountOccupiedSlots() const;

		/** The owner. Outlives this scheduler by construction. */
		TNotNull<IToolCallSink*> Sink;
		TMap<FName, FToolCallRecord> Records;
		/** Tool call ids in dispatch order. Rebuilt as rounds are evicted. */
		TArray<FName> DispatchOrder;
		int32 MaxConcurrentCalls = DefaultMaxConcurrentCalls;
	};
}
