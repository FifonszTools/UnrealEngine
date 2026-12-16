// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "LoreCoreAPI.h"

#include "Async/Async.h"
#include "Async/Future.h"
#include "Containers/Ticker.h"
#include "HAL/PlatformTime.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

namespace LoreCore::Private
{

/**
 * Accumulates one event's standard payload into Result: log text into the channel its level names,
 * and a COMPLETE status into StatusCode. Appends only, so folding a stream accumulates it.
 *
 * A COMPLETE's error message is not folded: Lore also logs the failure at ERROR, so the log already
 * puts it in Errors, with its trace. The detail stays on the event for a handler that wants it.
 *
 * A channel the caller did not ask for is not transcoded, which is the point of asking. The status
 * is not a channel and is always taken: it is a scalar, and the result means nothing without it.
 */
void FoldEvent(const FLoreEventView& Event, FLoreResult& Result, ELoreFoldChannels Channels)
{
	if (const FLoreLogEventDataView Log = Event.AsLog())
	{
		// Messages is where INFO, NONE and any level Lore adds later land. NONE is the level Lore
		// reports when it has none to give, not a request to drop the message.
		ELoreFoldChannels Channel = ELoreFoldChannels::Messages;
		TArray<FString>*  Target  = &Result.Messages;

		switch (Log.GetLevel())
		{
		case LORE_LOG_LEVEL_TRACE:
			Channel = ELoreFoldChannels::Trace;
			Target  = &Result.Trace;
			break;

		case LORE_LOG_LEVEL_DEBUG:
			Channel = ELoreFoldChannels::Debug;
			Target  = &Result.Debug;
			break;

		case LORE_LOG_LEVEL_WARN:
			Channel = ELoreFoldChannels::Warnings;
			Target  = &Result.Warnings;
			break;

		case LORE_LOG_LEVEL_ERROR:
			Channel = ELoreFoldChannels::Errors;
			Target  = &Result.Errors;
			break;

		case LORE_LOG_LEVEL_NONE:
		case LORE_LOG_LEVEL_INFO:
		default:
			break;
		}

		// Tested before ToString(), so an unasked-for channel allocates nothing.
		if (EnumHasAnyFlags(Channels, Channel))
		{
			Target->Add(Log.GetMessage().ToString());
		}

		return;
	}

	if (const FLoreCompleteEventDataView Complete = Event.AsComplete())
	{
		Result.StatusCode = Complete.GetStatus();
	}

	// END is a lifetime signal rather than a payload, so it folds to nothing; so does every event
	// this function does not name.
}

/**
 * Wraps a borrowed config in an owning one, so a blocking call can lend its config to a state that
 * owns what it delivers through.
 *
 * Only sound while the call blocks: the by-reference capture is what makes this allocate nothing, and
 * it dangles the moment the caller's config goes out of scope.
 */
FLoreEventCallbackConfig MakeBorrowingConfig(const FLoreEventCallbackConfig& Callback)
{
	return FLoreEventCallbackConfig(
		[&Callback](FLoreEventView Event, uint64 UserContext)
		{
			Callback.GetHandler()(Event, UserContext);
		},
		Callback.GetUserContext(),
		Callback.GetFoldChannels());
}

/**
 * Runs Continuation on CompletionThread.
 */
void DispatchToCompletionThread(
	ELoreCompletionThread CompletionThread,
	TUniqueFunction<void()> Continuation)
{
	switch (CompletionThread)
	{
	case ELoreCompletionThread::GameThread:
		// A one-shot core ticker which needs the game thread to drain its task queue.
		ExecuteOnGameThread(UE_SOURCE_LOCATION, MoveTemp(Continuation));
		break;
	case ELoreCompletionThread::WorkerThread:
	default:
		AsyncTask(ENamedThreads::AnyBackgroundThreadNormalTask, MoveTemp(Continuation));
		break;
	}
}

/**
 * Per-call state for one Lore operation.
 *
 * Its address is what travels in lore_event_callback_config_t::user_context, so the C callback
 * recovers it with a cast rather than a lookup in a mutex-guarded global map.
 *
 * A blocking call keeps this on its driver's stack and leaves Promise unset. An asynchronous one
 * outlives the frame that started it, and is given both a promise to fulfil and a reference that
 * holds it up until END lets go.
 */
struct FLoreCallState
{
	explicit FLoreCallState(FLoreEventCallbackConfig InCallback)
		: Callback(MoveTemp(InCallback))
	{
	}

	/** Pairs this state with the thunk, ready to hand to a native lore_*() call. */
	lore_event_callback_config_t MakeNativeConfig()
	{
		lore_event_callback_config_t Config = {};

		// The state pointer, not the caller's value. Recovered by the cast in CallbackThunk.
		Config.user_context = reinterpret_cast<uint64>(this);
		Config.func = &FLoreCallState::CallbackThunk;

		return Config;
	}

	void Dispatch(FLoreEventView Event)
	{
		// Folded alongside delivery to the handler, never instead of it.
		FoldEvent(Event, Result, Callback.GetFoldChannels());

		Callback.GetHandler()(Event, Callback.GetUserContext());

		// END marks the actual end of the callback stream, which is this layer's concern rather
		// than the fold's. Taken after the handler, so a thread the future wakes sees everything
		// the handler did; nothing may touch this state afterwards, here or in the thunk.
		if (Event.AsEnd())
		{
			Result.bEndEventDelivered = true;
			FulfillPromise();
		}
	}

	/**
	 * The one place an asynchronous call reports its result and lets go of the state.
	 *
	 * Runs on the Lore worker thread that delivered END, so it only dispatches: the promise itself is
	 * set on CompletionThread, by SetPromiseValue().
	 */
	void FulfillPromise()
	{
		if (!Promise.IsSet())
		{
			// A blocking call has no promise: its driver reads Result directly once Invoke returns.
			return;
		}

		if (bPromiseFulfilled)
		{
			// Fulfilling a promise twice is a check inside TPromise, and letting go of the state
			// twice a double free, so a repeated END stops here. Reachable only while the caller
			// still holds a reference: once RunAsync has returned, the first END frees this state
			// and a second one is a use-after-free that never gets this far.
			ensureMsgf(false, TEXT("Lore delivered a second END for one call."));
			return;
		}
		bPromiseFulfilled = true;

		// Ownership moves out of the state and into what is about to run on the completion thread, so
		// no member write can destroy the state under its own method and the Lore worker thread walks
		// back into the library owning nothing.
		TSharedPtr<FLoreCallState> KeepAlive = MoveTemp(SelfReference);

		// Taken here rather than on the completion thread: this is the call's duration, not the hop's.
		Result.DurationSeconds = FPlatformTime::Seconds() - StartTime;

		DispatchToCompletionThread(CompletionThread,
			[KeepAlive = MoveTemp(KeepAlive)]()
			{
				KeepAlive->SetPromiseValue();
			});
	}

	/**
	 * Sets the promise, on the completion thread, with the last reference to this state held by the
	 * frame that calls it.
	 *
	 * Whatever is waiting on the future runs from inside this call, so nothing may touch the state
	 * afterwards: the caller drops the reference on return and the state is gone.
	 */
	void SetPromiseValue()
	{
		Promise->EmplaceValue(MoveTemp(Result));
	}

	/**
	 * The C entry point Lore calls, matching its callback signature exactly.
	 */
	static void CallbackThunk(const lore_event_t* Event, uint64_t Context)
	{
		FLoreCallState* State = reinterpret_cast<FLoreCallState*>(Context);
		if (Event == nullptr || State == nullptr)
		{
			return;
		}

		State->Dispatch(FLoreEventView(*Event));
	}

	FLoreResult Result;
	FLoreEventCallbackConfig Callback;

	/**
	 * Set only for an asynchronous call, which is what makes it the marker for one: a blocking call
	 * has no promise to fulfil, and destroying an unfulfilled one is a check inside TPromise.
	 */
	TOptional<TPromise<FLoreResult>> Promise;

	/** Where that promise is fulfilled. Meaningless without one, so a blocking call ignores it. */
	ELoreCompletionThread CompletionThread = ELoreCompletionThread::WorkerThread;

	/**
	 * Holds an asynchronous state up from the moment the call is handed to Lore until END lets go of
	 * it. Empty for a blocking call, whose driver owns the state on its stack.
	 *
	 * A deliberate cycle: a cancellation path added later has to go through FulfillPromise(), because
	 * clearing this on its own would destroy an unfulfilled promise, which is a check.
	 */
	TSharedPtr<FLoreCallState> SelfReference;

	/** Timed from construction rather than around the call, which returns before the work starts. */
	const double StartTime = FPlatformTime::Seconds();

	/** Lore delivers one call's events one at a time, so the latch needs no atomic. */
	bool bPromiseFulfilled = false;
};

/**
 * Runs one blocking Lore operation and collects its result.
 */
FLoreResult RunSync(
	const FLoreGlobalArgs& Globals,
	TFunctionRef<int32(const lore_global_args_t*, lore_event_callback_config_t)> Invoke,
	const FLoreEventCallbackConfig& Callback)
{
	FLoreCallState State(MakeBorrowingConfig(Callback));

	const lore_global_args_t NativeGlobals = Globals;

	const int32 Status = Invoke(&NativeGlobals, State.MakeNativeConfig());
	State.Result.DurationSeconds = FPlatformTime::Seconds() - State.StartTime;

	if (Status != 0)
	{
		// A non-zero return could mean the call never got far enough to emit COMPLETE.
		State.Result.StatusCode = Status;
	}
	else
	{
		// lore.h documents END as always emitted. Its absence is a library-contract violation
		// worth surfacing rather than a routine path, so this reports itself without inventing a
		// status: StatusCode stands at whatever COMPLETE set, or at its MAX_int32 default.
		ensureMsgf(State.Result.bEndEventDelivered,
			TEXT("Lore call returned 0 without emitting END."));
	}

	return MoveTemp(State.Result);
}

/**
 * Starts one non-blocking Lore operation and hands back the result its END will carry.
 *
 * The handler runs on a Lore worker thread, possibly before this function has returned, and is
 * destroyed on that thread once END has arrived.
 *
 * A stream that never reaches END has nowhere left to report itself: unlike the blocking driver
 * this one is long gone by then, so the future never resolves and the state is never freed.
 */
FLoreFuture RunAsync(
	const FLoreGlobalArgs& Globals,
	TUniqueFunction<void(const lore_global_args_t*, lore_event_callback_config_t)> Invoke,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread = ELoreCompletionThread::WorkerThread)
{
	const TSharedRef<FLoreCallState> State = MakeShared<FLoreCallState>(MoveTemp(Callback));

	// Everything the callback reaches has to be in place before Lore is handed the call: it can be
	// running on a worker thread while Invoke is still on this one. The promise is what marks this
	// state asynchronous, so it is set before anything can reach FulfillPromise().
	State->Promise.Emplace();
	State->CompletionThread = CompletionThread;
	State->SelfReference = State;

	TFuture<FLoreResult> Future = State->Promise->GetFuture();
	const lore_event_callback_config_t NativeConfig = State->MakeNativeConfig();

	// lore.h documents arguments as copied before the call starts, asynchronous calls included, so
	// this stack copy has served its purpose by the time Invoke returns.
	const lore_global_args_t NativeGlobals = Globals;

	Invoke(&NativeGlobals, NativeConfig);

	// Nothing below may touch the state: END may already have fulfilled the promise and freed it.
	return FLoreFuture(MoveTemp(Future), CompletionThread);
}

/**
 * The one text a build without the Lore library reports, so no operation writes its own.
 */
extern const TCHAR* const LibraryUnavailableError = TEXT("Lorelib is not available on this platform.");

/**
 * The text WaitFor fails with when it is called on the game thread for a future that completes on it.
 */
extern const TCHAR* const GameThreadWaitError = TEXT("LoreCore::WaitFor was called on the game thread for a future that completes on ELoreCompletionThread::GameThread. Cause: a game-thread completion is delivered by a one-shot core ticker, which cannot tick while the game thread is blocked in this wait, so the wait would never return. Remedy: request ELoreCompletionThread::WorkerThread for a call you block on, or keep GameThread and attach a continuation with Next() instead of waiting.");

/**
 * The result of a call that never reached Lore: a precondition the caller failed, or a build where
 * the native symbol does not exist.
 */
FLoreResult FailSync(FString Error)
{
	FLoreResult Result;
	Result.Errors.Add(MoveTemp(Error));

	return Result;
}

/**
 * Hands back a future already destined to carry FailSync's result, without calling Lore.
 *
 * Resolved through the same hop as a normal completion, so a continuation runs on the thread the
 * caller asked for.
 */
FLoreFuture FailAsync(FString Error, ELoreCompletionThread CompletionThread)
{
	TPromise<FLoreResult> Promise;
	TFuture<FLoreResult> Future = Promise.GetFuture();

	DispatchToCompletionThread(CompletionThread,
		[Promise = MoveTemp(Promise), Error = MoveTemp(Error)]() mutable
		{
			Promise.EmplaceValue(FailSync(MoveTemp(Error)));
		});

	return FLoreFuture(MoveTemp(Future), CompletionThread);
}

} // namespace LoreCore::Private

FLoreResult LoreCore::WaitFor(FLoreFuture& Future)
{
	if (!ensureMsgf(Future.IsValid(), TEXT("LoreCore::WaitFor called on an invalid (default or already consumed) future.")))
	{
		return Private::FailSync(TEXT("WaitFor: the future is invalid."));
	}

	const bool bWouldSelfDeadlock = IsInGameThread() && Future.GetCompletionThread() == ELoreCompletionThread::GameThread;
	if (!ensureMsgf(!bWouldSelfDeadlock, TEXT("%s"), Private::GameThreadWaitError))
	{
		// Waiting here would never return, so fail the call instead. The future stays valid and still resolves on the game thread.
		return Private::FailSync(Private::GameThreadWaitError);
	}

	return Future.Consume();
}

FLoreResult LoreCore::LoreAuthClear(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthList(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthLocalUserInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLocalUserInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_local_user_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_local_user_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthLocalUserInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLocalUserInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_local_user_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_local_user_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthLoginInteractive(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLoginInteractiveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_login_interactive_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_login_interactive(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthLoginInteractiveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLoginInteractiveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_login_interactive_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_login_interactive_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthLoginWithToken(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLoginWithTokenArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_login_with_token_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_login_with_token(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthLoginWithTokenAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLoginWithTokenArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_login_with_token_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_login_with_token_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthLogout(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLogoutArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_logout_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_logout(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthLogoutAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthLogoutArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_logout_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_logout_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreAuthUserInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthUserInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_auth_user_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_auth_user_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreAuthUserInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreAuthUserInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_auth_user_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_auth_user_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchArchive(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchArchiveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_archive_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_archive(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchArchiveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchArchiveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_archive_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_archive_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchCreate(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchCreateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_create_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_create(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchCreateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchCreateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_create_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_create_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchDiff(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchDiffArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_diff_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_diff(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchDiffAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchDiffArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_diff_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_diff_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchLatestList(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchLatestListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_latest_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_latest_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchLatestListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchLatestListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_latest_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_latest_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchList(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeAbort(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeAbortArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_abort_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_abort(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeAbortAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeAbortArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_abort_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_abort_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeConflictsList(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeConflictsListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_conflicts_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_conflicts_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeConflictsListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeConflictsListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_conflicts_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_conflicts_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeInto(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeIntoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_into_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_into(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeIntoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeIntoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_into_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_into_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeResolve(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_resolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_resolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeResolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_resolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_resolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeResolveMine(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveMineArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_resolve_mine_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_resolve_mine(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeResolveMineAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveMineArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_resolve_mine_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_resolve_mine_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeResolveTheirs(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveTheirsArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_resolve_theirs_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_resolve_theirs(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeResolveTheirsAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeResolveTheirsArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_resolve_theirs_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_resolve_theirs_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeRestart(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeRestartArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_restart_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_restart(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeRestartAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeRestartArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_restart_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_restart_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeStart(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeStartArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_start_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_start(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeStartAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeStartArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_start_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_start_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMergeUnresolve(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeUnresolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_merge_unresolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_merge_unresolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	FLoreResult Result;
	Result.Errors.Add(TEXT("Lore library is not available on this platform (WITH_LORE=0)."));
	return Result;
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMergeUnresolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMergeUnresolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_merge_unresolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_merge_unresolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMetadataClear(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_metadata_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_metadata_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMetadataClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_metadata_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_metadata_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchProtect(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchProtectArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_protect_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_protect(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchProtectAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchProtectArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_protect_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_protect_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchPush(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchPushArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_push_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_push(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchPushAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchPushArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_push_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_push_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchReset(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchResetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_reset_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_reset(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchResetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchResetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_reset_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_reset_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchSwitch(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchSwitchArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_switch_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_switch(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchSwitchAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchSwitchArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_switch_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_switch_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreBranchUnprotect(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchUnprotectArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_branch_unprotect_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_branch_unprotect(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreBranchUnprotectAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreBranchUnprotectArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_branch_unprotect_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_branch_unprotect_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileAudit(
	const FLoreGlobalArgs& Globals,
	const FLoreFileAuditArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_audit_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_audit(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileAuditAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileAuditArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_audit_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_audit_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDependencyAdd(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyAddArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dependency_add_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dependency_add(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDependencyAddAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyAddArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dependency_add_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dependency_add_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDependencyList(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dependency_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dependency_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDependencyListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dependency_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dependency_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDependencyRemove(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyRemoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dependency_remove_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dependency_remove(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDependencyRemoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDependencyRemoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dependency_remove_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dependency_remove_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDiff(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDiffArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_diff_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_diff(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDiffAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDiffArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_diff_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_diff_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDirty(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dirty_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dirty(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDirtyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dirty_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dirty_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDirtyCopy(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyCopyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dirty_copy_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dirty_copy(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDirtyCopyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyCopyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dirty_copy_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dirty_copy_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDirtyMove(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyMoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dirty_move_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dirty_move(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDirtyMoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDirtyMoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dirty_move_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dirty_move_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileDump(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDumpArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_dump_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_dump(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileDumpAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileDumpArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_dump_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_dump_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileHash(
	const FLoreGlobalArgs& Globals,
	const FLoreFileHashArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_hash_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_hash(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileHashAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileHashArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_hash_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_hash_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileHistory(
	const FLoreGlobalArgs& Globals,
	const FLoreFileHistoryArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_history_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_history(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileHistoryAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileHistoryArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_history_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_history_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreFileInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileMetadataClear(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_metadata_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_metadata_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileMetadataClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_metadata_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_metadata_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileMetadataList(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_metadata_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_metadata_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileMetadataListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_metadata_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_metadata_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileObliterate(
	const FLoreGlobalArgs& Globals,
	const FLoreFileObliterateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_obliterate_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_obliterate(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileObliterateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileObliterateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_obliterate_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_obliterate_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileReset(
	const FLoreGlobalArgs& Globals,
	const FLoreFileResetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_reset_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_reset(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileResetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileResetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_reset_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_reset_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileResetToLastMerged(
	const FLoreGlobalArgs& Globals,
	const FLoreFileResetToLastMergedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_reset_to_last_merged_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_reset_to_last_merged(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileResetToLastMergedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileResetToLastMergedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_reset_to_last_merged_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_reset_to_last_merged_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileStage(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_stage_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_stage(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileStageAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_stage_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_stage_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileStageMerge(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageMergeArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_stage_merge_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_stage_merge(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileStageMergeAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageMergeArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_stage_merge_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_stage_merge_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileStageMove(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageMoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_stage_move_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_stage_move(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileStageMoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileStageMoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_stage_move_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_stage_move_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileUnmergeableSet(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnmergeableSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_unmergeable_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_unmergeable_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileUnmergeableSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnmergeableSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_unmergeable_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_unmergeable_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileUnmergeableShow(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnmergeableShowArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_unmergeable_show_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_unmergeable_show(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileUnmergeableShowAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnmergeableShowArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_unmergeable_show_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_unmergeable_show_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileUnstage(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnstageArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_unstage_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_unstage(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileUnstageAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileUnstageArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_unstage_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_unstage_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreFileWrite(
	const FLoreGlobalArgs& Globals,
	const FLoreFileWriteArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_file_write_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_file_write(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreFileWriteAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreFileWriteArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_file_write_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_file_write_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLayerAdd(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerAddArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_layer_add_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_layer_add(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLayerAddAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerAddArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_layer_add_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_layer_add_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLayerList(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_layer_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_layer_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLayerListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_layer_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_layer_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLayerRemove(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerRemoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_layer_remove_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_layer_remove(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLayerRemoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLayerRemoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_layer_remove_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_layer_remove_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkAdd(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkAddArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_add_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_add(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkAddAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkAddArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_add_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_add_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkList(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkListStaged(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkListStagedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_list_staged_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_list_staged(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkListStagedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkListStagedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_list_staged_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_list_staged_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkRemove(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkRemoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_remove_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_remove(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkRemoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkRemoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_remove_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_remove_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLinkUpdate(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkUpdateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_link_update_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_link_update(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLinkUpdateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLinkUpdateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_link_update_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_link_update_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLockFileAcquire(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileAcquireArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_lock_file_acquire_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_lock_file_acquire(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLockFileAcquireAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileAcquireArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_lock_file_acquire_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_lock_file_acquire_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLockFileQuery(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileQueryArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_lock_file_query_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_lock_file_query(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLockFileQueryAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileQueryArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_lock_file_query_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_lock_file_query_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLockFileRelease(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileReleaseArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_lock_file_release_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_lock_file_release(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLockFileReleaseAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileReleaseArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_lock_file_release_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_lock_file_release_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreLockFileStatus(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileStatusArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_lock_file_status_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_lock_file_status(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreLockFileStatusAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreLockFileStatusArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_lock_file_status_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_lock_file_status_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreNotificationSubscribe(
	const FLoreGlobalArgs& Globals,
	const FLoreNotificationSubscribeArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_notification_subscribe_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_notification_subscribe(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreNotificationSubscribeAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreNotificationSubscribeArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_notification_subscribe_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_notification_subscribe_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreNotificationUnsubscribe(
	const FLoreGlobalArgs& Globals,
	const FLoreNotificationUnsubscribeArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_notification_unsubscribe_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_notification_unsubscribe(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreNotificationUnsubscribeAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreNotificationUnsubscribeArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_notification_unsubscribe_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_notification_unsubscribe_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryClone(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryCloneArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_clone_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_clone(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryCloneAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryCloneArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_clone_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_clone_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryConfigGet(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryConfigGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_config_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_config_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryConfigGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryConfigGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_config_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_config_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryCreate(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryCreateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_create_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_create(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryCreateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryCreateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_create_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_create_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryDelete(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryDeleteArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_delete_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_delete(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryDeleteAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryDeleteArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_delete_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_delete_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryDump(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryDumpArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_dump_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_dump(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryDumpAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryDumpArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_dump_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_dump_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryFlush(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryFlushArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_flush_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_flush(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryFlushAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryFlushArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_flush_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_flush_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryGc(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryGcArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_gc_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_gc(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryGcAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryGcArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_gc_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_gc_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInstanceClone(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceCloneArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_instance_clone_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_instance_clone(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInstanceCloneAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceCloneArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_instance_clone_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_instance_clone_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInstanceDelete(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceDeleteArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_instance_delete_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_instance_delete(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInstanceDeleteAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceDeleteArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_instance_delete_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_instance_delete_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInstanceList(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_instance_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_instance_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInstanceListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_instance_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_instance_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInstanceMove(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceMoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_instance_move_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_instance_move(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInstanceMoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstanceMoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_instance_move_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_instance_move_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryInstancePrune(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstancePruneArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_instance_prune_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_instance_prune(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryInstancePruneAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryInstancePruneArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_instance_prune_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_instance_prune_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryList(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryMetadataClear(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_metadata_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_metadata_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryMetadataClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_metadata_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_metadata_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryRelease(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryReleaseArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_release_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_release(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryReleaseAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryReleaseArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_release_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_release_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryRename(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryRenameArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_rename_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_rename(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryRenameAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryRenameArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_rename_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_rename_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryStatus(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryStatusArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_status_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_status(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryStatusAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryStatusArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_status_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_status_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryStoreImmutableQuery(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryStoreImmutableQueryArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_store_immutable_query_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_store_immutable_query(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryStoreImmutableQueryAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryStoreImmutableQueryArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_store_immutable_query_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_store_immutable_query_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryUpdatePath(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryUpdatePathArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_update_path_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_update_path(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryUpdatePathAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryUpdatePathArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_update_path_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_update_path_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRepositoryVerifyState(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryVerifyStateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_repository_verify_state_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_repository_verify_state(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRepositoryVerifyStateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRepositoryVerifyStateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_repository_verify_state_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_repository_verify_state_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionAmend(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionAmendArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_amend_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_amend(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionAmendAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionAmendArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_amend_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_amend_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionBisect(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionBisectArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_bisect_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_bisect(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionBisectAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionBisectArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_bisect_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_bisect_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionCherryPick(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionCherryPickArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_cherry_pick_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_cherry_pick(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionCherryPickAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionCherryPickArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_cherry_pick_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_cherry_pick_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionCommit(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionCommitArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_commit_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_commit(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionCommitAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionCommitArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_commit_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_commit_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionDiff(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionDiffArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_diff_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_diff(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionDiffAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionDiffArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_diff_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_diff_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionFind(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionFindArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_find_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_find(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionFindAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionFindArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_find_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_find_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchArchive(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchArchiveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_archive_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_archive(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchArchiveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchArchiveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_archive_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_archive_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchCreate(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchCreateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_create_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_create(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchCreateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchCreateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_create_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_create_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchList(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchPush(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchPushArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_push_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_push(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchPushAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchPushArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_push_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_push_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchResolve(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchResolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_resolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_resolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchResolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchResolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_resolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_resolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphBranchSync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchSyncArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_branch_sync_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_branch_sync(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphBranchSyncAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphBranchSyncArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_branch_sync_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_branch_sync_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionGraphRevisionResolve(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphRevisionResolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_graph_revision_resolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_graph_revision_resolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionGraphRevisionResolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionGraphRevisionResolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_graph_revision_resolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_graph_revision_resolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionHistory(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionHistoryArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_history_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_history(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionHistoryAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionHistoryArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_history_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_history_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionMetadataClear(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_metadata_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_metadata_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionMetadataClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_metadata_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_metadata_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionMetadataList(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_metadata_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_metadata_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionMetadataListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_metadata_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_metadata_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRestore(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRestoreArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_restore_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_restore(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRestoreAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRestoreArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_restore_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_restore_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevert(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertAbort(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertAbortArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_abort_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_abort(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertAbortAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertAbortArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_abort_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_abort_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertResolve(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_resolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_resolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertResolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_resolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_resolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertResolveMine(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveMineArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_resolve_mine_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_resolve_mine(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertResolveMineAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveMineArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_resolve_mine_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_resolve_mine_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertResolveTheirs(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveTheirsArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_resolve_theirs_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_resolve_theirs(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertResolveTheirsAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertResolveTheirsArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_resolve_theirs_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_resolve_theirs_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertRestart(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertRestartArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_restart_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_restart(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertRestartAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertRestartArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_restart_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_restart_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionRevertUnresolve(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertUnresolveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_revert_unresolve_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_revert_unresolve(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionRevertUnresolveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionRevertUnresolveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_revert_unresolve_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_revert_unresolve_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionSync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionSyncArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_sync_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_sync(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionSyncAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionSyncArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_sync_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_sync_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeAdd(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeAddArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_add_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_add(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeAddAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeAddArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_add_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_add_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeClose(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeCloseArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_close_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_close(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeCloseAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeCloseArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_close_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_close_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeCommit(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeCommitArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_commit_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_commit(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeCommitAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeCommitArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_commit_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_commit_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeDelete(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeDeleteArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_delete_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_delete(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeDeleteAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeDeleteArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_delete_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_delete_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeListChildren(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeListChildrenArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_list_children_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_list_children(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeListChildrenAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeListChildrenArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_list_children_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_list_children_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeLoad(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeLoadArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_load_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_load(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeLoadAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeLoadArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_load_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_load_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeMetadataClear(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataClearArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_metadata_clear_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_metadata_clear(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeMetadataClearAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataClearArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_metadata_clear_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_metadata_clear_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeMetadataGet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_metadata_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_metadata_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeMetadataGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_metadata_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_metadata_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeMetadataSet(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataSetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_metadata_set_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_metadata_set(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeMetadataSetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMetadataSetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_metadata_set_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_metadata_set_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeModify(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeModifyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_modify_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_modify(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeModifyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeModifyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_modify_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_modify_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeMove(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMoveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_move_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_move(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeMoveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeMoveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_move_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_move_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeNodeInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeNodeInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_node_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_node_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeNodeInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeNodeInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_node_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_node_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeNodePath(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeNodePathArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_node_path_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_node_path(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeNodePathAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeNodePathArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_node_path_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_node_path_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreRevisionTreeResolvePath(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeResolvePathArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_revision_tree_resolve_path_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_revision_tree_resolve_path(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreRevisionTreeResolvePathAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreRevisionTreeResolvePathArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_revision_tree_resolve_path_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_revision_tree_resolve_path_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreScopeArchive(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeArchiveArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_scope_archive_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_scope_archive(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreScopeArchiveAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeArchiveArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_scope_archive_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_scope_archive_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreScopeCreate(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeCreateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_scope_create_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_scope_create(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreScopeCreateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeCreateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_scope_create_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_scope_create_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreScopeInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_scope_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_scope_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreScopeInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_scope_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_scope_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreScopeRename(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeRenameArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_scope_rename_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_scope_rename(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreScopeRenameAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreScopeRenameArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_scope_rename_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_scope_rename_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceSetExecutable(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetExecutableArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_set_executable_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_set_executable(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceSetExecutableAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetExecutableArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_set_executable_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_set_executable_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceSetExternalDirectory(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetExternalDirectoryArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_set_external_directory_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_set_external_directory(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceSetExternalDirectoryAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetExternalDirectoryArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_set_external_directory_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_set_external_directory_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceSetUseAutomatically(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetUseAutomaticallyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_set_use_automatically_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_set_use_automatically(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceSetUseAutomaticallyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceSetUseAutomaticallyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_set_use_automatically_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_set_use_automatically_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceStart(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStartArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_start_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_start(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceStartAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStartArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_start_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_start_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceStatus(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStatusArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_status_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_status(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceStatusAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStatusArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_status_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_status_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreServiceStop(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStopArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_service_stop_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_service_stop(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreServiceStopAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreServiceStopArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_service_stop_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_service_stop_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreSharedStoreCreate(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreCreateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_shared_store_create_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_shared_store_create(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreSharedStoreCreateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreCreateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_shared_store_create_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_shared_store_create_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreSharedStoreInfo(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreInfoArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_shared_store_info_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_shared_store_info(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreSharedStoreInfoAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreInfoArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_shared_store_info_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_shared_store_info_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreSharedStoreList(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_shared_store_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_shared_store_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreSharedStoreListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_shared_store_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_shared_store_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreSharedStoreSetUseAutomatically(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreSetUseAutomaticallyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_shared_store_set_use_automatically_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_shared_store_set_use_automatically(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreSharedStoreSetUseAutomaticallyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreSharedStoreSetUseAutomaticallyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_shared_store_set_use_automatically_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_shared_store_set_use_automatically_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageClose(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageCloseArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_close_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_close(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageCloseAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageCloseArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_close_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_close_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageCopy(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageCopyArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_copy_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_copy(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageCopyAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageCopyArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_copy_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_copy_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageFlush(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageFlushArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_flush_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_flush(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageFlushAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageFlushArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_flush_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_flush_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageGet(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_get_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_get(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageGetAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_get_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_get_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageGetFile(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetFileArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_get_file_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_get_file(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageGetFileAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetFileArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_get_file_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_get_file_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageGetFileResolved(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetFileResolvedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_get_file_resolved_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_get_file_resolved(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageGetFileResolvedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetFileResolvedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_get_file_resolved_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_get_file_resolved_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageGetMetadata(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetMetadataArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_get_metadata_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_get_metadata(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageGetMetadataAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetMetadataArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_get_metadata_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_get_metadata_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageGetResolved(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetResolvedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_get_resolved_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_get_resolved(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageGetResolvedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageGetResolvedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_get_resolved_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_get_resolved_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageMutableCompareAndSwap(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableCompareAndSwapArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_mutable_compare_and_swap_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_mutable_compare_and_swap(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageMutableCompareAndSwapAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableCompareAndSwapArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_mutable_compare_and_swap_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_mutable_compare_and_swap_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageMutableList(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableListArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_mutable_list_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_mutable_list(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageMutableListAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableListArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_mutable_list_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_mutable_list_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageMutableLoad(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableLoadArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_mutable_load_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_mutable_load(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageMutableLoadAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableLoadArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_mutable_load_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_mutable_load_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageMutableStore(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableStoreArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_mutable_store_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_mutable_store(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageMutableStoreAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageMutableStoreArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_mutable_store_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_mutable_store_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageObliterate(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageObliterateArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_obliterate_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_obliterate(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageObliterateAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageObliterateArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_obliterate_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_obliterate_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageOpen(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageOpenArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_open_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_open(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageOpenAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageOpenArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_open_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_open_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStoragePut(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_put_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_put(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStoragePutAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_put_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_put_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStoragePutFile(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutFileArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_put_file_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_put_file(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStoragePutFileAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutFileArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_put_file_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_put_file_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStoragePutFileResolved(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutFileResolvedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_put_file_resolved_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_put_file_resolved(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStoragePutFileResolvedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutFileResolvedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_put_file_resolved_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_put_file_resolved_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStoragePutResolved(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutResolvedArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_put_resolved_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_put_resolved(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStoragePutResolvedAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStoragePutResolvedArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_put_resolved_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_put_resolved_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

FLoreResult LoreCore::LoreStorageUpload(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageUploadArgs& Args,
	const FLoreEventCallbackConfig& Callback)
{
#if WITH_LORE
	const lore_storage_upload_args_t NativeArgs = Args;

	return Private::RunSync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			return lore_storage_upload(NativeGlobals, &NativeArgs, Config);
		},
		Callback);
#else
	return Private::FailSync(Private::LibraryUnavailableError);
#endif // WITH_LORE
}

FLoreFuture LoreCore::LoreStorageUploadAsync(
	const FLoreGlobalArgs& Globals,
	const FLoreStorageUploadArgs& Args,
	FLoreEventCallbackConfig Callback,
	ELoreCompletionThread CompletionThread)
{
#if WITH_LORE
	const lore_storage_upload_args_t NativeArgs = Args;

	return Private::RunAsync(Globals,
		[&NativeArgs](const lore_global_args_t* NativeGlobals, lore_event_callback_config_t Config)
		{
			lore_storage_upload_async(NativeGlobals, &NativeArgs, Config);
		},
		MoveTemp(Callback),
		CompletionThread);
#else
	return Private::FailAsync(Private::LibraryUnavailableError, CompletionThread);
#endif // WITH_LORE
}

int32 LoreCore::LoreSetCompressionLevel(int32 Level)
{
#if WITH_LORE
	return lore_set_compression_level(Level);
#else
	return MAX_int32;
#endif // WITH_LORE
}

int32 LoreCore::LoreSetCompressionMode(lore_compression_mode_t Mode)
{
#if WITH_LORE
	return lore_set_compression_mode(StaticCast<uint32>(Mode));
#else
	return MAX_int32;
#endif // WITH_LORE
}

FString LoreCore::LoreUserDirectory()
{
#if WITH_LORE
	return FString(UTF8_TO_TCHAR(lore_user_directory()));
#else
	return FString();
#endif // WITH_LORE
}

lore_cancel_token_t LoreCore::LoreCancelTokenCreate()
{
#if WITH_LORE
	return lore_cancel_token_create();
#else
	return 0;
#endif // WITH_LORE
}

void LoreCore::LoreCancel(lore_cancel_token_t Token)
{
#if WITH_LORE
	lore_cancel(Token);
#endif // WITH_LORE
}

void LoreCore::LoreCancelTokenDestroy(lore_cancel_token_t Token)
{
#if WITH_LORE
	lore_cancel_token_destroy(Token);
#endif // WITH_LORE
}
