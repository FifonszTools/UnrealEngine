// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/VerseCodeModelDiagnostic.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Delegates/Delegate.h"
#include "Documents/VerseSourceDocumentCompileScheduler.h"
#include "Misc/CoreMiscDefines.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

#define UE_API VERSECODEMODELTEXTEDITOR_API

class FVerseCodeModel;
class FVerseCodeModelCompiler;
class FVerseCodeModelTransactionContext;
class FVerseSourceDocument;
class IVerseCodeModelProgram;

namespace UE::VerseCodeModelTextEditor::Private
{
class FAdoptionTextChange;
}

/**
 * The Verse source files open as text, and the one program their text compiles into.
 *
 * After each pause in typing, the workspace compiles a variant of the program of a host code model, the editor's as a
 * rule, with the text of every document that differs from its file in place of that file: one compile, with a compiler
 * of the workspace's own, whatever the number of documents, so that files typed in together are compiled against each
 * other. It keeps one code model over what compiled. The host model is then asked to adopt each of those files from it
 * (FVerseCodeModelSource::AdoptFileFrom), which copies the classes and keeps nothing of the workspace. A text that does
 * not compile fails the program: no document's text is adopted until it is fixed.
 *
 * The compile a pause in typing makes due runs its build off the game thread when the compiler can run it there, so its
 * result comes in on a later Tick than the one that started it. Text typed meanwhile is compiled next; a result is
 * dropped when what it was compiled against is gone by then: the host model's program was replaced, or every document
 * went back to its file's text. A compile asked for with CompileNow is waited for: the host model has to have adopted
 * the text before its next edit.
 *
 * The workspace is the only writer of its documents' files while they hold text the files do not: a save of one of
 * those files' classes from the host model comes back to it, and an edit made in the host model is written into the
 * text of the document it belongs to.
 *
 * The editor's workspace belongs to UVerseSourceDocumentSubsystem, which drives it; one made directly is its maker's to
 * tick and to tell about the host model's events.
 *
 * Game thread only.
 */
class FVerseSourceWorkspace : public TSharedFromThis<FVerseSourceWorkspace>
{
public:
	/** The model whose program the documents' text varies and which adopts it; null while there is none. */
	DECLARE_DELEGATE_RetVal(FVerseCodeModel*, FGetHostCodeModel);

	UE_API explicit FVerseSourceWorkspace(FGetHostCodeModel InGetHostCodeModel);

	UE_API ~FVerseSourceWorkspace();

	UE_NONCOPYABLE(FVerseSourceWorkspace);

	/**
	 * The document of the file at FilePath, as the host model names it (FVerseCodeModelSource::GetClassSourceFilePath):
	 * the one already open, or a new one holding SavedText, the file's text as it is where the host model's compiler
	 * reads it. A document stays open for as long as someone holds it or it has unsaved text. A new document gets the
	 * host model's edits of its file written into its text at the next Tick.
	 */
	UE_API TSharedRef<FVerseSourceDocument> OpenDocument(const FString& FilePath, const FString& SavedText);

	/**
	 * What records the host model's adoptions for undo, over that same model: what one compile adopts is then one editor
	 * transaction, whose undo puts back the host model's classes and each document's text as they were before the text
	 * was typed. Unset, adoptions are not recorded.
	 */
	UE_API void SetHostTransactions(TWeakPtr<FVerseCodeModelTransactionContext> InHostTransactions);

	/** The document already open for the file; null when there is none. */
	UE_API TSharedPtr<FVerseSourceDocument> FindDocument(const FString& FilePath) const;

	/** Runs what is due: a compile whose pause is over, the host model's edits waiting to be folded into the documents' text. */
	UE_API void Tick(double NowSeconds);

	/**
	 * Compiles the documents' text now if a compile of it is waiting, and returns once its result is in: the calling
	 * thread waits for the build, and first for a compile that is already running.
	 */
	UE_API void CompileNow();

	/** Whether the documents' text as it is now compiled: its latest change was compiled, successfully. */
	UE_API bool IsLatestTextCompiled() const;

	/** Whether a change of a document's text waits to be compiled, or is compiling. */
	UE_API bool IsCompilePending() const;

	/** Whether a compile is due or running: what a progress indicator shows. */
	UE_API bool IsCompileDueOrRunning() const;

	/** Whether a compile was started and its result is not in yet. */
	UE_API bool IsCompileRunning() const;

	/**
	 * Whether the host model reads the document's file as its text has it: the text is the file's and nothing else is
	 * adopted for it, or it compiled and the host model adopted it, or it is the host model's own, written from its
	 * edits. What lets the host model be edited beside the text.
	 */
	UE_API bool IsTextReadByHostModel(const FVerseSourceDocument& Document) const;

	/** What the last compile reported, for every file of the program; empty before the first. */
	const TArray<FVerseCodeModelDiagnostic>& GetDiagnostics() const
	{
		return Diagnostics;
	}

	/** The first error of the last compile; null when it had none. */
	UE_API const FVerseCodeModelDiagnostic* FindFirstError() const;

	/** Whether the last compile succeeded; unset before the first and when there was nothing to compile against. */
	TOptional<bool> GetLastCompileSucceeded() const
	{
		return bLastCompileSucceeded;
	}

	/** Whether the last attempt to compile found no program to compile against. */
	bool HadNoProgramToCompileAgainst() const
	{
		return bLastCompileHadNoProgram;
	}

	/**
	 * The workspace's own model, over the program the documents' text last compiled into; null before a text compiled
	 * and once the host model's program changed. It reads the text of that compile, which is the current text only while
	 * IsLatestTextCompiled.
	 */
	const FVerseCodeModel* GetCompiledCodeModel() const
	{
		return CompiledCodeModel.Get();
	}

	/** The text the open documents hold, for diagnostics. */
	struct FTextMemory
	{
		int32 DocumentNum = 0;

		/**
		 * Bytes of every copy of its text a document keeps: the text, the file's, and those it last compiled, the host
		 * model adopted and it had before typing.
		 */
		SIZE_T TextSize = 0;
	};

	UE_API FTextMemory GetTextMemory() const;

	/**
	 * Asks for the host model's edits of the class or the module at VersePath to be written into the open documents'
	 * text, at the next Tick: a file regenerated with them is its document's new text, which is the host model's own
	 * (FVerseSourceDocument::OnTextUpdatedFromHostModel) and is not compiled for it. Not done at once, since the call
	 * usually comes from inside the edit's own notification.
	 *
	 * A class: the document its file has, if any. A module, whose modified members are spread over files: each of
	 * those files that has a document, and a document the module wrote to before and has nothing left to write to, as
	 * after an undo, goes back to what the host model's other edits make of it, or to its file's text. A module's edits
	 * are not written into a text the host model adopted, which is logged.
	 */
	UE_API void RequestFoldHostModelEdits(const UE::Core::FVersePath& VersePath);

	/**
	 * Saves the class at VersePath for the host model, whose file at FilePath is adopted: the host model's edits are
	 * folded into the document's text, which is then saved. False when the file has no document, or when its text could
	 * not be written.
	 */
	UE_API bool SaveHostModelClass(const FString& FilePath, const UE::Core::FVersePath& VersePath);

	/** The host model's program was replaced: what the text compiled into is stale, and unsaved text compiles again. */
	UE_API void HandleHostProgramChanged(double NowSeconds);

	/** The host model changed: text that compiled and is no longer adopted, as after DiscardEdits, is adopted again. */
	UE_API void HandleHostModelChanged();

	/**
	 * The host model dropped its edits (FVerseCodeModel::DiscardEdits), which it does not announce as such: a text that
	 * was its own goes back to the file's, or to the text it had adopted for the file, which is then adopted again.
	 * Typed text is kept.
	 */
	UE_API void HandleHostModelEditsDiscarded(double NowSeconds);

private:
	friend class FVerseSourceDocument;

	friend class UE::VerseCodeModelTextEditor::Private::FAdoptionTextChange;

	/** A document's text on one side of an adoption, and what the host model had of its file: what the undo and the redo of the adoption put back. */
	struct FAdoptionSide
	{
		FString Text;

		TOptional<FString> AdoptedText;

		TOptional<FString> TextBeforeTyping;

		bool bIsTextFromHostModel = false;

		bool bIsFileAdopted = false;
	};

	struct FInFlightCompile;

	static FString ToKey(const FString& FilePath);

	FVerseCodeModel* FindHostCodeModel() const;

	/** A document's text changed: its compile is due after a pause, or, the text being its file's again, its adoption ends. */
	void HandleDocumentTextChanged(FVerseSourceDocument& Document, double NowSeconds);

	bool SaveDocument(FVerseSourceDocument& Document);

	/** A document is going away: the host model reads its file as built again. */
	void HandleDocumentClosed(const FVerseSourceDocument& Document);

	/** Starts a compile of the text of every document that needs one; HandleCompileFinished takes its result. */
	void Compile(FVerseSourceDocumentCompileScheduler::FCompileCompleted OnCompleted);

	void HandleCompileFinished(TSharedPtr<IVerseCodeModelProgram> Program);

	void WaitForRunningCompile();

	void HandleSchedulerCompiled(const FVerseSourceDocumentCompileResult& Result);

	/** Has the host model adopt, from the compiled model, each file whose document still holds the text that compiled. */
	void AdoptIntoHostModel();

	FAdoptionSide CaptureAdoptionSide(const FVerseSourceDocument& Document) const;

	/**
	 * Puts the document's text and its file's adoption back as Side has them, for the undo or the redo of an adoption.
	 * Nothing is compiled unless the host model no longer reads that text; the host model's classes are not touched.
	 */
	void ApplyAdoptionSide(FVerseSourceDocument& Document, const FAdoptionSide& Side);

	void ReleaseFromHostModel(const FString& FilePath);

	/**
	 * Regenerates the document's file with the host model's edits of the class applied, over the document's text when
	 * the host model adopted it, over the file otherwise. With no edit left to write, a text that still holds earlier
	 * ones goes back to the text the host model reads. False when the text is to stay as it is or could not be
	 * regenerated.
	 */
	bool RegenerateWithHostModelEdits(const FVerseSourceDocument& Document, const UE::Core::FVersePath& VersePath, FString& OutText) const;

	void FoldHostModelModuleEdits(const UE::Core::FVersePath& ModuleVersePath);

	/**
	 * The document's text once a module has nothing left to write to it: regenerated through another class or module
	 * that folded edits into it and still has some, or the file's text. False when the text is to stay as it is.
	 */
	bool RegenerateWithRemainingHostModelEdits(const FVerseSourceDocument& Document, FString& OutText) const;

	/**
	 * The text a compile takes for the document: its text, or, for the host model's own text over a text it adopted,
	 * that adopted text, which is the one its edits are regenerated over.
	 */
	const FString& GetTextToCompile(const FVerseSourceDocument& Document) const;

	bool AnyDocumentNeedsCompile() const;

	void DropCompiledState();

	void BroadcastStateChanged() const;

	FGetHostCodeModel GetHostCodeModel;

	/** See SetHostTransactions. */
	TWeakPtr<FVerseCodeModelTransactionContext> HostTransactions;

	/** Keyed by full path. Held strongly: a document nobody else holds is dropped by Tick once it has no unsaved text. */
	TMap<FString, TSharedRef<FVerseSourceDocument>> Documents;

	FVerseSourceDocumentCompileScheduler Scheduler;

	/** Holds the program CompiledCodeModel reads. */
	TSharedPtr<FVerseCodeModelCompiler> Compiler;

	TUniquePtr<FVerseCodeModel> CompiledCodeModel;

	TArray<FVerseCodeModelDiagnostic> Diagnostics;

	TOptional<bool> bLastCompileSucceeded;

	bool bLastCompileHadNoProgram = false;

	/** Set when a compile is owed at the next Tick whatever the pause: see SaveHostModelClass. */
	bool bCompileAtNextTick = false;

	/** The time Tick was last given: the clock of a compile asked for outside it, as by an undo. */
	double LastTickSeconds = 0.0;

	/** The classes and the modules whose host-model edits wait for the next Tick to be folded into the documents' text. */
	TArray<UE::Core::FVersePath> PendingFoldVersePaths;

	/**
	 * The documents, by their key in Documents, each class or module asked to fold its edits into: what tells which
	 * documents to look at again when a module no longer writes to one, and through what. Emptied when the host model
	 * drops its edits.
	 */
	TMap<UE::Core::FVersePath, TSet<FString>> FoldedDocumentKeys;

	/**
	 * The modules among FoldedDocumentKeys: a module the host model no longer holds, as after the undo of its
	 * addition, is still folded as one, so that the documents it wrote to are looked at again.
	 */
	TSet<UE::Core::FVersePath> FoldedModuleVersePaths;

	/** Counts what makes a compile that is running worthless: its result is dropped when this moved since it began. */
	uint32 CompileGeneration = 0;

	/** Declared last, to be destroyed first: letting go of its compiler waits for the build. */
	TUniquePtr<FInFlightCompile> InFlightCompile;
};

#undef UE_API
