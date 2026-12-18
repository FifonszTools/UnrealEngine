// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "EditorSubsystem.h"
#include "Templates/SharedPointer.h"

#include "VerseSourceDocumentSubsystem.generated.h"

#define UE_API VERSECODEMODELTEXTEDITOR_API

class FVerseSourceDocument;
class FVerseSourceWorkspace;

/**
 * The editor's Verse text editor: the workspace (FVerseSourceWorkspace) every Verse text view of the editor shares,
 * whose documents compile together, into one program, as variants of the program of the editor's code model
 * (UVerseCodeModelSubsystem). Every Verse text editor gets its document here, one per file, so that two views of a file
 * show one text.
 *
 * The subsystem drives the workspace: it ticks it, tells it when the editor's code model has a new program or changes,
 * has the edits made in that model folded into the text of the file they belong to, and answers the model's saves of
 * adopted files.
 */
UCLASS(MinimalAPI)
class UVerseSourceDocumentSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	/** The editor's document subsystem. Null outside the editor, before it initializes and once it deinitializes. */
	UE_API static UVerseSourceDocumentSubsystem* Get();

	/**
	 * The document of the file at FilePath, a full path as FVerseCodeModelSource::GetClassSourceFilePath gives it: the
	 * one already open, or a new one holding the file's text as it is on disk. Null when the file cannot be read.
	 */
	UE_API TSharedPtr<FVerseSourceDocument> OpenDocument(const FString& FilePath);

	/** The document already open for the file; null when there is none. */
	UE_API TSharedPtr<FVerseSourceDocument> FindDocument(const FString& FilePath) const;

	/**
	 * Tells the file's document, if one is open, that the file was written by something other than the document: it
	 * reads the file again. See FVerseSourceDocument::SetSavedText.
	 */
	UE_API void NotifyFileWritten(const FString& FilePath);

	/**
	 * Tells the documents that the editor's code model dropped its edits (FVerseCodeModel::DiscardEdits), for whoever
	 * asked it to: see FVerseSourceWorkspace::HandleHostModelEditsDiscarded.
	 */
	UE_API void NotifyHostModelEditsDiscarded();

	/** The editor's workspace, there for as long as Get() hands out this subsystem. */
	UE_API const FVerseSourceWorkspace& GetWorkspace() const;

	UE_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;

	UE_API virtual void Deinitialize() override;

private:
	bool Tick(float DeltaSeconds);

	void HandleProgramChanged();

	void HandleModelChanged();

	void HandleVersePathEdited(const UE::Core::FVersePath& VersePath);

	bool HandleSaveAdoptedClass(const FString& FilePath, const UE::Core::FVersePath& VersePath);

	TSharedPtr<FVerseSourceWorkspace> Workspace;

	FTSTicker::FDelegateHandle TickHandle;
};

#undef UE_API
