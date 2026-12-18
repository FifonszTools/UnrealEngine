// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODELTEXTEDITOR_API

class IVerseCodeModelProgram;

/** One compile a FVerseSourceDocumentCompileScheduler ran. */
struct FVerseSourceDocumentCompileResult
{
	/** The version of the text compiled: versions count up from 1 with every change the scheduler is told of. */
	uint32 TextVersion = 0;

	/** What the compile made; null when no compile ran, because there was no program to vary, or when its result was dropped. */
	TSharedPtr<IVerseCodeModelProgram> Program;
};

/**
 * When text that is being typed is compiled: a pause in the typing, of DebounceSeconds since the last NoteTextChanged,
 * makes a compile due; only the latest text is compiled, and one compile runs at a time. The text and what compiles
 * it are the owner's: the scheduler is told that the text changed, and calls a delegate when its compile is due.
 *
 * Time is given by the caller rather than read from a clock, so the schedule is the caller's to drive: NoteTextChanged on
 * every edit, Tick every frame. A due compile starts on the Tick after the one that found it due, so that whoever shows
 * IsCompiling has a frame to show it before starting the compile holds that thread.
 *
 * A compile is over when its owner says so, which may be after the call that started it returned. Text that changes
 * meanwhile waits its pause as usual, and its compile starts once the running one is over.
 *
 * Compiles nothing while the console variable vce.CodeModel.EnableCompileAsYouType is off (it is on by default):
 * NoteTextChanged then counts the change but makes no compile due, and RequestCompile and CompileNow do nothing.
 *
 * Game thread only, as the compiler is.
 */
class FVerseSourceDocumentCompileScheduler
{
public:
	/** What a compile made; null when there was no program to vary, or when the result is not to be used. */
	using FCompileCompleted = TFunction<void(TSharedPtr<IVerseCodeModelProgram> /*Program*/)>;

	/**
	 * Starts a compile of the owner's text as it is now. The owner calls OnCompleted exactly once, on the game thread:
	 * before it returns or later, and never once the scheduler is gone.
	 */
	DECLARE_DELEGATE_OneParam(FCompile, FCompileCompleted /*OnCompleted*/);

	DECLARE_MULTICAST_DELEGATE_OneParam(FOnCompiled, const FVerseSourceDocumentCompileResult& /*Result*/);

	/** Whether compiles run at all: the console variable vce.CodeModel.EnableCompileAsYouType, on by default. */
	static UE_API bool IsEnabled();

	/** How long the text has to rest before it is compiled. */
	static constexpr double DefaultDebounceSeconds = 0.6;

	UE_API explicit FVerseSourceDocumentCompileScheduler(FCompile InCompile, double InDebounceSeconds = DefaultDebounceSeconds);

	UE_NONCOPYABLE(FVerseSourceDocumentCompileScheduler);

	/** Counts a change of the text, and makes a compile due DebounceSeconds after NowSeconds, unless another change comes first. */
	UE_API void NoteTextChanged(double NowSeconds);

	/**
	 * Makes a compile of the latest text due again, as NoteTextChanged would, without a change: for when what the
	 * text is compiled against has changed, as after a build. Nothing happens before the first change.
	 */
	UE_API void RequestCompile(double NowSeconds);

	/** Drops a compile that waits, as when the text went back to what needs none. The last result stays. */
	UE_API void CancelCompile();

	/** Runs the compile that is due, or marks one due whose pause is over. */
	UE_API void Tick(double NowSeconds);

	/**
	 * Starts the compile of the latest text now, whether or not its pause is over; nothing happens when no compile is
	 * waiting. While a compile is running, the waiting one is made due instead, and starts once that one is over.
	 */
	UE_API void CompileNow();

	/** Whether a text is waiting to be compiled: still in its pause, or due. */
	UE_API bool IsCompileWaiting() const;

	/** Whether a compile is due or running: what a progress indicator shows. */
	UE_API bool IsCompileDueOrRunning() const;

	/** Whether a compile was started and is not over yet. */
	bool IsCompileRunning() const
	{
		return bIsCompiling;
	}

	/** The last compile's result, unset before the first. */
	const TOptional<FVerseSourceDocumentCompileResult>& GetLastResult() const
	{
		return LastResult;
	}

	/** The version of the text as it is now; 0 before the first change. */
	uint32 GetLatestTextVersion() const
	{
		return LatestTextVersion;
	}

	/** Broadcast after each compile, with what GetLastResult then returns. */
	FOnCompiled& OnCompiled()
	{
		return CompiledEvent;
	}

private:
	enum class EState : uint8
	{
		/** Nothing waits to be compiled. */
		Idle,

		/** The latest text is in its pause. */
		Waiting,

		/** The pause is over: the next Tick compiles, unless a compile is still running. */
		Due,
	};

	void Compile();

	void HandleCompileCompleted(uint32 TextVersion, TSharedPtr<IVerseCodeModelProgram> Program);

	FCompile CompileDelegate;

	double DebounceSeconds = DefaultDebounceSeconds;

	uint32 LatestTextVersion = 0;

	/** When the latest text's pause is over. */
	double DueSeconds = 0.0;

	/** Of the latest text. A compile that is running is told by bIsCompiling, so that text can wait behind it. */
	EState State = EState::Idle;

	bool bIsCompiling = false;

	TOptional<FVerseSourceDocumentCompileResult> LastResult;

	FOnCompiled CompiledEvent;
};

#undef UE_API
