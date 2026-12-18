// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Documents/VerseSourceWorkspace.h"

#include "Compiler/IVerseCodeModelProgram.h"
#include "Compiler/VerseCodeModelBuildInputs.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "CoreGlobals.h"
#include "Documents/VerseSourceDocument.h"
#include "HAL/PlatformTime.h"
#include "Internationalization/Internationalization.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Change.h"
#include "Misc/ITransaction.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "Templates/UnrealTemplate.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelTextEditorLog.h"
#include "VerseCodeModelTransactionContext.h"
#include "VerseEditScope.h"

#define LOCTEXT_NAMESPACE "VerseSourceWorkspace"

namespace UE::VerseCodeModelTextEditor::Private
{

/**
 * Whether the model holds edits a save of the class or the module at VersePath would write: its own, or those of a
 * class or a module its save carries.
 */
static bool HasEditsSavedWith(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	TArray<UE::Core::FVersePath> SavedVersePaths;
	CodeModel.Query().GatherSavedWith(VersePath, SavedVersePaths);
	for (const UE::Core::FVersePath& SavedVersePath : SavedVersePaths)
	{
		const TSharedPtr<const FVerseCodeModelClass> Class = CodeModel.FindClass(SavedVersePath).Pin();
		if (Class.IsValid() && Class->IsModified())
		{
			return true;
		}

		const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(SavedVersePath).Pin();
		if (Module.IsValid() && Module->IsModified())
		{
			return true;
		}
	}

	return false;
}

/**
 * The text side of an adoption in the editor's undo buffer: a document's text and its file's adoption, as they were on
 * the other side. The host model's classes are put back by their own records, in the same transaction.
 */
class FAdoptionTextChange : public FSwapChange
{
public:
	FAdoptionTextChange(
		TWeakPtr<FVerseSourceWorkspace> InWorkspace,
		TSharedRef<FVerseSourceDocument> InDocument,
		FVerseSourceWorkspace::FAdoptionSide InRestore,
		uint32 InProgramGeneration)
		: Workspace(MoveTemp(InWorkspace))
		, Document(MoveTemp(InDocument))
		, Restore(MoveTemp(InRestore))
		, ProgramGeneration(InProgramGeneration)
	{
	}

	virtual TUniquePtr<FChange> Execute(UObject* Object) override
	{
		const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin();
		if (!PinnedWorkspace.IsValid())
		{
			return MakeUnique<FAdoptionTextChange>(Workspace, Document, Restore, ProgramGeneration);
		}

		// Exchanged with what the document holds now, text typed since included: the editor applies the records of the
		// classes whatever the text is, and a record that stood back would leave the two apart.
		FVerseSourceWorkspace::FAdoptionSide Current = PinnedWorkspace->CaptureAdoptionSide(Document.Get());
		PinnedWorkspace->ApplyAdoptionSide(Document.Get(), Restore);
		return MakeUnique<FAdoptionTextChange>(Workspace, Document, MoveTemp(Current), ProgramGeneration);
	}

	virtual bool HasExpired(UObject* Object) const override
	{
		// As the records of the classes do: a later program has none of what the adoption replaced.
		const TSharedPtr<FVerseSourceWorkspace> PinnedWorkspace = Workspace.Pin();
		const FVerseCodeModel* HostCodeModel = PinnedWorkspace.IsValid() ? PinnedWorkspace->FindHostCodeModel() : nullptr;
		return HostCodeModel == nullptr || HostCodeModel->GetProgramGeneration() != ProgramGeneration;
	}

	virtual FString ToString() const override
	{
		return FString::Printf(TEXT("Verse text adoption: %s"), *Document->GetFilePath());
	}

private:
	/** Weak, as the record can outlive it in the undo buffer. */
	TWeakPtr<FVerseSourceWorkspace> Workspace;

	/** Held: a document nobody shows is let go of once its text is its file's, and the redo would find none to give the text back to. */
	TSharedRef<FVerseSourceDocument> Document;

	FVerseSourceWorkspace::FAdoptionSide Restore;

	uint32 ProgramGeneration = 0;
};

} // namespace UE::VerseCodeModelTextEditor::Private

struct FVerseSourceWorkspace::FInFlightCompile
{
	struct FCompiledDocument
	{
		TSharedRef<FVerseSourceDocument> Document;

		/** The document's text as the compile was given it. */
		FString Text;
	};

	FInFlightCompile(
		TSharedRef<FVerseCodeModelCompiler> InCompiler,
		TArray<FCompiledDocument> InDocuments,
		FVerseSourceDocumentCompileScheduler::FCompileCompleted InOnCompleted,
		double InStartSeconds,
		uint32 InGeneration)
		: Compiler(MoveTemp(InCompiler))
		, Documents(MoveTemp(InDocuments))
		, OnCompleted(MoveTemp(InOnCompleted))
		, StartSeconds(InStartSeconds)
		, Generation(InGeneration)
	{
	}

	TSharedRef<FVerseCodeModelCompiler> Compiler;

	TArray<FCompiledDocument> Documents;

	FVerseSourceDocumentCompileScheduler::FCompileCompleted OnCompleted;

	double StartSeconds = 0.0;

	/** CompileGeneration as the compile began. */
	uint32 Generation = 0;
};

FVerseSourceWorkspace::FVerseSourceWorkspace(FGetHostCodeModel InGetHostCodeModel)
	: GetHostCodeModel(MoveTemp(InGetHostCodeModel))
	, Scheduler(FVerseSourceDocumentCompileScheduler::FCompile::CreateRaw(this, &FVerseSourceWorkspace::Compile))
{
	Scheduler.OnCompiled().AddRaw(this, &FVerseSourceWorkspace::HandleSchedulerCompiled);
}

FVerseSourceWorkspace::~FVerseSourceWorkspace()
{
	check(IsInGameThread());

	// The host model keeps the files' classes as the text had them, with nobody left to save them: back to the files.
	// Done here: a document that goes with its workspace no longer reaches it.
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Document : Documents)
	{
		ReleaseFromHostModel(Document.Value->GetFilePath());
	}
}

FString FVerseSourceWorkspace::ToKey(const FString& FilePath)
{
	FString Key = FPaths::ConvertRelativePathToFull(FilePath);
	FPaths::NormalizeFilename(Key);
	return Key;
}

FVerseCodeModel* FVerseSourceWorkspace::FindHostCodeModel() const
{
	return GetHostCodeModel.IsBound() ? GetHostCodeModel.Execute() : nullptr;
}

TSharedRef<FVerseSourceDocument> FVerseSourceWorkspace::OpenDocument(const FString& FilePath, const FString& SavedText)
{
	check(IsInGameThread());

	const FString Key = ToKey(FilePath);
	if (const TSharedRef<FVerseSourceDocument>* Document = Documents.Find(Key))
	{
		return *Document;
	}

	// A document opened after the host model was edited holds the file's text, and the edits found no document of this
	// file when they were made: whatever the host model holds modified is folded again at the next Tick.
	if (const FVerseCodeModel* HostCodeModel = FindHostCodeModel())
	{
		TArray<UE::Core::FVersePath> ModifiedVersePaths;
		HostCodeModel->Held().GatherModifiedVersePaths(ModifiedVersePaths);
		for (const UE::Core::FVersePath& VersePath : ModifiedVersePaths)
		{
			PendingFoldVersePaths.AddUnique(VersePath);
		}
	}

	return Documents.Add(Key, MakeShared<FVerseSourceDocument>(FVerseSourceDocument::FPrivateToken{}, AsShared(), FilePath, SavedText));
}

void FVerseSourceWorkspace::SetHostTransactions(TWeakPtr<FVerseCodeModelTransactionContext> InHostTransactions)
{
	HostTransactions = MoveTemp(InHostTransactions);
}

TSharedPtr<FVerseSourceDocument> FVerseSourceWorkspace::FindDocument(const FString& FilePath) const
{
	const TSharedRef<FVerseSourceDocument>* Document = FilePath.IsEmpty() ? nullptr : Documents.Find(ToKey(FilePath));
	return Document != nullptr ? TSharedPtr<FVerseSourceDocument>(*Document) : nullptr;
}

void FVerseSourceWorkspace::Tick(double NowSeconds)
{
	check(IsInGameThread());

	LastTickSeconds = NowSeconds;

	// Nobody shows them and nothing would be lost. Let go of after the walk: a document's end reaches the host model,
	// whose change comes back to the documents.
	TArray<TSharedRef<FVerseSourceDocument>> Closed;
	for (TMap<FString, TSharedRef<FVerseSourceDocument>>::TIterator It(Documents); It; ++It)
	{
		if (It.Value().IsUnique() && !It.Value()->HasUnsavedText())
		{
			Closed.Add(It.Value());
			It.RemoveCurrent();
		}
	}
	Closed.Reset();

	// Before any compile: one whose pause is over would have the host model adopt the text again, over these edits.
	if (!PendingFoldVersePaths.IsEmpty())
	{
		const TArray<UE::Core::FVersePath> VersePaths = MoveTemp(PendingFoldVersePaths);
		PendingFoldVersePaths.Reset();

		const FVerseCodeModel* HostCodeModel = FindHostCodeModel();
		for (const UE::Core::FVersePath& VersePath : VersePaths)
		{
			if ((HostCodeModel != nullptr && HostCodeModel->Held().GetVersePathKind(VersePath) == EVersePathKind::Module) || FoldedModuleVersePaths.Contains(VersePath))
			{
				FoldHostModelModuleEdits(VersePath);
				continue;
			}

			// Without compiles, text typed over the edits would never be read back by the host model.
			const TSharedPtr<FVerseSourceDocument> Document = HostCodeModel != nullptr ? FindDocument(HostCodeModel->Source().GetClassSourceFilePath(VersePath)) : nullptr;
			if (Document.IsValid())
			{
				FoldedDocumentKeys.FindOrAdd(VersePath).Add(ToKey(Document->GetFilePath()));
			}

			FString Regenerated;
			if (Document.IsValid() && FVerseSourceDocumentCompileScheduler::IsEnabled() && RegenerateWithHostModelEdits(*Document, VersePath, Regenerated))
			{
				Document->SetTextFromHostModel(MoveTemp(Regenerated));
			}
		}
	}

	if (bCompileAtNextTick)
	{
		bCompileAtNextTick = false;
		CompileNow();
	}

	Scheduler.Tick(NowSeconds);
}

void FVerseSourceWorkspace::CompileNow()
{
	// Waited for at both ends. A compile that is running was given older text and has to be over for this one to start;
	// and until this one's result is adopted, the host model's next edit of these files has no text to be folded into.
	WaitForRunningCompile();
	Scheduler.CompileNow();
	WaitForRunningCompile();
}

void FVerseSourceWorkspace::WaitForRunningCompile()
{
	if (InFlightCompile.IsValid())
	{
		// Held here: the result coming in lets go of what is in flight, and of the compiler with it.
		const TSharedRef<FVerseCodeModelCompiler> RunningCompiler = InFlightCompile->Compiler;
		RunningCompiler->WaitForCompile();
	}
}

bool FVerseSourceWorkspace::IsLatestTextCompiled() const
{
	if (!Scheduler.GetLastResult().IsSet())
	{
		return false;
	}

	const FVerseSourceDocumentCompileResult& Result = Scheduler.GetLastResult().GetValue();
	return Result.TextVersion == Scheduler.GetLatestTextVersion() && Result.Program.IsValid() && Result.Program->Succeeded();
}

bool FVerseSourceWorkspace::IsCompilePending() const
{
	return Scheduler.IsCompileWaiting() || Scheduler.IsCompileDueOrRunning();
}

bool FVerseSourceWorkspace::IsCompileDueOrRunning() const
{
	return Scheduler.IsCompileDueOrRunning();
}

bool FVerseSourceWorkspace::IsCompileRunning() const
{
	return Scheduler.IsCompileRunning();
}

bool FVerseSourceWorkspace::IsTextReadByHostModel(const FVerseSourceDocument& Document) const
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel == nullptr)
	{
		return false;
	}

	if (HostCodeModel->Source().IsFileAdopted(Document.GetFilePath()))
	{
		// The host model's own text is its edits over the text it adopted, which is the one that stays compiled.
		const FString& ReadText = Document.bIsTextFromHostModel && Document.AdoptedText.IsSet() ? Document.AdoptedText.GetValue() : Document.GetText();
		return CompiledCodeModel.IsValid() && Document.CompiledText.IsSet() && Document.CompiledText->Equals(ReadText, ESearchCase::CaseSensitive);
	}

	return Document.bIsTextFromHostModel || !Document.HasUnsavedText();
}

const FVerseCodeModelDiagnostic* FVerseSourceWorkspace::FindFirstError() const
{
	return Diagnostics.FindByPredicate(
		[](const FVerseCodeModelDiagnostic& Diagnostic)
		{
			return Diagnostic.bIsError;
		});
}

FVerseSourceWorkspace::FTextMemory FVerseSourceWorkspace::GetTextMemory() const
{
	FTextMemory Memory;
	Memory.DocumentNum = Documents.Num();
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Entry : Documents)
	{
		const FVerseSourceDocument& Document = Entry.Value.Get();
		Memory.TextSize += Document.Text.GetAllocatedSize() + Document.SavedText.GetAllocatedSize();
		for (const TOptional<FString>* Kept : { &Document.LastCompileText, &Document.CompiledText, &Document.AdoptedText, &Document.TextBeforeTyping })
		{
			Memory.TextSize += Kept->IsSet() ? Kept->GetValue().GetAllocatedSize() : 0;
		}
	}

	return Memory;
}

void FVerseSourceWorkspace::RequestFoldHostModelEdits(const UE::Core::FVersePath& VersePath)
{
	PendingFoldVersePaths.AddUnique(VersePath);
}

void FVerseSourceWorkspace::FoldHostModelModuleEdits(const UE::Core::FVersePath& ModuleVersePath)
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();

	// Without compiles, text typed over the edits would never be read back by the host model.
	if (HostCodeModel == nullptr || !FVerseSourceDocumentCompileScheduler::IsEnabled())
	{
		return;
	}

	TMap<FString, FString> Texts;
	if (!HostCodeModel->Source().RegenerateModuleSourceTexts(ModuleVersePath, Texts))
	{
		if (HostCodeModel->FindModule(ModuleVersePath).IsValid())
		{
			UE_LOGF(LogVerseCodeModelTextEditor, Warning, "The edits of module '%ls' are not written into the open documents: its files could not be regenerated.", *ModuleVersePath);
			return;
		}

		// The module is gone, as after the undo of its addition: the documents it wrote to are looked at again below.
		Texts.Reset();
	}

	TSet<FString> PreviousKeys;
	FoldedDocumentKeys.RemoveAndCopyValue(ModuleVersePath, PreviousKeys);
	FoldedModuleVersePaths.Remove(ModuleVersePath);

	TSet<FString> Keys;
	for (const TPair<FString, FString>& Text : Texts)
	{
		const TSharedPtr<FVerseSourceDocument> Document = FindDocument(Text.Key);
		if (!Document.IsValid())
		{
			continue;
		}

		const FString Key = ToKey(Text.Key);
		Keys.Add(Key);
		PreviousKeys.Remove(Key);

		// Trap: the model regenerates a module's files from its own program, never over a text it adopted, so writing
		// that text here would drop what was typed.
		if (HostCodeModel->Source().IsFileAdopted(Document->GetFilePath()))
		{
			UE_LOGF(LogVerseCodeModelTextEditor, Log, "The edits of module '%ls' are not written into the text of '%ls': the host model adopted that text, and a module's edits are not regenerated over an adopted text.", *ModuleVersePath, *Document->GetFilePath());
			continue;
		}

		if (!IsTextReadByHostModel(*Document))
		{
			continue;
		}

		FString Regenerated = FVerseSourceDocument::NormalizeText(Text.Value);
		if (!Regenerated.Equals(Document->GetText(), ESearchCase::CaseSensitive))
		{
			Document->SetTextFromHostModel(MoveTemp(Regenerated));
		}
	}

	UE_LOGF(LogVerseCodeModelTextEditor, Verbose, "Module '%ls' edited: %d file(s) regenerated, %d with an open document, %d document(s) it no longer writes to.",
		*ModuleVersePath, Texts.Num(), Keys.Num(), PreviousKeys.Num());

	if (!Keys.IsEmpty())
	{
		FoldedDocumentKeys.Add(ModuleVersePath, MoveTemp(Keys));
		FoldedModuleVersePaths.Add(ModuleVersePath);
	}

	// The module has nothing left to write to these, as after an undo: their text still shows its edits.
	for (const FString& PreviousKey : PreviousKeys)
	{
		const TSharedRef<FVerseSourceDocument>* Found = Documents.Find(PreviousKey);
		if (Found == nullptr)
		{
			continue;
		}

		const TSharedRef<FVerseSourceDocument> Document = *Found;
		FString Regenerated;
		if (RegenerateWithRemainingHostModelEdits(Document.Get(), Regenerated))
		{
			Document->SetTextFromHostModel(MoveTemp(Regenerated));
		}
	}
}

bool FVerseSourceWorkspace::RegenerateWithRemainingHostModelEdits(const FVerseSourceDocument& Document, FString& OutText) const
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel == nullptr || !Document.bIsTextFromHostModel || HostCodeModel->Source().IsFileAdopted(Document.GetFilePath()))
	{
		return false;
	}

	const FString Key = ToKey(Document.GetFilePath());
	for (const TPair<UE::Core::FVersePath, TSet<FString>>& Folded : FoldedDocumentKeys)
	{
		if (!Folded.Value.Contains(Key))
		{
			continue;
		}

		if (FoldedModuleVersePaths.Contains(Folded.Key))
		{
			TMap<FString, FString> Texts;
			if (!HostCodeModel->Source().RegenerateModuleSourceTexts(Folded.Key, Texts))
			{
				continue;
			}

			for (const TPair<FString, FString>& Text : Texts)
			{
				if (ToKey(Text.Key) == Key)
				{
					OutText = FVerseSourceDocument::NormalizeText(Text.Value);
					return !OutText.Equals(Document.GetText(), ESearchCase::CaseSensitive);
				}
			}

			continue;
		}

		if (HostCodeModel->Query().HasVersePath(Folded.Key) && UE::VerseCodeModelTextEditor::Private::HasEditsSavedWith(*HostCodeModel, Folded.Key))
		{
			return RegenerateWithHostModelEdits(Document, Folded.Key, OutText);
		}
	}

	// The file's text, as HandleHostModelEditsDiscarded puts it back: the model has no text of a file to give for a module.
	OutText = Document.SavedText;
	return !OutText.Equals(Document.GetText(), ESearchCase::CaseSensitive);
}

bool FVerseSourceWorkspace::SaveHostModelClass(const FString& FilePath, const UE::Core::FVersePath& VersePath)
{
	check(IsInGameThread());

	const TSharedPtr<FVerseSourceDocument> Document = FindDocument(FilePath);
	if (!Document.IsValid())
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Warning, "'%ls' is not saved: its file '%ls' is adopted, and no document is open for it.", *VersePath, *FilePath);
		return false;
	}

	// Called from inside the host model's save: the text is replaced and written here, and compiled only at the next
	// Tick, since the adoption that follows a compile changes the classes the save is walking.
	FString Regenerated;
	if (RegenerateWithHostModelEdits(*Document, VersePath, Regenerated))
	{
		Document->Text = MoveTemp(Regenerated);
		Scheduler.NoteTextChanged(FPlatformTime::Seconds());
		bCompileAtNextTick = true;
		Document->TextChangedEvent.Broadcast(nullptr);
	}

	return SaveDocument(*Document);
}

void FVerseSourceWorkspace::HandleHostProgramChanged(double NowSeconds)
{
	// Compiled as a variant of the program that is gone, as is whatever is compiling now.
	DropCompiledState();
	++CompileGeneration;
	FoldedDocumentKeys.Reset();
	FoldedModuleVersePaths.Reset();

	bool bHasUnsavedText = false;
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Document : Documents)
	{
		Document.Value->bIsFileWrittenSinceHostProgram = false;
		// The new program ended every adoption.
		Document.Value->AdoptedText.Reset();
		// The host model reads its new program, which has none of the edits it had written into the text.
		Document.Value->bIsTextFromHostModel = false;
		// Unsaved text is typed over the file from now on, which is what the new program has.
		Document.Value->TextBeforeTyping = Document.Value->HasUnsavedText() ? TOptional<FString>(Document.Value->SavedText) : TOptional<FString>();
		bHasUnsavedText |= Document.Value->HasUnsavedText();
	}

	if (bHasUnsavedText)
	{
		Scheduler.RequestCompile(NowSeconds);
	}

	BroadcastStateChanged();
}

void FVerseSourceWorkspace::HandleHostModelEditsDiscarded(double NowSeconds)
{
	check(IsInGameThread());

	FoldedDocumentKeys.Reset();
	FoldedModuleVersePaths.Reset();

	// Copied: a document's text change may open or let go of a document.
	TArray<TSharedRef<FVerseSourceDocument>> OpenDocuments;
	Documents.GenerateValueArray(OpenDocuments);
	for (const TSharedRef<FVerseSourceDocument>& Document : OpenDocuments)
	{
		if (Document->bIsTextFromHostModel)
		{
			// What is left of it is typed text: the text that was adopted, which is adopted again, or the file's.
			Document->bIsTextFromHostModel = false;
			Document->SetText(Document->AdoptedText.Get(Document->SavedText), NowSeconds);
			Document->TextBeforeTyping.Reset();
		}
	}

	AdoptIntoHostModel();
	BroadcastStateChanged();
}

void FVerseSourceWorkspace::HandleHostModelChanged()
{
	AdoptIntoHostModel();
	BroadcastStateChanged();
}

void FVerseSourceWorkspace::HandleDocumentTextChanged(FVerseSourceDocument& Document, double NowSeconds)
{
	// The file's own text, which the host model's program was built from: nothing of it to compile, and nothing to
	// adopt. Not so once the file was written since that build: the program is behind the file, and only a compile of
	// the text brings the host model up to it.
	if (!Document.NeedsCompile())
	{
		Document.CompiledText.Reset();
		Document.LastCompileText.Reset();
		Document.AdoptedText.Reset();
		Document.TextBeforeTyping.Reset();
		ReleaseFromHostModel(Document.GetFilePath());
	}

	// The other documents' text is compiled against this one's, whichever it is now.
	if (AnyDocumentNeedsCompile())
	{
		Scheduler.NoteTextChanged(NowSeconds);
	}
	else
	{
		// Every text is its file's: there is no variant of the program left to compile or to read, the one compiling now included.
		Scheduler.CancelCompile();
		++CompileGeneration;
		DropCompiledState();
		Diagnostics.Reset();
		bLastCompileSucceeded.Reset();
		bLastCompileHadNoProgram = false;

		// What the views showed of the last compile is gone with it.
		HandleSchedulerCompiled(FVerseSourceDocumentCompileResult());
	}
}

bool FVerseSourceWorkspace::SaveDocument(FVerseSourceDocument& Document)
{
	FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel == nullptr)
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Warning, "'%ls' is not saved: there is no code model to write it through.", *Document.GetFilePath());
		return false;
	}

	if (!HostCodeModel->Source().SaveSourceText(Document.GetFilePath(), Document.GetText()))
	{
		return false;
	}

	// The host model keeps the file adopted until its next build, which is the one that compiles what was saved.
	Document.SavedText = Document.Text;
	Document.bIsFileWrittenSinceHostProgram = true;
	Document.StateChangedEvent.Broadcast();
	return true;
}

void FVerseSourceWorkspace::HandleDocumentClosed(const FVerseSourceDocument& Document)
{
	ReleaseFromHostModel(Document.GetFilePath());
}

void FVerseSourceWorkspace::Compile(FVerseSourceDocumentCompileScheduler::FCompileCompleted OnCompleted)
{
	check(IsInGameThread());
	checkf(!InFlightCompile.IsValid(), TEXT("The scheduler starts one compile at a time."));

	TArray<FVerseCodeModelSourceOverride> Overrides;
	TArray<FInFlightCompile::FCompiledDocument> CompiledDocuments;
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Document : Documents)
	{
		if (Document.Value->NeedsCompile())
		{
			const FString& TextToCompile = GetTextToCompile(Document.Value.Get());
			Overrides.Add(FVerseCodeModelSourceOverride{ Document.Value->GetFilePath(), TextToCompile });
			CompiledDocuments.Add({ Document.Value, TextToCompile });
		}
	}

	FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	const TOptional<FVerseCodeModelBuildInputs> Inputs = HostCodeModel != nullptr && !Overrides.IsEmpty()
		? HostCodeModel->Source().DescribeInputsWithOverrides(Overrides)
		: TOptional<FVerseCodeModelBuildInputs>();
	if (!Inputs.IsSet())
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Log, "No program to compile the text of %d document(s) against; it is not compiled.", Overrides.Num());
		Diagnostics.Reset();
		bLastCompileSucceeded.Reset();
		bLastCompileHadNoProgram = true;
		OnCompleted(nullptr);
		return;
	}

	// In flight before the compile is asked for: a compile that cannot leave the game thread is over before the call returns.
	InFlightCompile = MakeUnique<FInFlightCompile>(
		FVerseCodeModelCompiler::MakeLocal(Inputs.GetValue()), MoveTemp(CompiledDocuments), MoveTemp(OnCompleted), FPlatformTime::Seconds(), CompileGeneration);
	InFlightCompile->Compiler->CompileAsync(
		[WeakWorkspace = AsWeak()](TSharedPtr<IVerseCodeModelProgram> Program)
		{
			if (const TSharedPtr<FVerseSourceWorkspace> Workspace = WeakWorkspace.Pin())
			{
				Workspace->HandleCompileFinished(MoveTemp(Program));
			}
		});
}

void FVerseSourceWorkspace::HandleCompileFinished(TSharedPtr<IVerseCodeModelProgram> Program)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FVerseSourceWorkspace::HandleCompileFinished);
	check(IsInGameThread());

	const TUniquePtr<FInFlightCompile> Finished = MoveTemp(InFlightCompile);
	check(Finished.IsValid());

	if (Finished->Generation != CompileGeneration)
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Log, "The compile of the text of %d document(s) is dropped: what it was compiled against changed while it ran.",
			Finished->Documents.Num());
		Finished->OnCompleted(nullptr);
		return;
	}

	const bool bSucceeded = Program.IsValid() && Program->Succeeded();
	UE_LOGF(LogVerseCodeModelTextEditor, Log, "Compiled the text of %d document(s) in %.2f s: %ls.",
		Finished->Documents.Num(), FPlatformTime::Seconds() - Finished->StartSeconds, bSucceeded ? TEXT("it compiles") : TEXT("it does not compile"));

	// Not before: what the last compile reported stays up while this one runs.
	Diagnostics.Reset();
	bLastCompileSucceeded.Reset();
	bLastCompileHadNoProgram = false;
	if (Program.IsValid())
	{
		Diagnostics = Program->GetDiagnostics();
		bLastCompileSucceeded = bSucceeded;
	}

	// A document whose text went back to its file's meanwhile has nothing compiled to keep.
	for (const FInFlightCompile::FCompiledDocument& Compiled : Finished->Documents)
	{
		if (Compiled.Document->NeedsCompile())
		{
			Compiled.Document->LastCompileText = Compiled.Text;
		}
	}

	// Text that does not compile leaves what the last one that did compiled into, which the host model still reads.
	if (!bSucceeded)
	{
		Finished->OnCompleted(Program);
		return;
	}

	// The model first: it follows the compiler it was made over, which has to outlive it.
	DropCompiledState();
	Compiler = Finished->Compiler;
	CompiledCodeModel = MakeUnique<FVerseCodeModel>(Finished->Compiler);
	for (const FInFlightCompile::FCompiledDocument& Compiled : Finished->Documents)
	{
		if (Compiled.Document->NeedsCompile())
		{
			Compiled.Document->CompiledText = Compiled.Text;
		}
	}

	AdoptIntoHostModel();
	Finished->OnCompleted(Program);
}

void FVerseSourceWorkspace::HandleSchedulerCompiled(const FVerseSourceDocumentCompileResult& Result)
{
	// Copied: a listener may open or let go of a document.
	TArray<TSharedRef<FVerseSourceDocument>> OpenDocuments;
	Documents.GenerateValueArray(OpenDocuments);
	for (const TSharedRef<FVerseSourceDocument>& Document : OpenDocuments)
	{
		Document->CompiledEvent.Broadcast();
		Document->StateChangedEvent.Broadcast();
	}
}

void FVerseSourceWorkspace::AdoptIntoHostModel()
{
	FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel == nullptr || !CompiledCodeModel.IsValid() || HostCodeModel->GetState() != EVerseCodeModelState::Available)
	{
		return;
	}

	// Only a file whose text is still the one that compiled, and only when the host model does not have that text
	// already: adopting it again would drop the edits the host model made since.
	const auto IsToAdopt = [HostCodeModel](const FVerseSourceDocument& Document)
	{
		// The host model holds what its own text says already: adopting it would drop the edits that text was written from.
		if (Document.bIsTextFromHostModel)
		{
			return false;
		}

		if (!Document.CompiledText.IsSet() || !Document.CompiledText->Equals(Document.GetText(), ESearchCase::CaseSensitive))
		{
			return false;
		}

		const bool bHostHasText = HostCodeModel->Source().IsFileAdopted(Document.GetFilePath())
			&& Document.AdoptedText.IsSet() && Document.AdoptedText->Equals(Document.GetText(), ESearchCase::CaseSensitive);
		return !bHostHasText;
	};

	// Copied: adopting changes the host model, whose listeners may open or let go of a document.
	TArray<TSharedRef<FVerseSourceDocument>> OpenDocuments;
	Documents.GenerateValueArray(OpenDocuments);
	if (!OpenDocuments.ContainsByPredicate([&IsToAdopt](const TSharedRef<FVerseSourceDocument>& Document) { return IsToAdopt(Document.Get()); }))
	{
		return;
	}

	// One transaction for what one compile adopts: the host model announces each class before it replaces it, which the
	// scope records.
	const TSharedPtr<FVerseCodeModelTransactionContext> Transactions = HostTransactions.Pin();
	TOptional<FVerseEditScope> AdoptionScope;
	if (Transactions.IsValid() && &Transactions->GetCodeModel() == HostCodeModel)
	{
		AdoptionScope.Emplace(Transactions.ToSharedRef(), UE::Core::FVersePath(), LOCTEXT("AdoptTypedText", "Type Verse Text"));
	}

	for (const TSharedRef<FVerseSourceDocument>& Document : OpenDocuments)
	{
		// Asked again: the host model's change, told from inside an adoption, comes back here and may have adopted it.
		if (!IsToAdopt(Document.Get()))
		{
			continue;
		}

		// Typed text is adopted over the last text the host model agreed with, which is the one its undo puts back.
		FAdoptionSide Before;
		Before.Text = Document->TextBeforeTyping.Get(Document->GetText());
		Before.AdoptedText = Document->AdoptedText;
		Before.bIsTextFromHostModel = Document->TextBeforeTyping.IsSet() || Document->bIsTextFromHostModel;
		Before.bIsFileAdopted = HostCodeModel->Source().IsFileAdopted(Document->GetFilePath());

		// Recorded first: the host model tells of its change from inside the adoption, which comes back here.
		Document->AdoptedText = Document->GetText();
		if (!HostCodeModel->Source().AdoptFileFrom(*CompiledCodeModel, Document->GetFilePath()))
		{
			Document->AdoptedText.Reset();
			continue;
		}

		Document->TextBeforeTyping.Reset();

		// Stored before the records of the host model's classes, which the scope stores as it closes: an undo applies
		// this one last, once the classes are back, and a redo applies it first.
		UObject* UndoTarget = AdoptionScope.IsSet() ? Transactions->GetUndoTarget() : nullptr;
		if (GUndo != nullptr && UndoTarget != nullptr)
		{
			GUndo->StoreUndo(UndoTarget, MakeUnique<UE::VerseCodeModelTextEditor::Private::FAdoptionTextChange>(
				AsWeak(), Document, MoveTemp(Before), HostCodeModel->GetProgramGeneration()));
		}
	}
}

FVerseSourceWorkspace::FAdoptionSide FVerseSourceWorkspace::CaptureAdoptionSide(const FVerseSourceDocument& Document) const
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();

	FAdoptionSide Side;
	Side.Text = Document.Text;
	Side.AdoptedText = Document.AdoptedText;
	Side.TextBeforeTyping = Document.TextBeforeTyping;
	Side.bIsTextFromHostModel = Document.bIsTextFromHostModel;
	Side.bIsFileAdopted = HostCodeModel != nullptr && HostCodeModel->Source().IsFileAdopted(Document.GetFilePath());
	return Side;
}

void FVerseSourceWorkspace::ApplyAdoptionSide(FVerseSourceDocument& Document, const FAdoptionSide& Side)
{
	check(IsInGameThread());

	Document.Text = Side.Text;
	Document.AdoptedText = Side.AdoptedText;
	Document.bIsTextFromHostModel = Side.bIsTextFromHostModel;
	Document.TextBeforeTyping = Side.TextBeforeTyping;

	// The mark alone: the file's classes are put back by their own records, in the same transaction.
	if (FVerseCodeModel* HostCodeModel = FindHostCodeModel())
	{
		HostCodeModel->Source().MarkFileAdopted(Document.GetFilePath(), Side.bIsFileAdopted);
	}

	// A compile that is running was given the text the exchange took away: its result would replace the model the text
	// put back compiled into, and report that other text's errors.
	const bool bDropsRunningCompile = InFlightCompile.IsValid();
	if (bDropsRunningCompile)
	{
		++CompileGeneration;
	}

	// The compiled model may be over the other side's text, and the text put back may be one typed and not compiled
	// yet. A text the host model does not read is compiled, and is not adopted again when it is the one it has.
	if (Document.NeedsCompile() && !IsTextReadByHostModel(Document))
	{
		Scheduler.NoteTextChanged(LastTickSeconds);
	}
	else if (!AnyDocumentNeedsCompile())
	{
		// A compile that waited for text the exchange took away has nothing left to compile.
		Scheduler.CancelCompile();
	}
	else if (bDropsRunningCompile)
	{
		// Text that still needs a compile was in the one that is dropped.
		Scheduler.RequestCompile(LastTickSeconds);
	}

	Document.TextChangedEvent.Broadcast(nullptr);
	Document.StateChangedEvent.Broadcast();
}

void FVerseSourceWorkspace::ReleaseFromHostModel(const FString& FilePath)
{
	FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel != nullptr && HostCodeModel->Source().IsFileAdopted(FilePath))
	{
		HostCodeModel->Source().ReleaseAdoptedFile(FilePath);
	}
}

bool FVerseSourceWorkspace::RegenerateWithHostModelEdits(const FVerseSourceDocument& Document, const UE::Core::FVersePath& VersePath, FString& OutText) const
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	if (HostCodeModel == nullptr || !IsTextReadByHostModel(Document))
	{
		return false;
	}

	// Only when there is something to write: regenerating reprints the file, which would reformat text nobody edited.
	// A class the host model took out has no path any more, and is an edit all the same.
	if (HostCodeModel->Query().HasVersePath(VersePath) && !UE::VerseCodeModelTextEditor::Private::HasEditsSavedWith(*HostCodeModel, VersePath))
	{
		if (!Document.bIsTextFromHostModel)
		{
			return false;
		}

		OutText = HostCodeModel->Source().IsFileAdopted(Document.GetFilePath()) && Document.AdoptedText.IsSet()
			? Document.AdoptedText.GetValue()
			: FVerseSourceDocument::NormalizeText(HostCodeModel->Source().GetSourceText(VersePath));
		return !OutText.IsEmpty() && !OutText.Equals(Document.GetText(), ESearchCase::CaseSensitive);
	}

	FString Regenerated;
	const bool bRegenerated = HostCodeModel->Source().IsFileAdopted(Document.GetFilePath())
		? HostCodeModel->Source().RegenerateClassSourceTextOver(*CompiledCodeModel, VersePath, Regenerated)
		: HostCodeModel->Source().RegenerateClassSourceText(VersePath, Regenerated);
	if (!bRegenerated)
	{
		return false;
	}

	OutText = FVerseSourceDocument::NormalizeText(Regenerated);
	return !OutText.Equals(Document.GetText(), ESearchCase::CaseSensitive);
}

const FString& FVerseSourceWorkspace::GetTextToCompile(const FVerseSourceDocument& Document) const
{
	const FVerseCodeModel* HostCodeModel = FindHostCodeModel();
	const bool bIsOverAdoptedText = Document.bIsTextFromHostModel && Document.AdoptedText.IsSet()
		&& HostCodeModel != nullptr && HostCodeModel->Source().IsFileAdopted(Document.GetFilePath());
	return bIsOverAdoptedText ? Document.AdoptedText.GetValue() : Document.GetText();
}

bool FVerseSourceWorkspace::AnyDocumentNeedsCompile() const
{
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Document : Documents)
	{
		if (Document.Value->NeedsCompile())
		{
			return true;
		}
	}

	return false;
}

void FVerseSourceWorkspace::DropCompiledState()
{
	CompiledCodeModel.Reset();
	Compiler.Reset();
	for (const TPair<FString, TSharedRef<FVerseSourceDocument>>& Document : Documents)
	{
		Document.Value->CompiledText.Reset();
	}
}

void FVerseSourceWorkspace::BroadcastStateChanged() const
{
	TArray<TSharedRef<FVerseSourceDocument>> OpenDocuments;
	Documents.GenerateValueArray(OpenDocuments);
	for (const TSharedRef<FVerseSourceDocument>& Document : OpenDocuments)
	{
		Document->StateChangedEvent.Broadcast();
	}
}

#undef LOCTEXT_NAMESPACE
