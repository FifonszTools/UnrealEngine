// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SEntityPrefabViewport.h"

#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "DataStorage/Scope/EditorDataScopeWidgetMetaData.h"
#include "DragAndDrop/Widgets/ViewportDropHandler.h"
#include "Editor/ObjectPositioning.h"
#include "EditorModeManager.h"
#include "EditorViewportCommands.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Entity.h" // Needed for the compatibility provider.
#include "EntityPrefabEditorViewportClient.h"
#include "EntityPrefabToolkit.h"
#include "EntityPrefabViewportExtensions.h"
#include "EntityPrefabViewportLayout.h"
#include "Framework/Application/SlateApplication.h"
#include "ViewportToolbar/UnrealEdViewportToolbar.h"
#include "AdvancedPreviewSceneMenus.h"
#include "PreviewProfileController.h"
#include "ToolMenus.h"
#include "Widgets/SOverlay.h"
#include "PrefabEditorViewportContextColumns.h"
#include "ScopedTransaction.h"
#include "Settings/LevelEditorViewportSettings.h"
#include "Viewports.h"

#define LOCTEXT_NAMESPACE "EntityPrefabViewport"

namespace UE::Editor::EntityPrefabViewport_Private
{

/**
 * Resolves the row of the prefab's root entity, which is what a drag and drop over the viewport targets when it is not
 * tracing against anything.
 * WidgetRow is the viewport's TEDS UI widget row; it carries the root entity from FPrefabEditorRootEntityColumn.
 */
static DataStorage::RowHandle GetDragAndDropTarget(DataStorage::RowHandle WidgetRow)
{
	using namespace UE::Editor::DataStorage;

	const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (!Storage || !Compatibility)
	{
		return InvalidRowHandle;
	}

	// Get the opened entity prefab root.
	if (const FPrefabEditorRootEntityColumn* RootEntityColumn = Storage->GetColumn<FPrefabEditorRootEntityColumn>(WidgetRow))
	{
		if (const verse::entity* RootEntity = RootEntityColumn->RootEntity.Get())
		{
			return Compatibility->FindRowWithCompatibleObjectExplicit(RootEntity);
		}
	}

	return InvalidRowHandle;
}

}

void SEntityPrefabViewport::Construct(const FArguments& InArgs, const FAssetEditorViewportConstructionArgs& InViewportConstructionArgs)
{
	PreviewScene = InArgs._PreviewScene;
	AssetEditorToolkitPtr = InArgs._AssetEditorToolkit;
	WidgetRow = InArgs._WidgetRow;

	SAssetEditorViewport::Construct(SAssetEditorViewport::FArguments(), InViewportConstructionArgs);

	if (InViewportConstructionArgs.ParentLayout)
	{
		ParentLayout = StaticCastSharedPtr<FEntityPrefabViewportLayout>(InViewportConstructionArgs.ParentLayout);
	}

	if (ViewportClient)
	{
		ViewportClient->SetWidgetRow(WidgetRow);

		// All drop operations can be removed when the toolkit is disabled. Set once at construction time.
		const TSharedPtr<FEntityPrefabToolkit> Toolkit = AssetEditorToolkitPtr.Pin();
		ensureMsgf(Toolkit && !Toolkit->GetObjectsCurrentlyBeingEdited()->IsEmpty(), TEXT("The editing object should be set before the viewport is created."));
		if (Toolkit && Toolkit->IsEditingEnabled())
		{
			DropHandler = MakeUnique<UE::Editor::FViewportDropHandler>(ViewportClient.ToSharedRef(),
				[WidgetRow = WidgetRow](const FEditorViewportClient&)
				{
					return UE::Editor::EntityPrefabViewport_Private::GetDragAndDropTarget(WidgetRow);
				});
		}

		if (InViewportConstructionArgs.ViewportType == LVT_Perspective)
		{
			ViewportClient->bUsingOrbitCamera = true;
		}
	}

	using namespace UE::Editor::DataStorage;
	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		ScopeRow = Storage->AddScopeRow(TEXT("Prefab Editor Viewport"));

		// Parent the viewport to the ambient scope. Expected that the Prefab Editor toolkit pushed its scope prior to this call
		Storage->SetParentScope(ScopeRow, Scope::GetCurrentScope());

		// Store our scope at construction time so it can be queried later
		AddMetadata(MakeWidgetScopeMetaData(ScopeRow));
	}
}

void SEntityPrefabViewport::RequestRedraw()
{
	if (ViewportClient)
	{
		ViewportClient->Invalidate();
	}
	// Also make sure Slate keeps ticking this widget, otherwise a non-realtime viewport will not get around to painting
	// the redrawn scene.
	Invalidate();
}

void SEntityPrefabViewport::InitializeViewportInteraction()
{
	if (ViewportClient)
	{
		ViewportClient->InitializeViewportInteraction();
	}
}


SEntityPrefabViewport::SEntityPrefabViewport()
{
}

SEntityPrefabViewport::~SEntityPrefabViewport()
{
	using namespace UE::Editor::DataStorage;
	if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		if (Storage->IsRowAvailable(ScopeRow))
		{
			Storage->RemoveScopeRow(ScopeRow);
		}
		ScopeRow = InvalidRowHandle;
	}
}

void SEntityPrefabViewport::BindCommands()
{
	SAssetEditorViewport::BindCommands();

	const FEditorViewportCommands& Commands = FEditorViewportCommands::Get();

	CommandList->MapAction(
		Commands.ViewportConfig_ToggleMaximize,
		FExecuteAction::CreateSP(this, &SEntityPrefabViewport::OnToggleMaximizeMode),
		FCanExecuteAction::CreateSP(this, &SEntityPrefabViewport::CanToggleMaximizeMode),
		FIsActionChecked::CreateSP(this, &SEntityPrefabViewport::IsMaximized));

	CommandList->MapAction(
		Commands.MoveSelectionToCursor,
		FExecuteAction::CreateSPLambda(this, [this]()
		{
			const FEditorModeTools* ModeTools = Client->GetModeTools();
			const UTypedElementSelectionSet* SelectionSet = ModeTools ? ModeTools->GetEditorSelectionSet() : nullptr;
			// We'll keep the selection check here instead of inside CanExecuteAction because it may feel
			//  unexpected for the command to propagate up just because selection changed.
			if (!SelectionSet)
			{
				return;
			}

			const FSnapToSurfaceSettings& SnapToSurface = GetDefault<ULevelEditorViewportSettings>()->SnapToSurface;
			UE::Positioning::FMoveSelectionToCursorParams Params;
			Params.bAlignToSurfaceNormal = SnapToSurface.bEnabled && SnapToSurface.bSnapRotation;

			// When grid visualization is on, use ground plane as fallback
			if (Client->IsSetShowGridChecked())
			{
				Params.GroundPlaneZ = 0.0;
			}

			const FScopedTransaction Transaction(LOCTEXT("MoveSelectionToCursor", "Move Selection to Cursor"));
			if (UE::Positioning::MoveSelectionToCursor(*Client, *SelectionSet, Params) && ViewportClient.IsValid())
			{
				ViewportClient->RedrawAllViewportsIntoThisScene();
			}
		}),
		FCanExecuteAction::CreateSPLambda(this, [this]()
		{
			// Need to check hover because viewport could have keyboard focus while mouse is elsewhere.
			const TSharedPtr<FEntityPrefabToolkit> Toolkit = AssetEditorToolkitPtr.Pin();
			return IsHovered() && Client.IsValid() && Toolkit && Toolkit->IsEditingEnabled();
		}));
}

TSharedRef<FEditorViewportClient> SEntityPrefabViewport::MakeEditorViewportClient()
{
	TSharedRef<FEntityPrefabEditorViewportClient> PrefabEditorClientClient = MakeShared<FEntityPrefabEditorViewportClient>(
		AssetEditorToolkitPtr.Pin().ToSharedRef(),
		PreviewScene,
		SharedThis(this));

	// Define initial camera position
	PrefabEditorClientClient->SetViewLocation(EditorViewportDefs::DefaultPerspectiveViewLocation);
	PrefabEditorClientClient->SetViewRotation(EditorViewportDefs::DefaultPerspectiveViewRotation);

	ViewportClient = PrefabEditorClientClient;
	return PrefabEditorClientClient;
}

TSharedPtr<SWidget> SEntityPrefabViewport::BuildViewportToolbar()
{
	// Register the viewport toolbar if another viewport hasn't already (it's shared).
	const FName ViewportToolbarName = "EntityPrefabEditor.ViewportToolbar";

	if (!UToolMenus::Get()->IsMenuRegistered(ViewportToolbarName))
	{
		UToolMenu* const ViewportToolbarMenu = UToolMenus::Get()->RegisterMenu(
			ViewportToolbarName, NAME_None /* parent */, EMultiBoxType::SlimHorizontalToolBar
		);

		ViewportToolbarMenu->StyleName = "ViewportToolbar";
		// Section separators inherit default resize params (clipping priority 0), so they would clip before any
		// real entry and summon an overflow menu containing nothing but suppressed separators.
		ViewportToolbarMenu->bSeparateSections = false;

		// Add the left-aligned part of the viewport toolbar.
		{
			FToolMenuSection& LeftSection = ViewportToolbarMenu->AddSection("Left");
			LeftSection.AddEntry(UE::UnrealEd::CreateTransformsSubmenu());
			LeftSection.AddEntry(UE::UnrealEd::CreateSnappingSubmenu());
		}

		// Add the right-aligned part of the viewport toolbar.
		{
			FToolMenuSection& RightSection = ViewportToolbarMenu->AddSection("Right");
			RightSection.Alignment = EToolMenuSectionAlign::Last;

			// Add the "Camera" submenu.
			RightSection.AddEntry(UE::UnrealEd::CreateCameraSubmenu(UE::UnrealEd::FViewportCameraMenuOptions().ShowAll()));

			// Add the "View Modes" sub menu.
			RightSection.AddEntry(UE::UnrealEd::CreateViewModesSubmenu());

			RightSection.AddEntry(UE::UnrealEd::CreateDefaultShowSubmenu());
			RightSection.AddEntry(UE::UnrealEd::CreatePerformanceAndScalabilitySubmenu());

			// Add Preview Scene Submenu
			{
				const FName PreviewSceneMenuName = "EntityPrefabEditor.ViewportToolbar.AssetViewerProfile";
				RightSection.AddEntry(UE::UnrealEd::CreateAssetViewerProfileSubmenu());
				UE::AdvancedPreviewScene::Menus::ExtendAdvancedPreviewSceneSettings(PreviewSceneMenuName);
				UE::UnrealEd::ExtendPreviewSceneSettingsWithTabEntry(PreviewSceneMenuName);
			}

			// Add multi viewport submenu
			{
				// The viewport sizing entries should _always_ be the last section.
				// Doing otherwise breaks the customized behavior of the overflow menu.
				FToolMenuSection& SizingSection = ViewportToolbarMenu->AddSection("ViewportSizing");
				SizingSection.Alignment = EToolMenuSectionAlign::Last;
				SizingSection.AddEntry(CreateViewportSizingSubmenu());
			}
		}
	}

	FToolMenuContext ViewportToolbarContext;
	{
		ViewportToolbarContext.AppendCommandList(PreviewScene->GetCommandList());
		ViewportToolbarContext.AppendCommandList(GetCommandList());

		// Add the UnrealEd viewport toolbar context.
		{
			UUnrealEdViewportToolbarContext* const ContextObject = UE::UnrealEd::CreateViewportToolbarDefaultContext(SharedThis(this));

			ContextObject->AssetEditorToolkit = AssetEditorToolkitPtr;
			ContextObject->PreviewSettingsTabId = FEntityPrefabToolkit::PreviewSettingsTabID;

			ViewportToolbarContext.AddObject(ContextObject);
		}
	}

	return UToolMenus::Get()->GenerateWidget(ViewportToolbarName, ViewportToolbarContext);
}

void SEntityPrefabViewport::PopulateViewportOverlays(TSharedRef<SOverlay> Overlay)
{
	SAssetEditorViewport::PopulateViewportOverlays(Overlay);

	if (const TSharedPtr<FEntityPrefabToolkit> Toolkit = AssetEditorToolkitPtr.Pin())
	{
		Overlay->AddSlot()
		.VAlign(VAlign_Top)
		.HAlign(HAlign_Fill)
		[
			Toolkit->MakeAccessPreviewBanner()
		];
	}

	if (const TSharedPtr<FEditorViewportClient> EditorViewportClient = GetViewportClient())
	{
		const UE::EntityPrefabEditor::FViewportOverlayContext Context{
			.Overlay = Overlay,
			.Viewport = SharedThis(this),
			.ViewportClient = EditorViewportClient.ToSharedRef(),
			.Toolkit = AssetEditorToolkitPtr
		};
		UE::EntityPrefabEditor::OnPopulateViewportOverlay().Broadcast(Context);
	}
}

void SEntityPrefabViewport::OnFocusViewportToSelection()
{
	using namespace UE::Editor::DataStorage;

	if (const ICoreProvider* Storage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName))
	{
		if (const FPrefabEditorFocusRequestColumn* FocusColumn = Storage->GetColumn<FPrefabEditorFocusRequestColumn>(WidgetRow))
		{
			if (TSharedPtr<FPrefabFocusOnSelection> OnRequestFocusOnSelection = FocusColumn->OnRequestFocusOnSelection)
			{
				OnRequestFocusOnSelection->ExecuteIfBound(GetViewportClient().Get());
				return;
			}
		}
	}

	// The viewport was not created through the "PrefabEditor.Viewport" purpose, or the editor hosting it has not
	// published a focus request delegate yet.
	if (TSharedPtr<FEntityPrefabToolkit> AssetEditorToolkit = AssetEditorToolkitPtr.Pin())
	{
		AssetEditorToolkit->FocusOnSelection(GetViewportClient().Get());
	}
}

TSharedPtr<IPreviewProfileController> SEntityPrefabViewport::CreatePreviewProfileController()
{
	return MakeShared<FPreviewProfileController>();
}

void SEntityPrefabViewport::OnToggleMaximizeMode()
{
	if (TSharedPtr<FEntityPrefabViewportLayout> Layout = ParentLayout.Pin())
	{
		if (Layout->IsMaximizeSupported() && !Layout->IsTransitioning())
		{
			const bool bWantMaximize = !Layout->IsViewportMaximized(ConfigKey);
			Layout->RequestMaximizeViewport(ConfigKey, bWantMaximize, false, true);
		}
	}
}

bool SEntityPrefabViewport::CanToggleMaximizeMode() const
{
	if (TSharedPtr<FEntityPrefabViewportLayout> Layout = ParentLayout.Pin())
	{
		return Layout->IsMaximizeSupported() && !Layout->IsTransitioning();
	}

	return false;
}

bool SEntityPrefabViewport::IsMaximized() const
{
	if (TSharedPtr<FEntityPrefabViewportLayout> Layout = ParentLayout.Pin())
	{
		return Layout->IsViewportMaximized(ConfigKey);
	}

	return false;
}

FToolMenuEntry SEntityPrefabViewport::CreateViewportSizingSubmenu()
{
	FToolMenuEntry Entry = FToolMenuEntry::InitSubMenu(
		"ViewportSizing",
		LOCTEXT("ViewportSizingLabel", "..."),
		LOCTEXT("ViewportSizingTooltip", "Viewport-sizing settings"),
		FNewToolMenuDelegate::CreateLambda(
			[](UToolMenu* Submenu) -> void
			{
				UUnrealEdViewportToolbarContext* const Context = Submenu->FindContext<UUnrealEdViewportToolbarContext>();
				if (!Context)
				{
					return;
				}

				const TSharedPtr<SEditorViewport> EditorViewport = Context->Viewport.Pin();
				if (!EditorViewport.IsValid())
				{
					return;
				}

				TSharedPtr<FUICommandList> CommandList = EditorViewport->GetCommandList();
				if (!CommandList.IsValid())
				{
					return;
				}

				FEditorViewportCommands& Commands = FEditorViewportCommands::Get();

				// Disable searching in this menu because it only contains visual representations of
				// viewport layouts without any searchable text.
				Submenu->bSearchable = false;

				// One pane section
				{
					FToolMenuSection& Section =
						Submenu->AddSection("EntityPrefabViewportOnePaneConfigs", LOCTEXT("OnePaneConfigHeader", "One Pane"));

					FSlimHorizontalToolBarBuilder OnePaneButton(CommandList, FMultiBoxCustomization::None);
					OnePaneButton.SetLabelVisibility(EVisibility::Collapsed);
					OnePaneButton.SetStyle(&FAppStyle::Get(), "ViewportLayoutToolbar");

					OnePaneButton.AddToolBarButton(Commands.ViewportConfig_OnePane);

					Section.AddEntry(FToolMenuEntry::InitWidget(
						"EntityPrefabViewportOnePaneConfigs",
						// clang-format off
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							OnePaneButton.MakeWidget()
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1)
						[
							SNullWidget::NullWidget
						],
						// clang-format on
						FText::GetEmpty(),
						true
					));
				}

				// Two Panes Section
				{
					FToolMenuSection& Section =
						Submenu->AddSection("EntityPrefabViewportTwoPaneConfigs", LOCTEXT("TwoPaneConfigHeader", "Two Panes"));
					FSlimHorizontalToolBarBuilder TwoPaneButtons(CommandList, FMultiBoxCustomization::None);
					TwoPaneButtons.SetLabelVisibility(EVisibility::Collapsed);
					TwoPaneButtons.SetStyle(&FAppStyle::Get(), "ViewportLayoutToolbar");

					TwoPaneButtons.AddToolBarButton(Commands.ViewportConfig_TwoPanesH, NAME_None, FText());
					TwoPaneButtons.AddToolBarButton(Commands.ViewportConfig_TwoPanesV, NAME_None, FText());

					Section.AddEntry(FToolMenuEntry::InitWidget(
						"EntityPrefabViewportTwoPaneConfigs",
						// clang-format off
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							TwoPaneButtons.MakeWidget()
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1)
						[
							SNullWidget::NullWidget
						],
						// clang-format on
						FText::GetEmpty(),
						true
					));
				}

				// Three Panes Section
				{
					FToolMenuSection& Section =
						Submenu->AddSection("EntityPrefabViewportThreePaneConfigs", LOCTEXT("ThreePaneConfigHeader", "Three Panes"));
					FSlimHorizontalToolBarBuilder ThreePaneButtons(CommandList, FMultiBoxCustomization::None);
					ThreePaneButtons.SetLabelVisibility(EVisibility::Collapsed);
					ThreePaneButtons.SetStyle(&FAppStyle::Get(), "ViewportLayoutToolbar");

					ThreePaneButtons.AddToolBarButton(Commands.ViewportConfig_ThreePanesLeft, NAME_None, FText());
					ThreePaneButtons.AddToolBarButton(Commands.ViewportConfig_ThreePanesRight, NAME_None, FText());
					ThreePaneButtons.AddToolBarButton(Commands.ViewportConfig_ThreePanesTop, NAME_None, FText());
					ThreePaneButtons.AddToolBarButton(Commands.ViewportConfig_ThreePanesBottom, NAME_None, FText());

					Section.AddEntry(FToolMenuEntry::InitWidget(
						"EntityPrefabViewportThreePaneConfigs",
						// clang-format off
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							ThreePaneButtons.MakeWidget()
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1)
						[
							SNullWidget::NullWidget
						],
						// clang-format on
						FText::GetEmpty(),
						true
					));
				}

				// Four Panes Section
				{
					FToolMenuSection& Section =
						Submenu->AddSection("EntityPrefabViewportFourPaneConfigs", LOCTEXT("PaneConfigHeader", "Four Panes"));
					FSlimHorizontalToolBarBuilder FourPaneButtons(CommandList, FMultiBoxCustomization::None);
					FourPaneButtons.SetLabelVisibility(EVisibility::Collapsed);
					FourPaneButtons.SetStyle(&FAppStyle::Get(), "ViewportLayoutToolbar");

					FourPaneButtons.AddToolBarButton(Commands.ViewportConfig_FourPanes2x2, NAME_None, FText());
					FourPaneButtons.AddToolBarButton(Commands.ViewportConfig_FourPanesLeft, NAME_None, FText());
					FourPaneButtons.AddToolBarButton(Commands.ViewportConfig_FourPanesRight, NAME_None, FText());
					FourPaneButtons.AddToolBarButton(Commands.ViewportConfig_FourPanesTop, NAME_None, FText());
					FourPaneButtons.AddToolBarButton(Commands.ViewportConfig_FourPanesBottom, NAME_None, FText());

					Section.AddEntry(FToolMenuEntry::InitWidget(
						"EntityPrefabViewportFourPaneConfigs",
						// clang-format off
						SNew(SHorizontalBox)
						+ SHorizontalBox::Slot()
						.AutoWidth()
						[
							FourPaneButtons.MakeWidget()
						]
						+ SHorizontalBox::Slot()
						.FillWidth(1)
						[
							SNullWidget::NullWidget
						],
						// clang-format on
						FText::GetEmpty(),
						true
					));
				}

				// Maximize/Restore section
				{
					FToolMenuSection& MaximizeSection = Submenu->FindOrAddSection("MaximizeSection");
					MaximizeSection.AddSeparator("MaximizeSeparator");

					MaximizeSection.AddDynamicEntry(
						"MaximizeRestoreDynamicEntry",
						FNewToolMenuSectionDelegate::CreateLambda(
							[](FToolMenuSection& InnerSection) -> void
							{
								UUnrealEdViewportToolbarContext* const ViewportContext =
									InnerSection.FindContext<UUnrealEdViewportToolbarContext>();
								if (!ViewportContext)
								{
									return;
								}

								TWeakPtr<SEditorViewport> WeakViewport = ViewportContext->Viewport;
								FEditorViewportCommands& Commands = FEditorViewportCommands::Get();

								const TAttribute<FText> Label = TAttribute<FText>::CreateLambda(
									[WeakViewport]() -> FText
									{
										if (TSharedPtr<SEntityPrefabViewport> VP = StaticCastSharedPtr<SEntityPrefabViewport>(WeakViewport.Pin()))
										{
											if (!VP->IsMaximized())
											{
												return LOCTEXT("MaximizeLabel", "Maximize Viewport");
											}
										}
										return LOCTEXT("RestoreLabel", "Restore All Viewports");
									});

								const TAttribute<FSlateIcon> Icon = TAttribute<FSlateIcon>::CreateLambda(
									[WeakViewport]() -> FSlateIcon
									{
										if (TSharedPtr<SEntityPrefabViewport> VP = StaticCastSharedPtr<SEntityPrefabViewport>(WeakViewport.Pin()))
										{
											if (!VP->IsMaximized())
											{
												return FSlateIcon(
													FAppStyle::GetAppStyleSetName(),
													"EditorViewportToolBar.Maximize.Normal");
											}
										}
										return FSlateIcon(
											FAppStyle::GetAppStyleSetName(),
											"EditorViewportToolBar.Maximize.Checked");
									});

								FToolMenuEntry& Entry = InnerSection.AddMenuEntry(
									Commands.ViewportConfig_ToggleMaximize,
									Label,
									LOCTEXT("MaximizeRestoreTooltip", "Toggles maximize/restore for this viewport"),
									Icon);
								Entry.SetShowInToolbarTopLevel(true);
								Entry.ToolBarData.ResizeParams.AllowClipping = false;
								Entry.StyleNameOverride = FName("ViewportToolbarViewportSizingSubmenu");
							}));
				}
			})
	);

	Entry.StyleNameOverride = FName("ViewportToolbarViewportSizingSubmenu");
	Entry.InsertPosition.Position = EToolMenuInsertType::Last;
	Entry.ToolBarData.LabelOverride = FText();
	Entry.ToolBarData.ResizeParams.AllowClipping = false;

	return Entry;
}

TSharedRef<SEditorViewport> SEntityPrefabViewport::GetViewportWidget()
{
	return SharedThis(this);
}

TSharedPtr<FExtender> SEntityPrefabViewport::GetExtenders() const
{
	TSharedPtr<FExtender> Result(MakeShareable(new FExtender));
	return Result;
}

void SEntityPrefabViewport::OnFloatingButtonClicked()
{
}

void SEntityPrefabViewport::OnDragEnter(const FGeometry& Geometry, const FDragDropEvent& DragDropEvent)
{
	UE::Editor::DataStorage::Scope::FPushScopeGuard ScopeGuard(ScopeRow);
	DropHandler && DropHandler->OnDragEnter(Geometry, DragDropEvent);
}

FReply SEntityPrefabViewport::OnDragOver(const FGeometry& Geometry, const FDragDropEvent& DragDropEvent)
{
	UE::Editor::DataStorage::Scope::FPushScopeGuard ScopeGuard(ScopeRow);
	return DropHandler ? DropHandler->OnDragOver(Geometry, DragDropEvent) : FReply::Unhandled();
}

void SEntityPrefabViewport::OnDragLeave(const FDragDropEvent& DragDropEvent)
{
	UE::Editor::DataStorage::Scope::FPushScopeGuard ScopeGuard(ScopeRow);
	DropHandler && DropHandler->OnDragLeave(DragDropEvent);
}

FReply SEntityPrefabViewport::OnDrop(const FGeometry& Geometry, const FDragDropEvent& DragDropEvent)
{
	UE::Editor::DataStorage::Scope::FPushScopeGuard ScopeGuard(ScopeRow);
	return DropHandler ? DropHandler->OnDrop(Geometry, DragDropEvent) : FReply::Unhandled();
}

void SEntityPrefabViewport::SetKeyboardFocusToThisViewport()
{
	if (ensure(ViewportWidget.IsValid()))
	{
		// Set keyboard focus directly
		FSlateApplication::Get().SetKeyboardFocus(ViewportWidget.ToSharedRef());
	}
}

FReply SEntityPrefabViewport::ProcessCommandBindings(const FKeyEvent& InKeyEvent)
{
	if( CommandList->ProcessCommandBindings( InKeyEvent ) )
	{
		ViewportClient->Invalidate();
		return FReply::Handled();
	}
	return FReply::Unhandled();
}


#undef LOCTEXT_NAMESPACE
