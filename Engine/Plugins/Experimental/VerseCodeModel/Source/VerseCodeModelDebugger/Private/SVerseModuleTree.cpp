// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseModuleTree.h"

#include "Api/VerseCodeModelEvent.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Framework/Commands/UIAction.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "HAL/PlatformProcess.h"
#include "ISolarisEditorModule.h"
#include "Layout/Margin.h"
#include "Layout/Visibility.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Styling/AppStyle.h"
#include "Styling/SlateColor.h"
#include "Textures/SlateIcon.h"
#include "Types/VerseCodeModelPath.h"
#include "Types/VerseCodeModelType.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"
#include "VerseCodeModelQueries.h"
#include "VerseCodeModelSubsystem.h"
#include "VerseViewPanels.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/Text/STextBlock.h"
#include "Widgets/Views/STableRow.h"
#include "Widgets/Views/STreeView.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace VerseModuleTreePrivate
{

static FText GetItemKindText(EVerseModuleTreeItemKind Kind)
{
	switch (Kind)
	{
	case EVerseModuleTreeItemKind::Module:
		return LOCTEXT("TreeKindModule", "module");
	case EVerseModuleTreeItemKind::Class:
		return LOCTEXT("TreeKindClass", "class");
	case EVerseModuleTreeItemKind::Struct:
		return LOCTEXT("TreeKindStruct", "struct");
	case EVerseModuleTreeItemKind::Interface:
		return LOCTEXT("TreeKindInterface", "interface");
	case EVerseModuleTreeItemKind::Field:
		return LOCTEXT("TreeKindField", "data");
	case EVerseModuleTreeItemKind::Function:
		return LOCTEXT("TreeKindFunction", "function");
	case EVerseModuleTreeItemKind::File:
		return LOCTEXT("TreeKindFile", "file");
	}

	checkf(false, TEXT("Unhandled EVerseModuleTreeItemKind %d"), static_cast<int32>(Kind));
	return FText::GetEmpty();
}

} // namespace VerseModuleTreePrivate

void SVerseModuleTree::Construct(const FArguments& InArgs)
{
	OnPathPicked = InArgs._OnPathPicked;

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		.Padding(0.0f, 0.0f, 0.0f, 4.0f)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(this, &SVerseModuleTree::GetRootText)
				.ToolTipText(this, &SVerseModuleTree::GetRootText)
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			[
				SNew(SButton)
				.ButtonStyle(FAppStyle::Get(), "SimpleButton")
				.ToolTipText(LOCTEXT("RefreshModuleTreeToolTip", "Read the outline from the code model again. An edit of a module's own members raises no event, so the outline does not follow one by itself."))
				.OnClicked(this, &SVerseModuleTree::OnRefreshClicked)
				[
					SNew(SImage)
					.Image(FAppStyle::Get().GetBrush("Icons.Refresh"))
					.ColorAndOpacity(FSlateColor::UseForeground())
				]
			]
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SAssignNew(TreeView, STreeView<FItemPtr>)
			.TreeItemsSource(&RootItems)
			.SelectionMode(ESelectionMode::Single)
			.OnGenerateRow(this, &SVerseModuleTree::OnGenerateRow)
			.OnGetChildren(this, &SVerseModuleTree::OnGetChildren)
			.OnSelectionChanged(this, &SVerseModuleTree::OnSelectionChanged)
			.OnContextMenuOpening(this, &SVerseModuleTree::OnContextMenuOpening)
		]
	];

	if (UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get())
	{
		FVerseCodeModel& CodeModel = CodeModelSubsystem->GetMutableCodeModel();

		// Not OnProgramChanged: it is raised before the model has taken the program in, and OnModelChanged follows it.
		CodeModel.Event().OnModelChanged().AddSP(this, &SVerseModuleTree::Refresh);
		CodeModel.Event().OnClassSaved().AddSP(this, &SVerseModuleTree::OnVersePathSaved);
		CodeModel.Event().OnModuleSaved().AddSP(this, &SVerseModuleTree::OnVersePathSaved);
		CodeModel.Event().OnModelEdited().AddSP(this, &SVerseModuleTree::OnVersePathEdited);
	}
}

SVerseModuleTree::~SVerseModuleTree()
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

void SVerseModuleTree::SetRootModule(const UE::Core::FVersePath& InVersePath)
{
	if (RootVersePath == InVersePath)
	{
		return;
	}

	RootVersePath = InVersePath;
	Refresh();
}

const UE::Core::FVersePath& SVerseModuleTree::GetRootModule() const
{
	return RootVersePath;
}

void SVerseModuleTree::Refresh()
{
	TSet<FString> ExpandedKeys;
	TSet<FItemPtr> ExpandedItems;
	TreeView->GetExpandedItems(ExpandedItems);
	for (const FItemPtr& Item : ExpandedItems)
	{
		ExpandedKeys.Add(MakeItemKey(*Item));
	}

	FString SelectedKey;
	const TArray<FItemPtr> SelectedItems = TreeView->GetSelectedItems();
	if (!SelectedItems.IsEmpty())
	{
		SelectedKey = MakeItemKey(*SelectedItems[0]);
	}

	const bool bHadRows = !RootItems.IsEmpty();
	RootItems.Reset();
	UVerseCodeModelSubsystem* CodeModelSubsystem = UVerseCodeModelSubsystem::Get();
	if (CodeModelSubsystem != nullptr && RootVersePath.IsValid())
	{
		if (const FItemPtr RootItem = MakeModuleItem(CodeModelSubsystem->GetCodeModel(), RootVersePath))
		{
			RootItems.Add(RootItem);
		}
	}

	TreeView->ClearSelection();
	TreeView->ClearExpandedItems();
	TreeView->RequestTreeRefresh();

	if (RootItems.IsEmpty())
	{
		return;
	}

	// A root shown for the first time opens; a rebuild leaves it as the user had it.
	if (!bHadRows || ExpandedKeys.Contains(MakeItemKey(*RootItems[0])))
	{
		TreeView->SetItemExpansion(RootItems[0], true);
	}

	TArray<FItemPtr> Pending = RootItems;
	while (!Pending.IsEmpty())
	{
		const FItemPtr Item = Pending.Pop();
		const FString Key = MakeItemKey(*Item);
		if (ExpandedKeys.Contains(Key))
		{
			TreeView->SetItemExpansion(Item, true);
		}

		if (!SelectedKey.IsEmpty() && Key == SelectedKey)
		{
			TreeView->SetSelection(Item, ESelectInfo::Direct);
		}

		Pending.Append(Item->Children);
	}
}

void SVerseModuleTree::SelectVersePath(const UE::Core::FVersePath& InVersePath)
{
	TArray<FItemPtr> Chain;
	const auto IsAtVersePath = [&InVersePath](const FVerseModuleTreeItem& Item)
	{
		return Item.Kind != EVerseModuleTreeItemKind::File && Item.VersePath == InVersePath;
	};

	if (RootItems.IsEmpty() || !FindItemChain(RootItems[0], IsAtVersePath, Chain))
	{
		TreeView->ClearSelection();
		return;
	}

	for (int32 Index = 0; Index < Chain.Num() - 1; ++Index)
	{
		TreeView->SetItemExpansion(Chain[Index], true);
	}

	TreeView->SetSelection(Chain.Last(), ESelectInfo::Direct);
	TreeView->RequestScrollIntoView(Chain.Last());
}

SVerseModuleTree::FItemPtr SVerseModuleTree::MakeModuleItem(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ModuleVersePath) const
{
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModuleVersePath).Pin();
	if (!Module.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "The module tree found no module at '%ls' (its kind is '%ls').",
			*ModuleVersePath, *UE::VerseCodeModelDebugger::GetVersePathKindText(CodeModel.Query().GetVersePathKind(ModuleVersePath)).ToString());
		return nullptr;
	}

	const FItemPtr ModuleItem = MakeShared<FVerseModuleTreeItem>();
	ModuleItem->Kind = EVerseModuleTreeItemKind::Module;
	ModuleItem->VersePath = ModuleVersePath;
	ModuleItem->Label = FText::FromString(GetVersePathLeaf(ModuleVersePath));
	ModuleItem->bIsModified = Module->IsModified();

	TArray<UE::Core::FVersePath> SubmoduleVersePaths = Module->GetSubmoduleVersePaths();
	SubmoduleVersePaths.Sort(FVersePathLess());
	for (const UE::Core::FVersePath& SubmoduleVersePath : SubmoduleVersePaths)
	{
		if (const FItemPtr SubmoduleItem = MakeModuleItem(CodeModel, SubmoduleVersePath))
		{
			ModuleItem->Children.Add(SubmoduleItem);
		}
	}

	TArray<UE::Core::FVersePath> ClassVersePaths = Module->GetClassVersePaths();
	ClassVersePaths.Sort(FVersePathLess());
	for (const UE::Core::FVersePath& ClassVersePath : ClassVersePaths)
	{
		const FItemPtr ClassItem = MakeShared<FVerseModuleTreeItem>();
		ClassItem->VersePath = ClassVersePath;
		ClassItem->Label = FText::FromString(GetVersePathLeaf(ClassVersePath));

		const EVersePathKind PathKind = CodeModel.Query().GetVersePathKind(ClassVersePath);
		if (PathKind == EVersePathKind::Struct)
		{
			ClassItem->Kind = EVerseModuleTreeItemKind::Struct;
		}
		else if (PathKind == EVersePathKind::Interface)
		{
			ClassItem->Kind = EVerseModuleTreeItemKind::Interface;
		}
		else
		{
			ClassItem->Kind = EVerseModuleTreeItemKind::Class;
		}

		ModuleItem->Children.Add(ClassItem);
	}

	for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
	{
		const FItemPtr FieldItem = MakeShared<FVerseModuleTreeItem>();
		FieldItem->Kind = EVerseModuleTreeItemKind::Field;
		FieldItem->VersePath = Field->GetVersePath();
		FieldItem->Label = FText::FromString(FString::Printf(TEXT("%s%s : %s"),
			Field->GetStorage() == EVerseCodeModelFieldStorage::Var ? TEXT("var ") : TEXT(""), *Field->GetName().ToString(), *Field->GetType().ToDisplayText()));
		FieldItem->bIsModified = Field->IsModified();
		ModuleItem->Children.Add(FieldItem);
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
	{
		const FItemPtr FunctionItem = MakeShared<FVerseModuleTreeItem>();
		FunctionItem->Kind = EVerseModuleTreeItemKind::Function;
		FunctionItem->VersePath = Function->GetVersePath();
		FunctionItem->Label = FText::FromString(Function->GetName().ToString() + TEXT("()"));
		FunctionItem->bIsModified = Function->IsModified();
		ModuleItem->Children.Add(FunctionItem);
	}

	TMap<FString, FString> SavedTexts;
	CodeModel.Source().RegenerateModuleSourceTexts(ModuleVersePath, SavedTexts);

	TArray<FString> FilePaths;
	UE::VerseCodeModelDebugger::GatherModuleFilePaths(CodeModel, *Module, FilePaths);
	FilePaths.Sort();
	for (const FString& FilePath : FilePaths)
	{
		const FItemPtr FileItem = MakeShared<FVerseModuleTreeItem>();
		FileItem->Kind = EVerseModuleTreeItemKind::File;
		FileItem->VersePath = ModuleVersePath;
		FileItem->FilePath = FilePath;
		FileItem->Label = FPaths::FileExists(FilePath)
			? FText::FromString(FPaths::GetCleanFilename(FilePath))
			: FText::Format(LOCTEXT("NewFileLabel", "{0} (not on disk yet)"), FText::FromString(FPaths::GetCleanFilename(FilePath)));
		for (const TPair<FString, FString>& SavedText : SavedTexts)
		{
			FileItem->bIsModified |= FPaths::IsSamePath(SavedText.Key, FilePath);
		}

		ModuleItem->Children.Add(FileItem);
	}

	return ModuleItem;
}

FString SVerseModuleTree::MakeItemKey(const FVerseModuleTreeItem& Item)
{
	return FString::Printf(TEXT("%d|%s|%s"), static_cast<int32>(Item.Kind), *Item.VersePath.ToKeyString(), *Item.FilePath);
}

bool SVerseModuleTree::FindItemChain(const FItemPtr& From, TFunctionRef<bool(const FVerseModuleTreeItem&)> Predicate, TArray<FItemPtr>& OutChain)
{
	OutChain.Add(From);
	if (Predicate(*From))
	{
		return true;
	}

	for (const FItemPtr& Child : From->Children)
	{
		if (FindItemChain(Child, Predicate, OutChain))
		{
			return true;
		}
	}

	OutChain.Pop();
	return false;
}

TSharedRef<ITableRow> SVerseModuleTree::OnGenerateRow(FItemPtr Item, const TSharedRef<STableViewBase>& OwnerTable)
{
	return SNew(STableRow<FItemPtr>, OwnerTable)
		[
			SNew(SHorizontalBox)

			+ SHorizontalBox::Slot()
			.FillWidth(1.0f)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Text(Item->bIsModified ? FText::Format(LOCTEXT("ModifiedLabel", "{0} *"), Item->Label) : Item->Label)
				.ToolTipText(Item->Kind == EVerseModuleTreeItemKind::File ? FText::FromString(Item->FilePath) : Item->VersePath.AsText())
				.OverflowPolicy(ETextOverflowPolicy::Ellipsis)
			]

			+ SHorizontalBox::Slot()
			.AutoWidth()
			.VAlign(VAlign_Center)
			.Padding(FMargin(8.0f, 0.0f, 4.0f, 0.0f))
			[
				SNew(STextBlock)
				.Text(VerseModuleTreePrivate::GetItemKindText(Item->Kind))
				.ColorAndOpacity(FSlateColor::UseSubduedForeground())
			]
		];
}

void SVerseModuleTree::OnGetChildren(FItemPtr Item, TArray<FItemPtr>& OutChildren)
{
	OutChildren = Item->Children;
}

void SVerseModuleTree::OnSelectionChanged(FItemPtr Item, ESelectInfo::Type SelectInfo)
{
	// Direct is this widget following what the debugger shows, which must not ask for it to be shown again.
	if (!Item.IsValid() || SelectInfo == ESelectInfo::Direct)
	{
		return;
	}

	// Trap: the pick may re-root the tree, which drops the rows and Item with them. Copies outlive that.
	const UE::Core::FVersePath PickedVersePath = Item->VersePath;
	const FString PickedFilePath = Item->FilePath;
	OnPathPicked.ExecuteIfBound(PickedVersePath, PickedFilePath);
}

TSharedPtr<SWidget> SVerseModuleTree::OnContextMenuOpening()
{
	const TArray<FItemPtr> SelectedItems = TreeView->GetSelectedItems();
	if (SelectedItems.Num() != 1 || SelectedItems[0]->Kind != EVerseModuleTreeItemKind::File)
	{
		return nullptr;
	}

	const FString FilePath = SelectedItems[0]->FilePath;
	const FCanExecuteAction IsOnDisk = FCanExecuteAction::CreateLambda([FilePath]()
		{
			return FPaths::FileExists(FilePath);
		});

	FMenuBuilder MenuBuilder(/*bInShouldCloseWindowAfterMenuSelection*/ true, nullptr);
	MenuBuilder.AddMenuEntry(
		LOCTEXT("OpenFileInVerseEditor", "Open in Verse Editor"),
		LOCTEXT("OpenFileInVerseEditorToolTip", "Open the file in the editor set for Verse files, Visual Studio Code unless another is preferred."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda([FilePath]()
				{
					const bool bOpened = ISolarisEditorModule::Get().EditVerseFile(FilePath);
					UE_LOGF(LogVerseCodeModelDebugger, Log, "Open '%ls' in the Verse editor: %ls.", *FilePath, bOpened ? TEXT("asked") : TEXT("failed"));
				}),
			IsOnDisk));
	MenuBuilder.AddMenuEntry(
		LOCTEXT("ShowFileInExplorer", "Show in Explorer"),
		LOCTEXT("ShowFileInExplorerToolTip", "Open the file's folder with the file selected."),
		FSlateIcon(),
		FUIAction(
			FExecuteAction::CreateLambda([FilePath]()
				{
					FPlatformProcess::ExploreFolder(*FilePath);
				}),
			IsOnDisk));

	return MenuBuilder.MakeWidget();
}

void SVerseModuleTree::OnVersePathSaved(const UE::Core::FVersePath& VersePath)
{
	Refresh();
}

void SVerseModuleTree::OnVersePathEdited(const UE::Core::FVersePath& VersePath)
{
	if (PendingRefreshHandle.IsValid())
	{
		return;
	}

	PendingRefreshHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(this,
		[this](float DeltaSeconds)
		{
			PendingRefreshHandle.Reset();
			Refresh();
			return false;
		}));
}

FReply SVerseModuleTree::OnRefreshClicked()
{
	Refresh();
	return FReply::Handled();
}

FText SVerseModuleTree::GetRootText() const
{
	return RootVersePath.IsValid() ? RootVersePath.AsText() : LOCTEXT("NoModuleOutlined", "No module");
}

namespace UE::VerseCodeModelDebugger
{

TSharedRef<SWidget> MakeModulePanelToggle()
{
	return MakeViewPanelToggle(ModulePanelName, LOCTEXT("ModulePanelToggle", "Module"));
}

TSharedRef<SWidget> MakeModulePanelFrame(const TSharedRef<SWidget>& ModulePanel)
{
	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("ToolPanel.GroupBorder"))
		.Padding(8.0f)
		.Visibility_Static(&GetViewPanelVisibility, ModulePanelName)
		[
			ModulePanel
		];
}

} // namespace UE::VerseCodeModelDebugger

#undef LOCTEXT_NAMESPACE
