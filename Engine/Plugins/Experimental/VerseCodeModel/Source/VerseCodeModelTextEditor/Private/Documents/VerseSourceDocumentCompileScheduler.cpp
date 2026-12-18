// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Documents/VerseSourceDocumentCompileScheduler.h"

#include "Compiler/IVerseCodeModelProgram.h"
#include "CoreGlobals.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

namespace UE::VerseCodeModelTextEditor::Private
{

static TAutoConsoleVariable<bool> CVarEnableCompileAsYouType(
	TEXT("vce.CodeModel.EnableCompileAsYouType"),
	true,
	TEXT("Compile the text of a Verse text editor after each pause in typing, without saving, and have the code model ")
	TEXT("adopt text that compiles. On by default; turn it off when its cost shows: the first such compile after a Verse build assembles the ")
	TEXT("project's packages on the game thread, which also writes the editor's Verse runtime caches, and each one holds the game thread while ")
	TEXT("its result is adopted."));

} // namespace UE::VerseCodeModelTextEditor::Private

FVerseSourceDocumentCompileScheduler::FVerseSourceDocumentCompileScheduler(FCompile InCompile, double InDebounceSeconds)
	: CompileDelegate(MoveTemp(InCompile))
	, DebounceSeconds(InDebounceSeconds)
{
}

bool FVerseSourceDocumentCompileScheduler::IsEnabled()
{
	return UE::VerseCodeModelTextEditor::Private::CVarEnableCompileAsYouType.GetValueOnGameThread();
}

void FVerseSourceDocumentCompileScheduler::NoteTextChanged(double NowSeconds)
{
	++LatestTextVersion;
	RequestCompile(NowSeconds);
}

void FVerseSourceDocumentCompileScheduler::RequestCompile(double NowSeconds)
{
	if (LatestTextVersion == 0 || !IsEnabled())
	{
		return;
	}

	State = EState::Waiting;
	DueSeconds = NowSeconds + DebounceSeconds;
}

void FVerseSourceDocumentCompileScheduler::CancelCompile()
{
	switch (State)
	{
	case EState::Idle:
		return;
	case EState::Waiting:
	case EState::Due:
		State = EState::Idle;
		return;
	}

	checkf(false, TEXT("Unhandled EState %d"), static_cast<int32>(State));
}

void FVerseSourceDocumentCompileScheduler::Tick(double NowSeconds)
{
	switch (State)
	{
	case EState::Idle:
		return;
	case EState::Waiting:
		if (NowSeconds >= DueSeconds)
		{
			State = EState::Due;
		}
		return;
	case EState::Due:
		if (!bIsCompiling)
		{
			Compile();
		}
		return;
	}

	checkf(false, TEXT("Unhandled EState %d"), static_cast<int32>(State));
}

void FVerseSourceDocumentCompileScheduler::CompileNow()
{
	if (!IsEnabled())
	{
		return;
	}

	switch (State)
	{
	case EState::Idle:
		return;
	case EState::Waiting:
	case EState::Due:
		if (bIsCompiling)
		{
			State = EState::Due;
		}
		else
		{
			Compile();
		}
		return;
	}

	checkf(false, TEXT("Unhandled EState %d"), static_cast<int32>(State));
}

bool FVerseSourceDocumentCompileScheduler::IsCompileWaiting() const
{
	switch (State)
	{
	case EState::Idle:
		return false;
	case EState::Waiting:
	case EState::Due:
		return true;
	}

	checkf(false, TEXT("Unhandled EState %d"), static_cast<int32>(State));
	return false;
}

bool FVerseSourceDocumentCompileScheduler::IsCompileDueOrRunning() const
{
	switch (State)
	{
	case EState::Idle:
	case EState::Waiting:
		return bIsCompiling;
	case EState::Due:
		return true;
	}

	checkf(false, TEXT("Unhandled EState %d"), static_cast<int32>(State));
	return false;
}

void FVerseSourceDocumentCompileScheduler::Compile()
{
	check(IsInGameThread());
	check(!bIsCompiling);

	// Idle, so that a change noted from here on, by whatever the compile reaches or while it runs, leaves its text waiting.
	State = EState::Idle;
	bIsCompiling = true;

	const uint32 TextVersion = LatestTextVersion;
	if (CompileDelegate.IsBound())
	{
		CompileDelegate.Execute(
			[this, TextVersion](TSharedPtr<IVerseCodeModelProgram> Program)
			{
				HandleCompileCompleted(TextVersion, MoveTemp(Program));
			});
	}
	else
	{
		HandleCompileCompleted(TextVersion, nullptr);
	}
}

void FVerseSourceDocumentCompileScheduler::HandleCompileCompleted(uint32 TextVersion, TSharedPtr<IVerseCodeModelProgram> Program)
{
	check(IsInGameThread());
	check(bIsCompiling);

	FVerseSourceDocumentCompileResult Result;
	Result.TextVersion = TextVersion;
	Result.Program = MoveTemp(Program);
	LastResult = MoveTemp(Result);

	// Before the broadcast, so that a listener that asks for a compile can have one.
	bIsCompiling = false;
	CompiledEvent.Broadcast(LastResult.GetValue());
}
