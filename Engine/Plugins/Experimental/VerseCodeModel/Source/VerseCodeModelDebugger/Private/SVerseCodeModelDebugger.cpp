// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseCodeModelDebugger.h"

#include "Editor.h"
#include "Editor/Transactor.h"
#include "Framework/Commands/GenericCommands.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/Commands/UICommandList.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Layout/Margin.h"
#include "SolarisLoadCompilerModule.h"
#include "SolBuildResults.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Styling/SlateTypes.h"
#include "SVerseClassView.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/WidgetActiveTimerDelegate.h"
#include "SVerseCodeModelMemoryReport.h"
#include "SVerseModuleTree.h"
#include "SVerseModuleView.h"
#include "SVersePathPicker.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

void SVerseCodeModelDebugger::Construct(const FArguments& InArgs)
{
	CommandList = MakeShared<FUICommandList>();
	CommandList->MapAction(
		FGenericCommands::Get().Undo,
		FExecuteAction::CreateLambda([]() { GEditor->UndoTransaction(); }),
		FCanExecuteAction::CreateLambda([]() { return GEditor->Trans->CanUndo(); }));
	CommandList->MapAction(
		FGenericCommands::Get().Redo,
		FExecuteAction::CreateLambda([]() { GEditor->RedoTransaction(); }),
		FCanExecuteAction::CreateLambda([]() { return GEditor->Trans->CanRedo(); }));

	ModuleTree = SNew(SVerseModuleTree)
		.OnPathPicked(this, &SVerseCodeModelDebugger::OnModuleTreePathPicked);

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(FMargin(8.0f, 6.0f))
			[
				SNew(SHorizontalBox)

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.IsEnabled(this, &SVerseCodeModelDebugger::CanGoBack)
					.ToolTipText(this, &SVerseCodeModelDebugger::GetBackToolTipText)
					.OnClicked(this, &SVerseCodeModelDebugger::OnBackClicked)
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("Icons.ArrowLeft"))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]

				+ SHorizontalBox::Slot()
				.AutoWidth()
				.VAlign(VAlign_Center)
				.Padding(0.0f, 0.0f, 6.0f, 0.0f)
				[
					SNew(SButton)
					.ButtonStyle(FAppStyle::Get(), "SimpleButton")
					.IsEnabled(this, &SVerseCodeModelDebugger::CanGoForward)
					.ToolTipText(this, &SVerseCodeModelDebugger::GetForwardToolTipText)
					.OnClicked(this, &SVerseCodeModelDebugger::OnForwardClicked)
					[
						SNew(SImage)
						.Image(FAppStyle::Get().GetBrush("Icons.ArrowRight"))
						.ColorAndOpacity(FSlateColor::UseForeground())
					]
				]

				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SAssignNew(VersePathPicker, SVersePathPicker)
				]
			]
		]

		// Status bar. The row itself always takes its slot; only its contents toggle, so appearing or
		// clearing a message never reflows the panels below. Hence Hidden rather than Collapsed, and no
		// AutoWrapText - a wrapping message would make the reserved height depend on the message.
		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(8.0f, 4.0f)
		[
			SNew(SHorizontalBox)
			.Visibility(this, &SVerseCodeModelDebugger::GetStatusVisibility)
			.ToolTipText(this, &SVerseCodeModelDebugger::GetStatusToolTipText)

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(0.0f, 0.0f, 6.0f, 0.0f)
			[
				SNew(SImage)
				.Image(FAppStyle::Get().GetBrush("Icons.Warning"))
				.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentOrange"))
			]

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(this, &SVerseCodeModelDebugger::GetStatusText)
				.ColorAndOpacity(FAppStyle::Get().GetSlateColor("Colors.AccentOrange"))
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]
		]

		// No border of its own: the view borders its panels.
		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(ClassViewBox, SBox)
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoClassShown", "Select a Verse path to show its class or its module."))
			]
		]

		+ SVerticalBox::Slot()
		.AutoHeight()
		[
			SNew(SBorder)
			.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
			.Padding(FMargin(8.0f, 4.0f))
			[
				SAssignNew(MemoryReport, SVerseCodeModelMemoryReport)
			]
		]
	];

	VersePathPicker->SetOnVersePathSelected(
		SVersePathPicker::FOnVersePathSelected::CreateSP(this, &SVerseCodeModelDebugger::OnVersePathSelected));

	IVerseCodeModelDebuggerModule::Get().OnVerseSourceFileWritten().AddSP(this, &SVerseCodeModelDebugger::OnSourceFileWritten);

	if (ISolarisLoadCompilerModule::IsLoaded())
	{
		OnBuildCompleteHandle = ISolarisLoadCompilerModule::Get().OnBuildComplete().AddSP(
			this, &SVerseCodeModelDebugger::OnVerseBuildComplete);
	}

	// The picker listens to the code model, not to the compiler. Multicast delegates broadcast in reverse
	// registration order, so subscribing to OnBuildComplete here would run before the code model - which
	// registered at editor startup - had taken in the new build, and the picker would read the old one.
	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		OnModelChangedHandle = CodeModel.Event().OnModelChanged().AddSP(
			this, &SVerseCodeModelDebugger::OnCodeModelChanged);
		OnClassSavedHandle = CodeModel.Event().OnClassSaved().AddSP(
			this, &SVerseCodeModelDebugger::OnClassSourceSaved);
		OnModuleSavedHandle = CodeModel.Event().OnModuleSaved().AddSP(
			this, &SVerseCodeModelDebugger::OnClassSourceSaved);
	}
}

SVerseCodeModelDebugger::~SVerseCodeModelDebugger()
{
	if (OnBuildCompleteHandle.IsValid() && ISolarisLoadCompilerModule::IsLoaded())
	{
		ISolarisLoadCompilerModule::Get().OnBuildComplete().Remove(OnBuildCompleteHandle);
	}

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		CodeModel.Event().OnModelChanged().Remove(OnModelChangedHandle);
		CodeModel.Event().OnClassSaved().Remove(OnClassSavedHandle);
		CodeModel.Event().OnModuleSaved().Remove(OnModuleSavedHandle);
	}

	if (IVerseCodeModelDebuggerModule* Module = FModuleManager::GetModulePtr<IVerseCodeModelDebuggerModule>("VerseCodeModelDebugger"))
	{
		Module->OnVerseSourceFileWritten().RemoveAll(this);
	}
}

FReply SVerseCodeModelDebugger::OnKeyDown(const FGeometry& MyGeometry, const FKeyEvent& InKeyEvent)
{
	return CommandList->ProcessCommandBindings(InKeyEvent) ? FReply::Handled() : FReply::Unhandled();
}

void SVerseCodeModelDebugger::ShowPath(const UE::Core::FVersePath& VersePath, const FString& FilePath)
{
	if (ClassView.IsValid() || ModuleView.IsValid())
	{
		// A class link asks for this from inside the view it replaces, through delegates that view and its details
		// panel own. Releasing the view here would free them while they are still executing, so it is held until
		// the next tick.
		RegisterActiveTimer(0.0f, FWidgetActiveTimerDelegate::CreateLambda(
			[RetiredClassView = ClassView, RetiredModuleView = ModuleView](double InCurrentTime, float InDeltaTime)
			{
				return EActiveTimerReturnType::Stop;
			}));
	}

	ClassView.Reset();
	ModuleView.Reset();

	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const EVersePathKind Kind = CodeModelSubsystem != nullptr ? CodeModelSubsystem->GetCodeModel().Query().GetVersePathKind(VersePath) : EVersePathKind::Unknown;
	UE_LOGF(LogVerseCodeModelDebugger, Log, "Showing '%ls', which the code model says is '%ls'.",
		*VersePath, *UE::VerseCodeModelDebugger::GetVersePathKindText(Kind).ToString());

	// The view shown next hosts the module tree. The one retired above is alive until the next tick but no longer
	// shown, and a widget moved to a new parent is let go by the slot it leaves.
	ClassViewBox->SetHAlign(HAlign_Fill);
	ClassViewBox->SetVAlign(VAlign_Fill);
	const UE::Core::FVersePath MemberModuleVersePath = CodeModelSubsystem != nullptr
		? UE::VerseCodeModelDebugger::FindModuleOfMember(CodeModelSubsystem->GetCodeModel(), VersePath)
		: UE::Core::FVersePath();
	if (Kind == EVersePathKind::Module || MemberModuleVersePath.IsValid())
	{
		// A module's own data member or function is shown by the view of its module.
		ModuleView = SNew(SVerseModuleView)
			.VersePath(MemberModuleVersePath.IsValid() ? MemberModuleVersePath : VersePath)
			.FilePath(FilePath)
			.MemberVersePath(MemberModuleVersePath.IsValid() ? VersePath : UE::Core::FVersePath())
			.ModulePanel(ModuleTree)
			.OnNavigateToClass(this, &SVerseCodeModelDebugger::OnNavigateToClass);
		ClassViewBox->SetContent(ModuleView.ToSharedRef());
		return;
	}

	// Anything else goes to the class view, which says so itself when the path names no class.
	ClassView = SNew(SVerseClassView)
		.VersePath(VersePath)
		.ModulePanel(ModuleTree)
		.OnNavigateToClass(this, &SVerseCodeModelDebugger::OnNavigateToClass);
	ClassViewBox->SetContent(ClassView.ToSharedRef());
}

void SVerseCodeModelDebugger::SelectInPicker(const UE::Core::FVersePath& VersePath)
{
	// Trap: the picker lists no member of a module, and asked for a path it does not list it switches to all Verse
	// paths to look for it. A member is given as its module.
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	const UE::Core::FVersePath MemberModuleVersePath = CodeModelSubsystem != nullptr
		? UE::VerseCodeModelDebugger::FindModuleOfMember(CodeModelSubsystem->GetCodeModel(), VersePath)
		: UE::Core::FVersePath();
	const UE::Core::FVersePath& PickerVersePath = MemberModuleVersePath.IsValid() ? MemberModuleVersePath : VersePath;
	if (!VersePathPicker->TrySelectVersePath(PickerVersePath))
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log,
			"Showing '%ls', which the picker does not list as '%ls'; leaving its selection alone.", *VersePath, *PickerVersePath);
	}
}

void SVerseCodeModelDebugger::SyncModuleTree(const UE::Core::FVersePath& VersePath, bool bRootAtModule)
{
	const UVerseCodeModelSubsystem* const CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem == nullptr)
	{
		return;
	}

	if (bRootAtModule || !UE::VerseCodeModelDebugger::IsVersePathAtOrUnder(VersePath, ModuleTree->GetRootModule()))
	{
		const UE::Core::FVersePath ModuleVersePath = UE::VerseCodeModelDebugger::FindEnclosingModuleVersePath(CodeModelSubsystem->GetCodeModel(), VersePath);
		UE_LOGF(LogVerseCodeModelDebugger, Log, "The module outline moves from '%ls' to '%ls', the module of '%ls'.",
			*ModuleTree->GetRootModule(), *ModuleVersePath, *VersePath);
		ModuleTree->SetRootModule(ModuleVersePath);
	}

	ModuleTree->SelectVersePath(VersePath);
}

void SVerseCodeModelDebugger::OnModuleTreePathPicked(const UE::Core::FVersePath& VersePath, const FString& FilePath)
{
	// The module's own row, or one of its file rows, while its view is shown: the view goes back to the module's
	// text, scrolled to the file, instead of being made again.
	if (ModuleView.IsValid() && ModuleView->GetVersePath() == VersePath)
	{
		if (ModuleView->GetMemberVersePath().IsValid())
		{
			History.Visit(VersePath);
		}

		if (FilePath.IsEmpty())
		{
			ModuleView->ShowModuleText();
		}
		else
		{
			ModuleView->ShowFile(FilePath);
		}
		return;
	}

	History.Visit(VersePath);
	SelectInPicker(VersePath);

	// The outline is left where it is: the row picked is in it.
	ShowPath(VersePath, FilePath);
}

void SVerseCodeModelDebugger::OnVersePathSelected(const FVersePathEntry& Entry)
{
	History.Visit(Entry.VersePath);
	SyncModuleTree(Entry.VersePath, Entry.Kind == EVersePathKind::Module);
	ShowPath(Entry.VersePath);
}

void SVerseCodeModelDebugger::OnNavigateToClass(const UE::Core::FVersePath& VersePath)
{
	History.Visit(VersePath);
	ShowHistoryPath(VersePath);
}

FReply SVerseCodeModelDebugger::OnBackClicked()
{
	if (const UE::Core::FVersePath* const VersePath = History.GoBack())
	{
		ShowHistoryPath(*VersePath);
	}
	return FReply::Handled();
}

FReply SVerseCodeModelDebugger::OnForwardClicked()
{
	if (const UE::Core::FVersePath* const VersePath = History.GoForward())
	{
		ShowHistoryPath(*VersePath);
	}
	return FReply::Handled();
}

bool SVerseCodeModelDebugger::CanGoBack() const
{
	return History.PeekBack() != nullptr;
}

bool SVerseCodeModelDebugger::CanGoForward() const
{
	return History.PeekForward() != nullptr;
}

FText SVerseCodeModelDebugger::GetBackToolTipText() const
{
	const UE::Core::FVersePath* const VersePath = History.PeekBack();
	return VersePath != nullptr
		? FText::Format(LOCTEXT("BackToolTip", "Back to {0}"), FText::FromString(VersePath->ToString()))
		: LOCTEXT("NoBackToolTip", "Back: no class was shown before this one.");
}

FText SVerseCodeModelDebugger::GetForwardToolTipText() const
{
	const UE::Core::FVersePath* const VersePath = History.PeekForward();
	return VersePath != nullptr
		? FText::Format(LOCTEXT("ForwardToolTip", "Forward to {0}"), FText::FromString(VersePath->ToString()))
		: LOCTEXT("NoForwardToolTip", "Forward: no class to go forward to.");
}

void SVerseCodeModelDebugger::ShowHistoryPath(const UE::Core::FVersePath& VersePath)
{
	// Trap: VersePath may point into the history, whose array a visit reallocates. Nothing below may visit.
	SelectInPicker(VersePath);

	SyncModuleTree(VersePath, /*bRootAtModule*/ false);
	ShowPath(VersePath);
}

void SVerseCodeModelDebugger::OnSourceFileWritten(const FString& FilePath)
{
	bNeedsVerseCompile = true;
}

void SVerseCodeModelDebugger::OnClassSourceSaved(const UE::Core::FVersePath& VersePath)
{
	bNeedsVerseCompile = true;
}

void SVerseCodeModelDebugger::OnVerseBuildComplete(const TSharedRef<FSolBuildResults>& BuildResults)
{
	if (!BuildResults->bSuccess)
	{
		// Leave the banner up: the classes still do not match the file the user edited.
		UE_LOGF(LogVerseCodeModelDebugger, Log, "Verse build failed; leaving the needs-compile banner up.");
		return;
	}

	bNeedsVerseCompile = false;
}

void SVerseCodeModelDebugger::OnCodeModelChanged()
{
	// The picker's list follows the model by itself: this only has it scope the list to the project's roots as they are now.
	VersePathPicker->Refresh();
	MemoryReport->Refresh();
}

FText SVerseCodeModelDebugger::GetStatusText() const
{
	return LOCTEXT("NeedsCompile", "Verse must be compiled for these modifications to take effect.");
}

FText SVerseCodeModelDebugger::GetStatusToolTipText() const
{
	return LOCTEXT("NeedsCompileToolTip", "The source on disk has changed since the last successful Verse build, so the classes the editor has loaded do not yet reflect the edit.");
}

EVisibility SVerseCodeModelDebugger::GetStatusVisibility() const
{
	// Hidden, not Collapsed: the status bar keeps its space so the panels below never shift.
	return bNeedsVerseCompile ? EVisibility::Visible : EVisibility::Hidden;
}

#undef LOCTEXT_NAMESPACE
