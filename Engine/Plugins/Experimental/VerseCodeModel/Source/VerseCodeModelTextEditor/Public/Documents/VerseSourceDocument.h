// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

#define UE_API VERSECODEMODELTEXTEDITOR_API

class FVerseSourceWorkspace;

/**
 * A Verse source file open for editing as text: the text as it is now, saved or not.
 *
 * A document holds text and nothing else. It belongs to a workspace (FVerseSourceWorkspace), which compiles the
 * unsaved text of all its documents together, into one program, and is asked what that compile said. Any number of
 * views show one document: they give it the text typed into them and follow OnTextChanged and
 * OnTextUpdatedFromHostModel.
 *
 * Made by FVerseSourceWorkspace::OpenDocument. Game thread only.
 */
class FVerseSourceDocument
{
public:
	/** Limits construction to the workspace, while keeping the constructor reachable by MakeShared. */
	struct FPrivateToken
	{
	private:
		friend class FVerseSourceWorkspace;

		explicit FPrivateToken() = default;
	};

	/** The text changed. Source is what SetText was given: a view compares it with itself to skip its own edits. */
	DECLARE_MULTICAST_DELEGATE_OneParam(FOnTextChanged, const void* /*Source*/);

	UE_API FVerseSourceDocument(FPrivateToken, const TSharedRef<FVerseSourceWorkspace>& InWorkspace, FString InFilePath, const FString& InSavedText);

	UE_API ~FVerseSourceDocument();

	UE_NONCOPYABLE(FVerseSourceDocument);

	/** Text as documents keep it: line breaks as `\n` alone. */
	UE_API static FString NormalizeText(const FString& Text);

	/** The workspace the document belongs to; null once that workspace is gone, which leaves the document a text nobody compiles. */
	TSharedPtr<FVerseSourceWorkspace> GetWorkspace() const
	{
		return Workspace.Pin();
	}

	const FString& GetFilePath() const
	{
		return FilePath;
	}

	const FString& GetText() const
	{
		return Text;
	}

	/** The file's text as loaded, as last saved from here, or as SetSavedText last gave it. */
	const FString& GetSavedText() const
	{
		return SavedText;
	}

	/** Whether the text is not the file's. */
	UE_API bool HasUnsavedText() const;

	/**
	 * Whether the workspace compiles the text in place of the file: the text is unsaved, or was written to the file
	 * since the host model's program was built, which leaves that program behind the file.
	 */
	UE_API bool NeedsCompile() const;

	/**
	 * Takes InText as the text, typed in a view or written by a tool; the workspace compiles it after a pause.
	 *
	 * @param Source	Handed to OnTextChanged's listeners, so that whoever gave the text can tell it is its own.
	 */
	UE_API void SetText(const FString& InText, double NowSeconds, const void* Source = nullptr);

	/**
	 * Tells the document what the file holds now, written by someone else: a document without unsaved text follows it,
	 * one with unsaved text keeps its text, which is then typed over the new file.
	 */
	UE_API void SetSavedText(const FString& InSavedText, double NowSeconds);

	/**
	 * Writes the text to the file, where the host model's compiler reads it. False, with the reason logged, when the
	 * file could not be written.
	 */
	UE_API bool Save();

	/**
	 * Whether the host model reads the file as the text has it: FVerseSourceWorkspace::IsTextReadByHostModel. False once
	 * the workspace is gone.
	 */
	UE_API bool IsTextReadByHostModel() const;

	/** The text the workspace last gave a compile, successful or not: what that compile's diagnostics are placed in. Unset before the first. */
	const TOptional<FString>& GetLastCompileText() const
	{
		return LastCompileText;
	}

	/**
	 * After the text changed, with what SetText was given as its source; null when the workspace changed it. Not told of
	 * the host model's own text: OnTextUpdatedFromHostModel is.
	 */
	FOnTextChanged& OnTextChanged()
	{
		return TextChangedEvent;
	}

	/** After the workspace gave the document the host model's own text, its edits written into the text, which nobody typed. */
	FSimpleMulticastDelegate& OnTextUpdatedFromHostModel()
	{
		return TextUpdatedFromHostModelEvent;
	}

	/** After each compile of the workspace, whose diagnostics may be this file's. */
	FSimpleMulticastDelegate& OnCompiled()
	{
		return CompiledEvent;
	}

	/** After anything IsTextReadByHostModel or HasUnsavedText answers may have changed. */
	FSimpleMulticastDelegate& OnStateChanged()
	{
		return StateChangedEvent;
	}

private:
	friend class FVerseSourceWorkspace;

	/** Takes InText as the host model's own text: views hear OnTextUpdatedFromHostModel, and no compile is asked for. */
	void SetTextFromHostModel(FString InText);

	TWeakPtr<FVerseSourceWorkspace> Workspace;

	FString FilePath;

	FString Text;

	FString SavedText;

	/** See GetLastCompileText. */
	TOptional<FString> LastCompileText;

	/** The text of this file in the program the workspace's compiled model reads; unset when that program does not replace the file. */
	TOptional<FString> CompiledText;

	/** The text the host model last adopted for this file from the workspace; unset when it has adopted none, or was made to let go of it. */
	TOptional<FString> AdoptedText;

	/** Set when the file was written, here or elsewhere, since the host model's program was built: that program is behind the file. */
	bool bIsFileWrittenSinceHostProgram = false;

	/**
	 * Set while the text is the host model's own: its edits, written into the text by the workspace. The host model holds
	 * what that text says already, so nothing compiles it for its own sake. Cleared once SetText gives another text.
	 */
	bool bIsTextFromHostModel = false;

	/**
	 * The text the document had when SetText first gave it another since the host model last agreed with its text: what
	 * the undo of an adoption puts back. Unset while nothing was typed since.
	 */
	TOptional<FString> TextBeforeTyping;

	FOnTextChanged TextChangedEvent;

	FSimpleMulticastDelegate TextUpdatedFromHostModelEvent;

	FSimpleMulticastDelegate CompiledEvent;

	FSimpleMulticastDelegate StateChangedEvent;
};

#undef UE_API
