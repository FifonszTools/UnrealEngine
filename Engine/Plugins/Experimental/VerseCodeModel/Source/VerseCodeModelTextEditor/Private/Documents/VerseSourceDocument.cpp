// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Documents/VerseSourceDocument.h"

#include "CoreGlobals.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModelTextEditorLog.h"

FVerseSourceDocument::FVerseSourceDocument(FPrivateToken, const TSharedRef<FVerseSourceWorkspace>& InWorkspace, FString InFilePath, const FString& InSavedText)
	: Workspace(InWorkspace)
	, FilePath(MoveTemp(InFilePath))
	, Text(NormalizeText(InSavedText))
	, SavedText(Text)
{
}

FVerseSourceDocument::~FVerseSourceDocument()
{
	check(IsInGameThread());

	if (const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin())
	{
		PinnedWorkspace->HandleDocumentClosed(*this);
	}
}

FString FVerseSourceDocument::NormalizeText(const FString& Text)
{
	return Text.Replace(TEXT("\r\n"), TEXT("\n"));
}

bool FVerseSourceDocument::HasUnsavedText() const
{
	return !Text.Equals(SavedText, ESearchCase::CaseSensitive);
}

bool FVerseSourceDocument::NeedsCompile() const
{
	return HasUnsavedText() || bIsFileWrittenSinceHostProgram;
}

void FVerseSourceDocument::SetText(const FString& InText, double NowSeconds, const void* Source)
{
	check(IsInGameThread());

	FString NewText = NormalizeText(InText);
	if (NewText.Equals(Text, ESearchCase::CaseSensitive))
	{
		return;
	}

	if (!TextBeforeTyping.IsSet())
	{
		TextBeforeTyping = MoveTemp(Text);
	}

	Text = MoveTemp(NewText);
	bIsTextFromHostModel = false;

	if (const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin())
	{
		PinnedWorkspace->HandleDocumentTextChanged(*this, NowSeconds);
	}

	TextChangedEvent.Broadcast(Source);
	StateChangedEvent.Broadcast();
}

void FVerseSourceDocument::SetTextFromHostModel(FString InText)
{
	check(IsInGameThread());

	Text = MoveTemp(InText);
	bIsTextFromHostModel = true;
	TextBeforeTyping.Reset();

	TextUpdatedFromHostModelEvent.Broadcast();
	StateChangedEvent.Broadcast();
}

void FVerseSourceDocument::SetSavedText(const FString& InSavedText, double NowSeconds)
{
	check(IsInGameThread());

	FString NewSavedText = NormalizeText(InSavedText);
	if (NewSavedText.Equals(SavedText, ESearchCase::CaseSensitive))
	{
		return;
	}

	// The host model's own text is what the host model wrote the file from.
	const bool bFollowsFile = !HasUnsavedText() || bIsTextFromHostModel;
	SavedText = MoveTemp(NewSavedText);
	bIsFileWrittenSinceHostProgram = true;

	if (bFollowsFile)
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Log, "'%ls' was written outside its document, which follows it.", *FilePath);
		SetText(SavedText, NowSeconds);
	}
	else
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Warning, "'%ls' was written outside its document, which holds unsaved text: the text is kept, typed over the new file.", *FilePath);
	}

	StateChangedEvent.Broadcast();
}

bool FVerseSourceDocument::Save()
{
	check(IsInGameThread());

	const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin();
	if (!PinnedWorkspace.IsValid())
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Warning, "'%ls' is not saved: its workspace is gone.", *FilePath);
		return false;
	}

	return PinnedWorkspace->SaveDocument(*this);
}

bool FVerseSourceDocument::IsTextReadByHostModel() const
{
	const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin();
	return PinnedWorkspace.IsValid() && PinnedWorkspace->IsTextReadByHostModel(*this);
}
