// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityPrefabToolkit.h"

#include "AssetEditorModeManager.h"
#include "Columns/VerseAccessSpecifierColumns.h"
#include "EditorViewportCommands.h"
#include "EditorViewportTabContent.h"
#include "Toolkits/AssetEditorToolkitMenuContext.h"
#include "ToolMenus.h"
#include "EntityPrefabEditorContextMenu.h"
#include "EntityPrefabEditorMenuContext.h"
#include "EntityPrefabEditorViewportClient.h"
#include "EntityPrefabEditorSettings.h"
#include "EntityPrefabThumbnailRenderer.h"
#include "EntityPrefabViewportTabContent.h"
#include "PrefabEditorViewportPrivateColumns.h"
#include "PrefabEditorViewportPurpose.h"
#include "PrefabEditorViewportCapabilityColumns.h"
#include "PrefabEditorViewportLocalCapabilityColumns.h"
#include "Widgets/Docking/SDockTab.h"
#include "Modules/ModuleManager.h"
#include "Entity.h"
#include "EntityDetails.h"
#include "EntityProxyActor.h"
#include "EntityDetailsFilter.h"
#include "EntityElementPrefabEditorSelectionCustomization.h"
#include "ComponentElementPrefabEditorSelectionCustomization.h"
#include "EntityProxyActorElementSelectionCustomization.h"
#include "EntityTypedElementSupport.h"
#include "Framework/Commands/GenericCommands.h"
#include "LevelEditor.h"
#include "LevelEntity.h"
#include "SceneGraphEditorUIUtil.h"
#include "SceneGraphEditorUtil.h"
#include "AccessSpecifier/VerseAccessPreview.h"
#include "AccessSpecifier/VerseAccessUtil.h"
#include "SceneGraphUtil.h"
#include "SSubobjectBlueprintEditor.h"
#include "TedsEditorCompatibility/Public/Factories/TedsEditorHierarchyFactory.h"
#include "TedsFilter.h"
#include "TedsRowFilterNode.h"
#include "TedsTableViewerColumn.h"
#include "TedsTableViewerUtils.h"
#include "Algo/AllOf.h"
#include "Algo/RemoveIf.h"
#include "DataStorage/Scope/EditorDataScope.h"
#include "DataStorage/Scope/EditorDataScopeColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "VerseFields/VerseFieldsAPI.h"
#include "SimulationEntity.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Elements/Framework/TypedElementCommonActions.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Columns/TypedElementHandleColumn.h"
#include "TransformEntityComponent.h"
#include "Widgets/Composite/STedsCompositeHierarchyViewer.h"
#include "AdvancedPreviewSceneModule.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Tools/DefaultEdMode.h"
#include "Tools/EdModeInteractiveToolsContext.h"
#include "Engine/Blueprint.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/SInvalidationPanel.h"
#include "Widgets/SOverlay.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Text/STextBlock.h"
#include "Containers/Set.h"
#include "Containers/VersePath.h"
#include "EntityPrefab.h"
#include "Widgets/SEntityPrefabClassSettings.h"
#include "Widgets/VerseAccessPreviewWidgets.h"

DEFINE_LOG_CATEGORY_STATIC(LogEntityPrefabToolkit, Log, All);

#define LOCTEXT_NAMESPACE "EntityPrefabToolkit"

const FName FEntityPrefabToolkit::OutlinerTabID(TEXT("EntityPrefabToolkit_Outliner"));
const FName FEntityPrefabToolkit::PreviewSettingsTabID(TEXT("EntityPrefabToolkit_PreviewSettings"));
const FName FEntityPrefabToolkit::ClassSettingsTabID(TEXT("EntityPrefabToolkit_ClassSettings"));
const FName FEntityPrefabToolkit::PreviewAccessTabID(TEXT("EntityPrefabToolkit_PreviewAccess"));

namespace EntityPrefabToolkitLocals
{
	TAutoConsoleVariable<bool> CVarDisconnectLevelEditorHooksInPrefabEditor(
		TEXT("EntityEditor.DisconnectLevelEditorHooks"),
		true,
		TEXT("Disconnects the legacy level editor hooks in the prefab editor.  It appears these shouldn't exist. CVar to enable back just in case"));

	class FTedsEditorModeManager : public FAssetEditorModeManager
	{
	public:
		FTedsEditorModeManager(FName SelectionSetName)
		{
			SelectionSet = NewObject<UTypedElementSelectionSet>(GetTransientPackage(), NAME_None, RF_Transactional);
			SelectionSet->SetNameForTedsIntegration(SelectionSetName);

			SelectionSet->RegisterInterfaceCustomizationByTypeName(
				NAME_Actor,
				MakeUnique<FEntityProxyActorElementSelectionCustomization>());

			SelectionSet->RegisterInterfaceCustomizationByTypeName(
				UE::EntityTypedElementSupport::NAME_Entity, 
				MakeUnique<FEntityElementPrefabEditorSelectionCustomization>(SelectionSetName));

			// Register selection customization for both verse::components and UComponents
			SelectionSet->RegisterInterfaceCustomizationByTypeName(
				NAME_Components,
				MakeUnique<FComponentElementPrefabEditorSelectionCustomization>());

			SelectionSet->RegisterInterfaceCustomizationByTypeName(
				UE::EntityTypedElementSupport::NAME_Component,
				MakeUnique<FComponentElementPrefabEditorSelectionCustomization>());

		}

		void AddReferencedObjects(FReferenceCollector& Collector) override
		{
			FAssetEditorModeManager::AddReferencedObjects(Collector);

			Collector.AddReferencedObject(SelectionSet);
		}

		UTypedElementSelectionSet* GetEditorSelectionSet() const override
		{
			return SelectionSet.Get();
		}

	private:
		TObjectPtr<UTypedElementSelectionSet> SelectionSet;
	};
}

//----------------------------------------------------------------------//
// FEntityPrefabToolkit
//----------------------------------------------------------------------//
FEntityPrefabToolkit::FEntityPrefabToolkit(UAssetEditor* InOwningAssetEditor, const FName& InWidgetsPurposeNamespace)
	: FBaseAssetToolkit(InOwningAssetEditor)
	, SelectionSetName(FString::Printf(TEXT("EntityPrefabEditor%p"), this))
{
	FPreviewScene::ConstructionValues PreviewSceneArgs;
	PreviewSceneArgs.AllowLumenPrimitiveTrackingInPreviewWorld(true);
	AdvancedPreviewScene = MakeShared<FAdvancedPreviewScene>(PreviewSceneArgs);

	// Apply small Z offset to not hide the grid
	constexpr float DefaultFloorOffset = 1.0f;
	AdvancedPreviewScene->SetFloorOffset(DefaultFloorOffset);

	// The default asset editor sky sphere currently writes to depth buffer in a scene capture, and is too close
	//  to be rejected in a depth-buffer-based placement fallback. We'll just make it not participate in scene captures.
	//  If we someday find a case where we do want it to participate (seems unlikely), we'll need to plumb its ID
	//  into the placement system for ignoring in the fallback.
	AdvancedPreviewScene->SetSkyHiddenInSceneCapture(true);

	DataStorage = UE::Editor::DataStorage::GetMutableDataStorageFeature<UE::Editor::DataStorage::ICoreProvider>(UE::Editor::DataStorage::StorageFeatureName);

	// Create scope row for Editor Scope Tree, parented to the current context
	if (DataStorage)
	{
		using namespace UE::Editor::DataStorage::Scope;
		PrefabEditorScopeRow = DataStorage->AddScopeRow(TEXT("Prefab Editor"));
		DataStorage->SetParentScope(PrefabEditorScopeRow, GetCurrentScope());

		FPrefabEditorWidgetsPurposeScopeInfo ScopeInfo;
		ScopeInfo.PurposeNamespace = InWidgetsPurposeNamespace == NAME_None ? UE::EntityPrefabEditor::ViewportPurposeNamespace : InWidgetsPurposeNamespace;
		DataStorage->SetScopeData<FPrefabEditorWidgetsPurposeScopeInfo>(PrefabEditorScopeRow, MoveTemp(ScopeInfo));
	}

	// Setup our default layout
	StandaloneDefaultLayout = FTabManager::NewLayout(FName("EntityPrefabEditorLayout_v2"))
		->AddArea
		(
			FTabManager::NewPrimaryArea()
			->SetOrientation(Orient_Vertical)
			->Split
			(
				FTabManager::NewSplitter()
				->SetOrientation(Orient_Horizontal)
				->Split
				(
					// Beside the viewport, so the outliner and details stay in view while the preview settings change.
					FTabManager::NewStack()
					->SetSizeCoefficient(0.2f)
					->AddTab(PreviewAccessTabID, ETabState::ClosedTab)
				)
				->Split
				(
					FTabManager::NewStack()
					->SetSizeCoefficient(0.7f)
					->AddTab(FBaseAssetToolkit::ViewportTabID, ETabState::OpenedTab)
					->SetHideTabWell(true)
				)
				->Split
				(
					FTabManager::NewSplitter()
					->SetOrientation(Orient_Vertical)
					->SetSizeCoefficient(0.3f)
					->Split
					(
						FTabManager::NewStack()
						->SetSizeCoefficient(0.4f)
						->AddTab(OutlinerTabID, ETabState::OpenedTab)
						->AddTab(ClassSettingsTabID, ETabState::OpenedTab)
						->SetForegroundTab(OutlinerTabID)
					)
					->Split
					(
						FTabManager::NewStack()
						->SetSizeCoefficient(0.6f)
						->AddTab(DetailsTabID, ETabState::OpenedTab)
						->SetForegroundTab(DetailsTabID)
					)
				)
			)
		);
}

FEntityPrefabToolkit::~FEntityPrefabToolkit()
{
	// Clean up the scope rows. OnTabClosed isn't guaranteed to fire when the whole editor closes, so
	// make sure the details panel scope is removed here
	if (DataStorage)
	{
		if (DataStorage->IsRowAvailable(DetailsPanelScopeRow))
		{
			DataStorage->RemoveScopeRow(DetailsPanelScopeRow);
			DetailsPanelScopeRow = UE::Editor::DataStorage::InvalidRowHandle;
		}
		if (DataStorage->IsRowAvailable(PrefabEditorScopeRow))
		{
			DataStorage->RemoveScopeRow(PrefabEditorScopeRow);
			PrefabEditorScopeRow = UE::Editor::DataStorage::InvalidRowHandle;
		}
	}

	if (EntityPrefabToolkitLocals::CVarDisconnectLevelEditorHooksInPrefabEditor->GetBool() == false)
	{
		if (FLevelEditorModule* LevelEditor = FModuleManager::GetModulePtr<FLevelEditorModule>(TEXT("LevelEditor")))
		{
			LevelEditor->OnComponentsEdited().RemoveAll(this);
		}
	}
	if (OnActorSpawnedHandle.IsValid() && AdvancedPreviewScene && AdvancedPreviewScene->GetWorld())
	{
		AdvancedPreviewScene->GetWorld()->RemoveOnActorSpawnedHandler(OnActorSpawnedHandle);
		AdvancedPreviewScene->GetWorld()->RemoveOnActorDestroyedHandler(OnActorDestroyedHandle);
	}
	
	UE::SceneGraph::OnEntityProxyActorsToggled().RemoveAll(this);

	ClearSelection(); // Make sure we deselect all entities belonging to us in TEDS
	EditorModeManager->GetEditorSelectionSet()->OnChanged().RemoveAll(this);
	EditorModeManager->GetEditorSelectionSet()->OnPreChange().RemoveAll(this);

	ShutdownQueries();

	// Explicit teardown for the preview-world LevelEntity and SimulationEntity
	// actor rows so subsequent prefab opens do not relink to stale rows. 
	if (UE::EntityEditor::VerseFields::IsEnabled()
		&& AdvancedPreviewScene && AdvancedPreviewScene->GetWorld())
	{
		using namespace UE::Editor::DataStorage;
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (Storage)
		{
			if (ICompatibilityProvider* Compat = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName))
			{
				UWorld* PreviewWorld = AdvancedPreviewScene->GetWorld();

				// Helper: destroy all Field rows owned by a given entity row, then
				// remove the entity's own compat row.
				auto DestroyFieldsAndRemoveEntity = [Storage, Compat](RowHandle EntityRow, auto* EntityActor)
				{
					UE::EntityEditor::VerseFields::RemoveFieldRowsOwnedBy(*Storage, EntityRow);
					Compat->RemoveCompatibleObjectExplicit(EntityActor);
				};

				if (ULevel* PersistentLevel = PreviewWorld->PersistentLevel)
				{
					if (ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(PersistentLevel))
					{
						const RowHandle EntityRow = Compat->FindRowWithCompatibleObject(LevelEntityActor);
						DestroyFieldsAndRemoveEntity(EntityRow, LevelEntityActor);
					}
				}
				if (ASimulationEntity* SimEntityActor = ASimulationEntity::GetSimulationEntityActor(PreviewWorld))
				{
					const RowHandle EntityRow = Compat->FindRowWithCompatibleObject(SimEntityActor);
					DestroyFieldsAndRemoveEntity(EntityRow, SimEntityActor);
				}
			}
		}
	}
}


void FEntityPrefabToolkit::OnEntityProxyActorsToggled()
{
	ClearSelection();
}

void FEntityPrefabToolkit::SetEditingScopeRootRow(UE::Editor::DataStorage::RowHandle NewRootRow)
{
	using namespace UE::Editor::DataStorage;

	if (!DataStorage || !DataStorage->IsRowAvailable(PrefabEditorScopeRow))
	{
		return;
	}

	if (!DataStorage->IsRowAvailable(NewRootRow))
	{
		NewRootRow = InvalidRowHandle;
	}

	const FEditingVerseScopeStack* Existing = DataStorage->GetScopeData<FEditingVerseScopeStack>(PrefabEditorScopeRow);
	if (!ensureMsgf(Existing && !Existing->Stack.IsEmpty(),
		TEXT("No editing scope stack published on the prefab editor's own scope row; the root row cannot be updated.")))
	{
		return;
	}

	if (Existing->Stack[0].RootRow == NewRootRow)
	{
		return;
	}

	FEditingVerseScopeStack ScopeStack = *Existing;
	ScopeStack.Stack[0].RootRow = NewRootRow;
	DataStorage->SetScopeData<FEditingVerseScopeStack>(PrefabEditorScopeRow, MoveTemp(ScopeStack));

	// The verse access walk stops at RootRow, so re-filter against the new one
	bVerseAccessNeedsRefresh = true;
}

FToolMenuContext FEntityPrefabToolkit::MakeContextMenuContext(TSharedPtr<UEntityPrefabEditorMenuContext::FViewportClickInformation> ClickInfo)
{
	const TSharedRef<FEntityPrefabToolkit> ThisToolkit = StaticCastSharedRef<FEntityPrefabToolkit>(AsShared());

	UEntityPrefabEditorMenuContext* PrefabMenuContext = NewObject<UEntityPrefabEditorMenuContext>();
	PrefabMenuContext->Toolkit = ThisToolkit;
	PrefabMenuContext->ClickInfo = MoveTemp(ClickInfo);
	PrefabMenuContext->bIsEditingEnabled = IsEditingEnabled();
	PrefabMenuContext->SelectedEntities = QuerySelectedEntities();
	PrefabMenuContext->SelectedComponents = QuerySelectedComponents();
	PrefabMenuContext->bHasRemovedEntitiesSelected = !QuerySelectedRemovedEntities().IsEmpty();
	PrefabMenuContext->bHasRemovedComponentsSelected = !QuerySelectedRemovedComponents().IsEmpty();

	FToolMenuContext MenuContext(GetToolkitCommands(), TSharedPtr<FExtender>(), PrefabMenuContext);

	// Modules that can't depend on EntityPrefabEditor read the toolkit and its open method from this
	UAssetEditorToolkitMenuContext* ToolkitMenuContext = NewObject<UAssetEditorToolkitMenuContext>();
	ToolkitMenuContext->Toolkit = ThisToolkit;
	MenuContext.AddObject(ToolkitMenuContext);
	InitToolMenuContext(MenuContext);

	return MenuContext;
}

void FEntityPrefabToolkit::AddReferencedObjects(FReferenceCollector& Collector)
{
	// References to entity are replaced during verse recompile
	// Collect these references for automagic replacement
	
	for (TWeakObjectPtr<verse::entity>& SelectedObjectWeak : PreviousFrameSelection)
	{
		Collector.AddReferencedObject(SelectedObjectWeak);
	}

	Collector.AddReferencedObject(RootEntity);
}

FString FEntityPrefabToolkit::GetReferencerName() const
{
	return TEXT("FEntityPrefabToolkit");
}

TSharedRef<SWidget> FEntityPrefabToolkit::MakeAccessPreviewBanner()
{
	const TWeakPtr<FEntityPrefabToolkit> WeakToolkit = StaticCastSharedRef<FEntityPrefabToolkit>(AsShared());
	return SNew(SVerseAccessPreviewBanner)
		// Tick already reads the preview, so the banner reuses it instead of looking it up each frame
		.AccessPreview_Lambda([WeakToolkit]() -> FVerseAccessPreviewColumn
		{
			const TSharedPtr<FEntityPrefabToolkit> Toolkit = WeakToolkit.Pin();
			return Toolkit ? Toolkit->LastAccessPreview : FVerseAccessPreviewColumn();
		})
		.OnOpenSettings_Lambda([WeakToolkit]() -> void
		{
			if (const TSharedPtr<FEntityPrefabToolkit> Toolkit = WeakToolkit.Pin())
			{
				Toolkit->GetTabManager()->TryInvokeTab(PreviewAccessTabID);
			}
		});
}

void FEntityPrefabToolkit::RegisterToolsMenu()
{
	// Every prefab editor shares this menu, so the toolkit is looked up from the menu context each time it opens.
	UToolMenu* ToolsMenu = UToolMenus::Get()->ExtendMenu("AssetEditor.EntityPrefabToolkit.MainMenu.Tools");
	ToolsMenu->AddDynamicSection("PreviewAccess", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu) -> void
	{
		const UAssetEditorToolkitMenuContext* ToolkitContext = InMenu->FindContext<UAssetEditorToolkitMenuContext>();
		if (!ToolkitContext)
		{
			return;
		}

		const TSharedPtr<FEntityPrefabToolkit> Toolkit = StaticCastSharedPtr<FEntityPrefabToolkit>(ToolkitContext->Toolkit.Pin());
		// Read-only prefabs are cooked or published, so they have nothing to preview
		if (!Toolkit || !Toolkit->DataStorage || !Toolkit->IsEditingEnabled()
			|| !UE::EntityEditor::AccessSpecifier::IsAccessPreviewAvailable(*Toolkit->DataStorage, Toolkit->PrefabEditorScopeRow))
		{
			return;
		}

		FToolMenuSection& Section =
			InMenu->AddSection("Access", LOCTEXT("AccessSection", "Access"), FToolMenuInsert(NAME_None, EToolMenuInsertType::First));
		const TWeakPtr<FEntityPrefabToolkit> WeakToolkit = Toolkit;
		Section.AddMenuEntry(
			"PreviewAccessSpecifiers",
			LOCTEXT("PreviewAccessSpecifiers", "Preview Access Specifiers"),
			LOCTEXT("PreviewAccessSpecifiers_ToolTip", "See content as it is seen from another Verse path, without changing what you are editing."),
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Visible"),
			FUIAction(FExecuteAction::CreateLambda([WeakToolkit]() -> void
			{
				if (const TSharedPtr<FEntityPrefabToolkit> PinnedToolkit = WeakToolkit.Pin())
				{
					PinnedToolkit->GetTabManager()->TryInvokeTab(PreviewAccessTabID);
				}
			})));
	}));
}

EAssetOpenMethod FEntityPrefabToolkit::GetOpenMethod() const
{
	// Force View when the package itself is cooked-for-editor, or when there's no live UEntityPrefab left at all
	// (cooking strips the source UEntityPrefab, leaving a bare UBlueprintGeneratedClass)
	if (HasEditingObject())
	{
		const UObject* EditingObject = GetEditingObject();
		const UPackage* Package = EditingObject->GetPackage();
		if ((Package && Package->bIsCookedForEditor) || !Cast<UEntityPrefab>(EditingObject))
		{
			return EAssetOpenMethod::View;
		}
	}

	return FBaseAssetToolkit::GetOpenMethod();
}

void FEntityPrefabToolkit::PostInitAssetEditor()
{
	EditorModeManager->SetDefaultMode(FAssetEdModes::EM_AssetDefault);

	// Set up our prefab to be edited.
	// TODO: This setup might be better to do somewhere in the asset editor class instead.
	{
		UClass* PrefabGeneratedClass = GetPrefabGeneratedClass();
		checkf(PrefabGeneratedClass, TEXT("Expecting a valid entity prefab"));

		// TODO: Revisit this. Currently, the entity we place into the world is the CDO itself, which seems
		// a bit suspect, though it probably comes with some advantages.
		RootEntity = CastChecked<verse::entity>(PrefabGeneratedClass->GetDefaultObject());

		UWorld* World = AdvancedPreviewScene->GetWorld();
		checkf(World, TEXT("The preview scene and the world should be set up on toolkit construction."));
		TNotNull<ALevelEntity*> LevelEntity = ALevelEntity::GetOrCreateLevelEntityActor(World->PersistentLevel);

		// The prefab editor world is purely temporary, so we don't want to save it or its transactions:
		ForEachObjectWithOuter(World, [](UObject* Object)
		{
			if (Object)
			{
				Object->SetFlags(RF_Transient);
				if (!Object->IsA<AActor>()) // Actors are expected to be transactional by the engine.
				{
					Object->ClearFlags(RF_Transactional);
				}
			}
		});
		
		LevelEntity->AddEntity(RootEntity.Get());

		if (UE::SceneGraph::AreEntityProxyActorsEnabled())
		{
			RootProxyActor = LevelEntity->GetEntityProxyFromEntity(RootEntity.Get());
		}

		if (TabManager && TabManager->FindExistingLiveTab(FBaseAssetToolkit::ViewportTabID))
		{
			FocusOnSelection();
		}

		// The viewports were created before the root entity existed, so they only learn about it here. Panes created after
		// this point pick the columns up in ConfigureViewportWidgetRow instead.
		ForEachViewportWidgetRow([this](UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle WidgetRow)
		{
			AddRootEntityColumnsToViewportWidgetRow(WidgetRow);
			return true;
		});

		// Initialize the viewport interactions for every viewport that supports it (i.e has FViewportInteractionSetupColumn)
		ForEachViewportWidgetRow([](UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle WidgetRow)
		{
			const FViewportInteractionSetupColumn* InteractionColumn = Storage.GetColumn<FViewportInteractionSetupColumn>(WidgetRow);
			if (!InteractionColumn)
			{
				return true;
			}

			if (const TSharedPtr<FSimpleDelegate> OnInitializeInteraction = InteractionColumn->OnInitializeInteraction)
			{
				OnInitializeInteraction->ExecuteIfBound();
			}
			return true;
		});
	}

	// The Hierarchy Viewer was constructed in CreateWidgets() before the editing object is setup so resync its read-only state now that it's reliable
	if (DataStorage && ensure(HierarchyViewer))
	{
		HierarchyViewer->SetReadOnly(!IsEditingEnabled());
	}

	// Register the prefab editor specific common action handling
	class FPrefabEditorCommonActionsCustomization : public FTypedElementCommonActionsCustomization
	{
	public:
		FPrefabEditorCommonActionsCustomization(FEntityPrefabToolkit* InToolkit)
			: Toolkit(InToolkit)
		{
		}

		//~ See UTypedElementCommonActions for API docs
		virtual bool CanDuplicateElements(ITypedElementWorldInterface* InWorldInterface, TArrayView<const FTypedElementHandle> InElementHandles) const override
		{
			return Toolkit->CanDuplicateSelectedEntities();
		}

	private:
		FEntityPrefabToolkit* Toolkit;
	};
	TSharedPtr<IToolkitHost> PinnedToolkitHost = ToolkitHost.Pin();
	TUniquePtr<FPrefabEditorCommonActionsCustomization> PrefabEditorCustomization = MakeUnique<FPrefabEditorCommonActionsCustomization>(this);
	PinnedToolkitHost->GetCommonActions()->SetDefaultInterfaceCustomization(MoveTemp(PrefabEditorCustomization));

	// Populate the editing verse scope on the scope row
	bool bMissingProjectScope = false;
	if (DataStorage && DataStorage->IsRowAvailable(PrefabEditorScopeRow))
	{
		using namespace UE::Editor::DataStorage;
		using namespace UE::Editor::DataStorage::Scope;

		// Publish this session's scope stack with the prefab being edited
		FEditingVerseScopeEntry PrefabEntry;
		if (const UClass* PrefabGeneratedClass = GetPrefabGeneratedClass())
		{
			PrefabEntry.VersePath = PrefabGeneratedClass->GetVersePath().ToString();
		}

		// A view only prefab is scoped to the project that opened it, so Internal and Private members are hidden like in a Verse digest.
		if (!IsEditingEnabled())
		{
			const FEditingVerseScopeStack* ProjectStack = DataStorage->GetScopeData<FEditingVerseScopeStack>(DataStorage->GetRootScope());
			// Without a project path the access checks can't hide anything and would show every Internal and Private member, so the editor is closed at the end of setup
			bMissingProjectScope = ProjectStack == nullptr || ProjectStack->Stack.IsEmpty() || ProjectStack->Stack[0].VersePath.IsEmpty();
			PrefabEntry.VersePath = bMissingProjectScope ? FString() : ProjectStack->Stack[0].VersePath;
		}
		if (const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName))
		{
			const RowHandle RootEntityRow = Compatibility->FindRowWithCompatibleObject(RootEntity);
			if (DataStorage->IsRowAvailable(RootEntityRow))
			{
				PrefabEntry.RootRow = RootEntityRow;
			}
		}
		FEditingVerseScopeStack ScopeStack;
		ScopeStack.Stack.Add(MoveTemp(PrefabEntry));
		DataStorage->SetScopeData<FEditingVerseScopeStack>(PrefabEditorScopeRow, MoveTemp(ScopeStack));
		DataStorage->SetScopeData<FEditorModeToolsScope>(PrefabEditorScopeRow, FEditorModeToolsScope{ .ModeTools = GetEditorModeManager().AsWeak()});

		// VerseAccessNode's first filter pass can run before the scope is published, leaving rows unfiltered; re-evaluate now that it exists
		if (VerseAccessNode)
		{
			VerseAccessNode->ForceRefresh();
		}
	}

	if(UE::Editor::DataStorage::AreEditorDataStorageFeaturesEnabled())
	{
		// The cell widget tag SetupQueries uses depends on the identifier
		HierarchyViewer->SetTableViewerIdentifier(RootEntity->GetFName());
		SetupQueries();
		SelectEntity(nullptr);
	}
	else
	{
		EditorModeManager->GetEditorSelectionSet()->OnChanged().AddSP(this, &FEntityPrefabToolkit::OnEditorModeManagerSelectionChanged);
		EditorModeManager->GetEditorSelectionSet()->OnPreChange().AddSP(this, &FEntityPrefabToolkit::PreEditorModeManagerSelectionChanged);
		OnEditorModeManagerSelectionChanged(EditorModeManager->GetEditorSelectionSet());
	}

	UE::SceneGraph::OnEntityProxyActorsToggled().AddSP(this, &FEntityPrefabToolkit::OnEntityProxyActorsToggled);

	FEntityPrefabEditorContextMenu::RegisterMenuIfNeeded();

	// A viewport that has its own commands folds them into the toolkit's list so that its shortcuts work from anywhere in
	// the editor. Viewports without a command list simply do not contribute any.
	ForEachViewportWidgetRow([this](UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle WidgetRow)
	{
		if (const FViewportCommandListColumn* CommandListColumn = Storage.GetColumn<FViewportCommandListColumn>(WidgetRow))
		{
			if (const TSharedPtr<FUICommandList> ViewportCommands = CommandListColumn->CommandList)
			{
				ToolkitCommands->Append(ViewportCommands.ToSharedRef());
			}
		}
		return true;
	});

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Delete,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::DeleteSelection),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanDeleteSelection));

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Copy,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CopySelectedEntities),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanCopySelectedEntities));

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Cut,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CutSelectedEntities),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanCutSelectedEntities));

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Paste,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::PasteSelectedEntities),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanPasteCopiedEntities));

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Duplicate,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::DuplicateSelectedEntities),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanDuplicateSelectedEntities));

	ToolkitCommands->MapAction(
		FEditorViewportCommands::Get().FocusViewportToSelection,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::FocusOnSelection));

	ToolkitCommands->MapAction(
		FGenericCommands::Get().Rename,
		FExecuteAction::CreateSP(this, &FEntityPrefabToolkit::RenameSelectedEntities),
		FCanExecuteAction::CreateSP(this, &FEntityPrefabToolkit::CanRenameSelectedEntities));

	// Start with the root entity selected so that we have things in the subobject tree viewer right away
	SelectEntity(GetRootEntity());

	// Closing is delayed until setup is done so the toolkit shuts down fully built
	if (bMissingProjectScope)
	{
		UE_LOGF(LogEntityPrefabToolkit, Error, "Root scope has no project Verse path; closing the read-only prefab view.");
		CloseWindow(EAssetEditorCloseReason::AssetUnloadingOrInvalid);
	}
}

void FEntityPrefabToolkit::CreateAddEntitySubmenu(UToolMenu* InMenu, verse::entity* OwningEntity)
{
	UE::SceneGraphEditorUIUtil::FillAddEntityMenu(InMenu, OwningEntity);
}

class FEntityDetailsPrefabSubobjectEditorUICustomization : public UE::EntityDetails::FEntityDetailsSCSEditorUICustomization
{
public:
	FEntityDetailsPrefabSubobjectEditorUICustomization();
	virtual bool HideAddComponentButton(TArrayView<UObject*> Context) const override;
	virtual bool HideBlueprintButtons(TArrayView<UObject*> Context) const override;
};

FEntityDetailsPrefabSubobjectEditorUICustomization::FEntityDetailsPrefabSubobjectEditorUICustomization() = default;

bool FEntityDetailsPrefabSubobjectEditorUICustomization::HideAddComponentButton(TArrayView<UObject*> Context) const
{
	// Unlike the level editor, the prefab editor can never show anything except entities and can have no selection
	// The FEntityDetailsSCSEditorUICustomization will return false if there is no selected entity which would cause
	// the button to be visible if the Context Objects array is either empty or does not have entity related objects
	// Force it to be hidden always here
	return true;
}

bool FEntityDetailsPrefabSubobjectEditorUICustomization::HideBlueprintButtons(TArrayView<UObject*> Context) const
{
	// Unlike the level editor, the prefab editor can never show anything except entities and can have no selection
	// The FEntityDetailsSCSEditorUICustomization will return false if there is no selected entity which would cause
	// the button to be visible if the Context Objects array is either empty or does not have entity related objects
	// Force it to be hidden always here
	return true;
}

void FEntityPrefabToolkit::CreateWidgets()
{
	// Push the prefab editor context so child widgets (e.g. SSubobjectBlueprintEditor)
	// see it as their parent via GetCurrentScope() during construction.
	UE::Editor::DataStorage::Scope::FPushScopeGuard PushScopeGuard(PrefabEditorScopeRow);

	FBaseAssetToolkit::CreateWidgets();

	if (TSharedPtr<FEntityPrefabViewportTabContent> PrefabViewportTabContent = StaticCastSharedPtr<FEntityPrefabViewportTabContent>(ViewportTabContent))
	{
		PrefabViewportTabContent->SetConfigureWidgetRowDelegate(
			FConfigurePrefabViewportWidgetRow::CreateSP(this, &FEntityPrefabToolkit::ConfigureViewportWidgetRow));
	}

	DetailsView->SetIsPropertyEditingEnabledDelegate(FIsPropertyEditingEnabled::CreateSP(this, &FEntityPrefabToolkit::IsEditingEnabled));

	// The right column holds the override widget
	DetailsView->SetRightColumnMinWidth(44);

	SAssignNew(SubobjectEditor, SSubobjectBlueprintEditor)
		.ObjectContext(this, &FEntityPrefabToolkit::GetSubobjectEditorContextObject)
		.OnSelectionUpdated(this, &FEntityPrefabToolkit::OnSubobjectEditorSelectionChanged)
		.AllowEditing(this, &FEntityPrefabToolkit::IsEditingEnabled);

	SubobjectEditor->SetSelectionSet(EditorModeManager->GetEditorSelectionSet());
	SubobjectEditor->SetUICustomization(MakeShared<FEntityDetailsPrefabSubobjectEditorUICustomization>());
	DetailsView->SetObjectFilter(MakeShared<FEntityDetailsViewObjectFilter>(FEntityDetailsViewObjectFilter::EComponentRedirection::OwnerActor));

	TSharedPtr<FEntityDetailsViewObjectFilter> ObjectFilter = MakeShared<FEntityDetailsViewObjectFilter>(
		FEntityDetailsViewObjectFilter::EComponentRedirection::OwnerActor);
	DetailsView->SetObjectFilter(ObjectFilter);

	// We would like to update the gizmo position as transforms are edited in the detail panel. The solution here
	//  is not perfect because it doesn't update as transform entries are scrubbed, only once the scrubbing ends.
	//  However this seems nicer/simpler than other approaches, which would likely be either to listen to PostEditChange
	//  events on selected objects (which would require changing what we're listening to as selection changes) or
	//  querying TEDS for selection every time we get the pivot via FEntityPrefabEditorViewportClient::GetWidgetLocation().
	//  For reference, blueprint editor holds cached selection and uses it in FSCSEditorViewportClient::GetWidgetLocation,
	//  and level editor gets an update from GUnrealEd->UpdatePivotLocationForSelection() being called in detail customization.
	DetailsView->OnFinishedChangingProperties().AddSPLambda(this, [this](const FPropertyChangedEvent&) 
	{ 
		UpdateGizmoPivotLocation(QuerySelectedEntities(), QuerySelectedComponents());
	});

	// For now, the display manager gets created in the filter and has to be retrieved from there
	TSharedPtr<FEntityDetailsDisplayManager> DisplayManager = StaticCastSharedPtr<FEntityDetailsDisplayManager>(ObjectFilter->GetDisplayManager());
	DisplayManager->OnComponentListModified.AddSPLambda(this, [this](FEntityDetailsDisplayManager*) 
	{
		ForEachViewportWidgetRow([](UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle WidgetRow)
			{
				const FViewportInvalidationColumn* InvalidationColumn = Storage.GetColumn<FViewportInvalidationColumn>(WidgetRow);
				if (InvalidationColumn && InvalidationColumn->OnInvalidate)
				{
					InvalidationColumn->OnInvalidate->Broadcast();
				}
				return true;
			});
	});

	if (EntityPrefabToolkitLocals::CVarDisconnectLevelEditorHooksInPrefabEditor->GetBool() == false)
	{
		FLevelEditorModule& LevelEditor = FModuleManager::LoadModuleChecked<FLevelEditorModule>(TEXT("LevelEditor"));
		LevelEditor.OnComponentsEdited().AddRaw(this, &FEntityPrefabToolkit::OnComponentsEdited);
	}
	
	if (DataStorage)
	{
		CreateHierarchyViewer();
	}
}

void FEntityPrefabToolkit::CreateEditorModeManager()
{
	EditorModeManager = MakeShared<EntityPrefabToolkitLocals::FTedsEditorModeManager>(GetTEDSSelectionSetName());

	// Set our advanced preview scene in the EditorModeManager
	StaticCastSharedPtr<FAssetEditorModeManager>(EditorModeManager)->SetPreviewScene(AdvancedPreviewScene.Get());

	// Hook up the ITF gizmos and viewport interactions
	EditorModeManager->SetSupportsViewportITF(true);
	if (UModeManagerInteractiveToolsContext* ToolsContext = EditorModeManager->GetInteractiveToolsContext())
	{
		ToolsContext->SetViewportInteractionsEnabled(true);
	}
}

void FEntityPrefabToolkit::RegisterTabSpawners(const TSharedRef<FTabManager>& InTabManager)
{
	FBaseAssetToolkit::RegisterTabSpawners(InTabManager);

	// Both the Subobject Editor/DetailsPanel and the Outliner build their own view-mode logic to allow
	// selection and panel navigation that the default View mode would otherwise restrict
	if (const TSharedPtr<FTabSpawnerEntry> DetailsSpawner = InTabManager->FindTabSpawnerFor(DetailsTabID))
	{
		DetailsSpawner->SetReadOnlyBehavior(ETabReadOnlyBehavior::Custom);
	}

	// Custom keeps the viewport navigable and selectable in View Only mode, the viewport client disables the gizmo/drag-drop edit paths
	if (const TSharedPtr<FTabSpawnerEntry> ViewportSpawner = InTabManager->FindTabSpawnerFor(FBaseAssetToolkit::ViewportTabID))
	{
		ViewportSpawner->SetReadOnlyBehavior(ETabReadOnlyBehavior::Custom);
	}

	InTabManager->RegisterTabSpawner(OutlinerTabID, FOnSpawnTab::CreateSP(this, &FEntityPrefabToolkit::SpawnTab_Outliner))
		.SetDisplayName(LOCTEXT("Outliner", "Outliner"))
		.SetGroup(AssetEditorTabsCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Outliner"))
		.SetReadOnlyBehavior(ETabReadOnlyBehavior::Custom);

	InTabManager->RegisterTabSpawner(PreviewSettingsTabID, FOnSpawnTab::CreateSP(this, &FEntityPrefabToolkit::SpawnTab_PreviewSceneSettings))
		.SetDisplayName(LOCTEXT("PreviewSceneTab", "Preview Scene Settings"))
		.SetGroup(AssetEditorTabsCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "LevelEditor.Tabs.Details"))
		.SetReadOnlyBehavior(ETabReadOnlyBehavior::Disabled);

	InTabManager->RegisterTabSpawner(ClassSettingsTabID, FOnSpawnTab::CreateSP(this, &FEntityPrefabToolkit::SpawnTab_ClassSettings))
		.SetDisplayName(LOCTEXT("ClassSettingsTab", "Class Settings"))
		.SetGroup(AssetEditorTabsCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Toolbar.Settings"))
		.SetReadOnlyBehavior(ETabReadOnlyBehavior::Disabled);

	// Opened from the Tools menu or the viewport banner. Read-only prefabs and cooked content has nothing to preview access for.
	InTabManager->RegisterTabSpawner(PreviewAccessTabID, FOnSpawnTab::CreateSP(this, &FEntityPrefabToolkit::SpawnTab_PreviewAccess))
		.SetDisplayName(LOCTEXT("PreviewAccessTab", "Preview Access"))
		.SetGroup(AssetEditorTabsCategory.ToSharedRef())
		.SetIcon(FSlateIcon(FAppStyle::GetAppStyleSetName(), "Icons.Visible"))
		.SetReadOnlyBehavior(ETabReadOnlyBehavior::Hidden)
		.SetMenuType(ETabSpawnerMenuType::Hidden);
}

void FEntityPrefabToolkit::OnClose()
{
	// Remove the CDO RootEntity from the world to reset it.
	if (TStrongObjectPtr<verse::entity> Entity = RootEntity.Pin())
	{
		verse::entity* Parent = Entity->GetParentNative();
		checkf(Parent != nullptr, TEXT("Expected Entity to still be in the World."));

		if (UE::SceneGraph::AreEntityProxyActorsEnabled())
		{
			TNotNull<ALevelEntity*> LevelEntityActor = ALevelEntity::GetLevelEntityActorChecked(Entity.Get());
			AEntityProxyActor* Proxy = LevelEntityActor->GetEntityProxyFromEntity(Entity.Get());
			checkf(Proxy != nullptr, TEXT("Expected proxy to exist."));

			LevelEntityActor->DestroyEntity(Entity.Get(), Proxy);
		}
		else
		{
			ensureMsgf(UE::SceneGraphAPI::RemoveOwnedEntity(Parent, Entity.Get()), TEXT("Expected Entity to be removed from World."));
		}

		RootEntity.Reset();
		RootProxyActor.Reset();
	}
	
	if (UEntityPrefabEditorSettings* Settings = GetMutableDefault<UEntityPrefabEditorSettings>())
	{
		Settings->SaveConfig();
	}

	// The dtor will release the world which cleans up the rest.
}

void FEntityPrefabToolkit::FindInContentBrowser_Execute()
{
	const TArray<UEntityPrefab*> SelectedPrefabs = QuerySelectedPrefabAssets();
	
	// No prefab selected. Fall back to the base toolkit behavior (browse to the asset being edited)
	if (SelectedPrefabs.IsEmpty())
	{
		FBaseAssetToolkit::FindInContentBrowser_Execute();
		return;
	}

	TArray<UObject*> AssetsToSync(SelectedPrefabs);
	GEditor->SyncBrowserToObjects(AssetsToSync);
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_Viewport(const FSpawnTabArgs& Args)
{
	UE::Editor::DataStorage::Scope::FPushScopeGuard Guard(PrefabEditorScopeRow);
	
	TSharedRef< SDockTab > DockableTab =
		SNew(SDockTab);

	const FString LayoutId = FString("EntityPrefabViewport");
	ViewportTabContent->Initialize(ViewportDelegate, DockableTab, LayoutId);

	// Ensure viewport layout configuration will persist
	DockableTab->SetOnPersistVisualState(
		SDockTab::FOnPersistVisualState::CreateSP(
			ViewportTabContent.ToSharedRef(), &FEditorViewportTabContent::SaveConfig));

	return DockableTab;
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_Details(const FSpawnTabArgs& Args)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::DataStorage::Scope;

	if (DataStorage)
	{
		// Remove any row from a previously spawned Details tab before replacing it
		if (DataStorage->IsRowAvailable(DetailsPanelScopeRow))
		{
			DataStorage->RemoveScopeRow(DetailsPanelScopeRow);
		}
		DetailsPanelScopeRow = DataStorage->AddScopeRow(TEXT("Prefab Editor Details Panel"));
		DataStorage->SetParentScope(DetailsPanelScopeRow, PrefabEditorScopeRow);
	}
	FPushScopeGuard PushScopeGuard(DetailsPanelScopeRow);

	TSharedPtr<SDockTab> DetailsTab = SNew(SDockTab)
		.Label(LOCTEXT("BaseDetailsTitle", "Details"))
		[
			SNew(SOverlay)
			+ SOverlay::Slot()
			[
				SNew(SSplitter)
					.MinimumSlotHeight(80.0f)
					.Orientation(Orient_Vertical)
					.Style(FAppStyle::Get(), "SplitterDark")
					.PhysicalSplitterHandleSize(2.0f)
				+ SSplitter::Slot()
				.SizeRule(SSplitter::ESizeRule::FractionOfParent)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						SNew(SBox)
						.Padding(FMargin(2.0f, 0.0f, 2.0f, 0.0f))
						.Content()
						[
							SubobjectEditor->AsShared()
						]
					]
					+ SOverlay::Slot()
					.HAlign(HAlign_Fill)
					.Padding(2.0f, 48.0f, 2.0f, 2.0f)
					[
						SNew(STextBlock)
							.Text(LOCTEXT("IncompatibleComponentsMessage", "Selected components/entities are not of the same type."))
							.AutoWrapText(true)
							.Justification(ETextJustify::Center)
							.Visibility_Lambda([this]() { return this->IsComponentSelectionValid() ? EVisibility::Collapsed : EVisibility::HitTestInvisible; })
					]
					+ SOverlay::Slot()
					.HAlign(HAlign_Fill)
					.Padding(2.0f, 48.0f, 2.0f, 2.0f)
					[
						SNew(STextBlock)
							.Text(LOCTEXT("NoSelectionMessage", "Select an entity or component in the Prefab Outliner to view its details."))
							.AutoWrapText(true)
							.Justification(ETextJustify::Center)
							.Visibility_Lambda([this]()
							{
								// When the selection is invalid, hide this warning in favor of the Incompatibility message above 
								return IsComponentSelectionValid() && SubobjectEditor->GetRootNodes().IsEmpty() ? EVisibility::HitTestInvisible : EVisibility::Collapsed;
							})
					]
				]
				+ SSplitter::Slot()
				.SizeRule(SSplitter::ESizeRule::FractionOfParent)
				[
					SNew(SOverlay)
					+ SOverlay::Slot()
					[
						DetailsView.ToSharedRef()
					]
					+ SOverlay::Slot()
					.HAlign(HAlign_Fill)
					.Padding(2.0f, 24.0f, 2.0f, 2.0f)
					[
						SNew(STextBlock)
							.Text(LOCTEXT("NoComponentSelectedMessage", "Select the root entity or a component to view its details."))
							.AutoWrapText(true)
							.Justification(ETextJustify::Center)
							.Visibility_Lambda([this]()
							{
								// Show only when an entity is selected in the outliner (root nodes populated) but no component
								// has been selected yet
								if (IsComponentSelectionValid() && !SubobjectEditor->GetRootNodes().IsEmpty() && DetailsView->GetSelectedObjects().IsEmpty())
								{
									return EVisibility::HitTestInvisible;
								}
								return EVisibility::Collapsed;
							})
					]
				]
			]
		];

	// Closing just the Details tab removes its scope row; closing the whole editor cleans scope through the destructor instead.
	DetailsTab->SetOnTabClosed(SDockTab::FOnTabClosedCallback::CreateSPLambda(
		this,
		[this](TSharedRef<SDockTab>)
		{
			if (DataStorage && DataStorage->IsRowAvailable(DetailsPanelScopeRow))
			{
				DataStorage->RemoveScopeRow(DetailsPanelScopeRow);
				DetailsPanelScopeRow = UE::Editor::DataStorage::InvalidRowHandle;
			}
		}));

	return DetailsTab.ToSharedRef();
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_Outliner(const FSpawnTabArgs& Args)
{
	TSharedRef<SDockTab> SpawnedTab = SNew(SDockTab)
		.Label(LOCTEXT("OutlinerTitle", "Outliner"))
		[
#if UE_SLATE_WITH_DYNAMIC_INVALIDATION
			SNew(SInvalidationPanel)
			.UseDynamicInvalidation(true)
			[
#endif
				HierarchyViewer ? HierarchyViewer->AsShared() : SNullWidget::NullWidget
#if UE_SLATE_WITH_DYNAMIC_INVALIDATION
			]
#endif
		];

	return SpawnedTab;
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_PreviewSceneSettings(const FSpawnTabArgs& Args)
{
	check(Args.GetTabId() == PreviewSettingsTabID);

	TSharedRef<SWidget> InWidget = SNullWidget::NullWidget;
	if (AdvancedPreviewScene.IsValid())
	{
		FAdvancedPreviewSceneModule& AdvancedPreviewSceneModule = FModuleManager::LoadModuleChecked<FAdvancedPreviewSceneModule>("AdvancedPreviewScene");
		InWidget = AdvancedPreviewSceneModule.CreateAdvancedPreviewSceneSettingsWidget(AdvancedPreviewScene.ToSharedRef());
	}

	TSharedRef<SDockTab> SpawnedTab = SNew(SDockTab)
		.Label(LOCTEXT("EntityPrefabPreviewScene_TabTitle", "Preview Scene Settings"))
		[
			SNew(SBox)
				[
					InWidget
				]
		];

	return SpawnedTab;
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_ClassSettings(const FSpawnTabArgs& Args)
{
	check(Args.GetTabId() == ClassSettingsTabID);

	return SNew(SDockTab)
		.Label(LOCTEXT("PrefabEditor_ClassSettingsTitle", "Class Settings"))
		[
			SNew(SEntityPrefabClassSettings)
			.Storage(DataStorage)
			.Prefab(Cast<UEntityPrefab>(GetEditingObject()))
			.GeneratedClass(GetPrefabGeneratedClass())
			.bEditingEnabled(IsEditingEnabled())
		];
}

TSharedRef<SDockTab> FEntityPrefabToolkit::SpawnTab_PreviewAccess(const FSpawnTabArgs& Args)
{
	check(Args.GetTabId() == PreviewAccessTabID);

	return SNew(SDockTab)
		.Label(LOCTEXT("PrefabEditor_PreviewAccessTitle", "Preview Access"))
		[
			DataStorage
				? StaticCastSharedRef<SWidget>(SNew(SVerseAccessPreviewSettings)
					.Storage(DataStorage)
					.ScopeRow(PrefabEditorScopeRow))
				: SNullWidget::NullWidget
		];
}

void FEntityPrefabToolkit::Tick(float DeltaTime)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FEntityPrefabToolkit::Tick");

	using namespace UE::Editor::DataStorage;

	// Push the prefab editor context so child operations see it
	Scope::FPushScopeGuard PushScopeGuard(PrefabEditorScopeRow);

	// Enforcement is scope data, not data on the filtered rows, so the Verse access filter doesn't notice when it changes
	if (DataStorage)
	{
		const Scope::FScopeDataVersion AccessEnforcementVersion = DataStorage->GetScopeDataVersion<FVerseAccessSpecifierEnforcementColumn>(PrefabEditorScopeRow);
		if (AccessEnforcementVersion != LastAccessEnforcementVersion)
		{
			LastAccessEnforcementVersion = AccessEnforcementVersion;
			// The version moves on any scope data write to the row that holds the column, so only refresh when the value flips
			const bool bAccessEnforced = UE::EntityEditor::AccessSpecifier::AreAccessSpecifiersEnforced(*DataStorage, PrefabEditorScopeRow);
			if (!LastAccessEnforced.IsSet() || LastAccessEnforced.GetValue() != bAccessEnforced)
			{
				LastAccessEnforced = bAccessEnforced;
				bVerseAccessNeedsRefresh = true;
			}
		}
	}

	bool bAnyComponentSelected = false;
	bool bSelectionChanged = false;

	// The access preview changes what is listed, marked and shown in details
	if (DataStorage)
	{
		using namespace UE::EntityEditor::AccessSpecifier;

		const TValueOrError<FVerseAccessPreviewColumn, UE::UnifiedError::FError> PublishedAccessPreview =
			GetAccessPreview(*DataStorage, PrefabEditorScopeRow);
		const FVerseAccessPreviewColumn AccessPreview = PublishedAccessPreview.HasValue()
			? PublishedAccessPreview.GetValue()
			: FVerseAccessPreviewColumn();

		if (AccessPreview != LastAccessPreview)
		{
			LastAccessPreview = AccessPreview;
			bVerseAccessNeedsRefresh = true;
		}
	}

	// Before the selection is handled, since it can change the selection
	if (bVerseAccessNeedsRefresh)
	{
		bVerseAccessNeedsRefresh = false;
		RefreshVerseAccessViews();
	}
	// Preview hides what the previewed path can't see, so a new selection of it moves to the root
	else if (bSelectionDirty && IsSelectionHiddenByAccessPreview())
	{
		SelectEntity(GetRootEntity());
	}

	if (bSelectionDirty)
	{
		if (HierarchyViewer)
		{
			HierarchyViewer->ClearSelection();
		}

		TArray<TWeakObjectPtr<verse::entity>> NewSelection = QuerySelectedEntities();

		int32 NewSize = Algo::RemoveIf(NewSelection, [](TWeakObjectPtr<verse::entity> WeakPtr)
		{
			return WeakPtr.Get() == nullptr;
		});
		NewSelection.SetNum(NewSize);

		TArray<TWeakObjectPtr<verse::component>> NewComponentSelection = QuerySelectedComponents();
		int32 NewComponentArraySize = Algo::RemoveIf(NewComponentSelection, [](TWeakObjectPtr<verse::component> WeakPtr)
		{
			return WeakPtr.Get() == nullptr;
		});
		NewComponentSelection.SetNum(NewComponentArraySize);
		bAnyComponentSelected = (NewComponentSelection.Num() > 0);

		const ICompatibilityProvider* Compat = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);

		if (Compat && DataStorage && HierarchyViewer)
		{
			// Reveals a newly selected entity only. Scrolling to every selected one would reopen the rows the user collapsed over the
			// others each time the selection is applied again, as on undo.
			const TSet<TWeakObjectPtr<verse::entity>> PreviousSelection(PreviousFrameSelection);
			RowHandle RowToReveal = InvalidRowHandle;
			for (const TWeakObjectPtr<verse::entity>& Entity : NewSelection)
			{
				RowHandle Row = Compat->FindRowWithCompatibleObject(Entity.Get());

				if (DataStorage->IsRowAvailable(Row))
				{
					HierarchyViewer->SetSelection(Row, true, ESelectInfo::Direct);
					if (!PreviousSelection.Contains(Entity))
					{
						RowToReveal = Row;
					}
				}
			}
			if (DataStorage->IsRowAvailable(RowToReveal))
			{
				// Its parents only: revealing an entity does not unfold its children
				const RowHandle ParentRow = DataStorage->GetParentRow(DataStorage->FindHierarchyByName(UTedsEditorHierarchyFactory::EditorObjectHierarchyName), RowToReveal);
				if (DataStorage->IsRowAvailable(ParentRow))
				{
					HierarchyViewer->ExpandWithParents(ParentRow);
				}
				HierarchyViewer->ScrollIntoView(RowToReveal);
			}

			for (const TWeakObjectPtr<verse::component>& Component : NewComponentSelection)
			{
				const RowHandle Row = Compat->FindRowWithCompatibleObject(Component.Get());
				if (DataStorage->IsRowAvailable(Row))
				{
					HierarchyViewer->SetSelection(Row, true, ESelectInfo::Direct);
				}
			}
		}

		auto ComponentIsSelected = [this](TNotNull<const verse::component*> Component)
		{
			if (!IsComponentSelectionValid())
			{
				return false;
			}

			const ICompatibilityProvider* const Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
			if (!Compatibility || !DataStorage)
			{
				return false;
			}
			const RowHandle Row = Compatibility->FindRowWithCompatibleObjectExplicit(Component);
			return DataStorage->HasColumns<FTypedElementSelectionColumn>(Row);
		};

		for (TWeakObjectPtr<verse::entity> SelectedEntityWeak : PreviousFrameSelection)
		{
			verse::entity* Entity = SelectedEntityWeak.Get();
			// Note that in cases such as undoing the duplication of an entity, PreviousFrameSelection 
			//  may hold an entity that no longer exists, hence these checks 
			if (IsValid(Entity) && Entity->GetWorld())
			{
				UE::SceneGraphUtil::UpdateSelectionRenderData(Entity);
			}
		}

		for (const TWeakObjectPtr<verse::component> SelectedComponentWeak : PreviousFrameComponentSelection)
		{
			if (verse::component* const Component = SelectedComponentWeak.Get())
			{
				Component->SetRenderAsSelected(ComponentIsSelected(Component));		
			}
		}

		for (TWeakObjectPtr<verse::entity> SelectedEntityWeak : NewSelection)
		{
			if (verse::entity* Entity = SelectedEntityWeak.Get())
			{
				UE::SceneGraphUtil::UpdateSelectionRenderData(Entity);
			}
		}

		for (const TWeakObjectPtr<verse::component> SelectedComponentWeak : NewComponentSelection)
		{
			if (verse::component* const Component = SelectedComponentWeak.Get())
			{
				Component->SetRenderAsSelected(ComponentIsSelected(Component));
			}
		}


		UpdateGizmoPivotLocation(NewSelection, NewComponentSelection);

		bSelectionChanged = (NewSelection != PreviousFrameSelection) || (NewComponentSelection != PreviousFrameComponentSelection);
		PreviousFrameSelection = MoveTemp(NewSelection);
		PreviousFrameComponentSelection = MoveTemp(NewComponentSelection);

		bNeedsRefresh = true;
	}

	if (bNeedsRefresh)
	{
		SubobjectEditor->PrePotentialTargetChange();
		SubobjectEditor->UpdateTree();

		// Scroll to the new component selection. Must happen after UpdateTree() since this rebuilds all FSubobjectEditorTreeNode objects
		// and re-applies selection. GetSelectedNodes() called before UpdateTree() would return stale results causing RequestScrollIntoView to fail
		if (bSelectionDirty && bAnyComponentSelected)
		{
			SelectComponentsInSubobjectEditor(PreviousFrameComponentSelection);

			const TArray<FSubobjectEditorTreeNodePtrType> SelectedNodes = SubobjectEditor->GetSelectedNodes();
			if (!SelectedNodes.IsEmpty())
			{
				if (TSharedPtr<SSubobjectEditorDragDropTree> Tree = SubobjectEditor->GetDragDropTree())
				{
					Tree->RequestScrollIntoView(SelectedNodes[0]);
				}
			}
		}

		if (bSelectionDirty && !bAnyComponentSelected)
		{
			// No components are selected, so clear any component-type-compatibility warning that no longer applies
			bComponentSelectionValid = true;

			// A new selection selects the entity root. An unchanged one (e.g. after adding a component) keeps the component selected in the tree.
			if (bSelectionChanged)
			{
				SubobjectEditor->SelectRoot();
			}
			else
			{
				SubobjectEditor->SelectDefaultSubobject();
			}
		}

		UpdateGizmoPivotLocation(QuerySelectedEntities(), QuerySelectedComponents());

		// Invalidate all viewports
		ForEachViewportWidgetRow([](ICoreProvider& Storage, RowHandle WidgetRow)
			{
				const FViewportInvalidationColumn* InvalidationColumn = Storage.GetColumn<FViewportInvalidationColumn>(WidgetRow);
				if (InvalidationColumn && InvalidationColumn->OnInvalidate)
				{
					InvalidationColumn->OnInvalidate->Broadcast();
				}
				return true;
			});

		// Invalidate thumbnail if the thumbnail renderer is enabled
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(TEXT("EntityPrefabEditor.EnablePrefabThumbnails"));
		
		if(CVar && CVar->GetBool())
		{
			if (UEntityPrefab* EntityPrefab = Cast<UEntityPrefab>(GetEditingObject()))
			{
				UEntityPrefabThumbnailRenderer::PrefabChanged(EntityPrefab);
			}
		}
	}
	if (bSelectionDirty)
	{
		bSelectionDirty = false;
	}
	if (bNeedsRefresh)
	{
		bNeedsRefresh = false;
	}

	if (bRebuildFilters)
	{
		TArray<TSharedPtr<FTedsFilter>> Filters;
		CreateFilters(Filters);
		HierarchyViewer->ReplaceFilters(Filters);
		bRebuildFilters = false;
	}

	if (UWorld* World = AdvancedPreviewScene->GetWorld())
	{
		World->Tick(LEVELTICK_All, DeltaTime);
	}
}

TStatId FEntityPrefabToolkit::GetStatId() const
{
	RETURN_QUICK_DECLARE_CYCLE_STAT(FEntityPrefabToolkit, STATGROUP_Tickables);
}

bool FEntityPrefabToolkit::IsRootEntity(verse::entity* InEntity) const
{
	return InEntity && RootEntity.Get() == InEntity;
}

UClass* FEntityPrefabToolkit::GetPrefabGeneratedClass() const
{
	if (const UEntityPrefab* Prefab = Cast<UEntityPrefab>(GetEditingObject()))
	{
		return Prefab->GeneratedClass;
	}

	// Cooked prefab: the UEntityPrefab itself was stripped by cooking, so the editing object is the generated class directly
	return Cast<UBlueprintGeneratedClass>(GetEditingObject());
}

UWorld* FEntityPrefabToolkit::GetWorld() const
{
	return AdvancedPreviewScene.IsValid() ? AdvancedPreviewScene->GetWorld() : nullptr;
}

void FEntityPrefabToolkit::OnComponentsEdited()
{
	bNeedsRefresh = true;
}

void FEntityPrefabToolkit::PostUndo(bool bSuccess)
{
	FSelfRegisteringEditorUndoClient::PostUndo(bSuccess);

	bSelectionDirty = true;
}

void FEntityPrefabToolkit::PostRedo(bool bSuccess)
{
	FSelfRegisteringEditorUndoClient::PostRedo(bSuccess);

	bSelectionDirty = true;
}

FText FEntityPrefabToolkit::GetTabSuffix() const
{
	bool bDirtyState = false;
	TArray<TWeakObjectPtr<verse::entity>> SelectedEntites = QuerySelectedEntities();

	for(TWeakObjectPtr<verse::entity> SelectedEntity : SelectedEntites)
	{
		bDirtyState |= SelectedEntity.IsValid() && SelectedEntity->GetOutermost()->IsDirty();
	}

	return bDirtyState ? LOCTEXT("TabSuffixAsterix", "*") : FBaseAssetToolkit::GetTabSuffix();
}

FText FEntityPrefabToolkit::GetToolkitName() const
{
	// Cooked prefabs are edited through their generated class
	if (const UBlueprintGeneratedClass* GeneratedClass = Cast<UBlueprintGeneratedClass>(GetEditingObject()))
	{
		return UE::SceneGraphEditorUtil::GetVerseClassDisplayNameText(GeneratedClass);
	}

	return FBaseAssetToolkit::GetToolkitName();
}

FText FEntityPrefabToolkit::GetToolkitToolTipText() const
{
	if (Cast<UBlueprintGeneratedClass>(GetEditingObject()))
	{
		return FText::Format(LOCTEXT("CookedPrefabToolTip", "Asset: {0}"), GetToolkitName());
	}

	return FBaseAssetToolkit::GetToolkitToolTipText();
}

FName FEntityPrefabToolkit::GetToolkitFName() const
{
	return TEXT("EntityPrefabToolkit");
}

void FEntityPrefabToolkit::SetEditingObject(UObject* InObject)
{
	// Override the default as we want to do our own selection of the details panel
}

#undef LOCTEXT_NAMESPACE
