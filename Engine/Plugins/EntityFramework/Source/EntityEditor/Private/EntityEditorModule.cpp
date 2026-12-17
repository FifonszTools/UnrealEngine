// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "EntityEditorModule.h"

#include "ActorFactories/ActorFactoryBasicShape.h"
#include "ActorGroupingUtils.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "ClassViewerFilter.h"
#include "ClassViewerModule.h"
#include "Columns/EntityIdentificationColumns.h"
#include "Components/AssetComponentHelpers.h"
#include "Components/EntityComponentCommands.h"
#include "ContentBrowserDelegates.h"
#include "ContentBrowserModule.h"
#include "DetailCustomizations.h"
#include "ComponentVisualizers/EntityComponentVisualizer.h"
#include "DataStorage/Features.h"
#include "DataStorage/Scope/EditorDataScopeColumns.h"
#include "Editor.h"
#include "EditorModeManager.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Framework/TypedElementQueryBuilder.h"
#include "Elements/Framework/TypedElementRegistry.h"
#include "Elements/Framework/TypedElementSelectionSet.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementSelectionInterface.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "HAL/IConsoleManager.h"
#include "Entity.h"
#include "EntityAdvancedRenamerProvider.h"
#include "EntityComponentCustomization.h"
#include "EntityProxyActor.h"
#include "EntityContextMenu.h"
#include "EntityDetails.h"
#include "EntityOriginCustomization.h"
#include "EntityPlacementFactory.h"
#include "EntityPrefab.h"
#include "EntityReferenceCustomization.h"
#include "OptionalEntityCustomization.h"
#include "EntitySpreadsheetMenu.h"
#include "EntitySubobjectContextMenu.h"
#include "EntityTypedElementInterfaces.h"
#include "EntityTypedElementSupport.h"
#include "EntityTypeRegistry.h"
#include "EntityVerseInstancePathProvider.h"
#include "VerseMessageCustomizations.h"
#include "IAssetTypeActions.h"
#include "ILevelEditor.h"
#include "Input/DragAndDrop.h"
#include "IPlacementModeModule.h"
#include "ISolarisEditorModule.h"
#include "KismetCompilerModule.h"
#include "LevelEditor.h"
#include "LevelEditorContextMenu.h"
#include "LevelEditorMenuContext.h"
#include "LevelEditorViewport.h" // FLevelEditorViewportClient
#include "LevelEntity.h"
#include "Origin.h"
#include "SceneGraph/SceneGraphEditorSubsystem.h"
#include "SceneGraphUtil.h"
#include "TransformComponentCustomization.h"
#include "TransformEntityComponent.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "NoActorsPlacementRestriction.h"
#include "PropertyEditorModule.h"
#include "PropertyEditorToolkitModule.h"
#include "Overrides/OverridesUtil.h" // InitializeDetailPanelOverrideButton
#include "Overrides/PropertyStateChangeMonitor.h"
#include "SceneGraphSubobjectEditorUtil.h"
#include "SceneOutlinerPublicTypes.h"
#include "SolEditorSettings.h"
#include "Subsystems/PlacementSubsystem.h"
#include "SVerseClassCombo.h"
#include "WorkspaceMenuStructure.h"
#include "WorkspaceMenuStructureModule.h"
#include "EntityDragDropGraphEdOp.h"
#include "Compatibility/SceneOutlinerTedsBridge.h"
#include "TedsOutlinerMode.h"
#include "Editor/UnrealEdEngine.h"
#include "Elements/Columns/TypedElementSelectionColumns.h"
#include "Algo/AnyOf.h"
#include "Algo/RemoveIf.h"
#include "Widgets/Docking/SDockTab.h"
#include "UnrealEdGlobals.h"
#include "EntityEditorStyle.h"
#include "EntitySubobjectEditorAdapters.h"
#include "IAdvancedRenamerModule.h"
#include "Providers/IAdvancedRenamerProvider.h"
#include "SceneGraphEditorUIUtil.h"
#include "Compatibility/SceneOutlinerRowHandleColumn.h"
#include "AccessSpecifier/VerseAccessUtil.h"
#include "SceneGraphEditorUtil.h"
#include "SubobjectDataSubsystem.h"
#include "HAL/PlatformApplicationMisc.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "ActorFolders/ActorFolderColumns.h"
#include "WorldTreeItem.h"
#include "SSceneOutliner.h"
#include "TedsOutlinerHelpers.h"
#include "TedsOutlinerItem.h"
#include "MetaDataViewer/SEntityMetaDataViewer.h"
#include "ToolMenus.h"
#include "ToolsetCore/ToolsetRegistration.h"
#include "Elements/Actor/ActorElementAssetDataInterface.h"
#include "Elements/Actor/ActorElementCounterInterface.h"
#include "Elements/Actor/ActorElementData.h"
#include "Elements/Actor/ActorElementHierarchyInterface.h"
#include "Elements/Actor/ActorElementObjectInterface.h"
#include "Elements/Actor/ActorElementSelectionInterface.h"
#include "Elements/Actor/ActorElementWorldInterface.h"
#include "Elements/Interfaces/TypedElementAssetDataInterface.h"
#include "Elements/Interfaces/TypedElementHierarchyInterface.h"
#include "Operations/DragAndDrop/RegisterDropOperations.h"
#include "Operations/Deletion/RegisterDeletionOperations.h"
#include "EditorWidgetsModule.h"
#include "DetailNameAreaObjectFilterRegistry.h"
#include "ObjectNameEditSinkRegistry.h"
#include "EntityNameHelpers.h"
#include "Framework/Commands/InputBindingManager.h"

#include "PropertyHandle.h"
#include "PropertyPath.h"
#include "Elements/Framework/TypedElementCommonActions.h"
#include "EntityEditor/EntityElementLevelEditorCommonActionsCustomization.h"
#include "EntityEditorUtils/PropertyPathHelpers.h"
#include "Widgets/EntityLevelViewport.h"

#define LOCTEXT_NAMESPACE "EntityEditorModule"

int32 GbEnableAssetComponentSupport = 1;
static FAutoConsoleVariableRef CVarEnableAssetComponentSupport(
	TEXT("EntityEditor.EnableAssetComponentSupport"),
	GbEnableAssetComponentSupport,
	TEXT("If > 0 assets as component ui changes will be enabled.\n"),
	ECVF_Default);

static TAutoConsoleVariable<bool> CVarEnableSceneGraphToolset(
	TEXT("SceneGraphEditorSubsystem.EnableToolset"),
	true,
	TEXT("When false, the Scene Graph editor subsystem's tools are not registered with the AI toolset registry. Python can still call them."));

namespace EntityEditorModuleLocals
{
	const FName EntitiesPlacementModeCategoryID("Entities");

	const FName LevelEditorModuleName(TEXT("LevelEditor"));

	// TODO: Not entirely sure whether this is needed. This override color code exists for the old basic shape
	// items (see PlacementModeModule.cpp), which is why it is here for now.
	TOptional<FLinearColor> GetBasicShapeColorOverride()
	{
		static TOptional<FLinearColor> BasicShapeColorOverride;

		if (!BasicShapeColorOverride.IsSet())
		{
			FAssetToolsModule& AssetToolsModule = FModuleManager::LoadModuleChecked<FAssetToolsModule>(TEXT("AssetTools"));
			TSharedPtr<IAssetTypeActions> AssetTypeActions;
			AssetTypeActions = AssetToolsModule.Get().GetAssetTypeActionsForClass(UClass::StaticClass()).Pin();
			if (AssetTypeActions.IsValid())
			{
				BasicShapeColorOverride = TOptional<FLinearColor>(AssetTypeActions->GetTypeColor());
			}
		}
		return BasicShapeColorOverride;
	}

	class FVerseComponentNameAreaObjectFilter : public UE::EditorWidgets::IDetailNameAreaObjectFilter
	{
	public:
		static FName FilterName;
		virtual ~FVerseComponentNameAreaObjectFilter() = default;

	private:

		virtual FName GetFilterName() const override
		{
			return FilterName;
		}

		virtual void FilterSelectedObjectsForNameArea(TArray<TWeakObjectPtr<UObject>>& InOutObjects) override
		{
			for (int32 ObjIndex = 0; ObjIndex < InOutObjects.Num(); ++ObjIndex)
			{
				if (const TStrongObjectPtr<const UObject> Obj = InOutObjects[ObjIndex].Pin())
				{
					if (const verse::component* const Component = Cast<verse::component>(Obj.Get()))
					{
						if (verse::entity* const Entity = Component->Entity)
						{
							InOutObjects[ObjIndex] = Entity;
						}
					}
				}
			}
		}
	};

	FName FVerseComponentNameAreaObjectFilter::FilterName = FName("VerseComponentNameAreaObjectFilter");

	// Customization for splitting up the full entity name into a name and GUID suffix
	class FVerseEntityObjectNameEditSink : public UE::EditorWidgets::IObjectNameEditSink
	{
	private:

		virtual UClass* GetSupportedClass() const override
		{
			return verse::entity::StaticClass();
		}

		virtual FText GetObjectDisplayName(UObject* Object) const override
		{
			if (const verse::level_entity* const LevelEntity = Cast<verse::level_entity>(Object))
			{
				return UE::SceneGraphEditorUtil::GetLevelEntityDisplayNameText(LevelEntity);
			}

			if (const verse::entity* const Entity = Cast<verse::entity>(Object))
			{
				const FName FullName = Entity->GetFName();

				UE::EntityNameHelpers::FUniversallyUniqueObjectNameResult SplitName;
				const TOptional<TPair<uint64, int32>> UIDFNameNumberPair = UE::EntityNameHelpers::ParseUniversallyUniqueObjectName(FullName, &SplitName);

				if (UIDFNameNumberPair)
				{
					const FString FullNameString = *FullName.ToString();
					const FString NameString = FullNameString.Mid(0, SplitName.SuffixIndex);
					return FText::FromString(*NameString);
				}
			}

			return FText::FromString(Object->GetName());
		}

		virtual bool IsObjectDisplayNameReadOnly(UObject* Object) const override
		{
			if (const verse::entity* Entity = Cast<verse::entity>(Object))
			{
				return !UE::SceneGraphUtil::CanRenameEntity(Entity);
			}
			return true;
		}

		virtual bool SetObjectDisplayName(UObject* Object, FString DisplayName) override
		{
			verse::entity* Entity = Cast<verse::entity>(Object);
			if (!Entity || !UE::SceneGraphUtil::CanRenameEntity(Entity))
			{
				return false;
			}

			FString FullNewName = MoveTemp(DisplayName);
			const FName CurrentName = Entity->GetFName();
			UE::EntityNameHelpers::FUniversallyUniqueObjectNameResult SplitName;
			if (UE::EntityNameHelpers::IsUniversallyUniqueObjectName(CurrentName, &SplitName))
			{
				const FString CurrentLabel = CurrentName.ToString();
				FullNewName += CurrentLabel.RightChop(SplitName.SuffixIndex);
			}

			// An illegal name is refused inline by VerifyObjectDisplayName before it gets here.
			return UE::SceneGraphUtil::RenameEntity(Entity, FullNewName);
		}

		virtual bool VerifyObjectDisplayName(const UObject* Object, const FString& DisplayName, FText& OutErrorMessage) const override
		{
			if (Cast<verse::entity>(Object))
			{
				return UE::EntityNameHelpers::IsValidEntityName(DisplayName, &OutErrorMessage);
			}
			return true;
		}

		virtual FText GetObjectNameTooltip(UObject* Object) const override
		{
			if (const verse::level_entity* const LevelEntity = Cast<verse::level_entity>(Object))
			{
				return UE::SceneGraphEditorUtil::GetLevelEntityDisplayNameText(LevelEntity);
			}

			if (const verse::entity* const Entity = Cast<verse::entity>(Object))
			{
				const FName FullName = Entity->GetFName();
				return FText::FromString(FullName.ToString());
			}
			return FText();
		}

		virtual bool ObjectDisplayNameHasSuffix(const UObject* Object) const override
		{
			if (const verse::entity* const Entity = Cast<verse::entity>(Object))
			{
				return !Entity->IsA<verse::level_entity>();
			}

			return false;
		};

		virtual FText GetObjectDisplayNameSuffix(const UObject* Object) const override
		{
			if (const verse::entity* const Entity = Cast<verse::entity>(Object))
			{
				const FName FullName = Entity->GetFName();

				UE::EntityNameHelpers::FUniversallyUniqueObjectNameResult SplitName;
				const TOptional<TPair<uint64, int32>> UIDFNameNumberPair = UE::EntityNameHelpers::ParseUniversallyUniqueObjectName(FullName, &SplitName);

				if (UIDFNameNumberPair)
				{
					const FString FullNameString = *FullName.ToString();
					const FString SuffixString = FullNameString.Mid(SplitName.SuffixIndex);
					return FText::FromString(*SuffixString);
				}
			}
			return FText();
		}
	};

	// Shows a notification listing entities that couldn't be renamed. No-op when RemovedEntities is empty
	void NotifyEntitiesCannotBeRenamed(const TArray<TNotNull<const verse::entity*>>& RemovedEntities)
	{
		if (RemovedEntities.IsEmpty())
		{
			return;
		}

		// Display a notification so the user knows what happened
		FText NotificationTitle = LOCTEXT("EntityExportFailedDuringRename",
			"The following child entities could not be renamed due to limitations on Scene Graph workflows:");

		// The notification description will be the names of the entities, up-to a max of 4
		FString NotificationDescription;
		static constexpr int32 MaxEntitiesShown = 4;

		for (int32 EntityIndex = 0; EntityIndex < RemovedEntities.Num(); ++EntityIndex)
		{
			if (EntityIndex >= MaxEntitiesShown)
			{
				NotificationDescription.Append(FString::Printf(TEXT("+%d more\n"), RemovedEntities.Num() - MaxEntitiesShown));
				break;
			}

			// "\x2022" is a bullet point
			NotificationDescription.Append(FString::Printf(TEXT("\x2022 %s\n"), *RemovedEntities[EntityIndex]->GetName()));
		}

		// Remove trailing newline
		NotificationDescription.LeftChopInline(1);
		UE::SceneGraphEditorUIUtil::DisplayEntityErrorNotification(NotificationTitle, FText::FromString(NotificationDescription));
	}

	// Returns a provider for the selected verse entities, or nullptr if no renamable entities are selected
	TSharedPtr<IAdvancedRenamerProvider> CreateEntityRenameProvider()
	{
		TArray<TWeakObjectPtr<verse::entity>> SelectedEntities;
		TArray<TNotNull<const verse::entity*>> RemovedEntities;
		UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS([&SelectedEntities, &RemovedEntities](TNotNull<verse::entity*> Entity)
			{
				if (UE::SceneGraphUtil::CanRenameEntity(Entity))
				{
					SelectedEntities.Add(Entity);
				}
				else
				{
					RemovedEntities.Add(Entity);
				}
			});

		NotifyEntitiesCannotBeRenamed(RemovedEntities);

		if (SelectedEntities.IsEmpty())
		{
			return nullptr;
		}

		TSharedRef<FEntityAdvancedRenamerProvider> Provider = MakeShared<FEntityAdvancedRenamerProvider>();
		Provider->SetEntityList(SelectedEntities);
		return Provider;
	}

	// Helper similar to FLevelEditorContextMenuImpl::FillBulkEditComponentsMenu
	void FillBulkEditComponentsMenu(UToolMenu* Menu, TArray<verse::entity*> Entities)
	{
		// Find the common components. Note that this is a bit different from what is done inside
		//  FEntitySubobjectDataSubsystemAdapter::GatherSubobjectData, because we don't allow common
		//  subclasses (since FLevelEditorContextMenuImpl::FillBulkEditComponentsMenu doesn't), aside
		//  from the ones implied by "component key type".
		TMap<TSubclassOf<verse::component>, TArray<verse::component* >> GroupedComponents;
		for (verse::entity* Entity : Entities)
		{
			if (!ensure(IsValid(Entity)))
			{
				return;
			}
			FForEachEntityComponentHelper::ForEachComponent(Entity, [&GroupedComponents](TNotNull<verse::component*> Component)
			{
				if (!IsValid(Component))
				{
					return true;
				}
				TSubclassOf<verse::component> ComponentKeyType = verse::component::GetComponentKeyType(Component->GetClass());
				if (!ComponentKeyType.Get())
				{
					return true;
				}

				TArray<verse::component*>& Entries = GroupedComponents.FindOrAdd(ComponentKeyType);
				Entries.Add(Component);
				return true;
			});
		}

		// Set up similar class type filtering as FEntityDetailsSCSEditorUICustomization::FilterSubobjectData 
		//  (unfortunately there doesn't seem to be a particularly elegant way to refactor that check into a
		//  util function)
		FClassViewerModule* ClassViewerModule = FModuleManager::GetModulePtr<FClassViewerModule>("ClassViewer");
		if (!ensure(ClassViewerModule))
		{
			return;
		}
		const TSharedPtr<IClassViewerFilter>& GlobalClassFilter = ClassViewerModule->GetGlobalClassViewerFilter();
		TSharedRef<FClassViewerFilterFuncs> ClassFilterFuncs = ClassViewerModule->CreateFilterFuncs();

		// Add the actual entries into the submenu
		FToolMenuSection& Section = Menu->AddSection("Section");
		auto NumAddedEntries = 0;
		for (auto Iterator = GroupedComponents.CreateIterator(); Iterator; ++Iterator)
		{
			// Make sure this was actually a common component across all entities
			if (Iterator.Value().Num() != Entities.Num())
			{
				continue;
			}

			// Filter on class type
			UClass* Class = Iterator.Key().Get();
			if (!IsValid(Class)
				|| Class->HasAnyClassFlags(CLASS_Hidden))
			{
				continue;
			}
			FClassViewerInitializationOptions ClassViewerOptions = {};
			const bool bPassesClassViewerFilter = !GlobalClassFilter.IsValid() || GlobalClassFilter->IsClassAllowed(ClassViewerOptions, Class, ClassFilterFuncs);
			if (!bPassesClassViewerFilter)
			{
				continue;
			}

			// Add the entry
			TArray<UObject*> ObjectsToEdit;
			ObjectsToEdit.Append(Iterator.Value());
			FUIAction BulkEditAction(FExecuteAction::CreateLambda([ObjectsToEdit]()
			{
				PropertyEditorToolkitUtils::CreatePropertyEditorToolkit(TSharedPtr<IToolkitHost>(), ObjectsToEdit);
			}));
			Section.AddMenuEntry(
				NAME_None,
				FText::FromName(Iterator.Key()->GetFName()),
				FText::GetEmpty(),
				FSlateIcon(),
				BulkEditAction);

			++NumAddedEntries;
		}

		// If we had no common components, show some text indicating this, as 
		//  FLevelEditorContextMenuImpl::FillBulkEditComponentsMenu does.
		if(NumAddedEntries == 0)
		{
			Section.AddEntry(FToolMenuEntry::InitWidget(
			NAME_None,
			SNew(SBox)
			.Padding(FMargin(6.f, 0.f))
			[
				SNew(STextBlock)
				.Text(LOCTEXT("NoCommonComponents", "The selected entities have no common editable components."))
				.TextStyle(FAppStyle::Get(), "HintText")
			],
			FText::GetEmpty(), /*bNoIndent*/ true, /*bSearchable*/ false, false,
			LOCTEXT("NoCommonComponentsTooltip", "There are no editable components of the same type between the currently selected entities.")));
		}
	}
}

namespace EntityEditorModule::Private
{
	// A 
	struct FWatchTokenWrapper
	{
		FPropertyStateChangeMonitor::FWatchToken ScopedWatchToken;
	};
}


void FEntityEditorModule::HandleDetailsPanelRowExtension(
	const FOnGenerateGlobalRowExtensionArgs& InArgs,
	TArray<FPropertyRowExtensionButton>& OutExtensions)
{
	if (InArgs.PropertyHandle.IsValid())
	{
		TArray<UObject*> Objects;
		InArgs.PropertyHandle->GetOuterObjects(Objects);
		if (Objects.IsEmpty())
		{
			return;
		}

		FOverridableManager& OverridableManager = FOverridableManager::Get();
		// TODO This does not yet support multi-select objects
		if (Objects.Num() > 1)
		{
			return;
		}

		bool bAllSupportOverride = true;
		for (UObject* Object : Objects)
		{
			bAllSupportOverride = Object && bAllSupportOverride && OverridableManager.IsEnabled(TNotNull<const UObject*>(Object));
		}
		if (bAllSupportOverride)
		{
			// TODO This does not yet support multi-select objects

			UObject* SingleObject = Objects[0];

			if (!SingleObject)
			{
				return;
			}

			TSharedPtr<FPropertyPath> PropertyPath = InArgs.PropertyHandle->CreateFPropertyPath();
			if (!PropertyPath.IsValid())
			{
				return;
			}
			TSharedRef<FPropertyPath> PropertyPathRef = PropertyPath.ToSharedRef();
			PropertyPath = nullptr;

			TSharedRef<FPropertyPath> TrimmedPropertyPath = PropertyPathHelpers::TrimPropertyPathRelativeTo(PropertyPathRef, SingleObject->GetClass());
			if (!TrimmedPropertyPath->IsValid())
			{
				// Don't create the widget since trimming failed
				return;
			}

			// TODO Add this property handle to TEDS to
			FPropertyRowExtensionButton Button;
			UE::SceneGraphEditorUIUtil::InitializeDetailPanelOverrideButton(Objects[0], TrimmedPropertyPath, [PropertyHandleWk = InArgs.PropertyHandle->AsWeak()]()
			{
				if (TSharedPtr<IPropertyHandle> Pinned = PropertyHandleWk.Pin())
				{
					Pinned->ResetToDefault();
				}
			}, Button);

			OutExtensions.Add(Button);
		}
	}
}

void FEntityEditorModule::StartupModule()
{
	FModuleManager::Get().LoadModuleChecked(TEXT("TypedElementFramework"));
	FModuleManager::Get().LoadModuleChecked(TEXT("SubobjectDataInterface"));

	PropertyStateChangeWatcher = MakeUnique<FPropertyStateChangeMonitor>();
	
	FCoreDelegates::GetOnPostEngineInit().AddRaw(this, &FEntityEditorModule::OnPostEngineInit);
	FCoreDelegates::OnEnginePreExit.AddRaw(this, &FEntityEditorModule::OnEnginePreExit);

	EntityContextMenu = MakeUnique<FEntityContextMenu>();
	EntityContextMenu->RegisterContextMenu();

	EntitySubobjectContextMenu = MakeUnique<FEntitySubobjectContextMenu>();
	EntitySubobjectContextMenu->RegisterContextMenu();

	EntitySpreadsheetMenu = MakeUnique<UE::EntityEditor::FEntitySpreadsheetMenu>();
	EntitySpreadsheetMenu->RegisterContextMenu();

	FEntityComponentCommands::Register();

	FEntityActorDetailsCustomization::Startup();

	IKismetCompilerInterface& KismetCompilerModule = FModuleManager::LoadModuleChecked<IKismetCompilerInterface>(KISMET_COMPILER_MODULENAME);
	KismetCompilerModule.OverrideBPTypeForClass(verse::entity::StaticClass(), UEntityPrefab::StaticClass());
	KismetCompilerModule.OverrideBPTypeForClass(verse::simulation_entity::StaticClass(), UEntityPrefab::StaticClass());

	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");

	// The verse::entity reference and entity_origin customizations are the legacy fallback for the TEDS UI based everything picker,
	// so register it only when the TEDS UI property override (TEDS.UI.PropertyEditorOverride) is disabled, 
	// and keep that in sync if the cvar is toggled at runtime.
	if (IConsoleVariable* TedsUiOverrideCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TEDS.UI.PropertyEditorOverride")))
	{
		SetEntityReferenceCustomizationsEnabled(!TedsUiOverrideCVar->GetBool());
		TedsUiOverrideChangedHandle = TedsUiOverrideCVar->OnChangedDelegate().Add(
			FConsoleVariableDelegate::CreateRaw(this, &FEntityEditorModule::OnTedsUiOverrideChanged));
	}
	else
	{
		SetEntityReferenceCustomizationsEnabled(true);
	}

	SetSceneGraphToolsetEnabled(CVarEnableSceneGraphToolset.GetValueOnGameThread());
	SceneGraphToolsetEnabledChangedHandle = CVarEnableSceneGraphToolset.AsVariable()->OnChangedDelegate().Add(
		FConsoleVariableDelegate::CreateRaw(this, &FEntityEditorModule::OnSceneGraphToolsetEnabledChanged));

	// Access specifier enforcement is derived from this CVar and the current Verse project; republish it whenever either changes
	if (IConsoleVariable* EnforceAccessSpecifierCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.EnforceAccessSpecifierVisibility")))
	{
		EnforceAccessSpecifierCVarChangedHandle = EnforceAccessSpecifierCVar->OnChangedDelegate().AddRaw(this, &FEntityEditorModule::OnEnforceAccessSpecifierCVarChanged);
	}
	CurrentVerseProjectChangedHandle = ISolarisEditorModule::Get().OnCurrentProjectChanged().AddRaw(this, &FEntityEditorModule::OnCurrentVerseProjectChanged);

	PropertyModule.RegisterCustomClassLayout(verse::component::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&FEntityComponentCustomization::MakeInstance));
	PropertyModule.RegisterCustomClassLayout(verse::entity::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&UE::EntityDetails::FEntityDetailsCustomization::MakeInstance));
	PropertyModule.RegisterCustomClassLayout(verse::transform_component::StaticClass()->GetFName(),
		FOnGetDetailCustomizationInstance::CreateStatic(&UE::SceneGraph::FTransformComponentCustomization::MakeInstance));

	PropertyModule.GetGlobalRowExtensionDelegate().AddRaw(this, &FEntityEditorModule::HandleDetailsPanelRowExtension);
	
	// Cache the names of our customized properties/classes as Verse types can fail to fetch their Static class during Module Shutdown
	CustomizedProperties.Emplace(verse::entity::StaticClass()->GetFName());
	CustomizedProperties.Emplace(verse::entity_origin::StaticClass()->GetFName());
	CustomizedClasses.Emplace(verse::component::StaticClass()->GetFName());
	CustomizedClasses.Emplace(verse::entity::StaticClass()->GetFName());
	CustomizedClasses.Emplace(verse::transform_component::StaticClass()->GetFName());

	if (UTypedElementRegistry* Registry = UTypedElementRegistry::GetInstance())
	{
		// Register TypedElements for verse::entity
		{
			Registry->RegisterElementType<UE::EntityTypedElementSupport::FEntityElementData, true>(UE::EntityTypedElementSupport::NAME_Entity);
	
			Registry->RegisterElementInterface<ITypedElementSelectionInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityElementEditorSelectionInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementWorldInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityElementWorldInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementDetailsInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityElementDetailsInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementObjectInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityElementObjectInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementAssetDataInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityElementAssetDataInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITedsTypedElementBridgeInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityTedsTypedElementBridgeInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementEditorVisualizerInterface>(UE::EntityTypedElementSupport::NAME_Entity,
				NewObject<UEntityTypedElementEditorVisualizerInterface>(), /*bAllowOverride*/true);
		}
	
		// Register TypedElements for verse::components
		{
			// Primarily to interface with selected objects in the SubobjectEditor
			Registry->RegisterElementType<UE::EntityTypedElementSupport::FEntityComponentElementData, true>(UE::EntityTypedElementSupport::NAME_Component);

			Registry->RegisterElementInterface<ITypedElementSelectionInterface>(UE::EntityTypedElementSupport::NAME_Component,
				NewObject<UEntityComponentElementEditorSelectionInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementWorldInterface>(UE::EntityTypedElementSupport::NAME_Component,
				NewObject<UEntityComponentElementWorldInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementDetailsInterface>(UE::EntityTypedElementSupport::NAME_Component,
				NewObject<UEntityComponentElementDetailsInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementObjectInterface>(UE::EntityTypedElementSupport::NAME_Component,
				NewObject<UEntityComponentElementObjectInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITedsTypedElementBridgeInterface>(UE::EntityTypedElementSupport::NAME_Component,
				NewObject<UEntityComponentTedsTypedElementBridgeInterface>(), true);
		}

		// Register TypedElements for removed entity/component ghost display rows
		{
			Registry->RegisterElementType<UE::EntityTypedElementSupport::FRemovedRowElementData, true>(UE::EntityTypedElementSupport::NAME_RemovedRow);

			Registry->RegisterElementInterface<ITypedElementObjectInterface>(UE::EntityTypedElementSupport::NAME_RemovedRow,
				NewObject<URemovedRowElementObjectInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITypedElementSelectionInterface>(UE::EntityTypedElementSupport::NAME_RemovedRow,
				NewObject<URemovedRowElementSelectionInterface>(), /*bAllowOverride*/true);
			Registry->RegisterElementInterface<ITedsTypedElementBridgeInterface>(UE::EntityTypedElementSupport::NAME_RemovedRow,
				NewObject<URemovedRowTedsTypedElementBridgeInterface>(), /*bAllowOverride*/true);
		}
	}

	// Dealing with the placement mode module should happen after editor initialization, because calling
	// IPlacementModeModule::Get() immediately causes the module to attempt its startup too early and to fail inside 
	// FindActorFactoryByClass while initializing it.
	// We might as well do other editor intialization at that time too.
	EditorInitializedHandle = FEditorDelegates::OnEditorInitialized.AddLambda([this](double TimeToInitializeEditor)
	{
		using namespace UE::Editor::DataStorage;
		if (ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
		{
			Operations::RegisterDropOperations(*Storage);
			Operations::RegisterDeletionOperations(*Storage);
		}
	
		USubobjectDataSubsystem::FSubobjectDataAdapterFilter SubobjectDataAdapterFilter = USubobjectDataSubsystem::FSubobjectDataAdapterFilter(
			[](const FSubobjectData& Data) -> bool
				{
					if (Data.IsValid())
					{
						if (const FSubobjectDataSubsystemContextData_TedsRow* TedsRowsContext = Data.GetContextData().GetPtr<FSubobjectDataSubsystemContextData_TedsRow>())
						{
							const ICoreProvider* DataStorage = GetDataStorageFeature<ICoreProvider>(StorageFeatureName);
							if (!DataStorage)
							{
								return false;
							}
							return UE::SceneGraphEditorUtil::RepresentsSceneGraphItem(*DataStorage, *TedsRowsContext);
						}
					}
					return false;
				});
		PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		SubobjectDataAdapterHandle = USubobjectDataSubsystem::Get()->RegisterSubobjectDataAdapter(MoveTemp(SubobjectDataAdapterFilter), MakeUnique<FEntitySubobjectDataAdapter>());
		PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS

		PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		SubobjectDataSubsystemAdapterHandle = USubobjectDataSubsystem::Get()->RegisterSubsystemAdapter(MakeUnique<FEntitySubobjectDataSubsystemAdapter>());
		PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
			
		PropertyStateChangeWatcher->Initialize();
		
		PlugIntoPlacementMode();
		PlugIntoTypedElementSelection();
		PlugIntoPropertyMatrix();

		// Plug into content browser (to allow dragging entities into it to create prefabs)
		ensure(UE::FEntityDragDropGraphEdOp::AddContentBrowserExtender(DropOntoContentBrowserHandle));
			

		// Add a delegate to make sure entities cannot be added to actor groups
		UActorGroupingUtils::Get()->AddCanGroupActorsDelegate("EntityEditor",
			UActorGroupingUtils::FCanGroupActors::CreateLambda([](const TArray<AActor*> Actors)
			{
				if (UE::SceneGraph::AreEntityProxyActorsEnabled())
				{
					for(AActor* Actor : Actors)
					{
						if(Cast<AEntityProxyActor>(Actor))
						{
							return false;
						}
					}
				}
				return true;
			}));
		
		// Add a delegate to normalize selections for copying when entities are present
		GEditor->OnFilterCopiedActors().AddLambda([](TArray<AActor*>& SelectedActors)
		{
			TArray<TNotNull<const verse::entity*>> Entities;
			for (AActor* SelectedActor : SelectedActors)
			{
				if (const AEntityProxyActor* EntityActor = Cast<AEntityProxyActor>(SelectedActor))
				{
					checkf(EntityActor->GetEntity() != nullptr, TEXT("EntityActor must have an Entity!"));
					Entities.Add(EntityActor->GetEntity());
				}
			}

			// Don't copy any entities owned by other selected entities
			SelectedActors.SetNum(Algo::StableRemoveIf(SelectedActors, [&Entities](AActor* Actor)
			{
				if (const AEntityProxyActor* EntityActor = Cast<AEntityProxyActor>(Actor))
				{
					if (const verse::entity* Entity = EntityActor->GetEntity())
					{
						return Algo::AnyOf(Entities, [Entity](TNotNull<const verse::entity*> PossibleOwnerEntity)
							{
								return Entity != PossibleOwnerEntity && UE::SceneGraphUtil::IsEntityOwnedBy(Entity, PossibleOwnerEntity);
							});
					}
				}
				return false;
			}));
		});

		GUnrealEd->ClassesToIgnoreDeleteReferenceWarning.Add(AEntityProxyActor::StaticClass());

		// Register default entity component visualizers
		UE::SceneGraphEditorUtil::RegisterDefaultEntityBridgeVisualizers();
	});

	// Cache the names of our suppressed development status names as Verse types can fail to fetch their Static class during Module Shutdown
	SuppressedDevelopmentStatusClasses.Emplace(verse::entity::StaticClass()->GetFName());
	SuppressedDevelopmentStatusClasses.Emplace(verse::component::StaticClass()->GetFName());
	FDetailCustomizationsModule& DetailCustomizationsModule = FModuleManager::LoadModuleChecked<FDetailCustomizationsModule>(TEXT("DetailCustomizations"));
	for (FName ClassName : SuppressedDevelopmentStatusClasses)
	{
		DetailCustomizationsModule.RegisterDevelopmentStatusWarningSuppression(ClassName);
	}

	AssetComponentHelpers = MakeShared<FAssetComponentHelpers>();

	FWorldTreeItem::RegisterContextMenuProvider(
		TEXT("FEntityEditorModule"),
		[](const UWorld* InWorld, UToolMenu* InToolMenu)
		{
			for (AActor* Actor : InWorld->PersistentLevel->Actors)
			{
				if (IsValid(Actor))
				{
					if (IEntityContainerInterface* EntityContainerInterface = Cast<IEntityContainerInterface>(Actor))
					{
						TNotNull<verse::entity*> RootEntity = EntityContainerInterface->GetContainedEntity();
						FToolMenuSection& Section = InToolMenu->AddSection(RootEntity->GetFName(), FText::FromString(FName::NameToDisplayString(RootEntity->GetName(), false)));
						FEntityContextMenu::FillEntityContextMenu(Section, RootEntity);
					}
				}
			}
			return true;
		});
	
	if (UToolMenu* TedsOutlinerMenu = UToolMenus::Get()->ExtendMenu(TEXT("TedsOutlinerContextMenu")))
	{
		TedsOutlinerMenu->AddDynamicSection(TEXT("EntityLevelEntitySection"), FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			using namespace UE::Editor::DataStorage;

			if (const UTedsOutlinerMenuContext* TedsContext = InMenu->FindContext<UTedsOutlinerMenuContext>(); 
				TedsContext && TedsContext->OwningSceneOutliner)
			{
				if (const TArray<FSceneOutlinerTreeItemPtr> Selection = TedsContext->OwningSceneOutliner->GetTree().GetSelectedItems();
				Selection.Num() == 1)
				{
					if (ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName))
                	{
						const UE::Editor::Outliner::FTedsOutlinerTreeItem* TedsItem = Selection[0]->CastTo<UE::Editor::Outliner::FTedsOutlinerTreeItem>();
						if (!TedsItem || !DataStorage->IsInTable(TedsItem->GetRowHandle(), "Editor_World"))
						{
							return;
						}
						const FTypedElementUObjectColumn* ObjectColumn = DataStorage->GetColumn<FTypedElementUObjectColumn>(TedsItem->GetRowHandle());
						const UWorld* World = ObjectColumn ? Cast<UWorld>(ObjectColumn->Object.Get()) : nullptr;
						if (!World || !World->PersistentLevel)
						{
							return;
						}
						
						if (ALevelEntity* LevelEntity = ALevelEntity::GetLevelEntityActor(World->PersistentLevel))
						{
							TNotNull<verse::entity*> RootEntity = LevelEntity->GetContainedEntity();
							FToolMenuSection& Section = 
								InMenu->AddSection(
									RootEntity->GetFName(), 
									FText::FromString(FName::NameToDisplayString(RootEntity->GetName(),false)), 
									FToolMenuInsert(NAME_None, EToolMenuInsertType::Last));
							FEntityContextMenu::FillEntityContextMenu(Section, RootEntity);
						}
					}
				}
			}
		}));

		// Select Immediate Children / All Descendants
		TedsOutlinerMenu->AddDynamicSection(TEXT("EntitySelectHierarchySection"), FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
		{
			if (const UTedsOutlinerMenuContext* TedsContext = InMenu->FindContext<UTedsOutlinerMenuContext>())
			{
				if (SSceneOutliner* Outliner = TedsContext->OwningSceneOutliner)
				{
					if (UE::SceneGraphEditorUtil::IsSomeEntitySelectedInTEDS() && !UE::SceneGraphEditorUtil::IsSomeNonEntitySelectedInTEDS())
					{
						FToolMenuSection& Section = InMenu->FindOrAddSection("Hierarchy", LOCTEXT("EntityHierarchySectionName", "Hierarchy"));
						UE::Editor::Outliner::Helpers::AddSelectDescendantsSubMenu(Section, Outliner->GetTree().GetSelectedItems(),
							StaticCastSharedRef<SSceneOutliner>(Outliner->AsShared()), /*bKeepRootSelected*/ true);
					}
				}
			}
		}));
	}

	FEditorWidgetsModule& EditorWidgetsModule = FModuleManager::LoadModuleChecked<FEditorWidgetsModule>("EditorWidgets");
	EditorWidgetsModule.GetDetailNameAreaObjectFilterRegistry()->RegisterDetailNameAreaObjectFilter(MakeUnique<EntityEditorModuleLocals::FVerseComponentNameAreaObjectFilter>());
	EditorWidgetsModule.GetObjectNameEditSinkRegistry()->RegisterObjectNameEditSink(MakeShared<EntityEditorModuleLocals::FVerseEntityObjectNameEditSink>());

	UE::Editor::SEntityLevelViewport::RegisterViewportType();

	VerseInstancePathProvider = UE::EntityEditor::MakeVerseInstancePathProvider();
	FVerseMessageCustomization::RegisterInstancePathProvider(VerseInstancePathProvider.ToSharedRef());
}

void FEntityEditorModule::PlugIntoPlacementMode()
{
	using namespace EntityEditorModuleLocals;

	if (!ensure(IPlacementModeModule::IsAvailable()))
	{
		return;
	}

	// Register the "Entities" placement category
	IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
	if (!PlacementModeModule.GetRegisteredPlacementCategory(EntitiesPlacementModeCategoryID))
	{
		// Determines where the category shows up in the list with respect to the others.
		// "All classes" happens to be priority 50, so we probably don't want to go above that.
		const int32 CategorySortOrder = 49;

		FPlacementCategoryInfo CategoryInfo(
			LOCTEXT("CategoryName", "Entities"),
			FSlateIcon(FEntityEditorStyle::Get().GetStyleSetName(), "Icons.Entity"),
			EntitiesPlacementModeCategoryID,
			TEXT("EntitiesTag"), // TODO: Not sure what the tag is used for...
			CategorySortOrder);

		PlacementModeModule.RegisterPlacementCategory(CategoryInfo);
	}

	PlacementCategoryRefreshHandle = PlacementModeModule.OnPlacementModeCategoryRefreshed().AddLambda([this](FName Category) {
		if (Category == FBuiltInPlacementCategories::AllClasses())
		{
			RegisterPlaceableItems(Category);
		}
		else if (Category == EntitiesPlacementModeCategoryID)
		{
			// Other than a few specific categories, placement mode does not clear out the placeable items when
			// refreshing most categories. So we have to do it ourselves, and currently the only way is removing
			// each one individually...
			// TODO: Is it worth adding some "clear category" method to the placement mode?
			IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();
			for (TOptional<FPlacementModeID> ID : EntityCategoryItemIDs)
			{
				if (ensure(ID.IsSet()))
				{
					PlacementModeModule.UnregisterPlaceableItem(ID.GetValue());
				}
			}
			EntityCategoryItemIDs.Reset();
			RegisterPlaceableItems(EntitiesPlacementModeCategoryID);
		}
	});

	// Bind to the list of classes that we need to look at for creating placeable items
	FEntityTypeRegistry& PrefabClassRegistry = FEntityTypeRegistry::Get();
	EntityListUpdatedHandle = PrefabClassRegistry.SubscribeToVerseClassList(VerseClassList).AddLambda([]()
	{
		// As classes get removed or renamed, the asset data that we put in our custom placeable items becomes
		// stale, so we need to update them. We'll rely on the FEntityTypeRegistry to notify us (though it's
		// worth noting that it only does so on next tick).

		IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();

		// TODO: It would be nice to only do this if the specific category is being shown, but there doesn't
		// seem to be a way to do that since the module doesn't actually know about the state of the slate object.
		PlacementModeModule.RegenerateItemsForCategory(FBuiltInPlacementCategories::AllClasses());
		PlacementModeModule.RegenerateItemsForCategory(EntitiesPlacementModeCategoryID);
	});
	
}

// Given a placeable item category, add our items to that category.
// @param ItemIDs Collects the id's of the items we added, for potential removal later.
void FEntityEditorModule::RegisterPlaceableItems(const FName& CategoryID)
{
	using namespace EntityEditorModuleLocals;

	IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();

	// If we're adding to our own category, we do things slightly differently- we apply some custom
	// sorting and we have to keep track of the things we add so we can remove them when refreshing
	// (we don't need to do this for the "all classes" category because that gets cleared for us in
	// refresh).
	const bool bDedicatedCategory = CategoryID == EntitiesPlacementModeCategoryID;

	int32 SortOrder = 0;
	TArray<TOptional<FPlacementModeID>> ItemIDs;
	auto GetSortOrder = [&SortOrder, bDedicatedCategory]() -> TOptional<int32> { return bDedicatedCategory ? SortOrder : TOptional<int32>(); };

	// For most of the placeable items, we don't need to pass an explicit asset factory because
	// they all get automatically registered in UPlacementSubsystem and queried to ask if they 
	// can deal with the given asset data, and our factories are the only ones that deal with 
	// scenegraph entity asset data.
	// However, for basic shape factories, we pass in static mesh asset data for the shape, which would
	// normally cause the static mesh actor factory to be selected. So for those, we need to explicitly
	// pass in the entity factory to use.
	TScriptInterface<IAssetFactoryInterface> BasicShapeEntityFactory = nullptr;
	if (ensure(GEditor))
	{
		if (UPlacementSubsystem* PlacementSubsystem = GEditor->GetEditorSubsystem<UPlacementSubsystem>())
		{
			BasicShapeEntityFactory = PlacementSubsystem->GetAssetFactoryFromFactoryClass(UBasicShapeEntityPlacementFactory::StaticClass());
		}
	}
	// Add empty core entity item
	ItemIDs.Add(PlacementModeModule.RegisterPlaceableItem(CategoryID, MakeShared<FPlaceableItem>(
		nullptr,
		FAssetData(verse::entity::StaticClass()), 
		NAME_None, 
		NAME_None,
		TOptional<FLinearColor>(),
		GetSortOrder())));
	SortOrder += 10;

	// Basic shapes as entities (i.e. core entity with a static mesh component). Order is same as for basic shape actors.
	auto RegisterPlaceableItem = [&PlacementModeModule, GetSortOrder, CategoryID, BasicShapeEntityFactory, &SortOrder, &ItemIDs](FAssetData InAssetData, FName ThumbnailName, FName ClassIconName, FString NativeName)
	{
		const FText DisplayName = FText::FromString(NativeName);
		TSharedRef<FPlaceableItem> CubeEntityPlaceable = MakeShared<FPlaceableItem>(BasicShapeEntityFactory,
			InAssetData, ThumbnailName, ClassIconName,
			GetBasicShapeColorOverride(), GetSortOrder(), DisplayName);
		CubeEntityPlaceable->NativeName = NativeName;
		ItemIDs.Add(PlacementModeModule.RegisterPlaceableItem(CategoryID, CubeEntityPlaceable));
		SortOrder += 10;
	};
	RegisterPlaceableItem(
		FAssetData(LoadObject<UStaticMesh>(nullptr, *UBasicShapeEntityPlacementFactory::BasicCube.ToString())),
		FName("ClassThumbnail.Cube"), FName("ClassIcon.Cube"),
		TEXT("CubeEntity"));
	RegisterPlaceableItem(
		FAssetData(LoadObject<UStaticMesh>(nullptr, *UBasicShapeEntityPlacementFactory::BasicSphere.ToString())),
		FName("ClassThumbnail.Sphere"), FName("ClassIcon.Sphere"),
		TEXT("SphereEntity"));
	RegisterPlaceableItem(
		FAssetData(LoadObject<UStaticMesh>(nullptr, *UBasicShapeEntityPlacementFactory::BasicCylinder.ToString())),
		FName("ClassThumbnail.Cylinder"), FName("ClassIcon.Cylinder"),
		TEXT("CylinderEntity"));
	RegisterPlaceableItem(
		FAssetData(LoadObject<UStaticMesh>(nullptr, *UBasicShapeEntityPlacementFactory::BasicCone.ToString())),
		FName("ClassThumbnail.Cone"), FName("ClassIcon.Cone"),
		TEXT("ConeEntity"));
	RegisterPlaceableItem(
		FAssetData(LoadObject<UStaticMesh>(nullptr, *UBasicShapeEntityPlacementFactory::BasicPlane.ToString())),
		FName("ClassThumbnail.Plane"), FName("ClassIcon.Plane"),
		TEXT("PlaneEntity"));

	// Create items for the verse and blueprint prefabs
	if (ensure(VerseClassList))
	{
		FAssetRegistryModule& AssetRegistryModule = FModuleManager::LoadModuleChecked<FAssetRegistryModule>("AssetRegistry");

		for (FVerseClassComboEntryPtr Entry : *VerseClassList)
		{
			// The verse class list actually has a bunch of things that are not classes (headers and dividers)
			if (!Entry->IsClass() 
				// There's at least one item that is marked as a class, but is actually meant to be an action button
				|| Entry->GetVerseClassCreateAction() != EVerseClassCreateAction::SpawnExistingClass)
			{
				continue;
			}
			
			if (Entry->GetVerseClass())
			{
				if (Entry->GetVerseClass() == verse::entity::StaticClass())
				{
					// We already have a separate factory for an empty core entity that has nicer
					// name formatting.
					continue;
				}

				FAssetData AssetData(Entry->GetVerseClass());

				ItemIDs.Add(PlacementModeModule.RegisterPlaceableItem(CategoryID,
					MakeShared<FPlaceableItem>(
						nullptr,
						AssetData,
						Entry->GetIconOverrideBrushName(),
						Entry->GetIconOverrideBrushName(),
						TOptional<FLinearColor>(),
						GetSortOrder()
						)));
			}
			else if (Entry->GetVerseClassPath().IsValid())
			{
				// If we didn't have a class, we must be a blueprint that is not yet loaded into memory. We get the
				// asset data slightly differently.
				FAssetData AssetData = AssetRegistryModule.Get().GetAssetByObjectPath(Entry->GetVerseClassPath());
				ItemIDs.Add(PlacementModeModule.RegisterPlaceableItem(CategoryID,
					MakeShared<FPlaceableItem>(
						nullptr,
						AssetData,
						Entry->GetIconOverrideBrushName(),
						Entry->GetIconOverrideBrushName(),
						TOptional<FLinearColor>(),
						GetSortOrder()
						)));
			}
			else
			{
				ensureMsgf(false, TEXT("Unable to create placeable item for an entry."));
			}
		}
	}

	if (bDedicatedCategory)
	{
		EntityCategoryItemIDs.Append(ItemIDs);
	}
};

void FEntityEditorModule::PlugIntoTypedElementSelection()
{
	using namespace EntityEditorModuleLocals;

	UTypedElementRegistry* Registry = UTypedElementRegistry::GetInstance();
	if (!ensure(Registry))
	{
		return;
	}
	
	ObjectsReplacedHandle = FCoreUObjectDelegates::OnObjectsReplaced.AddStatic(&UE::EntityTypedElementSupport::Private::ReplaceEntityElementHandles);
	
	// Override the Actor DetailsInterface in the engine to provide verse::entity* if the ActorType is a AEntityProxyActor
	// This is necessary for the Details Panel to be given a raw verse::entity* instead of the EntityActorProxy object which should never
	// be visible
	Registry->RegisterElementInterface<ITypedElementDetailsInterface>(NAME_Actor, NewObject<UEntityProxyActorElementDetailsInterface>(), /*bAllowOverride*/true);

	// Override the Actor WorldInterface to forward calls from AEntityProxyActor to its entity, and
	//  to allow ALevelEntity to forward some selection calls to entities when AEntityProxyActor is
	//  not used.
	Registry->RegisterElementInterface<ITypedElementWorldInterface>(NAME_Actor, NewObject<UEntityProxyActorWorldInterface>(), /*bAllowOverride*/true);

	// Override the selection interface of actor components so that clicking hack actors in viewport will
	//  forward their selection to the owning entity.
	Registry->RegisterElementInterface<ITypedElementSelectionInterface>(NAME_Components, NewObject<USceneGraphComponentTypedElementSelectionInterface>(), /*bAllowOverride*/true);
	
	// TODO: If we ever need it, we can add other interface implementations here
	PropertyStateChangeWatcher->Initialize();

	if (!ensure(FModuleManager::Get().IsModuleLoaded(LevelEditorModuleName)))
	{
		return;
	}

	FLevelEditorModule& LevelEditorModule = FModuleManager::GetModuleChecked<FLevelEditorModule>(LevelEditorModuleName);
	LevelEditorCreatedHandle = LevelEditorModule.OnLevelEditorCreated().AddLambda([this](TSharedPtr<ILevelEditor> LevelEditor)
	{
		if (!ensure(LevelEditor))
		{
			return;
		}

		UTypedElementSelectionSet* SelectionSet = LevelEditor->GetMutableElementSelectionSet();
		if (!ensure(SelectionSet))
		{
			return;
		}

		TUniquePtr<FEntityElementLevelEditorSelectionCustomization> ComponentCustomization = MakeUnique<FEntityElementLevelEditorSelectionCustomization>();
		ComponentCustomization->SetToolkitHost(LevelEditor.Get());
		SelectionSet->RegisterInterfaceCustomizationByTypeName(UE::EntityTypedElementSupport::NAME_Entity, 
			MoveTemp(ComponentCustomization));
		
		TUniquePtr<FEntityElementLevelEditorCommonActionsCustomization> EntityCustomization = MakeUnique<FEntityElementLevelEditorCommonActionsCustomization>();
		EntityCustomization->SetToolkitHost(LevelEditor.Get());
		LevelEditor->GetCommonActions()->RegisterInterfaceCustomizationByTypeName(UE::EntityTypedElementSupport::NAME_Entity, MoveTemp(EntityCustomization));

		// A map is usually already open by the time the level editor is created, and no OnMapChanged fires for it.
		// Populate the scope root for the current editor world manually here.
		if (GEditor)
		{
			RefreshLevelEditorScopeRoot(GEditor->GetEditorWorldContext().World());
		}
	});

	// Keep the level editor scope root pointing at the current level's level_entity as maps change.
	LevelEditorMapChangedHandle = LevelEditorModule.OnMapChanged().AddRaw(this, &FEntityEditorModule::OnLevelEditorMapChanged);

	// Hook in our gizmo customization. This has to be done per viewport client, so we have to do this
	//  whenever new viewports are created.
	if (GEditor)
	{
		RegisterGizmoCustomization();
		LevelViewportClientListChangedHandle = GEditor->OnLevelViewportClientListChanged().AddRaw(this, &FEntityEditorModule::RegisterGizmoCustomization);
	}
}

void FEntityEditorModule::RegisterGizmoCustomization()
{
	if (!GEditor)
	{
		return;
	}

	const TArray<FLevelEditorViewportClient*>& CurrentViewportClients = GEditor->GetLevelViewportClients();

	// It's not that important because a re-registration just stomps the existing one, but we keep a set of clients
	//  for which we've already registered to avoid redoing it.
	// Remove entries in the set for clients that are no longer in list.
	ViewportClientsWithGizmoCustomization = ViewportClientsWithGizmoCustomization.Intersect(TSet<FLevelEditorViewportClient*>(CurrentViewportClients));

	// Add customization for any clients that we don't already have in our set
	for (FLevelEditorViewportClient* ViewportClient : CurrentViewportClients)
	{
		if (!ViewportClient)
		{
			continue;
		}
		bool bAlreadyInSet = false;
		ViewportClientsWithGizmoCustomization.Add(ViewportClient, &bAlreadyInSet);
		if (!bAlreadyInSet)
		{
			TUniquePtr<FEntityElementEditorViewportInteractionCustomization> Customization = MakeUnique<FEntityElementEditorViewportInteractionCustomization>();
			// Note that our callback happens before the viewport client is fully initialized. But ModeTools should be set (from constructor).
			const FEditorModeTools* ModeTools = ViewportClient->GetModeTools();
			Customization->SetToolkitHost(ensure(ModeTools) ? ModeTools->GetToolkitHost().Get() : GLevelEditorModeTools().GetToolkitHost().Get());
			ViewportClient->RegisterInterfaceCustomizationByTypeName(UE::EntityTypedElementSupport::NAME_Entity, MoveTemp(Customization));
		}
	}
}

void FEntityEditorModule::PlugIntoPropertyMatrix()
{
	UToolMenus* const ToolMenus = UToolMenus::Get();
	if (!ensure(ToolMenus))
	{
		return;
	}

	UToolMenu* Menu = ToolMenus->ExtendMenu("LevelEditor.ActorContextMenu");
	if (!Menu)
	{
		return;
	}

	Menu->AddDynamicSection("EntityBulkEditDynamic", FNewToolMenuDelegate::CreateLambda([](UToolMenu* InMenu)
	{
		if (!FPropertyEditorModule::CVarAllowPropertyMatrixForNonActors.GetValueOnAnyThread())
		{
			return;
		}

		// See if the selected items are all entities.
		TArray<verse::entity*> SelectedEntities;
		UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS([&SelectedEntities](TNotNull<verse::entity*> SelectedEntity)
		{
			SelectedEntities.Add(SelectedEntity);
		});
		if (SelectedEntities.IsEmpty() || UE::SceneGraphEditorUtil::IsSomeNonEntitySelectedInTEDS())
		{
			return;
		}

		// Use same section name as the actor dropdown uses, so that our entry shows up in the same place
		FToolMenuSection& Section = InMenu->AddSection("ActorBulkEdit", LOCTEXT("ActorBulkEditHeading", "Bulk Editing"));
		
		Section.AddSubMenu(
			"BulkEditEntityComponentsSubmenu",
			LOCTEXT("BulkEditComponentsSubmenuName", "Edit Components in the Property Matrix"),
			LOCTEXT("BulkEditComponentsSubmenuTooltip", "Bulk Edit any editable components that are common between the selected entities in the Property Matrix"),
			FNewToolMenuDelegate::CreateLambda([SelectedEntities](UToolMenu* Menu) 
			{
				EntityEditorModuleLocals::FillBulkEditComponentsMenu(Menu, SelectedEntities); 
			}),
			FUIAction(),
			EUserInterfaceActionType::Button,
			false, // default value
			FSlateIcon(FAppStyle::GetAppStyleSetName(), "DetailsView.EditRawProperties"));
	}));
}

void FEntityEditorModule::PreUnloadCallback()
{
	if (GEditor)
	{
		USubobjectDataSubsystem::Get()->UnregisterSubobjectDataAdapter(SubobjectDataAdapterHandle);
		USubobjectDataSubsystem::Get()->UnregisterSubsystemAdapter(SubobjectDataSubsystemAdapterHandle);
	}
	UE::EntityTypedElementSupport::CleanUpTypedElementStore();
}


void FEntityEditorModule::ShutdownModule()
{
	using namespace EntityEditorModuleLocals;

	if (VerseInstancePathProvider.IsValid())
	{
		FVerseMessageCustomization::UnregisterInstancePathProvider(VerseInstancePathProvider.ToSharedRef());
		VerseInstancePathProvider.Reset();
	}

	FEditorWidgetsModule& EditorWidgetsModule = FModuleManager::LoadModuleChecked<FEditorWidgetsModule>("EditorWidgets");
	EditorWidgetsModule.GetDetailNameAreaObjectFilterRegistry()->UnregisterDetailNameAreaObjectFilter(EntityEditorModuleLocals::FVerseComponentNameAreaObjectFilter::FilterName);

	FWorldTreeItem::UnregisterContextMenuProvider(TEXT("FEntityEditorModule"));

	UE::EntityEditor::UnregisterNoActorsPlacementRestriction();

	FDetailCustomizationsModule& DetailCustomizationsModule = FModuleManager::LoadModuleChecked<FDetailCustomizationsModule>(TEXT("DetailCustomizations"));
	for (FName ClassName : SuppressedDevelopmentStatusClasses)
	{
		DetailCustomizationsModule.UnregisterDevelopmentStatusWarningSuppression(ClassName);
	}
	SuppressedDevelopmentStatusClasses.Empty();

	if (IPlacementModeModule::IsAvailable())
	{
		IPlacementModeModule& PlacementModeModule = IPlacementModeModule::Get();

		PlacementModeModule.UnregisterPlacementCategory(EntitiesPlacementModeCategoryID);
		// Regenerating the "All Classes" category automatically removes our placeable items added there.
		PlacementModeModule.RegenerateItemsForCategory(FBuiltInPlacementCategories::AllClasses());

		PlacementModeModule.OnPlacementModeCategoryRefreshed().Remove(PlacementCategoryRefreshHandle);
	}

	FEditorDelegates::OnEditorInitialized.Remove(EditorInitializedHandle);
	FCoreDelegates::GetOnPostEngineInit().RemoveAll(this);

	UE::EntityMetaData::Editor::Viewer::FEntityMetaDataViewerTab::Unregister();

	if (TedsUiOverrideChangedHandle.IsValid())
	{
		if (IConsoleVariable* TedsUiOverrideCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("TEDS.UI.PropertyEditorOverride")))
		{
			TedsUiOverrideCVar->OnChangedDelegate().Remove(TedsUiOverrideChangedHandle);
		}
		TedsUiOverrideChangedHandle.Reset();
	}

	CVarEnableSceneGraphToolset.AsVariable()->OnChangedDelegate().Remove(SceneGraphToolsetEnabledChangedHandle);
	SceneGraphToolsetEnabledChangedHandle.Reset();
	SceneGraphToolsetRegistration.Reset();

	if (EnforceAccessSpecifierCVarChangedHandle.IsValid())
	{
		if (IConsoleVariable* EnforceAccessSpecifierCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.EnforceAccessSpecifierVisibility")))
		{
			EnforceAccessSpecifierCVar->OnChangedDelegate().Remove(EnforceAccessSpecifierCVarChangedHandle);
		}
		EnforceAccessSpecifierCVarChangedHandle.Reset();
	}
	if (CurrentVerseProjectChangedHandle.IsValid())
	{
		if (ISolarisEditorModule::IsModuleLoaded())
		{
			ISolarisEditorModule::Get().OnCurrentProjectChanged().Remove(CurrentVerseProjectChangedHandle);
		}
		CurrentVerseProjectChangedHandle.Reset();
	}

	if (FModuleManager::Get().IsModuleLoaded(TEXT("PropertyEditor")))
	{
		FPropertyEditorModule& PropertyModule = FModuleManager::GetModuleChecked<FPropertyEditorModule>(TEXT("PropertyEditor"));
		for (const FName& PropertyName : CustomizedProperties)
		{
			PropertyModule.UnregisterCustomPropertyTypeLayout(PropertyName);
		}
		if (OptionalEntityIdentifier.IsValid())
		{
			PropertyModule.UnregisterCustomPropertyTypeLayout(FOptionalProperty::StaticClass()->GetFName(), OptionalEntityIdentifier);
			OptionalEntityIdentifier.Reset();
		}
		for (const FName& ClassName : CustomizedClasses)
		{
			PropertyModule.UnregisterCustomClassLayout(ClassName);
		}
	}
	// The UActorGroupingUtils instance is currently stored inside GEditor instead of being a proper singleton, so
	// we have to check for it otherwise it could crash on shutdown
	if(GEditor)
	{
		UActorGroupingUtils::Get()->RemoveCanGroupActorsDelegate("EntityEditor");
	}

	if (EntityListUpdatedHandle.IsValid())
	{
		// TODO: We should probably name some other way to get at this delegate for removal, since it is
		// odd to have a "subscribe" call for that.
		FEntityTypeRegistry::Get().SubscribeToVerseClassList(VerseClassList).Remove(EntityListUpdatedHandle);
	}

	if (LevelEditorCreatedHandle.IsValid() || LevelEditorMapChangedHandle.IsValid())
	{
		if (FLevelEditorModule* LevelEditorModule = static_cast<FLevelEditorModule*>(FModuleManager::Get().GetModule(LevelEditorModuleName)))
		{
			LevelEditorModule->OnLevelEditorCreated().Remove(LevelEditorCreatedHandle);
			LevelEditorModule->OnMapChanged().Remove(LevelEditorMapChangedHandle);
		}
	}

	if (GEditor)
	{
		GEditor->OnLevelViewportClientListChanged().Remove(LevelViewportClientListChangedHandle);

		for (FLevelEditorViewportClient* ViewportClient : ViewportClientsWithGizmoCustomization)
		{
			if (ViewportClient)
			{
				ViewportClient->UnregisterInterfaceCustomizationByTypeName(UE::EntityTypedElementSupport::NAME_Entity);
			}
		}
	}
	ViewportClientsWithGizmoCustomization.Empty();

	if (DropOntoContentBrowserHandle.IsValid())
	{
		UE::FEntityDragDropGraphEdOp::RemoveContentBrowserExtender(DropOntoContentBrowserHandle);
	}

	FCoreUObjectDelegates::OnObjectsReplaced.Remove(ObjectsReplacedHandle);

	FEntityActorDetailsCustomization::Shutdown();

	EntitySubobjectContextMenu->UnregisterContextMenu();
	EntitySubobjectContextMenu.Reset();

	EntityContextMenu->UnregisterContextMenu();
	EntityContextMenu.Reset();

	EntitySpreadsheetMenu->UnregisterContextMenu();
	EntitySpreadsheetMenu.Reset();

	UToolMenus::UnregisterOwner(this);
}

void FEntityEditorModule::SetEntityReferenceCustomizationsEnabled(bool bEnabled)
{
	FPropertyEditorModule& PropertyModule = FModuleManager::LoadModuleChecked<FPropertyEditorModule>("PropertyEditor");
	if (bEnabled)
	{
		PropertyModule.RegisterCustomPropertyTypeLayout(verse::entity::StaticClass()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FEntityReferenceCustomization::MakeInstance));
		PropertyModule.RegisterCustomPropertyTypeLayout(verse::entity_origin::StaticClass()->GetFName(),
			FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FEntityOriginCustomization::MakeInstance));

		if (!OptionalEntityIdentifier.IsValid())
		{
			OptionalEntityIdentifier = MakeShared<FOptionalEntityIdentifier>();
			PropertyModule.RegisterCustomPropertyTypeLayout(FOptionalProperty::StaticClass()->GetFName(),
				FOnGetPropertyTypeCustomizationInstance::CreateStatic(&FOptionalEntityCustomization::MakeInstance),
				OptionalEntityIdentifier);
		}
	}
	else
	{
		PropertyModule.UnregisterCustomPropertyTypeLayout(verse::entity::StaticClass()->GetFName());

		// With the TEDS UI override, origin properties use the origin widgets, which wrap the picked entity in an entity_origin
		PropertyModule.UnregisterCustomPropertyTypeLayout(verse::entity_origin::StaticClass()->GetFName());

		// With the TEDS UI override, optionals of entities use the generic optional property widget and the entity value picker
		if (OptionalEntityIdentifier.IsValid())
		{
			PropertyModule.UnregisterCustomPropertyTypeLayout(FOptionalProperty::StaticClass()->GetFName(), OptionalEntityIdentifier);
			OptionalEntityIdentifier.Reset();
		}
	}
}

void FEntityEditorModule::OnTedsUiOverrideChanged(IConsoleVariable* CVar)
{
	// Register the legacy customizations only when the TEDS UI property override is disabled.
	SetEntityReferenceCustomizationsEnabled(CVar == nullptr || !CVar->GetBool());
}

void FEntityEditorModule::SetSceneGraphToolsetEnabled(bool bEnabled)
{
	if (!bEnabled)
	{
		SceneGraphToolsetRegistration.Reset();
	}
	else if (!SceneGraphToolsetRegistration)
	{
		SceneGraphToolsetRegistration = MakeUnique<UE::Toolset::FToolsetRegistration>(USceneGraphEditorSubsystem::StaticClass());
	}
}

void FEntityEditorModule::OnSceneGraphToolsetEnabledChanged(IConsoleVariable* Variable)
{
	SetSceneGraphToolsetEnabled(CVarEnableSceneGraphToolset.GetValueOnGameThread());
}

void FEntityEditorModule::SetLevelEditorScopeRoot(UE::Editor::DataStorage::RowHandle RootEntityRow)
{
	using namespace UE::Editor::DataStorage;
	using namespace EntityEditorModuleLocals;

	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!Storage)
	{
		return;
	}

	FLevelEditorModule* LevelEditorModule = FModuleManager::GetModulePtr<FLevelEditorModule>(LevelEditorModuleName);
	if (!LevelEditorModule)
	{
		return;
	}

	TSharedPtr<ILevelEditor> LevelEditor = LevelEditorModule->GetLevelEditorInstance().Pin();
	if (!LevelEditor.IsValid())
	{
		return;
	}

	// GetEditingScopeRow() returns the row child widgets attach to; the scope stack lives on its parent so pushes and pops leave them alone.
	const RowHandle ChildScopeRow = LevelEditor->GetEditingScopeRow();
	if (!Storage->IsRowAvailable(ChildScopeRow))
	{
		return;
	}
	const RowHandle RootScopeRow = Storage->GetParentScope(ChildScopeRow);
	if (!Storage->IsRowAvailable(RootScopeRow))
	{
		return;
	}

	// Only the root entity belongs to this module. The base entry is shared with SLevelEditor, which owns the level's Verse path, so read
	// what is there and replace a single field rather than the whole stack.
	FEditingVerseScopeStack ScopeStack;
	if (const FEditingVerseScopeStack* Existing = Storage->GetScopeData<FEditingVerseScopeStack>(RootScopeRow))
	{
		ScopeStack = *Existing;
	}
	if (ScopeStack.Stack.IsEmpty())
	{
		ScopeStack.Stack.AddDefaulted();
	}

	ScopeStack.Stack[0].RootRow = RootEntityRow;
	Storage->SetScopeData<FEditingVerseScopeStack>(RootScopeRow, MoveTemp(ScopeStack));
}

void FEntityEditorModule::RefreshLevelEditorScopeRoot(UWorld* World)
{
	using namespace UE::Editor::DataStorage;

	if (!World || !World->PersistentLevel)
	{
		return;
	}

	const ICompatibilityProvider* Compatibility = GetDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (Compatibility == nullptr)
	{
		return;
	}

	ALevelEntity* LevelEntityActor = ALevelEntity::GetLevelEntityActor(World->PersistentLevel);
	if (!LevelEntityActor)
	{
		return;
	}

	verse::entity* LevelEntity = LevelEntityActor->GetLevelEntity();
	const RowHandle LevelEntityRow = Compatibility->FindRowWithCompatibleObject(LevelEntity);
	SetLevelEditorScopeRoot(LevelEntityRow);
}

void FEntityEditorModule::ClearLevelEditorScopeRoot()
{
	// Write an invalid root so no dangling torn-down entity lingers between maps
	SetLevelEditorScopeRoot(UE::Editor::DataStorage::InvalidRowHandle);
}

void FEntityEditorModule::OnLevelEditorMapChanged(UWorld* World, EMapChangeType ChangeType)
{
	switch (ChangeType)
	{
	case EMapChangeType::LoadMap:
	case EMapChangeType::NewMap:
		RefreshLevelEditorScopeRoot(World);
		break;
	case EMapChangeType::TearDownWorld:
		ClearLevelEditorScopeRoot();
		break;
	default:
		break;
	}
}

FEntityEditorModule::~FEntityEditorModule() = default;

uint64 FEntityEditorModule::FPickerExemptHandle::NextPickerExemptId = 1;

FEntityEditorModule::FPickerExemptHandle FEntityEditorModule::FPickerExemptHandle::CreateHandle()
{
	FPickerExemptHandle Handle;
	Handle.Id = NextPickerExemptId++;
	return Handle;
}

FEntityEditorModule::FPickerExemptHandle FEntityEditorModule::AddPickerExemptBaseClass(const UClass* InBaseClass)
{
	if (!InBaseClass)
	{
		return {};
	}

	const FPickerExemptHandle Handle = FPickerExemptHandle::CreateHandle();
	PickerExemptBaseClasses.Add(Handle.Id, InBaseClass);
	return Handle;
}

void FEntityEditorModule::RemovePickerExemptBaseClass(FPickerExemptHandle& Handle)
{
	if (Handle.IsValid())
	{
		PickerExemptBaseClasses.Remove(Handle.Id);
		Handle.Reset();
	}
}

bool FEntityEditorModule::IsClassExemptFromInternalFilters(const UClass* InClass) const
{
	if (!InClass)
	{
		return false;
	}

	for (const TPair<uint64, TWeakObjectPtr<const UClass>>& Pair : PickerExemptBaseClasses)
	{
		if (const UClass* BaseClass = Pair.Value.Get())
		{
			if (InClass->IsChildOf(BaseClass))
			{
				return true;
			}
		}
	}

	return false;
}

void FEntityEditorModule::OnPostEngineInit()
{
	UE::EntityEditor::RegisterNoActorsPlacementRestriction();

	UE::EntityMetaData::Editor::Viewer::FEntityMetaDataViewerTab::Register();

	USolEditorUserSettings::AddNativeScriptTemplateDirectory(FPaths::Combine(FPaths::EngineDir(), TEXT("Plugins/EntityFramework/Source/Component/ScriptTemplates")));

	ForceDeleteObjectsHandle = FEditorDelegates::OnPreForceDeleteObjects.AddRaw(this, &FEntityEditorModule::OnPreForceDeleteObjects);
	
	FEditorDelegates::OnEditCopyActorsBegin.AddRaw(
		this, &FEntityEditorModule::NotifyEntityExportFailure, LOCTEXT("CopyText", "copied"));
	FEditorDelegates::OnEditCutActorsBegin.AddRaw(
		this, &FEntityEditorModule::NotifyEntityExportFailure, LOCTEXT("CutText", "cut"));
	FEditorDelegates::OnDuplicateActorsBegin.AddRaw(
		this, &FEntityEditorModule::NotifyEntityExportFailure, LOCTEXT("DuplicateText", "duplicated"));

	if (IAdvancedRenamerModule::IsLoaded())
	{
		IAdvancedRenamerModule::Get().OnFilterAdvancedRenamerActors().AddRaw(this, &FEntityEditorModule::OnAdvancedRenamerOpen);
		IAdvancedRenamerModule::Get().OnCollectAdvancedRenamerProviders().AddRaw(this, &FEntityEditorModule::AddEntityRenameProvider);
		IAdvancedRenamerModule::Get().OnCollectCanOpenRenamer().AddRaw(this, &FEntityEditorModule::CanOpenEntityRenameProvider);
		RegisterSelectedObjectsBatchRenameContextMenuEntry();
	}

	PublishAccessSpecifierEnforcement();
}

void FEntityEditorModule::OnEnforceAccessSpecifierCVarChanged(IConsoleVariable* CVar)
{
	PublishAccessSpecifierEnforcement();
}

void FEntityEditorModule::OnCurrentVerseProjectChanged(const FVerseEditorProjectInfo& ProjectInfo)
{
	PublishAccessSpecifierEnforcement();
}

void FEntityEditorModule::PublishAccessSpecifierEnforcement()
{
	using namespace UE::Editor::DataStorage;

	ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (Storage == nullptr || !UE::EntityEditor::AccessSpecifier::PublishAccessSpecifierEnforcement(*Storage))
	{
		return;
	}

	// Open details panels keep the field access category they were built with, so rebuild them
	if (FPropertyEditorModule* PropertyEditorModule = FModuleManager::GetModulePtr<FPropertyEditorModule>("PropertyEditor"))
	{
		PropertyEditorModule->NotifyCustomizationModuleChanged();
	}
}

void FEntityEditorModule::OnEnginePreExit()
{
	if (ForceDeleteObjectsHandle.IsValid())
	{
		FEditorDelegates::OnPreForceDeleteObjects.Remove(ForceDeleteObjectsHandle);
	}

	FEditorDelegates::OnEditCopyActorsBegin.RemoveAll(this);
	FEditorDelegates::OnEditCutActorsBegin.RemoveAll(this);
	FEditorDelegates::OnDuplicateActorsBegin.RemoveAll(this);
	
	if (IAdvancedRenamerModule::IsLoaded())
	{
		IAdvancedRenamerModule::Get().OnFilterAdvancedRenamerActors().RemoveAll(this);
		IAdvancedRenamerModule::Get().OnCollectAdvancedRenamerProviders().RemoveAll(this);
		IAdvancedRenamerModule::Get().OnCollectCanOpenRenamer().RemoveAll(this);
	}

	if (UToolMenus* ToolMenus = UToolMenus::Get())
	{
		ToolMenus->UnregisterOwner(this);
	}
}

void FEntityEditorModule::OnPreForceDeleteObjects(const TArray<UObject*>& Objects)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_STR("FEntityEditorModule::OnPreForceDeleteObjects");

	using namespace UE::Editor::DataStorage::Queries;

	// If any of these objects are prefab assets, delete instances of those prefabs in any world
	TArray<TNotNull<const UClass*>> PrefabBlueprints;
	for (UObject* Object : Objects)
	{
		const UEntityPrefab* PrefabAsset = Cast<UEntityPrefab>(Object);
		if (PrefabAsset && PrefabAsset->GeneratedClass)
		{
			PrefabBlueprints.Add(PrefabAsset->GeneratedClass);
		}
	}

	if (PrefabBlueprints.IsEmpty())
	{
		return;
	}

	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	if (!DataStorage)
	{
		return;
	}

	// Make a query against all entity instances that are prefabs, collate them
	// and destroy them
	QueryHandle PrefabQueryHandle = DataStorage->RegisterQuery(
		Select()
			.ReadOnly<FPrefabColumn, FTypedElementUObjectColumn>()
		.Where()
			.All<FEntityTag>()
		.Compile());

	TArray<TNotNull<verse::entity*>> InstancesToDestroy;

	DataStorage->RunQuery(PrefabQueryHandle, CreateDirectQueryCallbackBinding(
		[&PrefabBlueprints, &InstancesToDestroy](const IDirectQueryContext& Context, 
		const FPrefabColumn* PrefabColumnsPtr, 
		const FTypedElementUObjectColumn* UObjectColumnsPtr)
		{
			const int32 RowCount = Context.GetRowCount();
			TConstArrayView<FPrefabColumn> PrefabColumns = MakeArrayView(PrefabColumnsPtr, RowCount);
			TConstArrayView<FTypedElementUObjectColumn> UObjectColumns = MakeArrayView(UObjectColumnsPtr, RowCount);

			// For all entities that are the root instance of a prefab...
			for (int32 Index = 0; Index < RowCount; ++Index)
			{
				// ... where the prefab is from a blueprint asset
				const FPrefabColumn& PrefabColumn = PrefabColumns[Index];
				if (PrefabColumn.Type == ECorePrefabType::Blueprint)
				{
					// ... and the prefab is in the set that is being force destroyed
					for (TNotNull<const UClass*> PrefabBlueprint : PrefabBlueprints)
					{
						if (PrefabColumns[Index].Prefab.Get() == PrefabBlueprint)
						{
							// Add that entity to a list to be destroyed
							if (verse::entity* Entity = Cast<verse::entity>(UObjectColumns[Index].Object.Get()))
							{
								InstancesToDestroy.Add(Entity);
							}
						}
					}
				}
			}
		}));

	DataStorage->UnregisterQuery(PrefabQueryHandle);

	for (TNotNull<verse::entity*> Entity : InstancesToDestroy)
	{
		if (UWorld* World = Entity->GetWorld())
		{
			TNotNull<ALevelEntity*> Level = ALevelEntity::GetLevelEntityActorChecked(Entity);
			AEntityProxyActor* Proxy = Level->GetEntityProxyFromEntity(Entity);
			Level->DestroyEntity(Entity, Proxy);
		}
		else
		{
			// It must be an entity inside a CDO, still need to clean it up.
			Entity->RemoveFromParentNative();
		}
	}	
}

void FEntityEditorModule::NotifyEntityExportFailure(FText InExportOperationName)
{
	using namespace UE::Editor::DataStorage::Queries;
	
	TArray<TNotNull<const verse::entity*>> EntitiesFailedExport;
	TSet<const verse::entity*> SelectedEntities;

	// First grab all the currently selected entities and all selected entities that cannot be exported, separately
	UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS([&EntitiesFailedExport, &SelectedEntities](TNotNull<const verse::entity*> Entity)
	{
		SelectedEntities.Add(Entity);
		
		if (!UE::SceneGraphUtil::CanExportEntity(Entity))
		{
			EntitiesFailedExport.Add(Entity);
		}
	});

	// If all the selected entities cannot be copied, clear the clipboard so the user explicitly knows the copy failed instead of potentially
	// pasting any previously selected entities.
	if (EntitiesFailedExport.Num() > 0 && SelectedEntities.Num() == EntitiesFailedExport.Num())
	{
		FPlatformApplicationMisc::ClipboardCopy(TEXT(""));
	}

	// If all entities can be copied successfully, there is nothing to notify
	if (EntitiesFailedExport.IsEmpty())
	{
		return;
	}

	// Hack to fix an edge case - when we normalize entity selection we don't actually deselect child entities, we simply filter them out of the list
	// of entities being copied. Because of this, if you select a parent and child entity that both cannot be exported the editor will only deselect
	// the parent and leave the child selected which is misleading since neither got copied. To fix that, we manually find any entities in our
	// selection that have only non-exportable parents in the selection
	for (const verse::entity* Entity : SelectedEntities)
	{
		bool bHasParentInSelection = false;
		bool bHasExportableParentInSelection = false;
		
		for (const verse::entity* Parent = Entity; Parent; Parent = Parent->GetParentNative())
		{
			if (SelectedEntities.Contains(Parent))
			{
				bHasParentInSelection = true;

				if (UE::SceneGraphUtil::CanExportEntity(Parent))
				{
					bHasExportableParentInSelection = true;

					// We can break at this point, since if we have any exportable parents in the selection we don't want to deselect the child
					break;
				}
			}
		}

		if (bHasParentInSelection && !bHasExportableParentInSelection)
		{
			UE::SceneGraphEditorUtil::RemoveEntityFromLevelEditorSelection(Entity, /*bDeselectChildren*/ false);
		}
	}
	
	UE::SceneGraphEditorUIUtil::NotifyOfFailedExport(EntitiesFailedExport, InExportOperationName);
}

void FEntityEditorModule::OnAdvancedRenamerOpen(TArray<TWeakObjectPtr<AActor>>& Actors)
{
	// Filter out entities that cannot be renamed
	TArray<TNotNull<const verse::entity*>> RemovedEntities;
	
	Actors.SetNum(Algo::StableRemoveIf(Actors, [&RemovedEntities](TWeakObjectPtr<AActor> Actor)
	{
		if (const AEntityProxyActor* EntityActor = Cast<AEntityProxyActor>(Actor))
		{
			if (const verse::entity* Entity = EntityActor->GetEntity())
			{
				if (!UE::SceneGraphUtil::CanRenameEntity(Entity))
				{
					RemovedEntities.Add(Entity);
					return true;
				}
			}
		}
		return false;
	}));

	EntityEditorModuleLocals::NotifyEntitiesCannotBeRenamed(RemovedEntities);
}

// Bound to OnCollectAdvancedRenamerProviders
// Adds Entity Rename Provider to OnCollectAdvancedRenamerProviders so it can be added to composite rename provider in AdvancedRenamerLevelEditorIntegration.cpp for BatchRenameCommand
void FEntityEditorModule::AddEntityRenameProvider(TArray<TSharedRef<IAdvancedRenamerProvider>>& OutProviders)
{
	// Only add the entity rename provider if Proxy Actors are disabled to avoid unnecessary overhead
	if (!UE::SceneGraph::AreEntityProxyActorsEnabled())
	{
		if (TSharedPtr<IAdvancedRenamerProvider> Provider = EntityEditorModuleLocals::CreateEntityRenameProvider())
		{
			OutProviders.Add(Provider.ToSharedRef());
		}
	}
}

// Sets bOutCanOpen to true if any renamable entities are selected, indicates that composite renamer can be opened
void FEntityEditorModule::CanOpenEntityRenameProvider(bool& bOutCanOpen)
{
	// Only assign bOutCanOpen if it is not already true to prevent overriding bOutCanOpen for composite renamer with
	// false if no renamable entities are selected but composite renamer can be opened for other providers' selected renamable objects
	if (!bOutCanOpen)
	{
		bool bRenamableEntitiesSelected = false;
		UE::SceneGraphEditorUtil::ForEachSelectedEntityInTEDS([&bRenamableEntitiesSelected](TNotNull<verse::entity*> Entity)
			{
				// Check !bRenamableEntitiesSelected to avoid needlessly running CanRenameEntity after first renamable entity is found
				if (!bRenamableEntitiesSelected && UE::SceneGraphUtil::CanRenameEntity(Entity))
				{
					bRenamableEntitiesSelected = true;
				}
			});
		bOutCanOpen = (!UE::SceneGraph::AreEntityProxyActorsEnabled() && bRenamableEntitiesSelected);
	}
}

void FEntityEditorModule::RegisterSelectedObjectsBatchRenameContextMenuEntry()
{
	if (UToolMenus* ToolMenus = UToolMenus::Get())
	{
		const TSharedPtr<FUICommandInfo> BatchRenameCommand =
			FInputBindingManager::Get().FindCommandInContext(TEXT("AdvancedRenamer"), TEXT("BatchRenameObject"));
		if (BatchRenameCommand.IsValid())
		{
			const FText Label = LOCTEXT("RenameSelectedObjects", "Rename Selected Objects");
			const FText Tooltip = LOCTEXT("RenameSelectedObjectsTooltip", "Opens the Batch Renamer Panel to rename all selected objects.");

			FToolMenuOwnerScoped OwnerScoped(this);   // module instance is the owner
			if (UToolMenu* EditMenu = ToolMenus->ExtendMenu("LevelEditor.TedsOutliner.ContextMenu.EditSubMenu"))
			{
				FToolMenuSection& Section = EditMenu->FindOrAddSection(NAME_None);
				Section.AddMenuEntry(
					BatchRenameCommand,
					Label,
					Tooltip);
			}

			if (UToolMenu* ElementEditMenu = ToolMenus->ExtendMenu("LevelEditor.ElementContextMenu.EditSubMenu"))
			{
				FToolMenuSection& Section = ElementEditMenu->FindOrAddSection(NAME_None);
				Section.AddMenuEntry(
					BatchRenameCommand,
					Label,
					Tooltip);
			}
		}

		const TSharedPtr<FUICommandInfo> BatchRenameByClassCommand =
			FInputBindingManager::Get().FindCommandInContext(TEXT("AdvancedRenamer"), TEXT("BatchRenameSharedClassActors"));
		if (BatchRenameByClassCommand.IsValid())
		{
			const FText Label = LOCTEXT("BatchRenameByClass", "Rename Actors of Selected Actor Classes");
			const FText Tooltip = LOCTEXT("BatchRenameByClassTooltip", "Opens the Batch Renamer Panel to rename all actors sharing a class with any selected actor.");

			FToolMenuOwnerScoped OwnerScoped(this);   // module instance is the owner
			if (UToolMenu* EditMenu = ToolMenus->ExtendMenu("LevelEditor.TedsOutliner.ContextMenu.EditSubMenu"))
			{
				FToolMenuSection& Section = EditMenu->FindOrAddSection(NAME_None);
				FToolMenuEntry& Entry = Section.AddMenuEntry(
					BatchRenameByClassCommand,
					Label,
					Tooltip);

				// Show Rename Actors of Selected Actor Classes button if proxy actors are enabled (so entities are also actors) or if any non-entity or non-component object is selected
				Entry.Visibility = FIsActionButtonVisible::CreateLambda([]()
					{
						return UE::SceneGraph::AreEntityProxyActorsEnabled() || UE::SceneGraphEditorUtil::IsSomeNonEntityOrComponentSelectedInTEDS();
					});
			}


		}
	}
}

IMPLEMENT_MODULE(FEntityEditorModule, EntityEditor)

#undef LOCTEXT_NAMESPACE
