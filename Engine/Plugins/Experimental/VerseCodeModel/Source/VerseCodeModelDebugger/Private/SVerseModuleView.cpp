// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseModuleView.h"

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "DetailsPanel/SVerseDetailsPanel.h"
#include "Framework/Text/TextLayout.h"
#include "Internationalization/Text.h"
#include "Layout/Margin.h"
#include "Misc/AssertionMacros.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelMember.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "SVerseCodePanel.h"
#include "SVerseModuleTree.h"
#include "Styling/AppStyle.h"
#include "Styling/CoreStyle.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseViewPanels.h"
#include "Widgets/Input/SMultiLineEditableTextBox.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SSplitter.h"
#include "Widgets/Layout/SWidgetSwitcher.h"
#include "Widgets/SBoxPanel.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseModuleViewPrivate
{

static TSharedRef<SMultiLineEditableTextBox> MakeReadOnlyTextBox(TSharedPtr<SMultiLineEditableTextBox>& OutTextBox)
{
	return SAssignNew(OutTextBox, SMultiLineEditableTextBox)
		.Font(FCoreStyle::GetDefaultFontStyle("Mono", 9))
		.IsReadOnly(true)
		.AlwaysShowScrollbars(true)
		// Off on purpose: indentation is the structure of the text.
		.AutoWrapText(false);
}

} // namespace VerseModuleViewPrivate

void SVerseModuleView::Construct(const FArguments& InArgs)
{
	VersePath = InArgs._VersePath;
	NavigateToClassDelegate = InArgs._OnNavigateToClass;

	const TSharedRef<SSplitter> Splitter =
		SNew(SSplitter)
		.Orientation(Orient_Horizontal)

		+ SSplitter::Slot()
		.Value(0.5f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(8.0f)
			.Visibility_Static(&UE::VerseCodeModelDebugger::GetViewPanelVisibility, UE::VerseCodeModelDebugger::CodePanelName)
			[
				SAssignNew(CodeSwitcher, SWidgetSwitcher)

				+ SWidgetSwitcher::Slot()
				[
					VerseModuleViewPrivate::MakeReadOnlyTextBox(ModuleTextBox)
				]

				+ SWidgetSwitcher::Slot()
				[
					SAssignNew(MemberCodePanel, SVerseCodePanel)
				]
			]
		]

		+ SSplitter::Slot()
		.Value(0.3f)
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(8.0f)
			.Visibility_Static(&UE::VerseCodeModelDebugger::GetViewPanelVisibility, UE::VerseCodeModelDebugger::DetailsPanelName)
			[
				SAssignNew(DetailsPanel, SVerseDetailsPanel)
			]
		];

	// The same toggles in the same order as the class view's, so the row does not change with the kind of path shown.
	const TSharedRef<SHorizontalBox> PanelToggles = SNew(SHorizontalBox);
	const auto AddToggle = [&PanelToggles](const TSharedRef<SWidget>& Toggle)
	{
		PanelToggles->AddSlot()
		.AutoWidth()
		.Padding(0.0f, 0.0f, 4.0f, 0.0f)
		[
			Toggle
		];
	};

	if (InArgs._ModulePanel.IsValid())
	{
		Splitter->AddSlot(0)
		.Value(0.2f)
		[
			UE::VerseCodeModelDebugger::MakeModulePanelFrame(InArgs._ModulePanel.ToSharedRef())
		];

		AddToggle(UE::VerseCodeModelDebugger::MakeModulePanelToggle());
	}
	AddToggle(UE::VerseCodeModelDebugger::MakeCodePanelToggle());
	AddToggle(UE::VerseCodeModelDebugger::MakeDetailsPanelToggle());

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.0f, 2.0f)
		[
			PanelToggles
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			Splitter
		]
	];

	DetailsPanel->SetOnNavigateToClass(SVerseDetailsPanel::FOnNavigateToClass::CreateSP(this, &SVerseModuleView::OnNavigateToClass));
	DetailsPanel->SetVersePath(VersePath);

	RefreshModuleText();
	if (InArgs._MemberVersePath.IsValid())
	{
		ShowMember(InArgs._MemberVersePath);
	}
	else if (!InArgs._FilePath.IsEmpty())
	{
		ShowFile(InArgs._FilePath);
	}

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		// Not OnProgramChanged: it is raised before the model has taken the program in, and OnModelChanged follows it.
		CodeModel.Event().OnModelChanged().AddSP(this, &SVerseModuleView::Refresh);
		CodeModel.Event().OnClassSaved().AddSP(this, &SVerseModuleView::OnVersePathSaved);
		CodeModel.Event().OnModuleSaved().AddSP(this, &SVerseModuleView::OnVersePathSaved);
		CodeModel.Event().OnModelEdited().AddSP(this, &SVerseModuleView::OnVersePathEdited);
	}
}

SVerseModuleView::~SVerseModuleView()
{
	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		CodeModel.Event().OnModelChanged().RemoveAll(this);
		CodeModel.Event().OnClassSaved().RemoveAll(this);
		CodeModel.Event().OnModuleSaved().RemoveAll(this);
		CodeModel.Event().OnModelEdited().RemoveAll(this);
	}
}

const UE::Core::FVersePath& SVerseModuleView::GetVersePath() const
{
	return VersePath;
}

const UE::Core::FVersePath& SVerseModuleView::GetMemberVersePath() const
{
	return MemberVersePath;
}

void SVerseModuleView::ShowModuleText()
{
	MemberVersePath = UE::Core::FVersePath();
	CodeSwitcher->SetActiveWidgetIndex(0);
	DetailsPanel->RevealMember(MemberVersePath);
}

void SVerseModuleView::ShowFile(const FString& InFilePath)
{
	ShowModuleText();

	const int32 Index = FilePaths.IndexOfByPredicate([&InFilePath](const FString& FilePath)
		{
			return FPaths::IsSamePath(FilePath, InFilePath);
		});
	if (Index == INDEX_NONE)
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "'%ls' is not one of the %d file(s) of '%ls'.", *InFilePath, FilePaths.Num(), *VersePath);
		return;
	}

	ModuleTextBox->ScrollTo(FTextLocation(FileStartLines[Index], 0));
}

void SVerseModuleView::ShowMember(const UE::Core::FVersePath& InMemberVersePath)
{
	MemberVersePath = InMemberVersePath;
	CodeSwitcher->SetActiveWidgetIndex(1);

	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = WeakModule.Pin();
	if (CodeModelSubsystem == nullptr || !Module.IsValid())
	{
		MemberCodePanel->SetVersePath(UE::Core::FVersePath(), FString());
		return;
	}

	bool bIsMember = false;
	FString MemberFilePath;
	for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
	{
		if (Field->GetVersePath() == MemberVersePath)
		{
			bIsMember = true;
			MemberFilePath = CodeModelSubsystem->GetCodeModel().Source().GetSourceFilePath(Field->GetVersePath());
		}
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
	{
		if (Function->GetVersePath() == MemberVersePath)
		{
			bIsMember = true;
			MemberFilePath = CodeModelSubsystem->GetCodeModel().Source().GetSourceFilePath(Function->GetVersePath(), Function->GetSignature());
		}
	}

	MemberCodePanel->SetVersePath(MemberVersePath, MemberFilePath);

	// Choice: the call is named for a class, but it resolves any definition the last build parsed.
	FVerseCodeModelTextRange Range;
	const bool bHasRange = CodeModelSubsystem->GetCodeModel().Source().FindClassDeclarationRange(MemberVersePath, Range);
	if (bHasRange)
	{
		MemberCodePanel->RevealLocation(Range.StartLine, 0);
	}

	UE_LOGF(LogVerseCodeModelDebugger, Log, "Showing '%ls' of the module '%ls': held by the module %d, file '%ls', declaration found %d at line %d.",
		*MemberVersePath, *VersePath, bIsMember, *MemberFilePath, bHasRange, bHasRange ? Range.StartLine : INDEX_NONE);

	DetailsPanel->RevealMember(MemberVersePath);
}

void SVerseModuleView::Refresh()
{
	RefreshModuleText();
	DetailsPanel->RequestRefresh();

	// Not the member's text: the panel may hold typed text, which loading it again would drop.
	if (MemberVersePath.IsValid())
	{
		MemberCodePanel->ReloadTrees();
	}
}

void SVerseModuleView::RefreshModuleText()
{
	FilePaths.Reset();
	FileStartLines.Reset();
	SavedTexts.Reset();
	WeakModule.Reset();

	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().FindModule(VersePath).Pin() : nullptr;
	if (CodeModelSubsystem == nullptr || !Module.IsValid())
	{
		ModuleTextBox->SetText(FText::GetEmpty());
		return;
	}

	const FVerseCodeModel& CodeModel = CodeModelSubsystem->GetCodeModel();
	WeakModule = Module;

	// The module and every module under it: what is shown of a submodule does not depend on whether it is declared in
	// a file of its parent or in a folder. A save of the module still writes its own members' files alone.
	TArray<UE::Core::FVersePath> ModuleVersePaths;
	UE::VerseCodeModelDebugger::GatherModuleVersePaths(CodeModel, VersePath, ModuleVersePaths);
	bool bRegenerated = true;
	for (const UE::Core::FVersePath& ModuleVersePath : ModuleVersePaths)
	{
		bRegenerated &= CodeModel.Source().RegenerateModuleSourceTexts(ModuleVersePath, SavedTexts);
	}
	UE_CLOGF(!bRegenerated, LogVerseCodeModelDebugger, Warning,
		"The files a save of '%ls' and of the modules under it would write could not all be built: %d built. See LogVerseCodeModel for the file that failed.", *VersePath, SavedTexts.Num());

	UE::VerseCodeModelDebugger::GatherModuleFilePathsWithSubmodules(CodeModel, VersePath, FilePaths);
	FilePaths.Sort();

	FString ModuleText;
	int32 LineCount = 0;
	for (const FString& FilePath : FilePaths)
	{
		FileStartLines.Add(LineCount);

		const bool bIsOnDisk = FPaths::FileExists(FilePath);
		FString FileText;
		const TCHAR* State = TEXT("As it is on disk.");
		if (const FString* const SavedText = FindSavedText(FilePath))
		{
			FileText = *SavedText;
			State = bIsOnDisk ? TEXT("As Save would write it, not as it is on disk.") : TEXT("As Save would write it; the file is not on disk yet.");
		}
		else if (!FFileHelper::LoadFileToString(FileText, *FilePath))
		{
			UE_LOGF(LogVerseCodeModelDebugger, Warning, "Could not read '%ls' (on disk: %d) for the module '%ls'.", *FilePath, bIsOnDisk, *VersePath);
			State = TEXT("Could not be read.");
		}

		// The header is a Verse comment, so the whole text still reads as Verse.
		FString Part = FString::Printf(TEXT("# ======== %s ========\n# %s\n# %s\n\n%s"), *FPaths::GetCleanFilename(FilePath), *FilePath, State, *FileText);
		Part.ReplaceInline(TEXT("\r\n"), TEXT("\n"));
		if (!Part.EndsWith(TEXT("\n")))
		{
			Part += TEXT("\n");
		}
		Part += TEXT("\n");

		for (const TCHAR Char : Part)
		{
			LineCount += Char == TEXT('\n') ? 1 : 0;
		}
		ModuleText += Part;
	}

	ModuleTextBox->SetText(FText::FromString(ModuleText));
}

const FString* SVerseModuleView::FindSavedText(const FString& InFilePath) const
{
	for (const TPair<FString, FString>& SavedText : SavedTexts)
	{
		if (FPaths::IsSamePath(SavedText.Key, InFilePath))
		{
			return &SavedText.Value;
		}
	}

	return nullptr;
}

void SVerseModuleView::OnVersePathSaved(const UE::Core::FVersePath& InVersePath)
{
	Refresh();

	// The member's code panel shows its file as it is on disk, which a save has just rewritten. Typed text is the
	// user's to keep: it is left alone, as the class view leaves it when another view writes its file.
	if (MemberVersePath.IsValid() && !MemberCodePanel->HasUnsavedTextEdits())
	{
		MemberCodePanel->ReloadSourceText();
	}
}

void SVerseModuleView::OnVersePathEdited(const UE::Core::FVersePath& InVersePath)
{
	const UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const bool bIsModule = CodeModelSubsystem != nullptr && CodeModelSubsystem->GetCodeModel().FindModule(InVersePath).IsValid();
	if (!bIsModule)
	{
		// Whatever the class: one of the module's files changes what a save writes to that file.
		Refresh();
	}
	else if (UE::VerseCodeModelDebugger::IsVersePathAtOrUnder(InVersePath, VersePath))
	{
		// Not the details: the panel rebuilds its own rows where an edit calls for it, and a rebuild under a value being
		// typed would take the focus from it.
		RefreshModuleText();
	}
}

void SVerseModuleView::OnNavigateToClass(const UE::Core::FVersePath& InVersePath)
{
	NavigateToClassDelegate.ExecuteIfBound(InVersePath);
}

#undef LOCTEXT_NAMESPACE
