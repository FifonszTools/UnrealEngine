// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseClassView.h"

#include "DetailsPanel/SVerseDetailsPanel.h"
#include "Documents/VerseSourceDocumentCompileScheduler.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Misc/MessageDialog.h"
#include "Misc/Paths.h"
#include "SVerseCodePanel.h"
#include "SVerseModuleTree.h"
#include "Styling/AppStyle.h"
#include "VerseCodeModelDebuggerLog.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseCodeModelTransactionSubsystem.h"
#include "VerseViewPanels.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

void SVerseClassView::Construct(const FArguments& InArgs)
{
	VersePath = InArgs._VersePath;
	CurrentVersePath = VersePath;
	NavigateToClassDelegate = InArgs._OnNavigateToClass;
	ModulePanel = InArgs._ModulePanel;

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

		FilePath = CodeModel.Source().GetClassSourceFilePath(VersePath);
	}

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.0f, 2.0f)
		[
			SAssignNew(PanelToggles, SHorizontalBox)
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(Splitter, SSplitter)
			.Orientation(Orient_Horizontal)

			+ SSplitter::Slot()
			.Value(0.5f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(8.0f)
				.Visibility(this, &SVerseClassView::GetPanelVisibility, UE::VerseCodeModelDebugger::CodePanelName)
				[
					SAssignNew(VerseCodePanel, SVerseCodePanel)
				]
			]

			+ SSplitter::Slot()
			.Value(0.3f)
			[
				SNew(SBorder)
				.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
				.Padding(8.0f)
				.Visibility(this, &SVerseClassView::GetPanelVisibility, UE::VerseCodeModelDebugger::DetailsPanelName)
				[
					SAssignNew(VerseDetailsPanel, SVerseDetailsPanel)
				]
			]
		]
	];

	if (ModulePanel.IsValid())
	{
		Splitter->AddSlot(0)
		.Value(0.2f)
		[
			UE::VerseCodeModelDebugger::MakeModulePanelFrame(ModulePanel.ToSharedRef())
		];
	}

	VerseCodePanel->SetOnVerseFileSaved(SVerseCodePanel::FOnVerseFileSaved::CreateSP(this, &SVerseClassView::OnVerseFileSaved));
	VerseDetailsPanel->SetOnClassSaved(SVerseDetailsPanel::FOnClassSaved::CreateSP(this, &SVerseClassView::OnClassSaved));
	VerseDetailsPanel->SetOnConfirmSave(SVerseDetailsPanel::FOnConfirmSave::CreateSP(this, &SVerseClassView::ConfirmDetailsSave));
	VerseDetailsPanel->SetOnNavigateToClass(SVerseDetailsPanel::FOnNavigateToClass::CreateSP(this, &SVerseClassView::OnNavigateToClass));

	VerseCodePanel->SetOnUnsavedEditsChanged(SVerseCodePanel::FOnUnsavedEditsChanged::CreateSP(this, &SVerseClassView::RefreshEditingState));
	VerseCodePanel->SetOnTextStateChanged(SVerseCodePanel::FOnTextStateChanged::CreateSP(this, &SVerseClassView::RefreshEditingState));

	VerseCodePanel->SetVersePath(VersePath, FilePath);
	VerseDetailsPanel->SetVersePath(VersePath);
	RevealClassDeclaration();

	RefreshEditingState();
	RefreshPanelToggles(TArray<FVerseClassViewExtension>());
	RefreshExtensions();

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		CodeModel.Event().OnModelChanged().AddSP(this, &SVerseClassView::OnCodeModelChanged);
		CodeModel.Event().OnProgramChanged().AddSP(this, &SVerseClassView::OnProgramChanged);
		CodeModel.Event().OnClassSaved().AddSP(this, &SVerseClassView::OnClassSourceSaved);
		CodeModel.Event().OnModelEdited().AddSP(this, &SVerseClassView::OnClassEdited);
		CodeModel.Event().OnClassRenamed().AddSP(this, &SVerseClassView::OnClassRenamed);
	}

	if (UVerseCodeModelTransactionSubsystem* Transactions = UVerseCodeModelTransactionSubsystem::Get())
	{
		Transactions->OnHistoryApplied().AddSP(this, &SVerseClassView::OnTransactionHistoryApplied);
	}

	IVerseCodeModelDebuggerModule::Get().OnVerseSourceFileWritten().AddSP(this, &SVerseClassView::OnAnySourceFileWritten);
}

SVerseClassView::~SVerseClassView()
{
	FTSTicker::GetCoreTicker().RemoveTicker(PendingFollowHandle);

	if (IVerseCodeModelDebuggerModule* Module = FModuleManager::GetModulePtr<IVerseCodeModelDebuggerModule>("VerseCodeModelDebugger"))
	{
		Module->OnVerseSourceFileWritten().RemoveAll(this);
	}

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		CodeModel.Event().OnModelChanged().RemoveAll(this);
		CodeModel.Event().OnProgramChanged().RemoveAll(this);
		CodeModel.Event().OnClassSaved().RemoveAll(this);
		CodeModel.Event().OnModelEdited().RemoveAll(this);
		CodeModel.Event().OnClassRenamed().RemoveAll(this);
	}

	if (UVerseCodeModelTransactionSubsystem* Transactions = UVerseCodeModelTransactionSubsystem::Get())
	{
		Transactions->OnHistoryApplied().RemoveAll(this);
	}
}

void SVerseClassView::OnNavigateToClass(const UE::Core::FVersePath& InVersePath)
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr || !CodeModelSubsystem->GetCodeModel().Query().HasVersePath(InVersePath))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Warning, "'%ls' is not a Verse path the code model knows, so it cannot be shown.", *InVersePath);
		return;
	}

	// Only for text no document holds, which goes with this view. The view shown next opens the file's document, which
	// keeps its unsaved text, typed or written from the model's edits.
	if (VerseCodePanel->HasUnsavedTextEditsOutsideDocument())
	{
		const EAppReturnType::Type Choice = FMessageDialog::Open(
			EAppMsgType::YesNo,
			EAppReturnType::No,
			FText::Format(
				LOCTEXT("DiscardTextEditsToNavigate", "The text editor has unsaved edits to this file.\n\nShowing {0} replaces this view, which will discard them.\n\nDiscard the text edits and show it?"),
				InVersePath.AsText()));
		if (Choice != EAppReturnType::Yes)
		{
			return;
		}
	}

	if (NavigateToClassDelegate.ExecuteIfBound(InVersePath))
	{
		bIsBeingReplaced = true;
	}
}

void SVerseClassView::OnClassRenamed(const UE::Core::FVersePath& InOldVersePath, const UE::Core::FVersePath& InNewVersePath)
{
	if (InOldVersePath != CurrentVersePath)
	{
		return;
	}

	CurrentVersePath = InNewVersePath;
	if (!PendingFollowHandle.IsValid())
	{
		PendingFollowHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this, [this](float)
		{
			PendingFollowHandle.Reset();
			FollowRename();
			return false;
		}));
	}
}

void SVerseClassView::FollowRename()
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (!bIsBeingReplaced && CurrentVersePath != VersePath && CodeModelSubsystem != nullptr && CodeModelSubsystem->GetCodeModel().Query().HasVersePath(CurrentVersePath))
	{
		OnNavigateToClass(CurrentVersePath);
	}
}

void SVerseClassView::OnVerseFileSaved(const FString& InFilePath, bool bWasReadByModel)
{
	// Unsaved text the model read without having adopted it is the model's own, written from its edits: the file holds
	// those edits, as after a save from the details panel, and nothing was typed that the program is behind.
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const bool bIsModelText = bWasReadByModel && CodeModelSubsystem != nullptr && !CodeModelSubsystem->GetCodeModel().Source().IsFileAdopted(InFilePath);

	// Noted before the broadcast, which is what refreshes every view's editing state.
	if (bIsModelText)
	{
		IVerseCodeModelDebuggerModule::Get().NoteSourceFileWrittenFromModel(InFilePath);
	}
	else
	{
		IVerseCodeModelDebuggerModule::Get().NoteSourceFileWrittenAsText(InFilePath);
	}

	IVerseCodeModelDebuggerModule::Get().OnVerseSourceFileWritten().Broadcast(InFilePath);
}

void SVerseClassView::OnClassSaved(const UE::Core::FVersePath& InVersePath)
{
	// The save rewrote the whole file, so the text view is showing something that is no longer on disk.
	// Read back rather than reprinted from the code model: the model still holds the snippet from the last
	// build, which is the pre-save text. Discarding unsaved edits here is safe - ConfirmDetailsSave is
	// what asked about them, and it ran before the write.
	VerseCodePanel->ReloadSourceText();

	IVerseCodeModelDebuggerModule::Get().OnVerseSourceFileWritten().Broadcast(FilePath);
}

bool SVerseClassView::ConfirmDetailsSave(const UE::Core::FVersePath& InVersePath)
{
	// Text the code model reads is saved with the model's edits by the file's document: nothing typed is lost.
	if (!VerseCodePanel->HasUnsavedTextEdits() || VerseCodePanel->IsTextReadByModel())
	{
		return true;
	}

	const EAppReturnType::Type Choice = FMessageDialog::Open(
		EAppMsgType::YesNo,
		EAppReturnType::No,
		LOCTEXT("DiscardTextEdits", "The text editor has unsaved edits to this file.\n\nSaving from the details panel regenerates the whole file from the last compiled version, which will discard them.\n\nDiscard the text edits and save?"));

	return Choice == EAppReturnType::Yes;
}

void SVerseClassView::OnAnySourceFileWritten(const FString& InFilePath)
{
	if (FilePath.IsEmpty() || !FPaths::IsSamePath(InFilePath, FilePath))
	{
		return;
	}

	// Edits the user has not saved are theirs to keep or throw away. A later save from here will overwrite
	// the other view's write, as it would any other change made to the file behind this editor's back.
	if (VerseCodePanel->HasUnsavedTextEdits())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log,
			"'%ls' was written from the view of another class; keeping the unsaved edits in the view of '%ls'.",
			*InFilePath, *VersePath);
	}
	else
	{
		VerseCodePanel->ReloadSourceText();
	}

	RefreshEditingState();
}

void SVerseClassView::OnClassSourceSaved(const UE::Core::FVersePath& InVersePath)
{
	// By file rather than by class: a save asked for another class of the same file rewrites the whole file,
	// and the text view would otherwise keep showing what it read before.
	if (InVersePath == VersePath || IsInThisFile(InVersePath))
	{
		IVerseCodeModelDebuggerModule::Get().NoteSourceFileWrittenFromModel(FilePath);
		OnAnySourceFileWritten(FilePath);
	}
}

void SVerseClassView::OnClassEdited(const UE::Core::FVersePath& InVersePath)
{
	if (InVersePath == VersePath)
	{
		VerseDetailsPanel->RequestRefresh();
	}

	// An edit anywhere in the file changes what a save writes, and can give the class an extension or take one away.
	if (InVersePath == VersePath || IsInThisFile(InVersePath))
	{
		if (!FilePath.IsEmpty())
		{
			IVerseCodeModelDebuggerModule::Get().NoteSourceFileEditedInModel(FilePath);
		}
		RefreshEditingState();
		RefreshExtensions();
	}
}

void SVerseClassView::OnCodeModelChanged()
{
	// Not just for new values: a rebuild replaces the value object behind every field, so the details
	// panel's rows have to be rebuilt against the new ones rather than left pointing at the old.
	VerseDetailsPanel->RequestRefresh();

	// The trees are derived from the compiled program, so this is the only event that changes them. The
	// text view is deliberately left as it is - it may hold edits the user has not saved, and a build is
	// not a reason to discard them.
	VerseCodePanel->ReloadTrees();

	RefreshEditingState();
	RefreshExtensions();
}

void SVerseClassView::OnTransactionHistoryApplied()
{
	VerseDetailsPanel->RequestRefresh();
	RefreshEditingState();
	RefreshExtensions();
}

bool SVerseClassView::IsInThisFile(const UE::Core::FVersePath& InVersePath) const
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const FString OtherFilePath = CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().Source().GetClassSourceFilePath(InVersePath) : FString();
	return !FilePath.IsEmpty() && !OtherFilePath.IsEmpty()
		&& FPaths::IsSamePath(FPaths::ConvertRelativePathToFull(OtherFilePath), FPaths::ConvertRelativePathToFull(FilePath));
}

void SVerseClassView::RefreshEditingState()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const int32 UnsavedScopeNum = UE::VerseCodeModelDebugger::CountUnsavedScopes(CodeModel, VersePath);
	const bool bHasTextEdits = VerseCodePanel->HasUnsavedTextEdits();

	// The model's edits of a file open as text go into that text, which the file's document compiles back into the model:
	// the text stays editable, and holds both kinds of edit in the order they were made. Without compile-as-you-type,
	// the model's edits are shown as a preview of what Save writes. So are those of a class added and not saved yet:
	// its file is not on disk, so it has no document to take them.
	if (FVerseSourceDocumentCompileScheduler::IsEnabled() && UnsavedScopeNum > 0 && CodeModel.Source().IsSourceTextEditable(VersePath)
		&& VerseCodePanel->HasTextDocument() && VerseCodePanel->IsTextReadByModel())
	{
		VerseCodePanel->ClearModelPreview();
		VerseCodePanel->SetNotice(FText::GetEmpty());
		RefreshLock();
		return;
	}

	FString PendingText;
	if (UnsavedScopeNum > 0 && !bHasTextEdits && CodeModel.Source().RegenerateClassSourceText(VersePath, PendingText))
	{
		const bool bIsWritten = !FilePath.IsEmpty() && IVerseCodeModelDebuggerModule::Get().IsSourceFileWrittenFromModelSinceEdit(FilePath);
		VerseCodePanel->SetModelPreview(PendingText, bIsWritten
			? LOCTEXT("PendingSourceSavedNotice", "Saved: the file holds the model's edits. Compile Verse to edit the text again.")
			: FText::Format(
				LOCTEXT("PendingSourceNotice", "Pending source: {0} {0}|plural(one=class or module,other=classes or modules) modified in the model, as Save writes them. Save, then compile Verse, to edit the text again."),
				UnsavedScopeNum));
	}
	else
	{
		VerseCodePanel->ClearModelPreview();

		FText Notice;
		if (UnsavedScopeNum > 0 && bHasTextEdits)
		{
			// Another view of the file edited the model under this view's typing. Neither side is thrown away here.
			Notice = LOCTEXT("PendingSourceConflictNotice", "The model holds unsaved edits to this file too. This buffer keeps your text; a Save from the details panel would write over it.");
		}
		else if (UnsavedScopeNum > 0)
		{
			Notice = LOCTEXT("PendingSourceFailedNotice", "The model holds unsaved edits to this file, but could not regenerate it. See the Output Log.");
		}
		VerseCodePanel->SetNotice(Notice);
	}

	RefreshLock();
}

bool SVerseClassView::AreStructuralEditsLocked() const
{
	// Typed text the code model reads is the model's view of the file already; only text it cannot read locks it.
	if (VerseCodePanel->HasUnsavedTextEdits())
	{
		return !VerseCodePanel->IsTextReadByModel();
	}

	return !FilePath.IsEmpty() && IVerseCodeModelDebuggerModule::Get().IsSourceFileWrittenAsTextSinceBuild(FilePath) && !IsSavedTextReadByModel();
}

bool SVerseClassView::IsSavedTextReadByModel() const
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	return CodeModelSubsystem != nullptr && !FilePath.IsEmpty()
		&& CodeModelSubsystem->GetCodeModel().Source().IsFileAdopted(FilePath) && VerseCodePanel->IsTextReadByModel();
}

void SVerseClassView::RefreshLock()
{
	// Computed on the events that change it rather than as an attribute: the reason is formatted from the compile's error.
	bIsLocked = AreStructuralEditsLocked();
	LockReason = GetStructuralLockReason();
	VerseDetailsPanel->SetStructuralLock(bIsLocked, LockReason);
}

bool SVerseClassView::IsLocked() const
{
	return bIsLocked;
}

FText SVerseClassView::GetLockReason() const
{
	return LockReason;
}

void SVerseClassView::OnProgramChanged()
{
	// A build is what makes a file written as text the model's again.
	RefreshLock();
}

FText SVerseClassView::GetStructuralLockReason() const
{
	if (VerseCodePanel->HasUnsavedTextEdits() && !FVerseSourceDocumentCompileScheduler::IsEnabled())
	{
		return LOCTEXT("LockedByTextEdits", "The text editor holds unsaved edits to this file, which the code model has not seen. Save them, then compile Verse, to edit the class here.");
	}

	if (VerseCodePanel->HasUnsavedTextEdits() && !VerseCodePanel->IsTextReadByModel())
	{
		return FText::Format(LOCTEXT("LockedByText", "{0} Fix the text to edit the class here."), VerseCodePanel->GetTextProblem());
	}

	if (AreStructuralEditsLocked())
	{
		return LOCTEXT("LockedByUnbuiltText", "This file was edited as text since the last Verse build. Compile Verse to edit the class here.");
	}

	return FText::GetEmpty();
}

void SVerseClassView::RevealClassDeclaration()
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	FVerseCodeModelTextRange Range;
	if (CodeModel.Source().FindClassDeclarationRange(VersePath, Range))
	{
		VerseCodePanel->RevealLocation(Range.StartLine, 0);
		return;
	}

	// No parse to ask: the line that declares the name, `name := class` or `name<public> := class`.
	const FString Name = GetVersePathLeaf(VersePath);
	TArray<FString> Lines;
	CodeModel.Source().GetSourceText(VersePath).ParseIntoArrayLines(Lines, /*bCullEmpty*/ false);
	for (int32 Index = 0; Index < Lines.Num(); ++Index)
	{
		const FString Line = Lines[Index].TrimStart();
		if (!Line.StartsWith(Name, ESearchCase::CaseSensitive) || !Line.Contains(TEXT(":=")))
		{
			continue;
		}

		const TCHAR Next = Line.Len() > Name.Len() ? Line[Name.Len()] : TEXT(' ');
		if (Next == TEXT('<') || Next == TEXT(':') || FChar::IsWhitespace(Next))
		{
			VerseCodePanel->RevealLocation(Index, 0);
			return;
		}
	}
}

void SVerseClassView::RefreshExtensions()
{
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();

	const TArray<FVerseClassViewExtension> Matched = IVerseCodeModelDebuggerModule::Get().FindClassViewExtensions(CodeModel, VersePath);

	bool bIsUnchanged = Matched.Num() == ExtensionSlots.Num();
	for (int32 Index = 0; bIsUnchanged && Index < Matched.Num(); ++Index)
	{
		bIsUnchanged = Matched[Index].Name == ExtensionSlots[Index].Name;
	}

	if (bIsUnchanged)
	{
		return;
	}

	const int32 FirstExtensionIndex = ModulePanel.IsValid() ? 1 : 0;
	for (int32 Index = ExtensionSlots.Num() - 1; Index >= 0; --Index)
	{
		Splitter->RemoveAt(FirstExtensionIndex + Index);
	}

	const TArray<FExtensionSlot> Previous = MoveTemp(ExtensionSlots);
	ExtensionSlots.Reset(Matched.Num());

	const FVerseClassViewExtensionArgs Args = MakeExtensionArgs();

	for (const FVerseClassViewExtension& Extension : Matched)
	{
		const FExtensionSlot* Kept = Previous.FindByPredicate(
			[&Extension](const FExtensionSlot& Slot)
			{
				return Slot.Name == Extension.Name;
			});

		FExtensionSlot& Slot = ExtensionSlots.AddDefaulted_GetRef();
		Slot.Name = Extension.Name;
		Slot.Widget = Kept != nullptr ? Kept->Widget : nullptr;
		if (!Slot.Widget.IsValid() && !UE::VerseCodeModelDebugger::IsViewPanelHidden(Extension.Name))
		{
			Slot.Widget = Extension.MakeWidget.Execute(Args);
		}

		Splitter->AddSlot(FirstExtensionIndex + ExtensionSlots.Num() - 1)
		.Value(0.3f)
		[
			SAssignNew(Slot.Frame, SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(8.0f)
			.Visibility(this, &SVerseClassView::GetPanelVisibility, Extension.Name)
			[
				Slot.Widget.IsValid() ? Slot.Widget.ToSharedRef() : SNullWidget::NullWidget
			]
		];
	}

	RefreshPanelToggles(Matched);
}

FVerseClassViewExtensionArgs SVerseClassView::MakeExtensionArgs()
{
	FVerseClassViewExtensionArgs Args;
	Args.VersePath = VersePath;
	Args.OnNavigateToClass = FOnNavigateToVerseClass::CreateSP(this, &SVerseClassView::OnNavigateToClass);
	Args.AreStructuralEditsLocked = TAttribute<bool>::CreateSP(this, &SVerseClassView::IsLocked);
	Args.StructuralLockReason = TAttribute<FText>::CreateSP(this, &SVerseClassView::GetLockReason);
	return Args;
}

void SVerseClassView::RefreshPanelToggles(const TArray<FVerseClassViewExtension>& Extensions)
{
	PanelToggles->ClearChildren();

	const auto AddToggle = [this](FName PanelName, const FText& Label)
	{
		PanelToggles->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			UE::VerseCodeModelDebugger::MakeViewPanelToggle(
				PanelName, Label, FSimpleDelegate::CreateSP(this, &SVerseClassView::OnPanelToggled, PanelName))
		];
	};

	if (ModulePanel.IsValid())
	{
		PanelToggles->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			UE::VerseCodeModelDebugger::MakeModulePanelToggle()
		];
	}

	for (const FVerseClassViewExtension& Extension : Extensions)
	{
		AddToggle(Extension.Name, Extension.DisplayName.IsEmpty() ? FText::FromName(Extension.Name) : Extension.DisplayName);
	}
	const auto AddWidget = [this](const TSharedRef<SWidget>& Toggle)
	{
		PanelToggles->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			Toggle
		];
	};
	AddWidget(UE::VerseCodeModelDebugger::MakeCodePanelToggle());
	AddWidget(UE::VerseCodeModelDebugger::MakeDetailsPanelToggle());
}

EVisibility SVerseClassView::GetPanelVisibility(FName PanelName) const
{
	return UE::VerseCodeModelDebugger::GetViewPanelVisibility(PanelName);
}

void SVerseClassView::OnPanelToggled(FName PanelName)
{
	const bool bIsShown = !UE::VerseCodeModelDebugger::IsViewPanelHidden(PanelName);

	FExtensionSlot* Slot = ExtensionSlots.FindByPredicate(
		[PanelName](const FExtensionSlot& Candidate)
		{
			return Candidate.Name == PanelName;
		});
	if (Slot == nullptr)
	{
		return;
	}

	if (!bIsShown)
	{
		// A hidden extension does no work: its widget is let go here and made again when the panel is shown.
		Slot->Widget.Reset();
		Slot->Frame->SetContent(SNullWidget::NullWidget);
	}
	else if (!Slot->Widget.IsValid())
	{
		const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
		if (CodeModelSubsystem == nullptr)
		{
			return;
		}

		const TArray<FVerseClassViewExtension> Matched = IVerseCodeModelDebuggerModule::Get().FindClassViewExtensions(CodeModelSubsystem->GetCodeModel(), VersePath);
		const FVerseClassViewExtension* Extension = Matched.FindByPredicate(
			[PanelName](const FVerseClassViewExtension& Candidate)
			{
				return Candidate.Name == PanelName;
			});
		if (Extension != nullptr)
		{
			Slot->Widget = Extension->MakeWidget.Execute(MakeExtensionArgs());
			Slot->Frame->SetContent(Slot->Widget.ToSharedRef());
		}
	}
}

#undef LOCTEXT_NAMESPACE
