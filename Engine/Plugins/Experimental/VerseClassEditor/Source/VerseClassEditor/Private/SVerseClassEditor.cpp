// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SVerseClassEditor.h"

#include "A2UICatalog.h"
#include "A2UIFeatures.h"
#include "A2UISurfaceProvider.h"
#include "A2UISurfaces.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "Dom/JsonObject.h"
#include "Elements/Framework/TypedElementMetaData.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"
#include "Framework/Application/SlateApplication.h"
#include "Framework/Docking/TabManager.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Misc/ConfigCacheIni.h"
#include "Styling/AppStyle.h"
#include "TedsFeatureOrchestratorColumns.h"
#include "TedsFeatureOrchestratorPurposes.h"
#include "TedsFeatureOrchestratorMenus.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextController.h"
#include "VerseClassEditorData.h"
#include "VerseClassEditorMenus.h"
#include "VerseClassEditorStyle.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/NavigationPurposes.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SNullWidget.h"
#include "Widgets/SOverlay.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"
#include "WritableSignal.h"

#define LOCTEXT_NAMESPACE "SVerseClassEditor"

namespace VerseClassEditorWidget
{
	/** The icons a saved Feature Space of a Verse class can be given, from [VerseClassEditor.SpaceIcons] in the editor config. Brushes no style has are left out. */
	TArray<FSlateIcon> MakeSpaceIcons()
	{
		TArray<FString> Brushes;
		GConfig->GetArray(TEXT("VerseClassEditor.SpaceIcons"), TEXT("Icons"), Brushes, GEditorIni);

		TArray<FSlateIcon> Icons;
		for (const FString& Brush : Brushes)
		{
			if (const FSlateIcon Icon = UE::A2UI::FindSlateIcon(Brush, FSlateIcon()); Icon.IsSet())
			{
				Icons.AddUnique(Icon);
			}
		}
		return Icons;
	}

	FString GetClassName(const FString& ClassPath)
	{
		int32 SlashIndex = INDEX_NONE;
		return ClassPath.FindLastChar(TEXT('/'), SlashIndex) ? ClassPath.Mid(SlashIndex + 1) : ClassPath;
	}

	/** A widget built through its TEDS UI purpose for a row, as SNavigationPane builds the navigation context's. */
	TSharedRef<SWidget> MakePurposeWidget(UE::Editor::DataStorage::IUiProvider& DataStorageUi, const UE::Editor::DataStorage::IUiProvider::FPurposeID& Purpose,
		UE::Editor::DataStorage::RowHandle ContextRow, const UE::Editor::DataStorage::FMetaData& Arguments)
	{
		using namespace UE::Editor::DataStorage;

		const TSharedPtr<SWidget> Widget = DataStorageUi.ConstructWidget(
			DataStorageUi.FindPurpose(Purpose),
			IUiProvider::EMatchApproach::LongestMatch,
			ContextRow,
			FGenericMetaDataView(Arguments));
		return Widget.IsValid() ? Widget.ToSharedRef() : SNullWidget::NullWidget;
	}
}

void SVerseClassEditor::Construct(const FArguments& InArgs, const TSharedRef<SDockTab>& InMajorTab)
{
	using namespace UE::Editor::DataStorage;

	Provider = InArgs._Provider;
	checkf(Provider.IsValid(), TEXT("SVerseClassEditor needs the Verse class surface's provider."));
	MajorTab = InMajorTab;

	DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	IUiProvider* DataStorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);

	CreateEditorScope();
	CreateNavigationContext();

	TSharedRef<SWidget> Content = SNullWidget::NullWidget;
	if (DataStorageUi && DataStorage && DataStorage->IsRowAvailable(ContextRow))
	{
		// Each class is shown in a view the content builds in the view's own scope, under the context and so under this tab.
		Content = VerseClassEditorWidget::MakePurposeWidget(*DataStorageUi, NavigationContext::FPurposes::NavigationContentID, ContextRow, UE::Editor::DataStorage::FMetaData());
	}

	ChildSlot
	[
		SNew(SVerticalBox)

		+ SVerticalBox::Slot()
		.AutoHeight()
		// A gap of the tab's own dark background between the toolbar and the panels, as wide as the one between docked
		// stacks: SDockingSplitter::PhysicalSplitterHandleSize, which is private to Slate.
		.Padding(0.0f, 0.0f, 0.0f, 5.0f)
		[
			MakeToolbar()
		]

		+ SVerticalBox::Slot()
		.FillHeight(1.0f)
		[
			SNew(SOverlay)

			+ SOverlay::Slot()
			[
				Content
			]

			+ SOverlay::Slot()
			.HAlign(HAlign_Center)
			.VAlign(VAlign_Center)
			[
				SNew(STextBlock)
				.Visibility_Lambda([this]() { return ShownClassPath.IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed; })
				.Text(DataStorage && DataStorageUi
					? LOCTEXT("NoClassShown", "No Verse class is open. Use Open Tabs to open one.")
					: LOCTEXT("NoDataStorage", "The Verse Class Editor needs TEDS, and it is not available."))
			]
		]
	];
}

SVerseClassEditor::~SVerseClassEditor()
{
	using namespace UE::Editor::DataStorage;

	// The panes go first, while the scopes and rows they were built under are still there to take down after them.
	ChildSlot.DetachWidget();
	NavigationBar.Reset();

	DestroyNavigationContext();

	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName); Storage && Storage->IsRowAvailable(EditorScopeRow))
	{
		Storage->RemoveScopeRow(EditorScopeRow);
	}
	EditorScopeRow = InvalidRowHandle;
}

void SVerseClassEditor::CreateEditorScope()
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor;

	if (!DataStorage)
	{
		return;
	}

	EditorScopeRow = DataStorage->AddScopeRow(TEXT("Verse Class Editor"), Scope::GetCurrentScope());

	// The surface's features and spaces are only available to panes built under this: each pane's class is the surface's key.
	const TWeakPtr<SVerseClassEditor> WeakEditor = SharedThis(this);
	DataStorage->SetScopeData<FA2UIFeatureHostScope>(EditorScopeRow, FA2UIFeatureHostScope
	{
		.Provider = Provider,
		.GetKey = [](const ICoreProvider& Storage, RowHandle TargetRow)
		{
			return GetClassPath(Storage, TargetRow);
		},
		.ShowKey = [WeakEditor](const FString& ClassPath)
		{
			if (const TSharedPtr<SVerseClassEditor> Editor = WeakEditor.Pin())
			{
				Editor->ShowClass(ClassPath);
			}
		},
		.RequestClose = [WeakEditor]()
		{
			if (const TSharedPtr<SVerseClassEditor> Editor = WeakEditor.Pin())
			{
				Editor->RequestClose();
			}
		},
	});

	// The panes' tabs belong to this tab's window, and its menu bar is the one the pane shown sets.
	DataStorage->SetScopeData<FFeatureOrchestratorHostScope>(EditorScopeRow, FFeatureOrchestratorHostScope
	{
		.OwnerTab = MajorTab,
		// The panes' spaces are picked in the toolbar instead.
		.bShowSpacePicker = false,
		.ShownSpaceModel = MakeShared<UE::Signals::TWritableSignal<TSharedPtr<FeatureOrchestrator::FFeatureSpaceModel>>>(),
		// What the features add to the menu bar and to the toolbars this draws.
		.ShownMenuModel = MakeShared<UE::Signals::TWritableSignal<TSharedPtr<FeatureOrchestrator::FFeatureMenuModel>>>(),
		// The class shown, so its pane takes the menu bar and the toolbar as soon as the tab navigates to it, rather than
		// once the pane navigated from has slid out.
		.ShownTarget = ShownTargetSignal,
		.MenuBarName = UE::VerseClassEditor::MenuBarName,
		// Every class's window shares the pins the user made in any of them.
		.SpacePinsKey = Provider.IsValid() ? Provider->GetSurfaceId() : NAME_None,
		// The tab, for the native entries of its toolbar.
		.AddMenuContext = [WeakEditor](FToolMenuContext& MenuContext)
		{
			UVerseClassEditorMenuContext* EditorContext = NewObject<UVerseClassEditorMenuContext>();
			EditorContext->Editor = WeakEditor;
			MenuContext.AddObject(EditorContext);
		},
		.SpacesKey = Provider.IsValid() ? Provider->GetSurfaceId() : NAME_None,
		.SpaceIcons = VerseClassEditorWidget::MakeSpaceIcons(),
	});
}

void SVerseClassEditor::CreateNavigationContext()
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor;

	if (!DataStorage)
	{
		return;
	}

	const TableHandle NavigationContextTable = DataStorage->FindTable(NavigationContext::NavigationContextTableName);
	if (NavigationContextTable == InvalidTableHandle)
	{
		return;
	}

	ContextRow = DataStorage->AddRow(NavigationContextTable);
	if (!DataStorage->IsRowAvailable(ContextRow))
	{
		return;
	}

	// Lets the Open Tabs menu of every Verse Class Editor tab find what this one views.
	DataStorage->AddColumn(ContextRow, FVerseClassEditorContextTag::StaticStruct());

	// The breadcrumbs open the editor's own context menu, which adds Open in New Tab to the default entries.
	Menus::RegisterBreadcrumbMenu();
	DataStorage->AddColumn(ContextRow, FNavigationBreadcrumbMenuColumn{ .MenuName = Menus::BreadcrumbMenuName });

	// The context's targets are shown in orchestrator panes, which find the tab's scope data through the context's scope.
	DataStorage->AddColumn(ContextRow, FNavigationTargetPurposeColumn{ .TargetPurpose = FeatureOrchestrator::FPurposes::OrchestratorPaneID });
	DataStorage->SetParentScope(ContextRow, EditorScopeRow);

	if (FOnNavigationRowChangedColumn* Changed = DataStorage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
	{
		Changed->OnRowChanged->AddSP(this, &SVerseClassEditor::OnNavigationChanged);
	}
}

void SVerseClassEditor::DestroyNavigationContext()
{
	using namespace UE::Editor::DataStorage;

	// Looked up again rather than trusting the cached pointer: the tab can outlive TEDS on editor shutdown.
	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!Storage || !Storage->IsRowAvailable(ContextRow))
	{
		return;
	}

	if (FOnNavigationRowChangedColumn* Changed = Storage->GetColumn<FOnNavigationRowChangedColumn>(ContextRow))
	{
		Changed->OnRowChanged->RemoveAll(this);
	}

	// Takes the context's view scopes and ViewedBy relations with it. The class targets stay: they describe classes,
	// not this tab, and other tabs view them by the same rows.
	Storage->RemoveRow(ContextRow);
	ContextRow = InvalidRowHandle;
}

void SVerseClassEditor::ShowClass(const FString& ClassPath)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor;

	if (!DataStorage || !DataStorage->IsRowAvailable(ContextRow))
	{
		return;
	}

	const RowHandle TargetRow = FindOrAddClassTarget(*DataStorage, ClassPath);
	if (!DataStorage->IsRowAvailable(TargetRow))
	{
		return;
	}

	// Viewed from now until it is closed from the Open Tabs menu, whether or not it stays the class shown.
	NavigationContext::GetViewRelationshipRowForTarget(DataStorage, ContextRow, TargetRow);

	NavigationContext::FNavigationController Controller(DataStorage, ContextRow);
	Controller.NavigateTo({ .TargetRow = TargetRow, .ScopeBehavior = NavigationContext::EScopeBehavior::Replace });

	// Navigating to the class already current changes nothing the context reports.
	if (ShownTarget != TargetRow)
	{
		OnNavigationChanged(ContextRow);
	}
}

void SVerseClassEditor::OnNavigationChanged(UE::Editor::DataStorage::RowHandle ChangedRow)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor;

	if (!DataStorage || !DataStorage->IsRowAvailable(ContextRow))
	{
		return;
	}

	// The navigation content shows the class. The tab only follows it for its title and its toolbar.
	const NavigationContext::FNavigationController Controller(DataStorage, ContextRow);
	const FNavigationViewScopeColumn* ViewScope = Controller.GetCurrentViewScope();
	ShownTarget = ViewScope ? ViewScope->CurrentTarget : InvalidRowHandle;
	ShownTargetSignal->Set(ShownTarget);
	ShownClassPath = GetClassPath(*DataStorage, ShownTarget);
	UpdateWindowTitle();
}

TSharedRef<SWidget> SVerseClassEditor::MakeToolbar()
{
	using namespace UE::Editor::DataStorage;

	// One ToolMenus toolbar: its native sections, with the features' contributions placed among them by name. It is
	// generated for the pane shown, through the orchestrator's toolbar purpose, and with this tab in its context.
	TSharedRef<SWidget> Toolbar = SNullWidget::NullWidget;
	IUiProvider* DataStorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
	if (DataStorageUi && DataStorage && DataStorage->IsRowAvailable(ContextRow))
	{
		UE::VerseClassEditor::Menus::RegisterToolbar();

		const Scope::FPushScopeGuard ScopeGuard(EditorScopeRow);
		UE::Editor::DataStorage::FMetaData ToolbarArguments;
		ToolbarArguments.AddImmutableData(FeatureOrchestrator::FToolbarMetadataKeys::Location, UE::VerseClassEditor::Menus::ToolbarName.ToString());
		Toolbar = VerseClassEditorWidget::MakePurposeWidget(*DataStorageUi, FeatureOrchestrator::FPurposes::ToolbarID, EditorScopeRow, ToolbarArguments);
	}

	return SNew(SBorder)
		.BorderImage(FAppStyle::GetBrush("AssetEditorToolbar.Background"))
		.Padding(0.0f)
		[
			Toolbar
		];
}

TSharedRef<SWidget> SVerseClassEditor::MakeNavigationBar()
{
	using namespace UE::Editor::DataStorage;

	// The same bar moves to each new toolbar, so its back, forward and breadcrumbs stay as they are drawn.
	if (NavigationBar.IsValid())
	{
		return NavigationBar.ToSharedRef();
	}

	IUiProvider* DataStorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
	if (!DataStorageUi || !DataStorage || !DataStorage->IsRowAvailable(ContextRow))
	{
		return SNullWidget::NullWidget;
	}

	UE::Editor::DataStorage::FMetaData BarArguments;
	BarArguments.AddImmutableData(NavigationContext::FMetadataKeys::StyleSet, FVerseClassEditorStyle::GetStyleSetName().ToString());
	BarArguments.AddImmutableData(NavigationContext::FMetadataKeys::Style, FVerseClassEditorStyle::NavigationBarStyleName.ToString());

	const Scope::FPushScopeGuard ScopeGuard(EditorScopeRow);
	NavigationBar = SNew(SBox)
		.Padding(4.0f, 0.0f)
		.VAlign(VAlign_Center)
		[
			VerseClassEditorWidget::MakePurposeWidget(*DataStorageUi, NavigationContext::FPurposes::NavigationBarID, ContextRow, BarArguments)
		];
	return NavigationBar.ToSharedRef();
}

TSharedRef<SWidget> SVerseClassEditor::MakeSpacePicker()
{
	using namespace UE::Editor::DataStorage;

	IUiProvider* DataStorageUi = GetMutableDataStorageFeature<IUiProvider>(UiFeatureName);
	if (!DataStorageUi || !DataStorage || !DataStorage->IsRowAvailable(EditorScopeRow))
	{
		return SNullWidget::NullWidget;
	}

	const Scope::FPushScopeGuard ScopeGuard(EditorScopeRow);
	return SNew(SBox)
		.Padding(4.0f, 0.0f, 8.0f, 0.0f)
		.VAlign(VAlign_Center)
		[
			VerseClassEditorWidget::MakePurposeWidget(*DataStorageUi, FeatureOrchestrator::FPurposes::SpacePickerID, EditorScopeRow, UE::Editor::DataStorage::FMetaData())
		];
}

TSharedRef<SWidget> SVerseClassEditor::MakeOpenTabsMenu()
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor;

	FMenuBuilder Menu(true, nullptr);

	Menu.BeginSection("OpenClasses", LOCTEXT("OpenClassesSection", "Open Classes"));
	if (DataStorage)
	{
		ICoreProvider& Storage = *DataStorage;
		const TArray<NavigationContext::FObservedTarget> Observed = NavigationContext::FindObservedTargets(DataStorage,
			[&Storage](RowHandle Context) { return IsEditorContext(Storage, Context); },
			[&Storage](RowHandle Target) { return !GetClassPath(Storage, Target).IsEmpty(); });

		// One entry per class, however many tabs view it.
		TArray<RowHandle> Targets;
		TSet<RowHandle> ViewedHere;
		for (const NavigationContext::FObservedTarget& Entry : Observed)
		{
			Targets.AddUnique(Entry.Target);
			if (Entry.Context == ContextRow)
			{
				ViewedHere.Add(Entry.Target);
			}
		}
		Targets.Sort([&Storage](RowHandle A, RowHandle B)
		{
			return VerseClassEditorWidget::GetClassName(GetClassPath(Storage, A)) < VerseClassEditorWidget::GetClassName(GetClassPath(Storage, B));
		});

		for (const RowHandle Target : Targets)
		{
			const FString ClassPath = GetClassPath(Storage, Target);
			const bool bViewedHere = ViewedHere.Contains(Target);

			const TSharedRef<SHorizontalBox> Row = SNew(SHorizontalBox)
				+ SHorizontalBox::Slot()
				.FillWidth(1.0f)
				.VAlign(VAlign_Center)
				[
					SNew(STextBlock)
					.Text(FText::FromString(VerseClassEditorWidget::GetClassName(ClassPath)))
					.Font(Target == ShownTarget ? FAppStyle::GetFontStyle("NormalFontBold") : FAppStyle::GetFontStyle("NormalFont"))
				];

			// Only this tab's own classes can be closed from it.
			if (bViewedHere)
			{
				Row->AddSlot()
					.AutoWidth()
					.VAlign(VAlign_Center)
					.Padding(8.0f, 0.0f, 0.0f, 0.0f)
					[
						SNew(SButton)
						.ButtonStyle(FAppStyle::Get(), "SimpleButton")
						.ToolTipText(LOCTEXT("CloseClassToolTip", "Close the class in this tab"))
						.OnClicked_Lambda([WeakThis = SharedThis(this).ToWeakPtr(), Target]()
						{
							if (const TSharedPtr<SVerseClassEditor> This = WeakThis.Pin())
							{
								This->CloseTarget(Target);
							}
							FSlateApplication::Get().DismissAllMenus();
							return FReply::Handled();
						})
						[
							SNew(SImage)
							.Image(FAppStyle::GetBrush("Icons.X"))
							.ColorAndOpacity(FSlateColor::UseForeground())
						]
					];
			}

			Menu.AddMenuEntry(
				FUIAction(
					FExecuteAction::CreateSPLambda(this, [this, ClassPath]() { ShowClass(ClassPath); }),
					FCanExecuteAction(),
					FIsActionChecked::CreateSPLambda(this, [this, Target]() { return Target == ShownTarget; })),
				SNew(SBox).ToolTipText(FText::FromString(ClassPath))[Row],
				NAME_None,
				FText::FromString(ClassPath),
				EUserInterfaceActionType::RadioButton);
		}

		if (Targets.IsEmpty())
		{
			Menu.AddWidget(
				SNew(STextBlock).Text(LOCTEXT("NoOpenClasses", "No Verse classes are open.")).ColorAndOpacity(FSlateColor::UseSubduedForeground()),
				FText::GetEmpty());
		}
	}
	Menu.EndSection();

	Menu.BeginSection("OpenClassActions");
	Menu.AddMenuEntry(
		LOCTEXT("OpenVerseClass", "Open Verse Class..."),
		LOCTEXT("OpenVerseClassToolTip", "Pick a Verse class of the project to show here"),
		UE::A2UI::FindSlateIcon(TEXT("SolarisEditor.VerseIcon"), Provider->GetIcon()),
		FUIAction(FExecuteAction::CreateSPLambda(this, [this]()
		{
			RunAction(TEXT("open_verse_class.py"), FText::GetEmpty());
		})));
	Menu.EndSection();

	return Menu.MakeWidget();
}

void SVerseClassEditor::RunAction(const FString& Script, const FText& Description)
{
	const TSharedRef<FJsonObject> Context = MakeShared<FJsonObject>();
	Context->SetStringField(TEXT("script"), Script);
	Context->SetStringField(Provider->GetKeyField(), ShownClassPath);
	if (!Description.IsEmpty())
	{
		Context->SetStringField(TEXT("description"), Description.ToString());
	}

	FString Message;
	FString NewFieldName;
	UE::A2UI::RunSurfaceAction(*Provider, UE::A2UI::RunPythonActionName, *Context, Message, NewFieldName);
	if (!Message.IsEmpty())
	{
		FNotificationInfo Info(FText::FromString(Message));
		Info.ExpireDuration = 5.0f;
		FSlateNotificationManager::Get().AddNotification(Info);
	}
}

void SVerseClassEditor::CloseTarget(UE::Editor::DataStorage::RowHandle TargetRow)
{
	using namespace UE::Editor::DataStorage;

	if (!DataStorage || !DataStorage->IsRowAvailable(ContextRow))
	{
		return;
	}

	// Showing whatever the context moves to is left to OnNavigationChanged, which the close reports to.
	NavigationContext::FNavigationController Controller(DataStorage, ContextRow);
	Controller.CloseTarget(TargetRow);
}

FText SVerseClassEditor::GetTitle() const
{
	return ShownClassPath.IsEmpty() ? Provider->GetDisplayName() : FText::FromString(VerseClassEditorWidget::GetClassName(ShownClassPath));
}

void SVerseClassEditor::UpdateWindowTitle()
{
	const TSharedPtr<SDockTab> PinnedMajorTab = MajorTab.Pin();
	if (!PinnedMajorTab.IsValid() || !PinnedMajorTab->IsForeground())
	{
		return;
	}

	const TSharedPtr<SWindow> ParentWindow = PinnedMajorTab->GetParentWindow();
	if (ParentWindow.IsValid() && ParentWindow != FGlobalTabmanager::Get()->GetRootWindow())
	{
		ParentWindow->SetTitle(GetTitle());
	}
}

void SVerseClassEditor::RequestClose()
{
	if (const TSharedPtr<SDockTab> PinnedMajorTab = MajorTab.Pin())
	{
		PinnedMajorTab->RequestCloseTab();
	}
}

#undef LOCTEXT_NAMESPACE
