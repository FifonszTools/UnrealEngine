// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Documents/VerseSourceDocumentSubsystem.h"

#include "Documents/VerseSourceDocument.h"
#include "Documents/VerseSourceWorkspace.h"
#include "Editor.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "Subsystems/SubsystemCollection.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTextEditorLog.h"
#include "VerseCodeModelTransactionSubsystem.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseSourceDocumentSubsystem)

namespace UE::VerseCodeModelTextEditor::Private
{

static FVerseCodeModel* GetEditorCodeModel()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr ? &CodeModelSubsystem->GetMutableCodeModel() : nullptr;
}

} // namespace UE::VerseCodeModelTextEditor::Private

UVerseSourceDocumentSubsystem* UVerseSourceDocumentSubsystem::Get()
{
	UVerseSourceDocumentSubsystem* Subsystem = GEditor != nullptr ? GEditor->GetEditorSubsystem<UVerseSourceDocumentSubsystem>() : nullptr;
	return Subsystem != nullptr && Subsystem->Workspace.IsValid() ? Subsystem : nullptr;
}

TSharedPtr<FVerseSourceDocument> UVerseSourceDocumentSubsystem::OpenDocument(const FString& FilePath)
{
	if (FilePath.IsEmpty())
	{
		return nullptr;
	}

	if (const TSharedPtr<FVerseSourceDocument> Document = Workspace->FindDocument(FilePath))
	{
		return Document;
	}

	FString SavedText;
	if (!FFileHelper::LoadFileToString(SavedText, *FilePath))
	{
		UE_LOGF(LogVerseCodeModelTextEditor, Log, "'%ls' cannot be read: no document is opened for it.", *FilePath);
		return nullptr;
	}

	return Workspace->OpenDocument(FilePath, SavedText);
}

TSharedPtr<FVerseSourceDocument> UVerseSourceDocumentSubsystem::FindDocument(const FString& FilePath) const
{
	return Workspace->FindDocument(FilePath);
}

void UVerseSourceDocumentSubsystem::NotifyFileWritten(const FString& FilePath)
{
	const TSharedPtr<FVerseSourceDocument> Document = Workspace->FindDocument(FilePath);
	FString SavedText;
	if (Document.IsValid() && FFileHelper::LoadFileToString(SavedText, *FilePath))
	{
		Document->SetSavedText(SavedText, FPlatformTime::Seconds());
	}
}

void UVerseSourceDocumentSubsystem::NotifyHostModelEditsDiscarded()
{
	Workspace->HandleHostModelEditsDiscarded(FPlatformTime::Seconds());
}

const FVerseSourceWorkspace& UVerseSourceDocumentSubsystem::GetWorkspace() const
{
	return *Workspace;
}

void UVerseSourceDocumentSubsystem::Initialize(FSubsystemCollectionBase& Collection)
{
	Super::Initialize(Collection);

	// The workspace compiles against the editor's code model, and has it adopt what compiles.
	Collection.InitializeDependency<UVerseCodeModelSubsystem>();

	Workspace = MakeShared<FVerseSourceWorkspace>(FVerseSourceWorkspace::FGetHostCodeModel::CreateStatic(&UE::VerseCodeModelTextEditor::Private::GetEditorCodeModel));

	if (const UVerseCodeModelTransactionSubsystem* TransactionSubsystem = Collection.InitializeDependency<UVerseCodeModelTransactionSubsystem>())
	{
		Workspace->SetHostTransactions(TransactionSubsystem->GetEditorTransactions());
	}

	if (FVerseCodeModel* CodeModel = UE::VerseCodeModelTextEditor::Private::GetEditorCodeModel())
	{
		CodeModel->Event().OnProgramChanged().AddUObject(this, &UVerseSourceDocumentSubsystem::HandleProgramChanged);
		CodeModel->Event().OnModelChanged().AddUObject(this, &UVerseSourceDocumentSubsystem::HandleModelChanged);
		CodeModel->Event().OnModelEdited().AddUObject(this, &UVerseSourceDocumentSubsystem::HandleVersePathEdited);
		CodeModel->Source().OnSaveAdoptedClass().BindUObject(this, &UVerseSourceDocumentSubsystem::HandleSaveAdoptedClass);
	}

	TickHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateUObject(this, &UVerseSourceDocumentSubsystem::Tick));
}

void UVerseSourceDocumentSubsystem::Deinitialize()
{
	FTSTicker::RemoveTicker(TickHandle);
	TickHandle.Reset();

	if (FVerseCodeModel* CodeModel = UE::VerseCodeModelTextEditor::Private::GetEditorCodeModel())
	{
		CodeModel->Event().OnProgramChanged().RemoveAll(this);
		CodeModel->Event().OnModelChanged().RemoveAll(this);
		CodeModel->Event().OnModelEdited().RemoveAll(this);
		CodeModel->Source().OnSaveAdoptedClass().Unbind();
	}

	// While the code model is still there: the workspace's end releases the files it had adopted.
	Workspace.Reset();

	Super::Deinitialize();
}

bool UVerseSourceDocumentSubsystem::Tick(float DeltaSeconds)
{
	Workspace->Tick(FPlatformTime::Seconds());
	return true;
}

void UVerseSourceDocumentSubsystem::HandleProgramChanged()
{
	Workspace->HandleHostProgramChanged(FPlatformTime::Seconds());
}

void UVerseSourceDocumentSubsystem::HandleModelChanged()
{
	Workspace->HandleHostModelChanged();
}

void UVerseSourceDocumentSubsystem::HandleVersePathEdited(const UE::Core::FVersePath& VersePath)
{
	Workspace->RequestFoldHostModelEdits(VersePath);
}

bool UVerseSourceDocumentSubsystem::HandleSaveAdoptedClass(const FString& FilePath, const UE::Core::FVersePath& VersePath)
{
	return Workspace->SaveHostModelClass(FilePath, VersePath);
}
