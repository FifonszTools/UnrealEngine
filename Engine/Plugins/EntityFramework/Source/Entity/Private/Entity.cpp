// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Entity.h"

#include "Algo/AnyOf.h"
#include "Algo/Copy.h"
#include "Assets/AssetTypes.h"
#include "Bounded.h"
#include "Component.h"
#include "Containers/Queue.h"
#include "ContentScopeComponent.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "EntityDynamicLoading.h"
#include "EntityMassHelper.h"
#include "EntityNameHelpers.h"
#include "EntityReferenceCleanup.h"
#include "EntityRegistryBase.h"
#include "EntityReplicationUtil.h"
#include "EntitySerializedDataAccess.h"
#include "EntityTagFunctions.h"
#include "EntityTypedElementSupport.h"
#include "EntityStats.h"
#include "EntityVerseEngineSubsystem.h"
#include "EntityWorldHelpers.h"
#include "Features/IModularFeatures.h"
#include "IVersePredictsModule.h"
#include "MassSubsystemBase.h"
#include "MetaData/EntityMetaDataProvider.h"
#include "Misc/Paths.h"
#include "Misc/VersePath.h"
#include "ObjectTrace.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ProfilingDebugging/CsvProfilerConfig.h"
#include "ReplicationEntityComponent.h"
#include "SceneGraphContext.h"
#include "SceneGraphScope.h"
#include "Serialization/ArchiveUObjectFromStructuredArchive.h"
#include "SimulationEntity.h"
#include "SpatialMath/Transform.h" // Needed by Entity.gen.ipp
#include "TransformEntityComponent.h"
#include "UObject/FortniteSeasonBranchObjectVersion.h"
#include "UObject/FortniteMainBranchObjectVersion.h"
#include "UObject/LinkerLoad.h"
#include "UObject/ObjectSaveContext.h"
#include "UObject/OverridableManager.h"
#include "UObject/OverrideEventHelper.h"
#include "UObject/PackageStructuredMetadata.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/UObjectAnnotation.h"
#include "UObject/UObjectHash.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UObjectThreadContext.h"
#include "UObject/UObjectArchetypeHelper.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseDiagnostic.h"
#include "VerseNativeCVars.h"
#include "VersePredicts.h"
#include "Engine/Blueprint.h"
#include "UObject/AssetRegistryTagsContext.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "OverriddenObjectsExternalPackageHelpers.h"
#include "VerseVM/VVMRuntimeError.h"

#include "SceneGraph.base_entity.gen.ipp"
#include "SceneGraph.entity.gen.ipp"
#include "SceneGraph.origin.gen.h"
#include "SceneGraph.scene_event.gen.ipp"
#include "SceneGraph.internal_access_specifier.gen.ipp"
#include "Entity.gen.ipp"

#include "Iris/ReplicationSystem/ReplicationFragment.h"

#if WITH_EDITOR && defined(WITH_TEDS_PREFAB_INTEGRATION)
#include "DataStorage/Features.h"
#include "Elements/Columns/TypedElementCompatibilityColumns.h"
#include "Elements/Columns/TypedElementLabelColumns.h"
#include "Elements/Columns/TypedElementMiscColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Elements/Interfaces/TypedElementDataStorageCompatibilityInterface.h"
#endif

#if WITH_EDITOR
#include "Cooker/CookDependency.h"
#include "Cooker/CookEvents.h"
#include "Editor.h" // GEditor
#include "EntityEditorPreviewWrites.h"
#include "EditChangeInfoUtil.h"
#include "Algo/RemoveIf.h"
#include "Misc/PackageName.h"
#include "Serialization/ArchiveUObject.h"
#include "AssetRegistry/AssetRegistryHelpers.h"
#include "EntityTedsRowDestroyStrategy.h"
#include "UObject/LinkerLoad.h"
#include "UObject/PropertyBagRepository.h"
#include "UObject/UObjectIterator.h"
#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
#include "MetaData/Write/EntityMetaDataRecordWriter.h"
#include "UObject/InstanceDataObjectUtils.h"
#endif

#if WITH_EDITOR
#include "VerseFields/VerseFieldsAPI.h"
#endif

#include "EntitySerializedDataAccess.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(Entity)

#define LOCTEXT_NAMESPACE "Entity"

DEFINE_LOG_CATEGORY(LogEntity);

#if WITH_EDITOR
namespace UE::EntityConfig
{
	static bool bOneFilePerEntityEnabled = false;
	static FAutoConsoleVariableRef CVarbOneFilePerEntityEnabled(
		TEXT("Entity.OneFilePerEntityEnabled"), bOneFilePerEntityEnabled,
		TEXT("Whether to enable one file per entity for newly created entities at the root of a level."),
		ECVF_ReadOnly
	);

	static bool bOneFilePerEntityOnAllInstancesEnabled = false;
	static FAutoConsoleVariableRef CVarbOneFilePerEntityOnAllInstancesEnabled(
		TEXT("Entity.OneFilePerEntityOnAllInstancesEnabled"), bOneFilePerEntityOnAllInstancesEnabled,
		TEXT("Whether to enable one file per entity for newly created entities on at any level of ownership in level entities."),
		ECVF_ReadOnly
	);

	static bool bOneFilePerPrefabEntityEnabled = false;
	static FAutoConsoleVariableRef CVarbOneFilePerPrefabEntityEnabled(
		TEXT("Entity.OneFilePerPrefabEntityEnabled"), bOneFilePerPrefabEntityEnabled,
		TEXT("Whether to enable one file per entity for newly created entities."),
		ECVF_ReadOnly
	);

	// Rollback if avoiding reinitialization on drag causes unexpected problems
	static bool bAvoidInteractiveReinitialization = true;
	static FAutoConsoleVariableRef CVarAvoidInteractiveReinitialization(
		TEXT("Entity.AvoidInteractiveReinitialization"), bAvoidInteractiveReinitialization,
		TEXT("Whether to skip the reinitialization of an entity while an interactive change (e.g. a slider drag) "
			"is in progress, deferring it to the final non-interactive change."));

	static bool bEnsureAgainstInteractiveReinitialization = false;
	static FAutoConsoleVariableRef CVarEnsureAgainstInteractiveReinitialization(
		TEXT("Entity.EnsureAgainstInteractiveReinitialization"), bEnsureAgainstInteractiveReinitialization,
		TEXT("When Entity.AvoidInteractiveReinitialization is true, whether to fire an ensure if an entity "
			"reinitializes during an interactive change. Used to catch cases of a detail customizations not "
			"passing down change type information that would have prevented it."));
};
#endif

#if WITH_EDITORONLY_DATA
namespace UE::EntityConfig
{
	// Off until the metadata layout settles: saved packages carry no entity metadata unless this is enabled
	static bool bPackageStructuredMetadataEnabled = false;
	static FAutoConsoleVariableRef CVarPackageStructuredMetadataEnabled(
		TEXT("Entity.PackageStructuredMetadataEnabled"), bPackageStructuredMetadataEnabled,
		TEXT("Whether saving an entity also stores its entity metadata (what editor tools need to show it without loading its package) in the package's structured metadata."));
}
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
namespace UE::Entity::TEDS::Private
{
	static constexpr EEntityTedsRowReinstanceDestroyStrategy DefaultEntityTedsRowDestroyStrategy =
		EEntityTedsRowReinstanceDestroyStrategy::PostReinstancing;

	// String literal kept in sync with EEntityTedsRowReinstanceDestroyStrategy::PostReinstancing.
	// StaticEnum<> cannot run at static-init time, so the default is a literal; the
	// runtime accessor below validates the cvar value against UEnum reflection.
	static TAutoConsoleVariable<FString> CVarReinstancingRowRemovalStrategy(
		TEXT("Entity.TEDS.EntityTedsRowReinstanceDestroyStrategy"),
		TEXT("PostReinstancing"),
		TEXT("Selects when TEDS compat rows for old verse-typed objects are removed during reinstancing. "
		     "Valid values come from EEntityTedsRowReinstanceDestroyStrategy (PostReinstancing, OnTearDown). "
		     "PostReinstancing (default): rows survive per-object TearDownForReInstantiation and are "
		     "removed by the once-per-pass OnObjectsReInstantiated handler after relation retarget; "
		     "required by TedsVerseEntityFields. OnTearDown: rows are removed inside per-object "
		     "TearDownForReInstantiation; relation retarget cannot run, new rows rebuild via "
		     "AddCompatibleObject paths."),
		ECVF_ReadOnly);

	EEntityTedsRowReinstanceDestroyStrategy EntityTedsRowDestroyStrategy()
	{
		const UEnum* Enum = StaticEnum<EEntityTedsRowReinstanceDestroyStrategy>();
		if (Enum == nullptr)
		{
			return DefaultEntityTedsRowDestroyStrategy;
		}

		const FString Value = CVarReinstancingRowRemovalStrategy.GetValueOnAnyThread();
		const int64 EnumValue = Enum->GetValueByNameString(Value);
		if (EnumValue == INDEX_NONE)
		{
			return DefaultEntityTedsRowDestroyStrategy;
		}
		return static_cast<EEntityTedsRowReinstanceDestroyStrategy>(EnumValue);
	}
}
#endif

namespace verse
{
	TAutoConsoleVariable<bool> CVarRestrictedEntityMoveIsRuntimeError(TEXT("Entity.RestrictedEntityMoveIsRuntimeError"), false, TEXT("If true, moving a restricted entity causes a runtime error. Otherwise log a warning and silently skip."), ECVF_Default);
	TAutoConsoleVariable<bool> CVarEnforceAccessSpecifiers(TEXT("Entity.EnforceAccessSpecifiers"), false, TEXT("If true, enforce access specifiers when attempting to get components and entities."), ECVF_Default);
}

#if WITH_EDITOR

namespace UE::EntityPackage::Private
{
	// This annotation transfers the semantics of DontLoadExternalEntitiesTag into the package object, to protect against loss of the linker.
	// Saving a package resets its linker (ResetLoadersForSave), so the next package importing it re-links it: a new linker, without context, binds
	// the objects already in memory without reading them again. That linker must skip too, since nothing would add what it loads to its owner.
	FUObjectAnnotationSparseBool DontLoadExternalEntitiesAnnotation;

	// Called from every entity's PostLoad, which runs before its package can be saved. Could be called earlier, but that's an obvious spot for it.
	void RecordSkippingExternalEntities(const FLinkerLoad& Linker)
	{
		if (Linker.GetInstancingContext().HasTag(GetDontLoadExternalEntitiesTag()))
		{
			DontLoadExternalEntitiesAnnotation.Set(Linker.LinkerRoot);
		}
	}

	// The getter checks but the linker tag and the annotation, so it works before PostLoad is executed.
	bool ShouldSkipExternalEntities(const FLinkerLoad& Linker)
	{
		return Linker.GetInstancingContext().HasTag(GetDontLoadExternalEntitiesTag()) || DontLoadExternalEntitiesAnnotation.Get(Linker.LinkerRoot);
	}
}

class FEntityExternalObjectsOverrideHelper : public FExternalObjectsOverrideHelper
{
	public:

	ENTITY_API FEntityExternalObjectsOverrideHelper(verse::entity* Outer);
	ENTITY_API static void ImportExternalOverrides(const FLinkerLoad& Linker, const FObjectExport& Export, TArray<FDynamicImport>& OutDynamicImports);

	static bool ShouldDelayOverridesLoadForEntity(verse::entity* Entity);

	/** Loads the entity of Outer saved in File unless its package is in memory, and adds it to Outer, with its own children. Only loads the package of a removal placeholder. */
	void LoadExternalEntity(const UE::SceneGraphAPI::FExternalEntityFile& File);

	private:

	virtual FString GetPackageName(UObject* Object) override;
	virtual UObject* GetOuterForRemovePlaceholder(UObject* Object, UObject* ObjectOuteredIn) override;

	friend verse::entity;
	friend FEntityPropertyArrayExternalOverrideHandler;

	static UObject* GetEmptyPackageDummyEntityOuter(verse::entity* Entity, const UObject* OuteredIn = nullptr);
	static bool HasExternalOverrideOperation(const verse::entity* Entity);
	
	void LoadExternalEntities(FOverridableObjectArrayOverrides* ArrayOverrides, bool bDelayApply);
	void RemoveSkippedExternalEntities(FOverridableObjectArrayOverrides* ArrayOverrides);
	void PostLoadAndSubObjectInstanceFixUp();
};

FEntityExternalObjectsOverrideHelper::FEntityExternalObjectsOverrideHelper(verse::entity* Outer) 
	: FExternalObjectsOverrideHelper(Outer, verse::entity::StaticClass(), verse::entity::GetOwnedEntitiesPropertyFName())
{
	// turned on by default (for deprecation) until we support multiple external overrides sources on entity
	SetConsiderExternalsWithoutPropertyTagsAsAdded(true);
}

FString FEntityExternalObjectsOverrideHelper::GetPackageName(UObject* Object)
{
	return UE::EntityPackage::GetEntityPackageName(Cast<verse::entity>(Object)); 
}

UObject* FEntityExternalObjectsOverrideHelper::GetOuterForRemovePlaceholder(UObject* Object, UObject* ObjectOuteredIn)
{
	return GetEmptyPackageDummyEntityOuter(CastChecked<verse::entity>(Object), ObjectOuteredIn);
}

UObject* FEntityExternalObjectsOverrideHelper::GetEmptyPackageDummyEntityOuter(verse::entity* Entity, const UObject* OuteredIn)
{
	const UObject* EntityOuterToUse = (OuteredIn) ? OuteredIn : Entity->GetOuter();
	UObject* DummyEntityOuter = Entity->GetLevel();
	if (!DummyEntityOuter)
	{
		// A child of a level entity that is being destroyed no longer resolves its level through GetLevel(), but its outer chain still reaches it.
		DummyEntityOuter = Entity->GetTypedOuter<ULevel>();
	}

	if (Entity->IsTemplate())
	{
		// We need to outer the dummy entity on the Prefab asset instead
		DummyEntityOuter = UBlueprint::GetBlueprintFromClass(EntityOuterToUse->GetOutermostObject()->GetClass());
	}
	if (!DummyEntityOuter)
	{
		// Can happen when moving entities to the transient package to install a remove placeholder
		DummyEntityOuter = GetTransientPackage();
	}

	return DummyEntityOuter;
}

void FEntityExternalObjectsOverrideHelper::ImportExternalOverrides(const FLinkerLoad& Linker, const FObjectExport& Export, TArray<FDynamicImport>& OutDynamicImports)
{
	if (UE::EntityPackage::Private::ShouldSkipExternalEntities(Linker))
	{
		// This package is marked to not load external entities, so skip
		return;
	}

	FExternalObjectsOverrideHelper::ImportExternalOverrides(Linker, Export, OutDynamicImports);
}

void FEntityExternalObjectsOverrideHelper::LoadExternalEntities(FOverridableObjectArrayOverrides* ArrayOverrides, bool bDelayApply)
{
	verse::entity* Entity = CastChecked<verse::entity>(Outer);

	LoadExternalObjects(true);

	if (!bDelayApply)
	{
		InitializeObjectArrayOverridesFromExternalAssets(ArrayOverrides, ExternalAssets, true);
		ApplyTo(Entity->OwnedEntities, 
		[Entity](UObject* ObjectToRemove, int32 RemoveAtIndex)
		{
			Entity->OwnedEntities.RemoveAt(RemoveAtIndex);
		}, 
		[Entity](UObject* ObjectToAdd)
		{
			Entity->OwnedEntities.Add(ObjectToAdd);
		},
		[Entity](UObject* Object, int32 ModifyAtIndex)
		{
			Entity->OwnedEntities[ModifyAtIndex] = Object;
		});	
	}	
}

void FEntityExternalObjectsOverrideHelper::RemoveSkippedExternalEntities(FOverridableObjectArrayOverrides* ArrayOverrides)
{
	verse::entity* Entity = CastChecked<verse::entity>(Outer);

	// Asset registry only: nothing is loaded. OwnedEntities still holds the prefab children, instanced later in PostLoadSubobjects.
	GetOverridesFromExternalObjects();

	for (const FExternalAsset& ExternalAsset : ExternalAssets)
	{
		if (ExternalAsset.OverrideOperation == EOverriddenPropertyOperation::Remove)
		{
			// The removed archetype is the prefab child, already in memory
			if (UObject* RemovedArchetype = ExternalAsset.AssetObject.Get())
			{
				Entity->OwnedEntities.RemoveAll([RemovedArchetype](const UObject* Object)
				{
					return Object && (Object == RemovedArchetype || Object->GetArchetype() == RemovedArchetype);
				});

				// Restores the Remove override, so the outliner and the next save still see the deletion
				ArrayOverrides->RemovedArchetypes.Add(RemovedArchetype);
			}
		}
		else if (ExternalAsset.OverrideOperation == EOverriddenPropertyOperation::None)
		{
			// An inherited child with a file: it exists once that file loads, not as a prefab copy. It has its prefab child's name.
			Entity->OwnedEntities.RemoveAll([&ExternalAsset](const UObject* Object)
			{
				return Object && Object->GetFName() == ExternalAsset.AssetName;
			});
		}
	}
}

void FEntityExternalObjectsOverrideHelper::LoadExternalEntity(const UE::SceneGraphAPI::FExternalEntityFile& File)
{
	// A package in memory holds the entity, or its deletion
	if (FindPackage(nullptr, *File.PackageName.ToString()))
	{
		return;
	}

	verse::entity* Owner = CastChecked<verse::entity>(Outer);
	FExternalAsset& ExternalAsset = ExternalAssets.AddDefaulted_GetRef();
	ExternalAsset.ObjectPackageName = File.PackageName;
	ExternalAsset.AssetName = File.EntityName;
	ExternalAsset.AssetPath = FSoftObjectPath(FString::Printf(TEXT("%s.%s"), *Owner->GetPathName(), *File.EntityName.ToString()));
	bExternalAssetsScanned = true;

	// Not loaded with the tag: the loaded entity brings its whole subtree
	LoadExternalObjects(true);

	if (File.bRemovalPlaceholder)
	{
		// The owner's load applied the removal already
		return;
	}

	verse::entity* Child = Cast<verse::entity>(ExternalAsset.AssetObject.Get());
	if (!Child)
	{
		UE_LOGF(LogEntity, Warning, "Could not load %ls", *File.PackageName.ToString());
		return;
	}

	if (FEntitySerializedDataAccess::ContainsOwnedEntity(Owner, Child))
	{
		return;
	}

	if (!UE::SceneGraphAPI::AddEntity(Owner, Child))
	{
		UE_LOGF(LogEntity, Warning, "Could not add %ls to %ls", *Child->GetName(), *Owner->GetName());
		return;
	}

	// Inherited from the prefab when the owner's archetype has a child of that name
	bool bInherited = false;
	if (const verse::entity* OwnerArchetype = Cast<verse::entity>(Owner->GetArchetype()))
	{
		FEntitySerializedDataAccess::ForEachOwnedEntity(OwnerArchetype, [&File, &bInherited](const verse::entity* ArchetypeChild)
		{
			bInherited = ArchetypeChild->GetFName() == File.EntityName;
			return bInherited ? EIteration::Break : EIteration::Continue;
		});
	}

	if (bInherited)
	{
		// AddEntity records an Add override, but this child is inherited from the prefab
		FProperty* OwnedEntitiesProperty = verse::entity::StaticClass()->FindPropertyByName(ExternalsPropertyName);
		if (FOverriddenPropertySet* OwnerOverrides = FOverridableManager::Get().GetOverriddenProperties(Owner))
		{
			if (FOverriddenPropertyNode* OwnedEntitiesNode = OwnerOverrides->RestoreOverriddenPropertyOperation(EOverriddenPropertyOperation::Modified, nullptr, OwnedEntitiesProperty))
			{
				OwnedEntitiesNode->RemoveSubPropertyNode(FOverriddenPropertyNodeID(Child));
			}
		}

		if (FOverriddenPropertySet* ChildOverrides = FOverridableManager::Get().GetOverriddenProperties(Child))
		{
			ChildOverrides->SetWasAdded(false);
		}
	}

	UE_LOGF(LogEntity, Display, "Loaded %ls into %ls", *Child->GetName(), *Owner->GetName());
}

namespace UE::Entity::Private
{
	/** Adds to OutFiles the files of Owner from the asset registry, for owners the entity metadata does not cover */
	static void ListExternalEntityFilesFromAssetRegistry(verse::entity* Owner, TArray<UE::SceneGraphAPI::FExternalEntityFile>& OutFiles)
	{
		TArray<FExternalObjectsOverrideHelper::FExternalAsset> Assets;
		FExternalObjectsOverrideHelper::GetExternalObjectOverrides(Owner->GetPackage()->GetFName(), Owner->GetPathName(), verse::entity::GetOwnedEntitiesPropertyFName(), /*bInConsiderExternalsWithoutPropertyTagsAsAdded*/ true, /*bOnlyDiskAssets*/ true, Assets);
		for (const FExternalObjectsOverrideHelper::FExternalAsset& Asset : Assets)
		{
			const bool bRemoval = Asset.OverrideOperation == EOverriddenPropertyOperation::Remove;
			OutFiles.Add({ Asset.ObjectPackageName, bRemoval ? NAME_None : Asset.AssetName, bRemoval });
		}
	}

	/**
	 * Calls Visitor with each file on disk of the owners in the subtree of Entity, until Visitor returns false: from the entity metadata, or
	 * the asset registry for owners it does not cover. The owners are collected first, so Visitor may add entities to the subtree.
	 */
	static void ForEachExternalEntityFile(TNotNull<verse::entity*> Entity, TFunctionRef<bool(verse::entity* Owner, const UE::SceneGraphAPI::FExternalEntityFile& File)> Visitor)
	{
		TArray<verse::entity*> Owners;
		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&Owners](TNotNull<verse::entity*> Descendant)
		{
			if (Descendant->GetSaveOwnedEntitiesAsExternalFiles() && !Descendant->IsTemplate())
			{
				Owners.Add(Descendant);
			}
			return true;
		}, true);

		// Registered once the EntityMetaData module loads
		IModularFeatures& ModularFeatures = IModularFeatures::Get();
		const FName FeatureName = UE::SceneGraphAPI::IEntityMetaDataProvider::GetModularFeatureName();
		const UE::SceneGraphAPI::IEntityMetaDataProvider* MetaData = ModularFeatures.IsModularFeatureAvailable(FeatureName) ? &ModularFeatures.GetModularFeature<UE::SceneGraphAPI::IEntityMetaDataProvider>(FeatureName) : nullptr;
		for (verse::entity* Owner : Owners)
		{
			TArray<UE::SceneGraphAPI::FExternalEntityFile> Files;
			if (!MetaData || !MetaData->ListExternalEntityFiles(Owner, Files))
			{
				ListExternalEntityFilesFromAssetRegistry(Owner, Files);
			}
			for (const UE::SceneGraphAPI::FExternalEntityFile& File : Files)
			{
				if (!Visitor(Owner, File))
				{
					return;
				}
			}
		}
	}

	/** The first package of an external entity or removal placeholder of the subtree of Entity that is on disk only, None if every one is in memory */
	static FName FindUnloadedExternalEntityPackage(TNotNull<verse::entity*> Entity)
	{
		FName Unloaded;
		ForEachExternalEntityFile(Entity, [&Unloaded](verse::entity*, const UE::SceneGraphAPI::FExternalEntityFile& File)
		{
			if (!FindPackage(nullptr, *File.PackageName.ToString()))
			{
				Unloaded = File.PackageName;
			}
			return Unloaded.IsNone();
		});
		return Unloaded;
	}

	/** Ensures the files of the subtree of Entity that Operation moves or deletes are in memory: the operation should have loaded them first (EnsureExternalEntitiesLoaded) */
	static void CheckExternalEntitiesLoaded(TNotNull<verse::entity*> Entity, const TCHAR* Operation)
	{
		// Game worlds touch no file
		if (!UE::SceneGraphUtil::IsAuthoringEntityData(Entity))
		{
			return;
		}

		const FName UnloadedPackage = FindUnloadedExternalEntityPackage(Entity);
		ensureMsgf(UnloadedPackage.IsNone(), TEXT("%s of %s while %s is on disk only: its file is orphaned"), Operation, *Entity->GetPathName(), *UnloadedPackage.ToString());
	}
}

void UE::SceneGraphAPI::EnsureExternalEntitiesLoaded(TNotNull<verse::entity*> Entity)
{
	// Game worlds touch no file
	if (!UE::SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		return;
	}

	// A load from disk, not an edit: undoing the edit that triggered it must not remove the loaded entities
	TGuardValue<ITransaction*> NoTransaction(GUndo, nullptr);

	// Loaded entities bring their whole subtree
	UE::Entity::Private::ForEachExternalEntityFile(Entity, [](verse::entity* Owner, const FExternalEntityFile& File)
	{
		FEntityExternalObjectsOverrideHelper(Owner).LoadExternalEntity(File);
		return true;
	});
}

void FEntityExternalObjectsOverrideHelper::PostLoadAndSubObjectInstanceFixUp()
{
	verse::entity* Entity = CastChecked<verse::entity>(Outer);
	ensure(Entity->GetSaveOwnedEntitiesAsExternalFiles());

	// Create external packages for entities that should have one (these are newly added entities in our base archetype) 
	// they were not present when we externalized the entities so we do it again. Since this is done on load we do not 
	// mark them dirty. 
	FEntitySerializedDataAccess::ForEachOwnedEntity(Entity, [this](verse::entity* OwnedEntity) -> EIteration 
	{
		//can't do this operation if we still have archetype objects pending a replacement
		ensure(OwnedEntity->GetOuter() == Outer);

		if (!OwnedEntity->IsPackageExternal() && UE::EntityPackage::ShouldCreateEntityPackage(OwnedEntity))
		{
			// All owned entities must be externally packaged fix it up if not up to date (not in PIE: they stay in the world package)
			CreateExternalObjectPackage(OwnedEntity, false);
		}

		return EIteration::Continue;
	});

	if (!HasExternalOverrideOperation(Entity))
	{	
		// Reset the flag to adjust the object flags & overrides
		Entity->SetSaveOwnedEntitiesAsExternalFiles(Entity->GetSaveOwnedEntitiesAsExternalFiles());	
	}
}

bool FEntityExternalObjectsOverrideHelper::ShouldDelayOverridesLoadForEntity(verse::entity* Entity)
{
	bool bDelayOverrides = !Entity->HasAnyFlags(RF_HasDynamicImports); // we delay if the entity doesn't have dynamic imports (support for initial levels saved with OFPE)
	    
	ensure(!bDelayOverrides || !Entity->IsTemplate()); // templates can't delay this load, but all external templates should have been created after this flag was added
	    
	return bDelayOverrides;
}

bool FEntityExternalObjectsOverrideHelper::HasExternalOverrideOperation(const verse::entity* Entity)
{
	if (const FOverriddenPropertySet* OverriddenSet = FOverridableManager::Get().GetOverriddenProperties(Entity))
	{
		FProperty* Property = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName());
		FOverriddenPropertyNodeID OverriddenID(Property);

		if (const FOverriddenPropertyNode* Node = OverriddenSet->GetOverriddenPropertyNode(OverriddenID))
		{
			for (const FOverriddenPropertyNode& OverriddenNode : Node->GetSubPropertyNodes())
			{
				if (OverriddenNode.GetNodeID() == FOverriddenPropertyNodeID())
				{
					if (OverriddenNode.GetOperation() == EOverriddenPropertyOperation::Externalized)
					{
						return true;
					}
				}
			}
		}
	}

	return false;
}




struct FEntityPropertyArrayExternalOverrideHandler : public IClassPropertyArrayExternalOverridesHandler
{
	bool SavesOwnedEntitiesAsExternal(UObject* Object)
	{
		if (FProperty* ConditionalSaveProperty = Object->GetClass()->FindPropertyByName(UBaseEntity::GetSaveOwnedEntitiesAsExternalFilesFName()))
		{
			bool bSaveEntitiesAsExternalFiles = false;
			ConditionalSaveProperty->GetValue_InContainer(Object, &bSaveEntitiesAsExternalFiles);
			return bSaveEntitiesAsExternalFiles;
		}

		return false;
	}

	virtual void NotifyAdd(UObject* Object, UObject* AddedObject) override
	{
		// If parent is using external entities verify this is an external package
		if (verse::entity* OwnerEntity = Cast<verse::entity>(Object))
		{
			// Transient entities do not need to do anything here
			// CDOs are the exception to parent == outer (see SetParentInternal): parenting them never moves them, so their owned entities' external packages are unaffected
			if (AddedObject->HasAnyFlags(RF_Transient | RF_ClassDefaultObject))
			{
				return;
			}

			// setting the package external is done while renaming the added entity to outer it to the owner 
			// so this should always be correct
			check(AddedObject->IsPackageExternal() == OwnerEntity->GetSaveOwnedEntitiesAsExternalFiles());

			verse::entity* AddedEntity = Cast<verse::entity>(AddedObject);
			
			// there might be pending external packages operations to apply here
			// For example when we move trees of entities with externals overrides 
			// we remove the external packages when the top entity is removed but we 
			// do not clear the flag to preserve intent, so we may need to recreate those
			// external pacakges when it's added back
			FForEachEntityHelper::ForEachEntityAndDescendants(AddedEntity, [](TNotNull<verse::entity*> OwnedEntity)
			{
				if (OwnedEntity->GetSaveOwnedEntitiesAsExternalFiles())
				{
					FEntityExternalObjectsOverrideHelper Helper(OwnedEntity);
					Helper.CreateExternalPackages(true);
				}
				return true;
			}, true);

		}		
	}

	virtual void NotifyRemove(UObject* Object, UObject* RemovedObject, UObject* RemovedObjectArchetype) override
	{
		if (verse::entity* OwnerEntity = Cast<verse::entity>(Object))
		{
			verse::entity* RemovedEntity = Cast<verse::entity>(RemovedObject);
			verse::entity* RemovedEntityArchetype = Cast<verse::entity>(RemovedObjectArchetype);

			// Transient entities do not need to do anything here
			// CDOs are the exception to parent == outer (see SetParentInternal): parenting them never moves them, so their owned entities' external packages are unaffected
			if (RemovedEntity->HasAnyFlags(RF_Transient | RF_ClassDefaultObject))
			{
				return;
			}
		
			if (OwnerEntity->GetSaveOwnedEntitiesAsExternalFiles())
			{
				FEntityExternalObjectsOverrideHelper Helper(OwnerEntity);
				Helper.HandleRemove(RemovedObject, RemovedObjectArchetype);
			}

			// since we're removing the entity all external owned entities need to be removed since there might 
			// not be any other callback
			UE::Entity::Private::CheckExternalEntitiesLoaded(RemovedEntity, TEXT("Removal"));
			FForEachEntityHelper::ForEachEntityAndDescendants(RemovedEntity, [](TNotNull<verse::entity*> OwnedEntity)
			{
				if (OwnedEntity->GetSaveOwnedEntitiesAsExternalFiles())
				{
					FEntityExternalObjectsOverrideHelper Helper(OwnedEntity);
					Helper.RemoveExternalPackages(true);
				}

				return true;
			}, true);
		}
	}

	virtual bool GetExternalOverrides(UObject* Object, FOverridableObjectArrayOverrides* Overrides) override
	{
		if (SavesOwnedEntitiesAsExternal(Object))
		{
			verse::entity* Entity = Cast<verse::entity>(Object);
			if (!Entity && UE::IsInstanceDataObject(Object))
			{
				// we may eventually want to acquire the overrides without needing the associated instance for the IDO
				// but right now that's how we do it
				UE::FPropertyBagRepository& Repository = UE::FPropertyBagRepository::Get();
				Entity = Cast<verse::entity>(const_cast<UObject*>(Repository.FindInstanceForDataObject(Object)));

				if (Entity)
				{
					FEntityExternalObjectsOverrideHelper Helper(Entity);
					Helper.InitializeObjectArrayOverridesFromObject(Overrides, Entity->GetClass()->FindPropertyByName(Helper.ExternalsPropertyName), Entity);
				}

				return true;
			}

			// Packages loaded with this tag skip their external entities entirely: injection did not add them as imports and nothing must load them
			const FLinkerLoad* Linker = Entity ? Entity->GetLinker() : nullptr;
			if (Linker && UE::EntityPackage::Private::ShouldSkipExternalEntities(*Linker))
			{
				FEntityExternalObjectsOverrideHelper Helper(Entity);
				Helper.RemoveSkippedExternalEntities(Overrides);
				return true;
			}

			bool bDelayOverrides = FEntityExternalObjectsOverrideHelper::ShouldDelayOverridesLoadForEntity(Entity);
			if (!bDelayOverrides)
			{
				FEntityExternalObjectsOverrideHelper Helper(Entity);
				Helper.LoadExternalEntities(Overrides, false);
			}
			
			return true;
		}

		return false;
	}

	virtual bool IsSavingExternal(UObject* Object) override
	{
		if (SavesOwnedEntitiesAsExternal(Object))
		{
			return true;
		}

		return false;
	}
};



#endif //#if WITH_EDITOR

namespace UE::Entity::Private
{
	/** Checks if Entity is derived from Archetype. */
	static bool IsEntityDerivedFromArchetype(TNotNull<const verse::entity*> Archetype, TNotNull<const verse::entity*> Entity)
	{
		TNotNull<const verse::entity*> DefaultEntity = GetDefault<verse::entity>();
				
		const UObject* Current = Entity;
		do
		{
			if (Archetype == Current)
			{
				return true;
			}

			// No need to check further than the default entity for entity archetypes.
			if (Current == DefaultEntity)
			{
				break;
			}
			
			Current = Current->GetArchetype();
		}
		while (Current);
		return false;
	}
	
	/** Checks if Entity or its descendants are derived from Archetype. */
	static bool IsEntityHierarchyDerivedFromArchetype(TNotNull<const verse::entity*> Archetype, TNotNull<const verse::entity*> Entity)
	{
		bool bIsDerived = false;
		FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [Archetype, &bIsDerived](TNotNull<const verse::entity*> Entity)
		{
			bIsDerived = IsEntityDerivedFromArchetype(Archetype, Entity);
			return !bIsDerived;
		});
		return bIsDerived;
	}

	// 0 = Allow silently, 1 = Allow but warn, 2 = Reject and error.
	enum class EComponentReparentingBehavior
	{
		Ignore = 0,
		Warn,
		Error
	};

	static int32 ComponentReparentingBehavior = 1;
	static FAutoConsoleVariableRef CVarComponentReparentingBehavior(
		TEXT("Entity.ComponentReparentingBehavior"), ComponentReparentingBehavior,
		TEXT("Controls what happens when a component is added to an entity while it still points at a different one.\n")
			TEXT("  0: allow, no logging\n")
			TEXT("  1: allow, log a warning (default)\n")
			TEXT("  2: reject and log an error"),
		ECVF_Default);

	static EComponentReparentingBehavior GetComponentReparentingBehavior()
	{
		return static_cast<EComponentReparentingBehavior>(FMath::Clamp(ComponentReparentingBehavior,
			static_cast<int32>(EComponentReparentingBehavior::Ignore),
			static_cast<int32>(EComponentReparentingBehavior::Error)));
	}

	static bool bUnregisterReparentedEntityFromPredicts = true;
	static FAutoConsoleVariableRef CVarUnregisterReparentedEntityFromPredicts(
		TEXT("SceneGraph.Predicts.UnregisterReparentedEntity"), bUnregisterReparentedEntityFromPredicts,
		TEXT("Server: an entity added under another parent is unregistered from <predicts>, with every object under it. ")
			TEXT("What clients were told these objects are, a stable name and an Iris handle, ends with the change of parent, ")
			TEXT("and whatever still leads to them registers them again as they are now.\n")
			TEXT("  0: they keep the identity they were first given, and a client goes on running <predicts> code on the instances it first resolved"),
		ECVF_Default);

	// helper function to identify if an AddComponent call would result in the component being reparented.
	// i.e. specifically moving from a valid entity to another valid entity
	static bool WouldReparentComponent(const verse::component* InComponent, const verse::entity* InCurrentEntity, const verse::entity* InTargetEntity)
	{
		if (InCurrentEntity == nullptr || InCurrentEntity == InTargetEntity)
		{
			return false;
		}

		// in some cases, like duplicating an object, the Component::Entity might be stale. We
		// want to allow parenting in that case
		if (InComponent->GetOuter() == InTargetEntity)
		{
			return false;
		}

		// during deserialization a placeholder Entity, outered to the Component can be created
		// and we want to allow parenting in that case
		if (InCurrentEntity->IsIn(InComponent))
		{
			return false;
		}

		return true;
	}

	static int32 CleanupComponentsImplementation = 1;
	static FAutoConsoleVariableRef CVarCleanupComponentsImplementation(
		TEXT("Entity.CleanupComponentsImplementation"),
		CleanupComponentsImplementation,
		TEXT("Selects how entity::Initialize removes invalid components. 0: Legacy, 1: KeyTypeArray."));

	static bool IsValidComponent(const verse::component* Component)
	{
		return IsValid(Component) && !Component->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists);
	}

	static void CleanupComponentsLegacy(TNotNull<verse::entity*> Entity)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UE::EntityComponentCleanup::RemoveInvalidComponentsLegacy);

		TSet<const verse::component*> SeenComponents;
		FEntitySerializedDataAccess::RemoveComponentByPredicate(Entity, [Entity, &SeenComponents](verse::component* Component)
		{
			if (!IsValidComponent(Component))
			{
				UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is invalid",
					*GetNameSafe(Entity), NotNullGet(Entity),
					*GetNameSafe(Component), Component);
				return true;
			}

			const TSubclassOf<verse::component> ComponentKeyType = verse::component::GetComponentKeyType(Component->GetClass());
			auto SecondComponentTypePredicate = [Entity, ComponentKeyType, Component](const verse::component* SecondComponent)
			{
				if (IsValid(SecondComponent) &&
					Component != SecondComponent &&
					!SecondComponent->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists) && // Skipping invalid classes
					SecondComponent->GetComponentKeyType() == ComponentKeyType)
				{
					UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is the same type as %ls(0x%p)",
						*GetNameSafe(Entity), NotNullGet(Entity),
						*GetNameSafe(Component), Component,
						*GetNameSafe(SecondComponent), SecondComponent);
					return true;
				}
				return false;
			};
			if (FEntitySerializedDataAccess::FindComponentByPredicate(Entity, SecondComponentTypePredicate) != nullptr)
			{
				return true;
			}

			// Recorded only after the checks above, so a repeat of a removed pointer is not treated as a duplicate
			bool bIsAlreadyInSet = false;
			SeenComponents.Add(Component, &bIsAlreadyInSet);
			if (bIsAlreadyInSet)
			{
				UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is already in the components list",
					*GetNameSafe(Entity), NotNullGet(Entity),
					*GetNameSafe(Component), Component);
				return true;
			}

			return false;
		}, /*bSkipValidCheck =*/ true);
	}

	/** Caches all key types in an array, then removes all invalids, duplicates and duplicate key types walking both arrays in parallel. */
	static void CleanupComponentsKeyTypeArray(TNotNull<verse::entity*> Entity)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(UE::EntityComponentCleanup::RemoveInvalidComponentsKeyTypeArray);

		struct FComponentEntry
		{
			const verse::component* Component = nullptr;
			const UClass* KeyType = nullptr;
		};
		
		constexpr bool bSkipValidCheck = true;

		TArray<FComponentEntry, TInlineAllocator<32>> Entries;
		Entries.Reserve(FEntitySerializedDataAccess::GetNumComponents(Entity));
		FEntitySerializedDataAccess::ForEachComponent(Entity, [&Entries](verse::component* Component)
		{
			Entries.Add({ Component, IsValidComponent(Component) ? Component->GetComponentKeyType().Get() : nullptr });
			return EIteration::Continue;
		}, bSkipValidCheck);

		int32 Index = 0;
		FEntitySerializedDataAccess::RemoveComponentByPredicate(Entity, [Entity, &Entries, &Index](verse::component* Component)
		{
			const int32 CurrentIndex = Index++;
			check(Entries[CurrentIndex].Component == Component);

			const UClass* KeyType = Entries[CurrentIndex].KeyType;
			if (!KeyType)
			{
				UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is invalid",
					*GetNameSafe(Entity), NotNullGet(Entity),
					*GetNameSafe(Component), Component);
				return true;
			}

			for (int32 OtherIndex = CurrentIndex + 1; OtherIndex < Entries.Num(); ++OtherIndex)
			{
				const auto& [OtherComponent, OtherKeyType] = Entries[OtherIndex];
				if (OtherComponent == Component)
				{
					UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is already in the components list",
						*GetNameSafe(Entity), NotNullGet(Entity),
						*GetNameSafe(Component), Component);
					return true;
				}
				
				if (OtherKeyType == KeyType)
				{
					UE_LOGF(LogEntity, Log, "Entity '%ls(0x%p)' Removing component %ls(0x%p) as it is the same type as %ls(0x%p)",
						*GetNameSafe(Entity), NotNullGet(Entity),
						*GetNameSafe(Component), Component,
						*GetNameSafe(OtherComponent), OtherComponent);
					return true;
				}
			}

			return false;
		}, bSkipValidCheck);
	}

	static void CleanupComponents(TNotNull<verse::entity*> Entity)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::CleanupComponents);
		if (CleanupComponentsImplementation == 1)
		{
			CleanupComponentsKeyTypeArray(Entity);
		}
		else
		{
			CleanupComponentsLegacy(Entity);
		}
	}

#if WITH_EDITOR
	/**
	 * Tracks active cook-save detachments on the game thread so that overlapping cook saves
	 * (e.g. UPackage::SaveAsync or UPackage::SaveConcurrent saving multiple streaming cells
	 * sharing a prefab CDO or an outer entity) keep external packages detached until the last
	 * overlapping save completes PostSaveRoot.
	 */
	struct FExternalPackageCookDetachTracker
	{
		static FExternalPackageCookDetachTracker& Get()
		{
			static FExternalPackageCookDetachTracker Instance;
			return Instance;
		}

		void BeginRootSave(const verse::entity* RootEntity)
		{
			check(IsInGameThread());
			++ActiveRootSaveCounts.FindOrAdd(TObjectKey<const verse::entity>(RootEntity), 0);
		}

		/** Returns false if PostSaveRoot was called without a matching PreSaveRoot (e.g. UPackage::SaveConcurrent after failed ValidatePackage). */
		bool EndRootSave(const verse::entity* RootEntity)
		{
			check(IsInGameThread());
			const TObjectKey<const verse::entity> Key(RootEntity);
			if (int32* Count = ActiveRootSaveCounts.Find(Key))
			{
				if (--(*Count) == 0)
				{
					ActiveRootSaveCounts.Remove(Key);
				}
				return true;
			}
			return false;
		}

		void Detach(verse::entity* Entity)
		{
			check(IsInGameThread());
			const TObjectKey<const verse::entity> Key(Entity);
			if (int32* Count = DetachCounts.Find(Key))
			{
				++(*Count);
			}
			else if (Entity->IsPackageExternal())
			{
				DetachCounts.Add(Key, 1);
				Entity->DetachExternalPackage();
			}
		}

		void DetachIfEditorOnly(verse::entity* Entity)
		{
			check(IsInGameThread());
			const TObjectKey<const verse::entity> Key(Entity);
			if (int32* Count = DetachCounts.Find(Key))
			{
				++(*Count);
			}
			else if (const UPackage* ExternalPackage = Entity->GetExternalPackage(); ExternalPackage && ExternalPackage->HasAnyPackageFlags(PKG_EditorOnly))
			{
				DetachCounts.Add(Key, 1);
				Entity->DetachExternalPackage();
			}
		}

		void Reattach(verse::entity* Entity)
		{
			check(IsInGameThread());
			const TObjectKey<const verse::entity> Key(Entity);
			if (int32* Count = DetachCounts.Find(Key))
			{
				if (--(*Count) == 0)
				{
					DetachCounts.Remove(Key);
					Entity->ReattachExternalPackage();
				}
			}
		}

		/** Returns true when this is the first active cook save entering the CDO (so its subtree must be detached). */
		bool EnterCDO(const verse::entity* PrefabCDO)
		{
			check(IsInGameThread());
			int32& Count = ActiveCDOSaveCounts.FindOrAdd(TObjectKey<const verse::entity>(PrefabCDO), 0);
			return ++Count == 1;
		}

		/** Returns true when this is the last active cook save leaving the CDO (so its subtree must be reattached). */
		bool LeaveCDO(const verse::entity* PrefabCDO)
		{
			check(IsInGameThread());
			const TObjectKey<const verse::entity> Key(PrefabCDO);
			if (int32* Count = ActiveCDOSaveCounts.Find(Key))
			{
				if (--(*Count) == 0)
				{
					ActiveCDOSaveCounts.Remove(Key);
					return true;
				}
			}
			return false;
		}

	private:
		TMap<TObjectKey<const verse::entity>, int32> ActiveRootSaveCounts;
		TMap<TObjectKey<const verse::entity>, int32> DetachCounts;
		TMap<TObjectKey<const verse::entity>, int32> ActiveCDOSaveCounts;
	};

	static verse::entity* FindArchetypeCDO(TNotNull<const verse::entity*> Entity)
	{
		if (const verse::entity* Archetype = Cast<verse::entity>(Entity->GetArchetype()))
		{
			// Discrete prefab children (e.g. House.Door whose archetype is Default__House_C:Door) have a
			// non-CDO archetype; walk up to its outermost CDO so the whole prefab hierarchy (including
			// sibling CDO subobjects imported via GetCDOSubobjects) is detached.
			if (verse::entity* PrefabCDO = Cast<verse::entity>(Archetype->GetOutermostObject()))
			{
				if (PrefabCDO != Entity->GetOutermostObject()
					&& PrefabCDO->HasAllFlags(RF_ClassDefaultObject)
					&& PrefabCDO->GetClass() != verse::entity::StaticClass())
				{
					return PrefabCDO;
				}
			}
		}
		return nullptr;
	}

	static void PreSaveFromRootInternal(TNotNull<verse::entity*> Entity, FObjectPreSaveRootContext ObjectSaveContext)
	{
		FExternalPackageCookDetachTracker& Tracker = FExternalPackageCookDetachTracker::Get();

		if (Entity->HasAllFlags(RF_ClassDefaultObject))
		{
			if (!Tracker.EnterCDO(Entity))
			{
				return;
			}
		}

		if (verse::entity* PrefabCDO = FindArchetypeCDO(Entity))
		{
			PreSaveFromRootInternal(PrefabCDO, ObjectSaveContext);
		}

		FEntitySerializedDataAccess::ForEachOwnedEntity(Entity, [&Tracker, &ObjectSaveContext](verse::entity* OwnedEntity)
		{
			PreSaveFromRootInternal(OwnedEntity, ObjectSaveContext);
			Tracker.Detach(OwnedEntity);
			return EIteration::Continue;
		});
	}

	static void PostSaveFromRootInternal(TNotNull<verse::entity*> Entity, FObjectPostSaveRootContext ObjectSaveContext)
	{
		FExternalPackageCookDetachTracker& Tracker = FExternalPackageCookDetachTracker::Get();

		if (Entity->HasAllFlags(RF_ClassDefaultObject))
		{
			if (!Tracker.LeaveCDO(Entity))
			{
				return;
			}
		}

		if (verse::entity* PrefabCDO = FindArchetypeCDO(Entity))
		{
			PostSaveFromRootInternal(PrefabCDO, ObjectSaveContext);
		}

		FEntitySerializedDataAccess::ForEachOwnedEntity(Entity, [&Tracker, &ObjectSaveContext](verse::entity* OwnedEntity)
		{
			PostSaveFromRootInternal(OwnedEntity, ObjectSaveContext);
			Tracker.Reattach(OwnedEntity);
			return EIteration::Continue;
		});
	}
#endif // WITH_EDITOR
} // UE::Entity::Private

namespace verse {

	static bool bAccelerateSceneEventSend = true;
	static FAutoConsoleVariableRef CVarbAccelerateSceneEventSend(
		TEXT("Entity.AccelerateSceneEventSend"), bAccelerateSceneEventSend,
		TEXT("Whether to use Entity Registry to accelerate Scene Event send functions."));

	static bool bUseComponentOperationLinks = true;
	static FAutoConsoleVariableRef CVarUseComponentOperationLinks(
		TEXT("Entity.UseComponentOperationLinks"),
		bUseComponentOperationLinks,
		TEXT("Whether entity::GetComponentByClass and entity::GetComponents follow the links between the pending component operations of an entity, instead of visiting every pending operation."));

/**
 * Types of operations that could be requested on the entity that could affect its life cycle.
 * Those operations rely on a queue when they are nested which gets flushed when leaving the highest scope.
 */
enum class EEntityOperationType : uint8
{
	Entity,
	Component,
	Lambda,
	Unset
};

/**
 * Whether an entity or component operation adds or removes its object. Lambda operations leave it Unset.
 */
enum class EEntityOperationAction : uint8
{
	Add,
	Remove,
	Unset
};

/**
 * Indicates the mode in which the operation must be executed.
 * Default mode is 'Single' which implies that the action affects a single entity.
 * In some cases we have multiple entities involved in the operation and we must rebuild a list
 * before executing the operation to respect the order of actions.
 */
enum class EEntityOperationMode : uint8
{
	Single,
	BatchInProgress,
	BatchDone
};

static const TCHAR* LexToString(const EEntityOperationType EntityOperationType)
{
	switch (EntityOperationType)
	{
	case EEntityOperationType::Entity:			return TEXT("Entity");
	case EEntityOperationType::Component:		return TEXT("Component");
	case EEntityOperationType::Lambda:			return TEXT("Lambda");
	default:
		ensureMsgf(false, TEXT("Unhandled operation type: %d"), EnumToUnderlyingType(EntityOperationType));
	}

	return TEXT("Unhandled operation type");
}

static const TCHAR* LexToString(const EEntityOperationAction EntityOperationAction)
{
	switch (EntityOperationAction)
	{
	case EEntityOperationAction::Add:			return TEXT("Add");
	case EEntityOperationAction::Remove:		return TEXT("Remove");
	case EEntityOperationAction::Unset:			return TEXT("Unset");
	default:
		ensureMsgf(false, TEXT("Unhandled operation action: %d"), EnumToUnderlyingType(EntityOperationAction));
	}

	return TEXT("Unhandled operation action");
}

/**
 * Fetches the notifications required newly added entities, or components, based on the current entity notification status
 * @param bOutShouldNotifyInitialize Output parameters set to 'true' of 'Initialize' should be notified, set to false otherwise
 * @param bOutShouldNotifyAddedToScene Output parameters set to 'true' of 'AddedToScene' should be notified, set to false otherwise
 * @param bOutShouldNotifyBeginSimulation Output parameters set to 'true' of 'BeginSimulation' should be notified, set to false otherwise
 */
static void GetRequiredNotifications(const EEntityNotificationState State, bool& bOutShouldNotifyInitialize, bool& bOutShouldNotifyAddedToScene, bool& bOutShouldNotifyBeginSimulation)
{
	bOutShouldNotifyBeginSimulation =
		State == EEntityNotificationState::BeginningSimulation
		|| State == EEntityNotificationState::BeganSimulation;

	bOutShouldNotifyAddedToScene =
		bOutShouldNotifyBeginSimulation
		|| State == EEntityNotificationState::AddingToScene
		|| State == EEntityNotificationState::AddedToScene
		|| State == EEntityNotificationState::EndingSimulation
		|| State == EEntityNotificationState::EndedSimulation;

	bOutShouldNotifyInitialize =
		bOutShouldNotifyAddedToScene
		|| State == EEntityNotificationState::Initializing
		|| State == EEntityNotificationState::Initialized
		|| State == EEntityNotificationState::RemovingFromScene
		|| State == EEntityNotificationState::RemovedFromScene;
}

/**
 * Struct holding pending operations for a given entity
 */
struct FEntityPendingOperation
{
	explicit FEntityPendingOperation(TNotNull<UObject*> InObject, const EEntityOperationType InType, const EEntityOperationAction InAction, const EEntityOperationMode InMode = EEntityOperationMode::Single)
		: Object(InObject)
		, Type(InType)
		, Action(InAction)
		, Mode(InMode)
	{
	}

	explicit FEntityPendingOperation(const EEntityOperationType InType, const EEntityOperationAction InAction, const EEntityOperationMode InMode = EEntityOperationMode::Single)
		: Type(InType)
		, Action(InAction)
		, Mode(InMode)
	{
	}

	explicit FEntityPendingOperation(TFunction<void(TNotNull<entity*> Entity)>&& InLambda, const EEntityOperationMode InMode = EEntityOperationMode::Single)
		: Lambda(MakeUnique<TFunction<void(TNotNull<entity*> Entity)>>(MoveTemp(InLambda)))
		, Type(EEntityOperationType::Lambda)
		, Mode(InMode)
	{
	}

	FEntityPendingOperation(FEntityPendingOperation&& Other)
		: Lambda(MoveTemp(Other.Lambda))
		, Object(Other.Object)
		, Type(Other.Type)
		, Action(Other.Action)
		, Mode(Other.Mode)
		, NextPendingOperationIndex(Other.NextPendingOperationIndex)
		, PrevPendingOperationIndex(Other.PrevPendingOperationIndex)
	{
	}

	FEntityPendingOperation(const FEntityPendingOperation& Other) = delete;
	FEntityPendingOperation& operator=(const FEntityPendingOperation& Other) = delete;

	bool operator ==(const FEntityPendingOperation& Other) const
	{
		return Object == Other.Object && Type == Other.Type && Action == Other.Action;
	}

	TUniquePtr<TFunction<void(TNotNull<entity*> Entity)>> Lambda;
	UObject* Object = nullptr;
	EEntityOperationType Type = EEntityOperationType::Unset;
	EEntityOperationAction Action = EEntityOperationAction::Unset;
	EEntityOperationMode Mode = EEntityOperationMode::Single;

	// Links between the component operations (Add and Remove) of one FEntityOperationList: the index of the next and the
	// previous component operation in PendingOperations, INDEX_NONE at either end. Lambda and entity operations are never linked.
	// Set only by FEntityOperationList::Queue(); FEntityOperationList::StartNextOperation() reads them.
	int32 NextPendingOperationIndex = INDEX_NONE;
	int32 PrevPendingOperationIndex = INDEX_NONE;
};

/**
 * Struct holding nested operation count and all pending operations for a given entity
 */
struct FEntityOperationList
{
	TNotNull<entity*> Entity;
	TArray<FEntityPendingOperation> PendingOperations;

	// Index of the first operation that has not started executing
	int32 CurrOperationIndex = 0;

	// Ends of the links between the component operations, maintained by Queue() and StartNextOperation().
	// Index of the first component operation that has not started executing, or INDEX_NONE when there is none.
	int32 FirstComponentOperationIndex = INDEX_NONE;
	// Index of the most recently queued component operation, or INDEX_NONE before the first one.
	// It may already have started: no component operation is pending when CurrOperationIndex is past it.
	int32 LastComponentOperationIndex = INDEX_NONE;

	int8 OpenScopeCount = 0;

	void Queue(FEntityPendingOperation&& Operation)
	{
		UE_LOGF(LogEntity, Verbose, "Entity '%ls(0x%p)' --> Queuing '%ls %ls'", *GetNameSafe(Entity), (entity*)Entity, LexToString(Operation.Action), LexToString(Operation.Type));
		PendingOperations.Emplace(MoveTemp(Operation));

		if (Operation.Type == EEntityOperationType::Component)
		{
			FEntityPendingOperation& LastOperation = PendingOperations.Last();
			const int32 LastOperationIndex = PendingOperations.Num() - 1;
			if (FirstComponentOperationIndex == INDEX_NONE)
			{
				FirstComponentOperationIndex = LastOperationIndex;
			}
			else if (ensure(PendingOperations.IsValidIndex(LastComponentOperationIndex)))
			{
				PendingOperations[LastComponentOperationIndex].NextPendingOperationIndex = LastOperationIndex;
			}
			LastOperation.PrevPendingOperationIndex = LastComponentOperationIndex;
			LastComponentOperationIndex = LastOperationIndex;
		}
	}

	FEntityPendingOperation StartNextOperation()
	{
		FEntityPendingOperation Operation = MoveTemp(PendingOperations[CurrOperationIndex++]);
		if (Operation.Type == EEntityOperationType::Component)
		{
			FirstComponentOperationIndex = Operation.NextPendingOperationIndex;
		}
		return Operation;
	}
};

/**
 * Struct holding operations for all entities
 */
struct FAllEntityOperationLists
{
	~FAllEntityOperationLists()
	{
		ensureMsgf(AllOperationLists.IsEmpty(), TEXT("Expecting the entity operation list to be emptied before destruction"));
	}

	FEntityOperationList& GetOrCreateOperationListForEntity(TNotNull<entity*> Entity)
	{
		FEntityOperationList* Operations = GetOperationListForEntity(Entity);
		if (Operations == nullptr)
		{
			Operations = new FEntityOperationList{ Entity };
			AllOperationLists.Add(Operations);
		}

		return *Operations;
	}

	FEntityOperationList* GetOperationListForEntity(TNotNull<const entity*> Entity) const
	{
		const TNotNull<FEntityOperationList*>* Operations = AllOperationLists.FindByPredicate([Entity](const FEntityOperationList* Existing)
		{
			return Existing->Entity == Entity;
		});
		return Operations ? (FEntityOperationList*)(*Operations) : nullptr;
	}

	bool RemoveOperationListForEntity(TNotNull<FEntityOperationList*> Operations)
	{
		return AllOperationLists.RemoveSingleSwap(Operations, EAllowShrinking::No) == 1;
	}

	TArray<TNotNull<FEntityOperationList*>> AllOperationLists;
};
thread_local FAllEntityOperationLists* GEntityOperationLists;

/**
 * Helper to queue a new operation for a given entity
 * This should only be called when the entity already has pending operations
 * (i.e., HasPendingOperations returns true) otherwise it will assert.
 */
void QueueOperationForEntity(entity* Entity, FEntityPendingOperation&& EntityPendingOperation)
{
	checkf(GEntityOperationLists != nullptr, TEXT("GPendingOperations must be assigned before calling QueueOperationForEntity"));
	GEntityOperationLists->GetOrCreateOperationListForEntity(Entity).Queue(MoveTemp(EntityPendingOperation));
}

/**
 * Helper to query if a given entity has a specific operation already queued.
 */
bool IsOperationPendingForEntity(const entity* Entity, FEntityPendingOperation&& Operation)
{
	if (GEntityOperationLists == nullptr)
	{
		return false;
	}

	if (const FEntityOperationList* ExistingOperations = GEntityOperationLists->GetOperationListForEntity(Entity))
	{
		for (int32 OperationIndex = ExistingOperations->CurrOperationIndex; OperationIndex < ExistingOperations->PendingOperations.Num(); ++OperationIndex)
		{
			if (ExistingOperations->PendingOperations[OperationIndex] == Operation)
			{
				return true;
			}
		}
	}

	return false;
}

/**
 * Helper to execute a visitor on all pending operations for a given entity.
 * The visitor takes a const FEntityPendingOperation& and returns EIteration::Continue to keep iterating or EIteration::Break to stop.
 */
template<typename VisitorType>
void ForEachEntityOperation(TNotNull<const entity*> Entity, VisitorType&& Visitor)
{
	static_assert(std::is_invocable_r_v<EIteration, VisitorType&, const FEntityPendingOperation&>, "Visitor must take a const FEntityPendingOperation& and return an EIteration.");

	if (GEntityOperationLists == nullptr)
	{
		return;
	}

	for (TNotNull<const FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
	{
		if (Operations->Entity == Entity)
		{
			for (int32 OperationIndex = Operations->CurrOperationIndex; OperationIndex < Operations->PendingOperations.Num(); ++OperationIndex)
			{
				const FEntityPendingOperation& PendingOperation = Operations->PendingOperations[OperationIndex];
				if (Visitor(PendingOperation) == EIteration::Break)
				{
					return;
				}
			}
			break;
		}
	}
}

/**
 * Helper to execute a visitor on all pending operations in reverse for a given entity.
 * The visitor takes a const FEntityPendingOperation& and returns EIteration::Continue to keep iterating or EIteration::Break to stop.
 */
template<typename VisitorType>
void ForEachEntityOperationReverse(TNotNull<const entity*> Entity, VisitorType&& Visitor)
{
	static_assert(std::is_invocable_r_v<EIteration, VisitorType&, const FEntityPendingOperation&>, "Visitor must take a const FEntityPendingOperation& and return an EIteration.");

	if (GEntityOperationLists == nullptr)
	{
		return;
	}

	for (TNotNull<const FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
	{
		if (Operations->Entity == Entity)
		{
			for (int32 OperationIndex = Operations->PendingOperations.Num() - 1; OperationIndex >= Operations->CurrOperationIndex; --OperationIndex)
			{
				const FEntityPendingOperation& PendingOperation = Operations->PendingOperations[OperationIndex];
				if (Visitor(PendingOperation) == EIteration::Break)
				{
					return;
				}
			}
			break;
		}
	}
}

/**
 * Helper to execute a visitor on all pending component operations for a given entity.
 * Follows the Component Operation Links, or falls back to iterating over all the pending operations when Entity.UseComponentOperationLinks is off.
 * The visitor takes a const FEntityPendingOperation& and returns EIteration::Continue to keep iterating or EIteration::Break to stop.
 */
template<typename VisitorType>
void ForEachPendingComponentOperation(TNotNull<const entity*> Entity, VisitorType&& Visitor)
{
	static_assert(std::is_invocable_r_v<EIteration, VisitorType&, const FEntityPendingOperation&>, "Visitor must take a const FEntityPendingOperation& and return an EIteration.");

	if (GEntityOperationLists == nullptr)
	{
		return;
	}

	// Fall back to visiting every pending operation when the links are off.
	if (!bUseComponentOperationLinks)
	{
		ForEachEntityOperation(Entity, [&Visitor](const FEntityPendingOperation& PendingOperation) -> EIteration
		{
			if (PendingOperation.Type == EEntityOperationType::Component)
			{
				return Visitor(PendingOperation);
			}

			return EIteration::Continue;
		});
		return;
	}

	for (TNotNull<const FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
	{
		if (Operations->Entity == Entity)
		{
			// If no component operation was ever queued, or the current operation index is past the last one queued,
			// there is nothing to visit, return early
			if (Operations->CurrOperationIndex > Operations->LastComponentOperationIndex)
			{
				break;
			}

			int32 OperationIndex = Operations->FirstComponentOperationIndex;
			while (OperationIndex != INDEX_NONE)
			{
				const FEntityPendingOperation& PendingOperation = Operations->PendingOperations[OperationIndex];
				if (ensure(PendingOperation.Type == EEntityOperationType::Component))
				{
					if (Visitor(PendingOperation) == EIteration::Break)
					{
						return;
					}
					OperationIndex = PendingOperation.NextPendingOperationIndex;
				}
				else
				{
					UE_LOGF(LogEntity, Warning, "Component Operation Links resolve to an invalid operation with type: %ls", LexToString(PendingOperation.Type));
					break;
				}
			}
			break;
		}
	}
}

/**
 * Helper to execute a visitor on all pending component operations in reverse for a given entity.
 * Follows the Component Operation Links, or falls back to iterating over all the pending operations when Entity.UseComponentOperationLinks is off.
 * The visitor takes a const FEntityPendingOperation& and returns EIteration::Continue to keep iterating or EIteration::Break to stop.
 */
template<typename VisitorType>
void ForEachPendingComponentOperationReverse(TNotNull<const entity*> Entity, VisitorType&& Visitor)
{
	static_assert(std::is_invocable_r_v<EIteration, VisitorType&, const FEntityPendingOperation&>, "Visitor must take a const FEntityPendingOperation& and return an EIteration.");

	if (GEntityOperationLists == nullptr)
	{
		return;
	}

	// Fall back to visiting every pending operation when the links are off.
	if (!bUseComponentOperationLinks)
	{
		ForEachEntityOperationReverse(Entity, [&Visitor](const FEntityPendingOperation& PendingOperation) -> EIteration
		{
			if (PendingOperation.Type == EEntityOperationType::Component)
			{
				return Visitor(PendingOperation);
			}

			return EIteration::Continue;
		});
		return;
	}

	for (TNotNull<const FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
	{
		if (Operations->Entity == Entity)
		{
			// If no component operation was ever queued, or the current operation index is past the last one queued,
			// there is nothing to visit, return early
			if (Operations->CurrOperationIndex > Operations->LastComponentOperationIndex)
			{
				break;
			}

			int32 OperationIndex = Operations->LastComponentOperationIndex;
			while (OperationIndex >= Operations->CurrOperationIndex)
			{
				const FEntityPendingOperation& PendingOperation = Operations->PendingOperations[OperationIndex];
				if (ensure(PendingOperation.Type == EEntityOperationType::Component))
				{
					if (Visitor(PendingOperation) == EIteration::Break)
					{
						return;
					}
					OperationIndex = PendingOperation.PrevPendingOperationIndex;
				}
				else
				{
					UE_LOGF(LogEntity, Warning, "Component Operation Links resolve to an invalid operation with type: %ls", LexToString(PendingOperation.Type));
					break;
				}
			}
			break;
		}
	}
}

/**
 * Helper to query if a given entity has a specific component operation queued that has not started executing.
 * Follows the links between the component operations instead of visiting every pending operation, unless Entity.UseComponentOperationLinks is off.
 */
static bool IsComponentOperationPendingForEntity(TNotNull<const entity*> Entity, FEntityPendingOperation&& Operation)
{
	checkSlow(Operation.Type == EEntityOperationType::Component);
	if (!bUseComponentOperationLinks)
	{
		return IsOperationPendingForEntity(Entity, MoveTemp(Operation));
	}

	bool bIsPending = false;
	ForEachPendingComponentOperation(Entity, [&Operation, &bIsPending](const FEntityPendingOperation& PendingOperation)
	{
		bIsPending = PendingOperation == Operation;

		// Stop at the first match
		return bIsPending ? EIteration::Break : EIteration::Continue;
	});
	return bIsPending;
}

/**
 * Helper to execute a functor on the operation list of a given entity if it has one.
 * @note: When passing a null EntityToProcess to flush all remaining operations, it is expected that no other scopes are open.
 * 		  We verify this by checking the OpenScopeCount on the FEntityOperationList of each of the remaining entities.
 */
void ProcessEntityPendingOperations(const entity* EntityToProcess, TFunctionRef<void(TNotNull<entity*>, const FEntityPendingOperation&, TArray<TNotNull<entity*>>& BatchedEntities)> Functor)
{
	checkf(GEntityOperationLists != nullptr, TEXT("Expecting the pointer to the pending operations to be valid when calling this method"));

	// null EntityToProcess means to flush all pending operations
	if (!EntityToProcess)
	{
		for (TNotNull<FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
		{
			checkf(Operations->OpenScopeCount == 0, TEXT("All scopes should be closed before flushing the remaining operations"));

			// Make sure nobody else messes around with the operation list
			Operations->OpenScopeCount++;

			TArray<TNotNull<entity*>> BatchedEntities;
			while (Operations->CurrOperationIndex < Operations->PendingOperations.Num())
			{
				const FEntityPendingOperation PendingOperation = Operations->StartNextOperation();
				Functor(Operations->Entity, PendingOperation, BatchedEntities);
			}

			checkf(Operations->OpenScopeCount == 1, TEXT("Something wrong in the processing of pending operations"));
			delete Operations;
		}
		GEntityOperationLists->AllOperationLists.Empty();
		return;
	}

	for (TNotNull<FEntityOperationList*> Operations : GEntityOperationLists->AllOperationLists)
	{
		if (Operations->Entity == EntityToProcess)
		{
			// Decrement reference scope count after processing to prevent scoped operations created to try to flush
			if (Operations->OpenScopeCount > 1)
			{
				Operations->OpenScopeCount--;
				break;
			}

			TArray<TNotNull<entity*>> BatchedEntities;
			// Iterate on the pending operations within the window CurrOperationIndex to MaxOperationIndex.
			// As there is a possibility that executing the functor might schedule more pending operations, we
			// don't want to go in an infinite loop, and just get out after processing till MaxOperationIndex.
			const int32 MaxOperationIndex = Operations->PendingOperations.Num();
			while (Operations->CurrOperationIndex < MaxOperationIndex)
			{
				const FEntityPendingOperation PendingOperation = Operations->StartNextOperation();
				Functor(Operations->Entity, PendingOperation, BatchedEntities);
			}

			// If new operations have not been scheduled
			if (Operations->PendingOperations.Num() == MaxOperationIndex)
			{
				// Let's cleanup the pending list for this entity
				verifyf(GEntityOperationLists->RemoveOperationListForEntity(Operations), TEXT("Expecting the removal to always succeed"));
				delete Operations;
			}
			else
			{
				// If we get here it is because new operations were queued up and that is because some sub-entity scope was not closed yet.
				// They will be flushed when all scope are closed, but we need to decrement the open scope count to tell this scope is now closed.
				Operations->OpenScopeCount--;
			}
			break;
		}
	}
}

/** 
 * Scope around an entity operation that sets then notification state to <state>ing when it starts and to
 * <state>ed when it completes. It also handles the processing of pending operations that might be queued in the process.
 * Usage:
 *		FScopedEntityOperation ScopedOperation(*this, EEntityNotificationState::Initializing, EEntityNotificationState::Initialized);
 */
struct FScopedEntityOperation
{
	FScopedEntityOperation() = delete;

	/** Handle notifications done on the entity, like BeginningSimulation */
	explicit FScopedEntityOperation(TNotNull<entity*> Entity, const EEntityNotificationState ScopeBeginState, const EEntityNotificationState ScopeEndState)
		: Entity(Entity)
		, ScopeEndState(ScopeEndState)
		, PreviousNotificationState(Entity->NotificationState)
		, NotificationStateForReentranceToRestore(Entity->NotificationStateForReentrance)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FScopedEntityOperation::Begin);
		OldGPendingOperations = GEntityOperationLists;
		GEntityOperationLists = GEntityOperationLists ? GEntityOperationLists : &PendingOperations;
		Indent = GEntityOperationLists->GetOrCreateOperationListForEntity(Entity).OpenScopeCount++;

		UE_LOGF(LogEntity, Verbose, "Entity '%ls(0x%p)' -->%*ls%ls", *Entity->GetName(), static_cast<entity*>(Entity), Indent*NumSpacesPerIndent, TEXT(" "),
			Entity->NotificationState == ScopeBeginState
			? *FString::Printf(TEXT("BeginOp: %s"), *UEnum::GetValueAsString(Entity->NotificationState))
			: *FString::Printf(TEXT("BeginOp: %s -> %s"), *UEnum::GetValueAsString(Entity->NotificationState), *UEnum::GetValueAsString(ScopeBeginState)));

		Entity->NotificationState = ScopeBeginState;
	}

	/** Handle actions done on the entity, like RemovingEntity */
	explicit FScopedEntityOperation(TNotNull<entity*> Entity, const EEntityNotificationState ActionState)
		: FScopedEntityOperation(Entity, ActionState, Entity->NotificationState)
	{
		// The NotificationStateForReentrance is only use when performing actions.
		// Actions are not really making the NotificationState progress to a new one,
		// but while performing them we need to know what the state was before.
		// This is also important for re-entrance, we only want to capture it when we open the first scope, 
		// otherwise we should just use what was already set.
		if (Entity->NotificationStateForReentrance == EEntityNotificationState::Unset)
		{
			Entity->NotificationStateForReentrance = PreviousNotificationState;
		}
	}

	~FScopedEntityOperation()
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(FScopedEntityOperation::End);
		UE_LOGF(LogEntity, Verbose, "Entity '%ls(0x%p)' -->%*ls%ls",
			*Entity->GetName(), static_cast<entity*>(Entity), Indent*NumSpacesPerIndent, TEXT(" "), Entity->NotificationState == ScopeEndState
			? *FString::Printf(TEXT("EndOp: %s"), *UEnum::GetValueAsString(Entity->NotificationState))
			: *FString::Printf(TEXT("EndOp: %s -> %s"), *UEnum::GetValueAsString(Entity->NotificationState), *UEnum::GetValueAsString(ScopeEndState)));

		Entity->NotificationState = ScopeEndState;
		checkf(Entity->NotificationStateForReentrance != EEntityNotificationState::Unset || NotificationStateForReentranceToRestore == EEntityNotificationState::Unset, TEXT("Something worng in the restore logic of the notification state"));
		Entity->NotificationStateForReentrance = NotificationStateForReentranceToRestore;
		Entity->ProcessPendingOperations(Entity);

		// The last scope should flush all operations if they were done on entities that didn't have an opened scope
		if (OldGPendingOperations == nullptr && !PendingOperations.AllOperationLists.IsEmpty())
		{
			entity::ProcessPendingOperations(nullptr);
		}

		GEntityOperationLists = OldGPendingOperations;
	}

	FAllEntityOperationLists PendingOperations;
	TNotNull<entity*> Entity;
	FAllEntityOperationLists* OldGPendingOperations = nullptr;
	EEntityNotificationState ScopeEndState;
	static constexpr uint8 NumSpacesPerIndent = 3;
	uint8 Indent = 0;
	EEntityNotificationState PreviousNotificationState = EEntityNotificationState::Unset;
	EEntityNotificationState NotificationStateForReentranceToRestore = EEntityNotificationState::Unset;
};


/*************************
* entity
**************************/

ENTITY_IMPL();

#if WITH_EDITOR
void verse::entity::OnObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap)
{
	// TedsVerseEntityFields: collect Verse-typed pairs to retarget in one batch.
	// This plugin has no EntityFramework dependency, so the Verse filter is done here
	// on the caller side. The bulk call below registers compat rows for all newly
	// reinstanced objects, then delegates relation retargeting to the plugin.
	TMap<UObject*, UObject*> VersePairsForRetarget;
	VersePairsForRetarget.Reserve(OldToNewInstanceMap.Num());

	for (TPair<UObject*, UObject*> Pair : OldToNewInstanceMap)
	{
		UObject* NewObject = Pair.Value;
		UObject* OldObject = Pair.Key;

		// skip over objects that got trashed
		if (NewObject && NewObject->HasAnyFlags(RF_MirroredGarbage))
		{
			continue;
		}

		// Checking both Old and New covers nullability (Old destroyed, or New null).
		if ((OldObject && (Cast<verse::entity>(OldObject) || Cast<verse::component>(OldObject)))
			|| (NewObject && (Cast<verse::entity>(NewObject) || Cast<verse::component>(NewObject))))
		{
			VersePairsForRetarget.Add(OldObject, NewObject);
		}

		if (verse::entity* Entity = Cast<verse::entity>(NewObject))
		{
			if (Entity->GetSaveOwnedEntitiesAsExternalFiles())
			{
				// Validate the modified op got carried along
				ensureAlwaysMsgf(FEntityExternalObjectsOverrideHelper::HasExternalOverrideOperation(Entity), TEXT("entity %s has a missing Externalize override operation in it's override set"), *Entity->GetFullName());

				// Transfer all UOverrideRemovePlaceholder from the old outer to the new outer, since they're merely outered to the object
				// they're removing an object into they won't be carried along during reinstantiation
				
				// Accumulate in an array since we can't modify the object tables while iterating 
				TArray<UOverrideRemovePlaceholder*> PlaceHoldersToRename;
				ForEachObjectWithOuter(OldObject, [&PlaceHoldersToRename](UObject* Inner)
				{
					if (UOverrideRemovePlaceholder* PlaceHolder = Cast<UOverrideRemovePlaceholder>(Inner))
					{
						PlaceHoldersToRename.Add(PlaceHolder);
					}
				});

				for (UOverrideRemovePlaceholder* PlaceHolder : PlaceHoldersToRename)
				{ 
					// Reinstantiation will mark those as garbage and wipe RF_Standalone since they appear unused, undo that
					PlaceHolder->SetFlags(RF_Standalone); 
					PlaceHolder->ClearGarbage();
					// Place the object under the new outer
					PlaceHolder->Rename(nullptr, Entity, REN_DoNotDirty|REN_DontCreateRedirectors);
				}

				// Newly added entities in the prefab will not be externally packaged in their instances
				// that externalize their owned entities, fix this here 
				FEntityExternalObjectsOverrideHelper Helper(Entity);
				FEntitySerializedDataAccess::ForEachOwnedEntity(Entity, [Entity, &Helper](verse::entity* OwnedEntity) -> EIteration 
				{
					if (!OwnedEntity->IsPackageExternal())
					{
						// All owned entities must be externally packaged fix it up if not up to date
						Helper.CreateExternalObjectPackage(OwnedEntity, false);
					}
					return EIteration::Continue;
				});

			}
		}
	}
	
	using namespace UE::Editor::DataStorage;
	ICompatibilityProvider* DataStorageCompatibility = GIsEditor ? GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName) : nullptr;
	if (DataStorageCompatibility)
	{
		if (UE::Entity::TEDS::Private::EntityTedsRowDestroyStrategy() == EEntityTedsRowReinstanceDestroyStrategy::PostReinstancing)
		{
			// AddCompatibleObject is idempotent; this call and the one in Initialize() can race
			// non-deterministically. Both are needed: CDOs may skip Initialize() entirely when
			// not under a simulation_entity.
			for (TPair<UObject*, UObject*> Pair : VersePairsForRetarget)
			{
				UObject* NewObject = Pair.Value;
				if (NewObject)
				{
					DataStorageCompatibility->AddCompatibleObject(NewObject);
				}
			}
			
			if (UE::EntityEditor::VerseFields::IsEnabled())
			{
				UE::EntityEditor::VerseFields::OnObjectsReinstancedForVerseRows(VersePairsForRetarget);
			}
		}
		
		// PostReinstancing: remove old rows here (single deterministic removal point via the global OnObjectsReinstanced delegate).
		if (UE::Entity::TEDS::Private::EntityTedsRowDestroyStrategy() == EEntityTedsRowReinstanceDestroyStrategy::PostReinstancing)
		{
			using namespace UE::Editor::DataStorage;

			for (const TPair<UObject*, UObject*>& Pair : OldToNewInstanceMap)
			{
				UObject* OldObject = Pair.Key;
				if (OldObject == nullptr)
				{
					continue;
				}

				if (verse::entity* OldEntity = Cast<verse::entity>(OldObject))
				{
					// Mirror entity::TearDownForReInstantiation's row cleanup so the
					// row state stays consistent regardless of which strategy fires.
					DataStorageCompatibility->RemoveCompatibleObject(OldEntity);
				}
				if (verse::component* OldComponent = Cast<verse::component>(OldObject))
				{
					DataStorageCompatibility->RemoveCompatibleObject(OldComponent);
				}
			}
		}
	}
}

FDelegateHandle entity::ObjectsReInstantiatedHandle;
FEntityPropertyArrayExternalOverrideHandler* entity::Handler = nullptr;

void entity::RegisterClassHandlers()
{
	static FEntityPropertyArrayExternalOverrideHandler StaticHandler;
	check(Handler == nullptr);
	Handler = &StaticHandler;
	FPropertyArrayExternalObjectHandler::Get().RegisterHandler(UBaseEntity::StaticClass(), GetOwnedEntitiesPropertyFName(), Handler);

	ObjectsReInstantiatedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddStatic(&OnObjectsReInstantiated);
}

void entity::UnregisterClassHandlers()
{
	FPropertyArrayExternalObjectHandler::Get().UnregisterHandler(Handler);
	Handler = nullptr;
	FCoreUObjectDelegates::OnObjectsReinstanced.Remove(ObjectsReInstantiatedHandle);
}

#endif

entity::entity()
{
#if WITH_EDITOR
	// For now, we don't allow entities with the RF_Public flag, unless we're loading entities saved before this change, in such case the flag will be cleared for the entity and all subobjects in entity::Serialize.
	// This isn't fatal per-se, but it's important to keep consistency and reduce the package export tables.
	ensureMsgf(!HasAnyFlags(RF_Public) || HasAnyFlags(RF_NeedLoad | RF_WasLoaded | RF_ClassDefaultObject | RF_DefaultSubObject | RF_ArchetypeObject), TEXT("Creating public entity \"%s\": entities should not be public"), *GetName());
#endif // WITH_EDITOR

	FOverridableManager::Get().Enable(this);

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE_AUTORTFM_ONCOMMIT(this)
	{
		UE::Entity::CSVStats::OnEntityCreated(this);
	};
#endif // (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
}

bool entity::IsRootEntity() const
{
	return false;
}

entity* entity::GetRootEntity()
{
	const entity* ConstThis = this;
	return const_cast<entity*>(ConstThis->GetRootEntity());
}

const entity* entity::GetRootEntity() const
{
	const entity* CurrentEntity = this;
	while (CurrentEntity && !CurrentEntity->IsRootEntity())
	{
		CurrentEntity = CurrentEntity->GetParentNative();
	}
	return CurrentEntity;
}

TOptional<TNonNullPtr<entity>> entity::GetParent()
{
	entity* ParentEntity = GetParentNative();
	return ParentEntity ? TOptional<TNonNullPtr<entity>>(ParentEntity) : NullOpt;
}

void entity::AddEntities(TArray<TNonNullPtr<entity>> const& NewChildEntities)
{
	AddEntitiesWithAccess(NewChildEntities, {});
}

void entity::AddEntities(TArray<TNonNullPtr<verse::entity>> const& NewChildEntities, Einternal_access_specifier Specifier)
{
	AddEntitiesWithAccess(NewChildEntities, Specifier == Einternal_access_specifier::Public ? EVerseAccessLevel::Public : EVerseAccessLevel::EpicInternal);
}

void entity::AddEntitiesWithAccess(TArray<TNonNullPtr<entity>> const& NewChildEntities, TOptional<EVerseAccessLevel> AccessLevel)
{
	TArray<const TNotNull<entity*>> ValidatedNewChildEntities;
	ValidatedNewChildEntities.Reserve(NewChildEntities.Num());

	for (const TNonNullPtr<entity>& NewChild : NewChildEntities)
	{
		if (!NewChild.IsInitialized())
		{
			UE_LOGF(LogEntity, Error, "%s: '%ls(0x%p)' is attempting to add an uninitialized entity ptr. Will be skipped.'", __FUNCTION__, *GetName(), this);
			continue;
		}

		if (!NewChild->IsValidParent(this))
		{
			if (verse::CVarRestrictedEntityMoveIsRuntimeError.GetValueOnAnyThread())
			{
				RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal, TEXT("%hs: '%s(0x%p)' is attempting to add the entity %s(0x%p) that is restricted and cannot be moved.'"), __FUNCTION__, *GetName(), this, *NewChild->GetName(), NewChild.Get());
			}
			else
			{
				UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' is attempting to add the entity %ls(0x%p) that is restricted and cannot be moved. Will be skipped.'", __FUNCTION__, *GetName(), this, *NewChild->GetName(), NewChild.Get());
			}

			continue;
		}

		ValidatedNewChildEntities.Add(NewChild);
	}

	if (ValidatedNewChildEntities.Num())
	{
		AddEntitiesNative(ValidatedNewChildEntities, AccessLevel);
	}
}

void entity::RemoveFromParent()
{
	RemoveFromParentInternal();
}

bool entity::RemoveFromParentNative()
{
	return RemoveFromParentInternal() != entity::EOperationResult::Failed;
}

entity::EOperationResult entity::RemoveFromParentInternal()
{
	if (entity* CurrentParent = GetParentNative())
	{
		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);
		return CurrentParent->RemoveEntityInternal(this);
	}

	return EOperationResult::Failed;
}

TArray<TNonNullPtr<entity>> entity::GetEntities() const
{
	TArray<TNonNullPtr<entity>> Results;
	GetEntities(Results, EEntityIterationFlags::IncludePending, UE::AccessSpecifier::GetCallerVersePath());
	return Results;
}

TArray<TNonNullPtr<entity>> entity::GetEntitiesInternal() const
{
	TArray<TNonNullPtr<entity>> Results;
	GetEntities(Results);
	return Results;
}

void entity::GetEntities(TArray<TNonNullPtr<entity>>& Results, EEntityIterationFlags Flags) const
{
	GetEntitiesImpl(Results, Flags, nullptr);
}

void entity::GetEntities(TArray<TNonNullPtr<entity>>& Results, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath& CallerPath) const
{
	GetEntitiesImpl(Results, Flags, &CallerPath);
}

void entity::GetEntitiesImpl(TArray<TNonNullPtr<entity>>& Results, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath) const
{
	const bool bEnforceAccessSpecifiers = CallerPath && CVarEnforceAccessSpecifiers.GetValueOnAnyThread();
	const bool bSkipValidCheck = !!(Flags & EEntityIterationFlags::SkipValidCheck);
	const bool bIncludePending = !!(Flags & EEntityIterationFlags::IncludePending);

	Results.Reserve(FEntitySerializedDataAccess::GetNumOwnedEntities(this));
	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [&Results, CallerPath, bSkipValidCheck, bEnforceAccessSpecifiers](entity* Entity)
	{
		if (bSkipValidCheck && !IsValid(Entity))
		{
			return EIteration::Continue;
		}
	
		if (bEnforceAccessSpecifiers && !Entity->IsDirectlyAccessible(*CallerPath))
		{
			return EIteration::Continue;
		}
		
		Results.Emplace(Entity);
		return EIteration::Continue;
	}
	, bSkipValidCheck);

	if (bIncludePending)
	{
		// Look for all pending operations that could affect the results
		ForEachEntityOperation(this, [&Results, CallerPath, bEnforceAccessSpecifiers](const FEntityPendingOperation& Operation)
		{
			if (Operation.Type != EEntityOperationType::Entity)
			{
				return EIteration::Continue;
			}
			switch (Operation.Action)
			{
			case EEntityOperationAction::Add:
				if (entity* PendingEntity = CastChecked<entity>(Operation.Object))
				{
					if (!bEnforceAccessSpecifiers || PendingEntity->IsDirectlyAccessible(*CallerPath))
					{
						Results.Emplace(PendingEntity);
					}
				}
				break;
			case EEntityOperationAction::Remove:
				if (entity* PendingEntity = CastChecked<entity>(Operation.Object))
				{
					Results.Remove(PendingEntity);
				}
				break;
			default:
				break;
			}
			// Keep iterating to next pending operation
			return EIteration::Continue;
		});
	}
}

int32 entity::GetEntityNum() const
{
	return FEntitySerializedDataAccess::GetNumOwnedEntities(this);
}

bool entity::ContainsEntity(TNotNull<const entity*> Entity) const
{
	return FEntitySerializedDataAccess::ContainsOwnedEntity(this, NotNullGet(Entity));
}

TOptional<TNonNullPtr<component>> entity::GetComponent(verse::castable_subtype<component> ComponentType)
{
	// Finding the caller walks the stack, so it's only done when enforcement needs it.
	if (!CVarEnforceAccessSpecifiers.GetValueOnAnyThread())
	{
		if (component* FoundComponent = GetComponentByClass(ComponentType.AsUEClassChecked()))
		{
			return TNonNullPtr{FoundComponent};
		}
		return NullOpt;
	}
	return GetComponent(ComponentType, UE::AccessSpecifier::GetCallerVersePath());
}

TOptional<TNonNullPtr<component>> entity::GetComponent(verse::castable_subtype<component> ComponentType, const UE::Core::FWeakVersePath& CallerPath)
{
	const UClass* ComponentClass = ComponentType.AsUEClassChecked();
	component* FoundComponent = GetComponentByClass(ComponentClass);
	if (!FoundComponent)
	{
		return NullOpt;
	}

	if (!CVarEnforceAccessSpecifiers.GetValueOnAnyThread())
	{
		return TNonNullPtr{FoundComponent};
	}

	if (FoundComponent->IsDirectlyAccessible(CallerPath))
	{
		return TNonNullPtr{FoundComponent};
	}

	// Uniqueness is per key type, so a base type query can have other matches; return the first one the caller can see.
	TArray<TNonNullPtr<component>> AccessibleComponents;
	GetComponents(AccessibleComponents, EEntityIterationFlags::IncludePending, CallerPath);
	for (const TNonNullPtr<component>& Component : AccessibleComponents)
	{
		if (Component->IsA(ComponentClass))
		{
			return Component;
		}
	}

	return NullOpt;
}

TArray<TNonNullPtr<component>> entity::GetComponents() const
{
	TArray<TNonNullPtr<component>> Results;
	GetComponents(Results, EEntityIterationFlags::IncludePending, UE::AccessSpecifier::GetCallerVersePath());
	return Results;
}

TArray<TNonNullPtr<component>> entity::GetComponentsInternal() const
{
	TArray<TNonNullPtr<component>> Results;
	GetComponents(Results);
	return Results;
}

void entity::GetComponents(TArray<TNonNullPtr<component>>& Results, EEntityIterationFlags Flags) const
{
	GetComponentsImpl(Results, Flags, nullptr);
}

void entity::GetComponents(TArray<TNonNullPtr<component>>& Results, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath& CallerPath) const
{
	GetComponentsImpl(Results, Flags, &CallerPath);
}

void entity::GetComponentsImpl(TArray<TNonNullPtr<component>>& Results, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath) const
{
	const bool bEnforceAccessSpecifiers = CallerPath && CVarEnforceAccessSpecifiers.GetValueOnAnyThread();
	bool bSkipValidCheck = !!(Flags & EEntityIterationFlags::SkipValidCheck);
	if (!bSkipValidCheck)
	{
		// NULL/invalid entries are removed in entity::Initialize() - but this method might be called beforehand
		bSkipValidCheck = NotificationState == EEntityNotificationState::Created;
	}
	const bool bIncludePending = !!(Flags & EEntityIterationFlags::IncludePending);

	Results.Reserve(FEntitySerializedDataAccess::GetNumComponents(this));
	FEntitySerializedDataAccess::ForEachComponent(this, [&Results, CallerPath, bSkipValidCheck, bEnforceAccessSpecifiers](component* Component)
	{
		if (bSkipValidCheck && !IsValid(Component))
		{
			return EIteration::Continue;
		}
		
		if (bEnforceAccessSpecifiers && !Component->IsDirectlyAccessible(*CallerPath))
		{
			return EIteration::Continue;
		}
		
		Results.Emplace(Component);
		return EIteration::Continue;
	}, bSkipValidCheck);

	if (bIncludePending)
	{
		// Look for all pending operations that could affect the results
		auto ApplyPendingOperation = [&Results, CallerPath, bEnforceAccessSpecifiers](const FEntityPendingOperation& Operation) -> EIteration
		{
			if (Operation.Type != EEntityOperationType::Component)
			{
				return EIteration::Continue;
			}

			switch (Operation.Action)
			{
			case EEntityOperationAction::Add:
			{
				component* PendingComponent = CastChecked<component>(Operation.Object);

				if (!bEnforceAccessSpecifiers || PendingComponent->IsDirectlyAccessible(*CallerPath))
				{
					Results.Emplace(PendingComponent);
				}
			}
			break;
			case EEntityOperationAction::Remove:
			{
				component* PendingComponent = CastChecked<component>(Operation.Object);
				Results.Remove(PendingComponent);
			}
			break;
			default:
				break;
			}

			return EIteration::Continue;
		};

		if (bUseComponentOperationLinks)
		{
			ForEachPendingComponentOperation(this, ApplyPendingOperation);
		}
		else
		{
			ForEachEntityOperation(this, ApplyPendingOperation);
		}
	}
}

int32 entity::GetComponentNum() const
{
	return FEntitySerializedDataAccess::GetNumComponents(this);
}

bool entity::ContainsComponent(TNotNull<const component*> Component) const
{
	return FEntitySerializedDataAccess::ContainsComponent(this, NotNullGet(Component));
}

void entity::AddComponents(TArray<TNonNullPtr<verse::component>> const& NewComponents)
{
	AddComponentsWithAccess(NewComponents, {});
}

void entity::AddComponents(TArray<TNonNullPtr<verse::component>> const& NewComponents, Einternal_access_specifier Specifier)
{
	AddComponentsWithAccess(NewComponents, Specifier == Einternal_access_specifier::Public ? EVerseAccessLevel::Public : EVerseAccessLevel::EpicInternal);
}

void entity::AddComponentsWithAccess(TArray<TNonNullPtr<component>> const& NewComponents, TOptional<EVerseAccessLevel> AccessLevel)
{
	TArray<TNotNull<component*>> NewComponentsArray;
	NewComponentsArray.Reserve(NewComponents.Num());
	for (TNonNullPtr<component> NewComponent : NewComponents)
	{
		NewComponentsArray.Emplace(NewComponent);
	}
	AddComponentsNative(NewComponentsArray, AccessLevel);
}

void entity::RemoveComponents(TArray<TNonNullPtr<component>> const& ComponentsToRemove)
{
	TArray<TNotNull<component*>> ComponentsArray;
	ComponentsArray.Reserve(ComponentsToRemove.Num());
	for (TNonNullPtr<component> ComponentToRemove : ComponentsToRemove)
	{
		ComponentsArray.Emplace(ComponentToRemove);
	}
	RemoveComponentsInternal(ComponentsArray);
}

bool entity::RemoveComponentsNative(TArrayView<const TNotNull<component*>> ComponentsToRemove)
{
	return RemoveComponentsInternal(ComponentsToRemove) != verse::entity::EOperationResult::Failed;
}

void entity::BeginDestroy()
{
#if WITH_EDITOR
	using namespace UE::Editor::DataStorage;
	ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
	if (DataStorageCompatibility)
	{
		DataStorageCompatibility->RemoveCompatibleObject(this);
	}

	// Note that this can't be done in the destructor because in the case of editor shutdown,
	// UTypedElementRegistry might end up completing its destruction before our entity. BeginDestroy, 
	// however, will be called before any objects in that garbage pass get fully destroyed.
	UE::EntityTypedElementSupport::DestroyTypedElementHandleForEntity(this);
#endif // WITH_EDITOR

#if (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)
	UE_AUTORTFM_ONCOMMIT(this)
	{
		UE::Entity::CSVStats::OnEntityDestroyed(this);
	};
#endif // (CSV_PROFILER_STATS && !UE_BUILD_SHIPPING)

	// Safety net: free the Mass aggregator state if the entity is destroyed without going through Uninitialize.
	UE::SceneGraphAPI::Mass::ResetMassState(this);

	Super::BeginDestroy();
}

IMPLEMENT_FSTRUCTUREDARCHIVE_SERIALIZER(entity)

void entity::Serialize(FArchive& Ar)
{
	Ar.UsingCustomVersion(FFortniteSeasonBranchObjectVersion::GUID);
	Ar.UsingCustomVersion(FFortniteMainBranchObjectVersion::GUID);

	Super::Serialize(Ar);

	if (Ar.IsLoading())
	{
		FEntitySerializedDataAccess::CleanOwnedComponents(this);
		FEntitySerializedDataAccess::CleanOwnedEntities(this);

#if WITH_EDITOR
		// Clear the RF_Public on load.
		if (!IsTemplate())
		{
			const bool bIsFixingPublicEntityComponentsAndSubobjects = (Ar.CustomVer(FFortniteMainBranchObjectVersion::GUID) < FFortniteMainBranchObjectVersion::FixPublicEntityComponentsAndSubobjects);

			TArray<UObject*> SubObjectStack({ this });
			while (!SubObjectStack.IsEmpty())
			{
				UObject* SubObject = SubObjectStack.Pop();

				if (SubObject->HasAnyFlags(RF_Public))
				{
					SubObject->ClearFlags(RF_Public);
					UE_LOGF(LogEntity, Verbose, "Clearing public flag on '%ls' (reason: %ls).", *SubObject->GetPathName(GetOuter()), bIsFixingPublicEntityComponentsAndSubobjects ? TEXT("deprecation") : TEXT("invalid"));
				}

				ForEachObjectWithOuter(SubObject, [&SubObjectStack](UObject* Object)
				{
					if (!Cast<entity>(Object))
					{
						SubObjectStack.Push(Object);
					}
				}, EGetObjectsFlags::None);
			}
		}	
#endif // WITH_EDITOR
	}

	if (Ar.IsSaving())
	{
	#if WITH_EDITOR		
		if (bSaveOwnedEntitiesAsExternalFiles)
		{
			// validate we have the externalize override op (objects in the transient packages are pretty trashed)
			ensureAlwaysMsgf(FEntityExternalObjectsOverrideHelper::HasExternalOverrideOperation(this) || GetPackage() == GetTransientPackage(), TEXT("entity %s has a missing Externalize override operation in it's override set"), *GetFullName());
		}
	#endif // WITH_EDITOR
	}
}

void entity::PostLoad()
{
	Super::PostLoad();
#if WITH_EDITOR	
	if (const FLinkerLoad* Linker = GetLinker())
	{
		UE::EntityPackage::Private::RecordSkippingExternalEntities(*Linker);
	}

	// RF_HasDynamicImports triggers the importing of external entities during loading, much earlier than this. Only take the legacy path based on bSaveOwnedEntitiesAsExternalFiles if RF_HasDynamicImports is not present.
	if (!HasAnyFlags(RF_HasDynamicImports))
	{
	    if (!IsTemplate())
	    {
		    // In PIE, PostLoad gets called but we already properly duplicated entities, so no need to do this (no linker in PIE).
		    if (FLinkerLoad* OuterLinker = GetLinker(); OuterLinker && !UE::EntityPackage::Private::ShouldSkipExternalEntities(*OuterLinker))
		    {
			    const bool IsLoadingPreSceneGraphExternalOwnedEntities = OuterLinker->CustomVer(FFortniteSeasonBranchObjectVersion::GUID) < FFortniteSeasonBranchObjectVersion::SceneGraphExternalOwnedEntities;
			    			    
			    if  ((GetSaveOwnedEntitiesAsExternalFiles() && FEntityExternalObjectsOverrideHelper::ShouldDelayOverridesLoadForEntity(this))	// Load external entities if we saved them this way and are still using the legacy load path (only Adds on root entities supported)
				     || (IsRootEntity() && IsLoadingPreSceneGraphExternalOwnedEntities))	// Load external entities if loading legacy maps saved before was bSaveOwnedEntitiesAsExternalFiles was introduced (only Adds on root entities supported)
			    {
				    FOverridableObjectArrayOverrides Overrides;
				    FEntityExternalObjectsOverrideHelper Helper(this);
				    Helper.LoadExternalEntities(&Overrides, true);
			    }
		    }
	    }
	
		if (bSaveOwnedEntitiesAsExternalFiles)
		{
			// Upgrade this entity to the dynamic import mechanism for its next load, if it is saved.
			// Must be sure to do this AFTER the above block of code which loads using the old path, through LoadPackageAsync
			SetFlags(RF_HasDynamicImports);
		}
	}
#endif // WITH_EDITOR

#if WITH_EDITOR || DO_CHECK
	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [this](entity* Entity)
	{
#if WITH_EDITOR
		Entity->ConditionalPostLoad();
#endif // WITH_EDITOR
#if DO_CHECK
		Entity->ValidateParent(this);
#endif // DO_CHECK
		return EIteration::Continue;
	});
#endif // WITH_EDITOR || DO_CHECK

	// NULL/invalid entries will be removed later on in entity::Initialize() - this allows them through here.
	constexpr bool bSkipValidCheck = true;

	/** Needed to fix up component backpointers to this entity as there might some data where it was not saved. */
	FEntitySerializedDataAccess::ForEachComponent(this, [this](component* Component)
	{
		if (Component)
		{
			// Always setting it here, as we might have old saved prefab that will have this ptr set because they are inheriting from the CDO,
			// which that code will have set it for them, but it was never saved on its instances.
			Component->InitializeEntityPropertyInternal(this);
		}
		return EIteration::Continue;
	},
	bSkipValidCheck);
}

void entity::PostLoadSubobjects(FObjectInstancingGraph* OuterInstanceGraph)
{
	Super::PostLoadSubobjects(OuterInstanceGraph);

#if WITH_EDITOR
	if (IsPackageExternal() && !IsTemplate())
	{
		if (FLinkerLoad* OuterLinker = GetLinker(); OuterLinker && !UE::EntityPackage::Private::ShouldSkipExternalEntities(*OuterLinker))
		{
			entity* ParentEntity = CastChecked<entity>(GetOuter());

			// must check the linker version on the parent entity since externals might have been saved with a newer version but it's not them when enable this behavior
			const bool IsLoadingPreSceneGraphExternalOwnedEntities = ParentEntity->GetLinker()->CustomVer(FFortniteSeasonBranchObjectVersion::GUID) < FFortniteSeasonBranchObjectVersion::SceneGraphExternalOwnedEntities;

			if ((ParentEntity->GetSaveOwnedEntitiesAsExternalFiles() && FEntityExternalObjectsOverrideHelper::ShouldDelayOverridesLoadForEntity(ParentEntity))  //Delay loaded entities are always adds due to it being the only behavior supported in that mode (either load triggered from PostLoad or loading of externals through RF_HasDynamicImports before full override support)
				|| (ParentEntity->IsRootEntity() && IsLoadingPreSceneGraphExternalOwnedEntities))	// Load external entities if loading  
			{
				UE::SceneGraphAPI::AddEntity(ParentEntity, this);
			}
		}
	}

	// Apply externalization to owned entities that are new (if they we're added in our archetype we never got the chance to externalize them)
	if (GetSaveOwnedEntitiesAsExternalFiles())
	{
		bool bHadDynamicImportsFlag = HasAnyFlags(RF_HasDynamicImports);
		FEntityExternalObjectsOverrideHelper Helper(this);
		Helper.PostLoadAndSubObjectInstanceFixUp();

		// Maintain RF_HasDynamicImports in the same state so entity::PostLoad can do it's deprecation
		if (!bHadDynamicImportsFlag)
		{
			ClearFlags(RF_HasDynamicImports);
		}
	}

	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [this](entity* Entity)
	{
		Entity->ConditionalPostLoadSubobjects();
		return EIteration::Continue;
	});
#endif // WITH_EDITOR
}

bool entity::IsAsset() const
{
	if (IsPackageExternal())
	{
		if (IsRunningCookCommandlet())
		{
			// During cooking, entities will be moved either into the map or streaming packages.
			return false;
		}
		else if (HasAllFlags(RF_Transient | RF_Standalone))
		{
			// Return true for deleted entity placeholders to show up as deleted in save dialogs.
			return true;
		}
		else if (!IsValidChecked(this))
		{
			// Return true even even if not valid, in order to show up as deleted in save dialogs.
			return true;
		}
		else if (!HasAnyFlags(RF_Transient) && !GetClass()->HasAnyClassFlags(CLASS_Optional))
		{
			UPackage* ObjectPackage = GetExternalPackage();
			return !ObjectPackage->HasAnyFlags(RF_Transient) && !ObjectPackage->HasAnyPackageFlags(PKG_PlayInEditor);
		}
	}

	return Super::IsAsset();
}

/**
 *	When an external entity changes name or outer, we need to create a new corresponding package, and potentially create a dummy object in the 
 *  old package if we didn't ask to create a redirector.
  */
bool entity::Rename(const TCHAR* NewName, UObject* NewOuter, ERenameFlags Flags)
{
	const bool bRenameTest = !!(Flags & REN_Test);
	const UObject* OldOuter = GetOuter();
	const bool bChangingOuter = NewOuter && (NewOuter != OldOuter);

	// Do not check template as they get moved to transient packages during reinstantiation
	if (bChangingOuter && !IsTemplate() && NewOuter != GetTransientPackage())
	{
		if (!NewOuter->IsA<entity>() && !NewOuter->IsA<UPackage>())
		{
			checkf(bRenameTest, TEXT("Expecting the new outer %s(0x%p) to be an entity or a package"), *GetNameSafe(NewOuter), NewOuter);
			return false;
		}

		if (const entity* OldParent = Cast<entity>(OldOuter))
		{
			if (FEntitySerializedDataAccess::ContainsOwnedEntity(OldParent, this))
			{
				checkf(bRenameTest, TEXT("Upon rename, Entity %s(0x%p) should not be in the list of entities of %s(0x%p)"),*GetNameSafe(this), this, *GetNameSafe(OldParent), OldParent);
				return false;
			}
		}
	}

#if WITH_EDITOR
	const FName OldName = GetFName();
	const bool bShouldDirty = !(Flags & REN_DoNotDirty);
	const bool bChangingName = NewName && FName(NewName) != OldName;
	const bool bCreateRedirector = !(Flags & REN_DontCreateRedirectors);
	const bool bIsValid = IsValidChecked(this);
	const bool bWasAsset = IsAsset();

	// HandleRename below renames the packages of the external entities in memory only
	if (!bRenameTest && !GIsReinstancing && bChangingName)
	{
		UE::Entity::Private::CheckExternalEntitiesLoaded(this, TEXT("Rename"));
	}
#endif	

	const bool bResult = Super::Rename(NewName, NewOuter, Flags);

#if WITH_EDITOR
	// A preview moves entities back where they were before it ends, so their packages stay as authored.
	if (!bRenameTest && !GIsReinstancing && (bChangingName || bChangingOuter)
		&& !::UE::SceneGraphUtil::IsInEditorPreviewWrites(this) && !(NewOuter && ::UE::SceneGraphUtil::IsInEditorPreviewWrites(NewOuter)))
	{
		Modify(bShouldDirty);

		// Only create an external package for the renamed entity if:
		//	- the entity is valid (it will be invalid if deleted).
		//  - the entity is not being reinstantiated.
		//	- the entity is outered to an entity with owned entities saved as external.
		const entity* ParentEntity = Cast<entity>(GetOuter());
		const bool bCreateExternalPackage = bIsValid && ParentEntity && ParentEntity->GetSaveOwnedEntitiesAsExternalFiles() && UE::EntityPackage::ShouldCreateEntityPackage(this);

		bool bPackageChanged = false;

		if (UPackage* ExternalPackage = GetExternalPackage())
		{
			// Reset linker exports on the external package
			ResetLinkerExports(ExternalPackage);

			if (!bCreateRedirector 
				&& !ExternalPackage->HasAllPackagesFlags(PKG_NewlyCreated) ) // newly created packages aren't on disk, so there's no need to create the dummy entity in them, they'll just get GCed 
			{
				// Create a dummy entity in the old package for deleted entities so it gets properly deleted on save
				UObject* DummyEntityOuter = FEntityExternalObjectsOverrideHelper::GetEmptyPackageDummyEntityOuter(this, OldOuter);
				FExternalObjectsOverrideHelper::CreateDeletePlaceholder(DummyEntityOuter, verse::entity::StaticClass(), OldName, ExternalPackage);
			}

			// Detach from the external package
			SetExternalPackage(nullptr);

			bPackageChanged = true;
		}

		if (bCreateExternalPackage)
		{
			UPackage* EntityPackage = UE::EntityPackage::CreateEntityPackage(this);
			SetExternalPackage(EntityPackage);

			bPackageChanged = true;
		}

		if (bPackageChanged)
		{
			// The registry still lists the asset of a package taken over from a pending delete, and AssetCreated would flag it newly created
			if (IsAsset() && !bWasAsset && GetPackage()->HasAnyPackageFlags(PKG_NewlyCreated))
			{
				FAssetRegistryModule::AssetCreated(this);
			}
			MarkPackageDirty();
		}

		if (bChangingName)
		{
			// This will move handle external inner packages that need to be renamed to match the new name of their outer
			FEntityExternalObjectsOverrideHelper Helper(this);
			Helper.HandleRename(this);
		}
	}
#endif

	return bResult;
}

bool entity::IsSupportedForNetworking() const
{
	return true;
}

#if	WITH_EDITOR
void entity::PreRenameFromRoot(const FWorldRenameFromRootContext& RenameContext)
{
}

void entity::PostRenameFromRoot(const FWorldRenameFromRootContext& RenameContext)
{
	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [](entity* Entity)
	{
		if (Entity->IsPackageExternal())
		{
			// An entity that gets no package of its own (PIE) moves into the world package rather than keep the old one.
			UPackage* EntityPackage = nullptr;
			if (UE::EntityPackage::ShouldCreateEntityPackage(Entity))
			{
				EntityPackage = UE::EntityPackage::CreateEntityPackage(Entity);
			}
			Entity->SetExternalPackage(EntityPackage);
		}
		return EIteration::Continue;
	});
}
#endif

void entity::PreSaveFromRoot(FObjectPreSaveRootContext ObjectSaveContext)
{
#if WITH_EDITOR
	if (ObjectSaveContext.IsCooking())
	{
		using namespace UE::Entity::Private;
		FExternalPackageCookDetachTracker& Tracker = FExternalPackageCookDetachTracker::Get();
		Tracker.BeginRootSave(this);

		// When saving a detached root entity (such as a streaming cell root whose outer stays in another
		// package), PackageHarvester imports its outer chain and each outer's class CDO subobjects.
		for (entity* OuterEntity = Cast<entity>(GetOuter()); OuterEntity; OuterEntity = Cast<entity>(OuterEntity->GetOuter()))
		{
			Tracker.DetachIfEditorOnly(OuterEntity);
			if (entity* OuterPrefabCDO = FindArchetypeCDO(OuterEntity))
			{
				PreSaveFromRootInternal(OuterPrefabCDO, ObjectSaveContext);
			}
		}

		PreSaveFromRootInternal(this, ObjectSaveContext);
	}
#endif
}

void entity::PostSaveFromRoot(FObjectPostSaveRootContext ObjectSaveContext)
{
#if WITH_EDITOR
	if (ObjectSaveContext.IsCooking())
	{
		using namespace UE::Entity::Private;
		FExternalPackageCookDetachTracker& Tracker = FExternalPackageCookDetachTracker::Get();
		if (!Tracker.EndRootSave(this))
		{
			return;
		}

		PostSaveFromRootInternal(this, ObjectSaveContext);

		for (entity* OuterEntity = Cast<entity>(GetOuter()); OuterEntity; OuterEntity = Cast<entity>(OuterEntity->GetOuter()))
		{
			if (entity* OuterPrefabCDO = FindArchetypeCDO(OuterEntity))
			{
				PostSaveFromRootInternal(OuterPrefabCDO, ObjectSaveContext);
			}
			Tracker.Reattach(OuterEntity);
		}
	}
#endif
}

UWorld* entity::GetWorld() const
{
	return World.Get();
}

ULevel* entity::GetLevel() const
{
	const entity* Current = this;

	// Special case for archetype objects that were added to a level (e.g. in the prefab editor).
	// CDOs do not change their outer when reparenting, so we need to find the first non-archetype entity for this query.
	while (Current->HasAnyFlags(RF_ArchetypeObject))
	{
		Current = Current->GetParentNative();
		if (!Current)
		{
			// Must be a CDO that is not in a level.
			return nullptr;
		}
	}
	
	if (const entity* Root = Current->GetRootEntity())
	{
		if (ULevel* Level = Root->GetTypedOuter<ULevel>())
		{
			return Level;
		}
	}

	// We require all entities in a level to have a root entity, so this entity must not be in a level.
	return nullptr;
}

void entity::Initialize(entity* InParent)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::Initialize);

#if WITH_EDITOR
	using namespace UE::Editor::DataStorage;
#endif // WITH_EDITOR

	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	checkf(NotificationState == EEntityNotificationState::Created || 
		NotificationState == EEntityNotificationState::Uninitialized || 
		NotificationState == EEntityNotificationState::ReInstantiated, TEXT("Entity is in an unexpected state (%s) to call this method. Name=(%s), Owner=(%s)"), *UEnum::GetValueAsString(NotificationState), *GetFullName(), *GetFullNameSafe(InParent));
#if WITH_EDITOR
	
	ICoreProvider* DataStorageInterface = GIsEditor ? GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName) : nullptr;
	ICompatibilityProvider* DataStorageCompatibility = GIsEditor ? GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName) : nullptr;
	
	RowHandle ExistingRow = InvalidRowHandle;
	if (DataStorageCompatibility != nullptr && DataStorageInterface != nullptr)
	{
		ExistingRow = DataStorageCompatibility->FindRowWithCompatibleObject(this);
		if (DataStorageInterface->IsRowAvailable(ExistingRow))
		{
			// We currently register entities in TEDS on Initialize() but don't unregister them on Uninitialize(). This means that any entity
			// that is uninitialized and initialized again does not give TEDS any notification. This flow happens in a few places and can lead
			// to data changes in the entity, so we manually add the sync tag to make sure the TEDS processors that sync entity data are run.
			DataStorageInterface->AddColumn<FTypedElementSyncFromWorldTag>(ExistingRow);
		}
		else
		{
			ExistingRow = DataStorageCompatibility->AddCompatibleObject(this);
		}
		
		// Component rows persist across uninitialize/initialize just like the entity row, so we have to add the sync tag to each child component too
		FEntitySerializedDataAccess::ForEachComponent(this, [DataStorageInterface, DataStorageCompatibility](component* Component)
		{
			if (IsValid(Component))
			{
				const RowHandle ComponentRow = DataStorageCompatibility->FindRowWithCompatibleObject(Component);
				if (DataStorageInterface->IsRowAvailable(ComponentRow))
				{
					DataStorageInterface->AddColumn<FTypedElementSyncFromWorldTag>(ComponentRow);
				}
			}
			return EIteration::Continue;
		});
	}
#endif // WITH_EDITOR

	// Associate with parent
	SetParentInternal(InParent);

	////////////////////////////////////////////////////////////////////////////////////////////////////////////
	// There seems to be entities that are not resaved during cook so we need to do this even none editor builds

	// Removing invalid components, repeated references to the same component, and the one of the same type
	UE::Entity::Private::CleanupComponents(this);

	// This is used as a safety against UE-202028, force delete of a prefab creates null entries in the array of entities
	FEntitySerializedDataAccess::RemoveOwnedEntityByPredicate(this, [this](entity* Entity)
	{
		return !IsValid(Entity) || Entity->GetClass()->HasAnyClassFlags(CLASS_NewerVersionExists);
	}, /*bSkipValidCheck =*/ true);

	// There seems to be entities that are not resaved during cook so we need to do this even none editor builds
	////////////////////////////////////////////////////////////////////////////////////////////////////////////

	{
		FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::Initializing, EEntityNotificationState::Initialized);

		UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::Initialize), this);

		FEntitySerializedDataAccess::ForEachComponent(this, [this](component* Component)
		{
			Component->NotifyInitialized(this);
			return EIteration::Continue;
		});


		FEntitySerializedDataAccess::ForEachOwnedEntity(this, [this](entity* Entity)
		{
			Entity->Initialize(this);
			return EIteration::Continue;
		});
	}

#if WITH_EDITOR
	// If we had a state stored from previous uninitialization, it is no longer relevant now that
	// we are initialized again.
	SetRestoreParent(Parent.Get());
#endif // WITH_EDITOR
}

void entity::Uninitialize()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::Uninitialize);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' skipped (ReInstantiated)", __FUNCTION__, *GetName(), this);
		return;
	}
	
	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	checkf(NotificationState == EEntityNotificationState::EndedSimulation || NotificationState == EEntityNotificationState::RemovedFromScene || NotificationState == EEntityNotificationState::Initialized, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::Uninitializing, EEntityNotificationState::Uninitialized);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::Uninitialize), this);

#if WITH_EDITOR
	if (GIsEditor)
	{
		using namespace UE::Editor::DataStorage;
 
		ICoreProvider* DataStorageInterface = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (DataStorageInterface != nullptr && DataStorageCompatibility != nullptr)
		{
			// Rows stay registered after Uninitialize(), so request a sync to drop stale world data. This mirrors the sync requested in Initialize()
			RowHandle ExistingRow = DataStorageCompatibility->FindRowWithCompatibleObject(this);
			if (DataStorageInterface->IsRowAvailable(ExistingRow))
			{
				DataStorageInterface->AddColumn<FTypedElementSyncFromWorldTag>(ExistingRow);
			}
			
			// Must also add the tag to any owned components so their world can be updated as well
			FEntitySerializedDataAccess::ForEachComponent(this, [DataStorageInterface, DataStorageCompatibility](component* Component)
			{
				if (IsValid(Component))
				{
					const RowHandle ComponentRow = DataStorageCompatibility->FindRowWithCompatibleObject(Component);
					if (DataStorageInterface->IsRowAvailable(ComponentRow))
					{
						DataStorageInterface->AddColumn<FTypedElementSyncFromWorldTag>(ComponentRow);
					}
				}
				return EIteration::Continue;
			});
		}
	}
#endif // WITH_EDITOR
	
	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [](entity* Entity)
	{
		Entity->Uninitialize();
		return EIteration::Continue;
	});

	content_scope_component* ContentScopeComponent = nullptr;

	FEntitySerializedDataAccess::ForEachComponent(this, [&ContentScopeComponent](component* Component)
	{
		if (!ContentScopeComponent && Component->IsA<content_scope_component>())
		{
			ContentScopeComponent = CastChecked<content_scope_component>(Component);
		}

		Component->NotifyUninitializing();
		return EIteration::Continue;
	});

	// Free this entity's Mass aggregator state once all components have been uninitialized.
	UE::SceneGraphAPI::Mass::ResetMassState(this);

	if (ContentScopeComponent)
	{
		ContentScopeComponent->TerminateContentScope();
	}

	if (IsRootEntity())
	{
		const UE::SceneGraphAPI::FSceneGraphContext& Context = SceneGraphScope.GetContext();
		if (UContentScopeRepository* ContentScopeRepository = Context.GetContentScopeRepository(); ensure(ContentScopeRepository))
		{
			ContentScopeRepository->Unregister(this);
		}
	}

#if WITH_EDITOR
	// Clear this reference so we don't keep our parent alive after being removed.
	// During the Pre/PostEditChange scope the entity is de-initialized, so this would clear the property,
	// but PreEditChange resets it after the de-initialization is finished, so we can safely clear it here.
	SetRestoreParent(nullptr);
#endif // WITH_EDITOR
}

entity* entity::GetParentInternal() const
{
#if WITH_EDITOR
	// The parent cache follows the outer in every editor world, preview included, so it is still consistent once a preview ends.
	if (UE::SceneGraphUtil::IsEntityInEditorWorld(this))
	{
		checkf(!Parent.IsValid() || Parent.Get() == GetOuter() // Parent should be unset or equal to Outer.
			|| HasAnyFlags(RF_ClassDefaultObject) // Ignore the check for CDOs, since they may be temporarily added to worlds for editing.
			|| (HasAnyFlags(RF_ArchetypeObject) && GIsReinstancing), // Ignore the check during reinstantiation, as the outer gets changed to transient package.
			TEXT("Expecting the parent in editor:%s(0x%p) to always match the outer:%s(0x%p)"),
				*GetNameSafe(Parent.Get()), Parent.Get(),
				*GetNameSafe(GetOuter()), GetOuter());
		
		if (entity* CachedParent = Parent.Get())
		{
			return CachedParent;
		}
	}
#else // WITH_EDITOR
	{
		// Not enabling this ensure because we intentionally test in unittest this case and it is expecting to return null.
		ensureMsgf(!HasAnyFlags(RF_ClassDefaultObject), TEXT("We should never need the parent of a CDO at run time"));
	}
#endif // WITH_EDITOR

	entity* OuterEntity = Cast<entity>(GetOuter());
	if (IsInitialized() || GetLifetimeState() == EEntityNotificationState::Initializing)
	{
		return OuterEntity;
	}

	if (IsValid(OuterEntity) && FEntitySerializedDataAccess::ContainsOwnedEntity(OuterEntity, this))
	{
		// If the entity is not initialized, make sure it is still contained in the outer entity
		return OuterEntity;
	}
	return nullptr;
}

void entity::SetParentInternal(entity* InParent)
{
#if WITH_EDITOR
	// The parent cache follows the outer in every editor world, preview included, so it is still consistent once a preview ends.
	if (UE::SceneGraphUtil::IsEntityInEditorWorld(this))
	{
		checkf(!Parent.IsValid() || Parent == InParent || InParent == nullptr, TEXT("The entity seems to be already associated with an other entity"));
		Parent = InParent;

		// Do not change the outer of a CDO
		if (HasAnyFlags(RF_ClassDefaultObject))
		{
			return;
		}
	}
	else
#endif // WITH_EDITOR
	{
		checkf(!HasAnyFlags(RF_ClassDefaultObject), TEXT("We should never have to change the parent of a CDO at run time"));
	}

	// Only change the outer when the specified parent is not null
	if (InParent != nullptr && GetOuter() != InParent)
	{
		// Flag this entity as reparented since it needs to be considered a new replicated object.
		if (replication_component* RepComp = GetComponentByType<replication_component>())
		{
			UE::Net::FEntityNetAccess::SetEntityReparented(RepComp);
		}

		// This should be moved to generic UObject::Rename when safe
		FObjectArchetypeHelper::InvalidateArchetypeCache(this);

		// Change the outer of this entity
		ERenameFlags RenameFlags = REN_DontCreateRedirectors;
#if WITH_EDITOR
		if (::UE::SceneGraphUtil::IsInEditorPreviewWrites(this) || ::UE::SceneGraphUtil::IsInEditorPreviewWrites(InParent))
		{
			RenameFlags |= REN_DoNotDirty;
		}
#endif // WITH_EDITOR
		Rename(nullptr, InParent, RenameFlags);

		// We need to clear the RF_WasLoaded flag so this Entity and all it's subobjects are not longer considered StableObjects via IsNameStableForNetworking
		ClearFlags(RF_WasLoaded);
		UE_LOGF(LogNetEntity, Verbose, "%s Clearing RF_WasLoaded from %ls and it's subobjects.", __FUNCTION__, *GetNameSafe(this));

		// What <predicts> told clients this entity is ends here too, as it does for every object under it.
		// With <predicts> off clients were told nothing, so there is nothing to end
		const bool bUnregisterFromPredicts = UE::Entity::Private::bUnregisterReparentedEntityFromPredicts
			&& ::Verse::CVarPredictsEnabled.GetValueOnAnyThread() != 0;
		if (bUnregisterFromPredicts)
		{
			VersePredicts().ServerUnregisterObject(this);
		}

		TArray<UObject*> SubObjects;
		GetObjectsWithOuter(this, SubObjects, EGetObjectsFlags::IncludeNestedObjects);
		for (UObject* SubObject : SubObjects)
		{
			UE_LOGF(LogNetEntity, VeryVerbose, "%s Clearing RF_WasLoaded from %ls::%ls", __FUNCTION__, *GetNameSafe(this), *GetNameSafe(SubObject));
			SubObject->ClearFlags(RF_WasLoaded);

			// Every children entity also needs to know it was reparented
			if (replication_component* ChildRepComp = Cast<replication_component>(SubObject))
			{
				UE::Net::FEntityNetAccess::SetEntityReparented(ChildRepComp);
			}

			if (bUnregisterFromPredicts)
			{
				VersePredicts().ServerUnregisterObject(SubObject);
			}
		}
	}
}

void entity::ValidateParent(TNotNull<entity*> InParent) const
{
#if WITH_EDITOR
	// The parent cache follows the outer in every editor world, preview included, so it is still consistent once a preview ends.
	if (UE::SceneGraphUtil::IsEntityInEditorWorld(this))
	{
		checkf(!Parent.IsValid() || Parent == InParent, TEXT("Entity %s(0x%p)(%s) is expecting the parent to be %s(0x%p)(%s) but was %s(0x%p)(%s)"),
			*GetNameSafe(this), this, *LexToString(GetFlags()),
			*GetNameSafe(InParent), NotNullGet(InParent), *LexToString(InParent->GetFlags()),
			*GetNameSafe(Parent.Get()), Parent.Get(), *LexToString(Parent.Get() ? Parent.Get()->GetFlags() : EObjectFlags::RF_NoFlags));
		if (HasAnyFlags(RF_ClassDefaultObject))
		{
			// CDO do not use their outer as parent.
			return;
		}
	}
	else
#endif // WITH_EDITOR
	{
		checkf(!HasAnyFlags(RF_ClassDefaultObject), TEXT("We should never validate the parent of a CDO in non editor builds"));
	}

	checkf(GetOuter() == InParent, TEXT("Entity %s(0x%p)(%s) in package %s is expecting the parent to be %s(0x%p)(%s) in package %s but its outer was %s(0x%p)(%s). If the two packages are in different plugins or modules, the parent's package was probably cooked against an older version of the entity's package and needs a new cook against the current one."),
		*GetNameSafe(this), this, *LexToString(GetFlags()), *GetNameSafe(GetPackage()),
		*GetNameSafe(InParent), NotNullGet(InParent), *LexToString(InParent->GetFlags()), *GetNameSafe(InParent->GetPackage()),
		*GetNameSafe(GetOuter()), GetOuter(), *LexToString(GetOuter() ? GetOuter()->GetFlags() : EObjectFlags::RF_NoFlags));

	checkf(FEntitySerializedDataAccess::ContainsOwnedEntity(InParent, this),  
		TEXT("Expecting the entity %s(0x%p)(%s) to be contained in the parent entity %s(0x%p)(%s)"),
		*GetNameSafe(this), this, *LexToString(GetFlags()),
		*GetNameSafe(InParent), NotNullGet(InParent), *LexToString(InParent->GetFlags()));
}

void entity::AddedToScene(TNotNull<UWorld*> InWorld)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddedToScene);

	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	checkf(NotificationState == EEntityNotificationState::Initialized, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));

	// Batch the subtree's Mass entity creation:
	// every EnsureMassEntityCreated below (this entity and the recursion into owned entities) queues while a scope is active and builds grouped when the outermost closes.
	UE::SceneGraphAPI::Mass::FScopedEntityCreationBatch MassCreationBatch;

	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::AddingToScene, EEntityNotificationState::AddedToScene);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::AddedToScene), this, InWorld);

	checkf(!World.IsValid() || World == InWorld, TEXT("Expecting the world to not be set or to be the same"));
	World = InWorld;

	const UE::SceneGraphAPI::FSceneGraphContext& Context = SceneGraphScope.GetContext();
	if (UEntityRegistryBase* EntityRegistry = Context.GetEntityRegistry())
	{
		EntityRegistry->Register(this);
	}

	// Consume this entity's accumulated contributions before notifying components.
	// Under an active batch scope the notify loop below runs batch-pending: component scene-add hooks contribute into the pending composition
	// and must not read the Mass entity back - GetEntityView stays invalid until the outermost scope closes.
	// No lifecycle hook guarantees a built Mass entity (the processing-deferred path never did either):
	// components read the Mass entity lazily at first use and tolerate an invalid view.
	UE::SceneGraphAPI::Mass::EnsureMassEntityCreated(this);

	FEntitySerializedDataAccess::ForEachComponent(this, [InWorld](component* Component)
	{
		// The component might have been removed by the other component
		Component->NotifyAddedToScene(InWorld);
		return EIteration::Continue;
	});

	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [InWorld](entity* Entity)
	{
		Entity->AddedToScene(InWorld);
		return EIteration::Continue;
	});
}

void entity::RemovingFromScene(TNotNull<UWorld*> InWorld)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemovingFromScene);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' skipped (ReInstantiated)", __FUNCTION__, *GetName(), this);
		return;
	}

	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	checkf(NotificationState == EEntityNotificationState::EndedSimulation || NotificationState == EEntityNotificationState::AddedToScene, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::RemovingFromScene, EEntityNotificationState::RemovedFromScene);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::RemovingFromScene), this, InWorld);

	checkf(World == InWorld, TEXT("Removing from a world that was not previously the one added to"));

	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [InWorld](entity* Entity)
	{
		Entity->RemovingFromScene(InWorld);
		return EIteration::Continue;
	});

	// The Mass entity destroy queued below drops the composition wholesale at the next command flush, so flag it first:
	// per-component element removals become no-ops instead of each paying an archetype move plus an observer broadcast (see the MarkMassEntityPendingDestroy contract).
	UE::SceneGraphAPI::Mass::MarkMassEntityPendingDestroy(this);

	FEntitySerializedDataAccess::ForEachComponent(this, [InWorld](component* Component)
	{
		Component->NotifyRemovingFromScene(InWorld);
		return EIteration::Continue;
	});

	// Destroy after the component notifications (their adds and swaps still land on the live entity) and before the World reset below:
	// with a null World the deferred destroy is silently skipped and the whole Mass entity leaks.
	UE::SceneGraphAPI::Mass::DestroyMassEntity(this);

	const UE::SceneGraphAPI::FSceneGraphContext& Context = SceneGraphScope.GetContext();
	if (UEntityRegistryBase* EntityRegistry = Context.GetEntityRegistry())
	{
		EntityRegistry->Unregister(this);
	}

	World = nullptr;
}

void entity::BeginSimulation()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::BeginSimulation);

	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);
	TRACE_OBJECT_LIFETIME_BEGIN(this);
	checkf(!HasAnyFlags(RF_NeedPostLoad | RF_NeedPostLoadSubobjects), TEXT("Entity has an unexpected load flag (0x%08x) to call this method"), GetFlags());

	checkf(NotificationState == EEntityNotificationState::AddedToScene || NotificationState == EEntityNotificationState::EndedSimulation, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::BeginningSimulation, EEntityNotificationState::BeganSimulation);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::BeginSimulation), this);

	// Make sure to start replication first so all replication API calls will be accepted
	if (replication_component* ReplicationComponent = GetComponentByType<replication_component>())
	{
		UE::Net::FEntityNetAccess::PreBeginSimulation(ReplicationComponent);
	}

	FEntitySerializedDataAccess::ForEachComponent(this, [](component* Component)
	{
		Component->NotifyBeginSimulation();
		return EIteration::Continue;
	});

	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [](entity* Entity)
	{
		Entity->BeginSimulation();
		return EIteration::Continue;
	});
}

void entity::EndSimulation()
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::EndSimulation);

	// This object was reinstantiated, nothing to do here
	if (NotificationState == EEntityNotificationState::ReInstantiated)
	{
		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' skipped (ReInstantiated)", __FUNCTION__, *GetName(), this);
		return;
	}

	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	checkf(NotificationState == EEntityNotificationState::BeganSimulation, TEXT("Entity is in an unexpected state (%s) to call this method"), *UEnum::GetValueAsString(NotificationState));
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::EndingSimulation, EEntityNotificationState::EndedSimulation);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::EndSimulation), this);

	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [](entity* Entity)
	{
		Entity->EndSimulation();
		return EIteration::Continue;
	});

	// Cache the replication component when found
	replication_component* ReplicationComponent = nullptr;

	FEntitySerializedDataAccess::ForEachComponent(this, [&ReplicationComponent](component* Component)
	{
		if (!ReplicationComponent && Component->IsA<replication_component>())
		{
			ReplicationComponent = CastChecked<replication_component>(Component);
		}
		
		Component->NotifyEndSimulation();
		return EIteration::Continue;
	});

	// Stop replication last so components can trigger last-minute RPCs in their EndSimulation
	if (ReplicationComponent)
	{
		UE::Net::FEntityNetAccess::PostEndSimulation(ReplicationComponent);
	}

	TRACE_OBJECT_LIFETIME_END(this);
}

#if WITH_EDITOR
void entity::NotifyEditorDestroy(UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup)
{
	if (!ensureMsgf(!HasAnyFlags(RF_MirroredGarbage), TEXT("Entity is already destroyed; NotifyEditorDestroy should not be called twice on the same entity")))
	{
		return;
	}

	Modify(/*bAlwaysMarkDirty*/false);

	// Everything marked as garbage must be recorded so EditorDestroy can null all live references to them.
	ReferenceCleanup.Add(this);
	MarkAsGarbage();

	if (FString Name = GetName();
		!Name.StartsWith(TEXT("TRASH_")))
	{
		Rename(*MakeUniqueObjectName(GetOuter(), GetClass(), *FString::Printf(TEXT("TRASH_%s"), *Name)).ToString(), nullptr, REN_DontCreateRedirectors);
	}

	constexpr bool bSkipValidCheck = WITH_EDITOR;
	FEntitySerializedDataAccess::ForEachOwnedEntity(this, [&ReferenceCleanup](entity* Entity)
	{
		Entity->NotifyEditorDestroy(ReferenceCleanup);
		return EIteration::Continue;
	}, bSkipValidCheck);

	FEntitySerializedDataAccess::ForEachComponent(this, [&ReferenceCleanup](component* Component)
	{
		Component->NotifyEditorDestroy(ReferenceCleanup);
		return EIteration::Continue;
	}, bSkipValidCheck);
}

void entity::EditorDestroy(UE::SceneGraphAPI::FScopedEntityReferenceCleanup& ReferenceCleanup)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::EditorDestroy);

	const bool bShouldDirtyMapPackage = !HasAllFlags(RF_Transient) && !IsPackageExternal();
	const bool bMapPackageWasDirty = GetOutermostObject()->GetPackage()->IsDirty();

	// Collect every object in this hierarchy marked as garbage, appending them to the cleanup batch.
	// The batch nulls all live references to these objects in a single pass when it goes out of scope,
	// so deleting multiple entities collapses the otherwise per-entity O(all live objects) reference
	// sweep into one. Modify() is called on each referencing object before any field is nulled so the
	// undo buffer captures the pre-destruction state.
	NotifyEditorDestroy(ReferenceCleanup);

	if (!bShouldDirtyMapPackage && !bMapPackageWasDirty)
	{
		GetOutermostObject()->GetPackage()->ClearDirtyFlag();
	}
}
#endif // WITH_EDITOR

bool entity::IsInitialized() const
{
	const EEntityNotificationState LifetimeState = GetLifetimeState();
	return LifetimeState >= EEntityNotificationState::Initializing && LifetimeState <= EEntityNotificationState::Uninitializing;
}

bool entity::IsInScene() const
{
	const EEntityNotificationState LifetimeState = GetLifetimeState();
	return (LifetimeState >= EEntityNotificationState::AddingToScene && LifetimeState <= EEntityNotificationState::RemovingFromScene);
}

bool entity::IsSimulating() const
{
	const EEntityNotificationState LifetimeState = GetLifetimeState();
	return (LifetimeState >= EEntityNotificationState::BeginningSimulation && LifetimeState <= EEntityNotificationState::EndingSimulation);
}

bool entity::IsAddingComponent() const
{
	return NotificationState == EEntityNotificationState::AddingComponent;
}

bool entity::IsRemovingComponent() const
{
	return NotificationState == EEntityNotificationState::RemovingComponent;
}

bool entity::IsInValidState() const
{
	return NotificationState >= EEntityNotificationState::FirstValidState && NotificationState <= EEntityNotificationState::LastValidState;
}

#if WITH_EDITOR
void entity::TearDownForReInstantiation(TNotNull<const UWorld*> InWorld)
{
	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	if (NotificationState == EEntityNotificationState::TearedDown)
	{
		return;
	}

	if (UEntityRegistryBase* EntityRegistry = UEntityRegistryBase::GetFromWorld(InWorld))
	{
		EntityRegistry->Unregister(this);
	}

	// Stop replicating a simulating entity and its subobjects like EndSimulation does, or Iris polls them after GC
	if (IsSimulating())
	{
		if (replication_component* ReplicationComponent = GetComponentByType<replication_component>())
		{
			UE::Net::FEntityNetAccess::PostEndSimulation(ReplicationComponent);
		}
	}

	NotificationState = EEntityNotificationState::TearingDown;

	// During reinstancing the UObject backing this entity is being swapped. This callback
	// fires inside HandleObjectsReplaced, which can be invoked many times in the middle of
	// registering themselves with TEDS Compatibility
	// row is removed here, or deferred to a once-per-pass post-reinstancing handler, is
	// gated by Entity.TEDS.EntityTedsRowDestroyOnTeardown.
	if (UE::Entity::TEDS::Private::EntityTedsRowDestroyStrategy() == EEntityTedsRowReinstanceDestroyStrategy::OnTearDown)
	{
		using namespace UE::Editor::DataStorage;
		ICompatibilityProvider* DataStorageCompatibility = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);

		if (DataStorageCompatibility)
		{
			DataStorageCompatibility->RemoveCompatibleObject(this);
		}
	}

	// Reinstancing never takes the replaced entity through RemovingFromScene, which is where its Mass entity is otherwise destroyed.
	// Freeing the entity's Mass state only forgets the handle.
	UE::SceneGraphAPI::Mass::DestroyMassEntity(this);

	NotificationState = EEntityNotificationState::TearedDown;
}
#endif // WITH_EDITOR

void entity::ProcessPendingOperations(const entity* Entity)
{
	ProcessEntityPendingOperations(Entity, [](TNotNull<entity*> EntityToProcess, const FEntityPendingOperation& Operation, TArray<TNotNull<entity*>>& BatchedEntities)
	{
		UE_LOGF(LogEntity, Verbose, "Entity '%ls(0x%p)' --> Processing pending '%ls %ls'", *GetNameSafe(EntityToProcess), static_cast<entity*>(EntityToProcess), LexToString(Operation.Action), LexToString(Operation.Type));
		switch (Operation.Type)
		{
		case EEntityOperationType::Entity:
		{
			if (Operation.Action == EEntityOperationAction::Add)
			{
				checkf(IsValid(Operation.Object), TEXT("Expecting a valid object here"));
				TNotNull<entity*> EntityToAdd = CastChecked<entity>(Operation.Object);
				checkf(IsValid(EntityToAdd), TEXT("Expecting a valid entity at this point"));

				// Intentionally not calling AddEntitiesInternal since phases are already propagated,
				// the only missing part was to add to the parent owned entities list.
				checkf(!FEntitySerializedDataAccess::ContainsOwnedEntity(EntityToProcess, EntityToAdd), TEXT("Entity already exist in the list of entities"));
				FEntitySerializedDataAccess::AddOwnedEntity(EntityToProcess, EntityToAdd);
			}
			else if (Operation.Action == EEntityOperationAction::Remove)
			{
				checkf(IsValid(Operation.Object), TEXT("Expecting a valid object here"));
				TNotNull<entity*> EntityToRemove = CastChecked<entity>(Operation.Object);

				if (Operation.Mode == EEntityOperationMode::Single)
				{
					EntityToProcess->RemoveEntityInternal(EntityToRemove);
				}
				else // EEntityOperationMode::BatchInProgress, EEntityOperationMode::BatchDone
				{
					BatchedEntities.Emplace(EntityToRemove);
					if (Operation.Mode == EEntityOperationMode::BatchDone)
					{
						EntityToProcess->RemoveEntitiesInternal(BatchedEntities);
						BatchedEntities.Reset();
					}
				}
			}
			else
			{
				ensureMsgf(false, TEXT("Unhandled entity operation action: %s"), LexToString(Operation.Action));
			}
			break;
		}
		case EEntityOperationType::Component:
		{
			if (Operation.Action == EEntityOperationAction::Add)
			{
				checkf(IsValid(Operation.Object), TEXT("Expecting a valid object here"));
				TNotNull<component*> ComponentToAdd = CastChecked<component>(Operation.Object);
				checkf(IsValid(ComponentToAdd), TEXT("Expecting a valid component at this point"));

				// Intentionally not calling AddComponentsInternal since phases are already propagated,
				// the only missing part was to add to the parent owned components list.
				UClass* Type = ComponentToAdd->GetClass();
				const verse::component* ExistingComponent = FEntitySerializedDataAccess::FindComponentByClass(EntityToProcess, Type);
				checkf(ExistingComponent == nullptr, TEXT("Component '%s' already exists '(0x%p)' on entity '%s(0x%p)'"), *Type->GetName(), ExistingComponent, *EntityToProcess->GetName(), NotNullGet(EntityToProcess));

				FEntitySerializedDataAccess::AddComponent(EntityToProcess, ComponentToAdd);
			}
			else if (Operation.Action == EEntityOperationAction::Remove)
			{
				checkf(IsValid(Operation.Object), TEXT("Expecting a valid object here"));
				EntityToProcess->RemoveComponentInternal(CastChecked<component>(Operation.Object));
			}
			else
			{
				ensureMsgf(false, TEXT("Unhandled component operation action: %s"), LexToString(Operation.Action));
			}
			break;
		}
		case EEntityOperationType::Lambda:
			(*Operation.Lambda)(EntityToProcess);
			break;
		default:
			break;
		}
	});
}

bool entity::IsProcessingOperation() const
{
	return NotificationState == EEntityNotificationState::Initializing ||
			NotificationState == EEntityNotificationState::AddingToScene ||
			NotificationState == EEntityNotificationState::BeginningSimulation ||
			NotificationState == EEntityNotificationState::EndingSimulation ||
			NotificationState == EEntityNotificationState::RemovingFromScene ||
			NotificationState == EEntityNotificationState::Uninitializing ||
			NotificationState == EEntityNotificationState::AddingEntity ||
			NotificationState == EEntityNotificationState::AddingComponent ||
			NotificationState == EEntityNotificationState::RemovingEntity ||
			NotificationState == EEntityNotificationState::RemovingComponent ||
			NotificationState == EEntityNotificationState::SyncingComponent;
}

void entity::RunOrPendOperation(TFunction<void(TNotNull<entity*> Entity, const bool bRanImmediately)>&& Lambda)
{
	UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)'", __FUNCTION__, *GetName(), this);

	if (IsProcessingOperation())
	{
		QueueOperationForEntity(this, FEntityPendingOperation([Lambda](entity* Entity) { Lambda(Entity, false);} ));
		return;
	}

	Lambda(this, true);
}

bool entity::SendDown(TInterfaceInstance<verse::scene_event> SceneEvent)
{
	return SendDownNative(SceneEvent, /*bOriginIsExternalSim*/ false);
}

bool entity::SendDownNative(TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::SendDown)

	if (bAccelerateSceneEventSend)
	{
		if (const UEntityRegistryBase* EntityRegistry = UEntityRegistryBase::GetFromWorld(GetWorld()))
		{
			return EntityRegistry->SendDown(this, SceneEvent, bOriginIsExternalSim);
		}
	}

	// Slow Path: Every entity and component could override, we must visit all of them.
	return UEntityRegistryBase::SendDown_Impl(this, SceneEvent,
		[](TNonNullPtr<verse::entity>) { return true; },
		[](TNonNullPtr<verse::component>) { return true; }, bOriginIsExternalSim);
}

bool entity::SendUp(TInterfaceInstance<verse::scene_event> SceneEvent)
{
	return SendUpNative(SceneEvent, /*bOriginIsExternalSim*/ false);
}

bool entity::SendUpNative(TInterfaceInstance<verse::scene_event> SceneEvent, const bool bOriginIsExternalSim)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::SendUp)

	if (bAccelerateSceneEventSend)
	{
		if (const UEntityRegistryBase* EntityRegistry = UEntityRegistryBase::GetFromWorld(GetWorld()))
		{
			return EntityRegistry->SendUp(this, SceneEvent, bOriginIsExternalSim);
		}
	}

	// Slow Path: Every entity and component could override, we must visit all of them.
	return UEntityRegistryBase::SendUp_Impl(this, SceneEvent,
		[](TNonNullPtr<verse::entity>) { return true; },
		[](TNonNullPtr<verse::component>) { return true; }, bOriginIsExternalSim);
}


entity* entity::CreateEntityNative(const TSubclassOf<entity> EntityType, FName Name)
{
	if(Name != NAME_None)
	{
		if (StaticFindObjectFast(nullptr, this, Name))
		{
			UE_LOGF(LogEntity, Error, "A subobject with name '%ls' already exists with '%ls(0x%p)' as outer. Creating an entity with the same name is not a valid operation.",
				*Name.ToString(), *GetName(), this);
			return nullptr;
		}
	}
	
	entity* Entity = NewObject<entity>(this, *EntityType, Name, RF_Transactional | GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	checkf(Entity, TEXT("Expecting the entity to be created"));

	verifyf(AddEntityInternal(Entity), TEXT("Expecting the entity to always be added"));
	return Entity;
}

bool entity::AddEntitiesInternal(TArrayView<const TNotNull<entity*>> Entities, TOptional<EVerseAccessLevel> AccessLevel)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddEntitiesInternal);
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(SG_AddEntities);

	bool bResult = true;
	if (Entities.IsEmpty())
	{
		return bResult;
	}

	TSet<TNotNull<entity*>> ValidatedEntities;
	ValidatedEntities.Reserve(Entities.Num());
	// Maps each entity whose removal from its previous parent was queued to that previous parent.
	TMap<TNotNull<entity*>, TNotNull<entity*>> PendingMoveEntities;

	bool bShouldMarkPackageDirty = false;
	UPackage* ThisPackage = GetPackage();

	for (TNotNull<entity*> Entity : Entities)
	{
#if !UE_ENABLE_NOTNULL_WRAPPER
		checkf(Entity != nullptr, TEXT("%hs: '%s(0x%p)' attempting to add a null entity"), __FUNCTION__, *GetName(), this);
#endif // !UE_ENABLE_NOTNULL_WRAPPER

		switch (UE::SceneGraphAPI::CanAddEntity(this, Entity))
		{
		case UE::SceneGraphAPI::EAddEntityResult::Ok:
			break;
		case UE::SceneGraphAPI::EAddEntityResult::InvalidChild:
			UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' skipped (cannot add entity '%ls(0x%p)' because it is not valid)", __FUNCTION__, *GetName(), this, *Entity->GetName(), NotNullGet(Entity));
			bResult = false;
			continue;
		case UE::SceneGraphAPI::EAddEntityResult::SameEntity:
			UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' skipped (attempting to add entity to itself)", __FUNCTION__, *GetName(), this);
			bResult = false;
			continue;
		case UE::SceneGraphAPI::EAddEntityResult::RecursiveHierarchy:
			UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' skipped (circular ownership detected, cannot add entity '%ls(0x%p)' as a child when it is already one of its parent)",
				__FUNCTION__, *GetName(), this, *Entity->GetName(), NotNullGet(Entity));
			bResult = false;
			continue;
		case UE::SceneGraphAPI::EAddEntityResult::RecursiveInheritance:
			UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' skipped (circular inheritance detected, cannot add entity '%ls(0x%p)' as a child when it is already derived from it)",
				__FUNCTION__, *GetName(), this, *Entity->GetName(), NotNullGet(Entity));
			bResult = false;
			continue;
		default:
			UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' skipped (cannot add entity'%ls(0x%p)')", __FUNCTION__, *GetName(), this, *Entity->GetName(), NotNullGet(Entity));
			bResult = false;
			continue;
		}

		if (FEntitySerializedDataAccess::ContainsOwnedEntity(this, Entity) ||
			IsOperationPendingForEntity(this, FEntityPendingOperation(Entity, EEntityOperationType::Entity, EEntityOperationAction::Add)))
		{
			// It is ok if the parent is not set if we are not Initialized yet (this can happen during reinstantiation)
			if (!IsInitialized() && !Entity->GetParentNative())
			{
				UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' setting parent to '%ls(0x%p)'", __FUNCTION__, *Entity->GetName(), static_cast<entity*>(Entity), *GetName(), this);
				Entity->SetParentInternal(this);
			}
			else
			{
				checkf(Entity->GetParentNative() == this, TEXT("Make sure if the parent is set to this entity"));
			}

			// Access only changes through a remove and re-add, which replicates it; an in-place update would leave clients on the old level.
			if (AccessLevel && UE::AccessSpecifier::GetOwningFieldAccessSpecifier(NotNullGet(Entity)).GetAccess().Get(EVerseAccessLevel::Public) != *AccessLevel)
			{
				UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' adding '%ls(0x%p)' with access %ls ignored (already owned); remove and re-add the entity to change its access.", __FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity), *LexToString(*AccessLevel));
			}

			UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' adding '%ls(0x%p)' skipped (already owned)", __FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity));
			bResult = false;
			continue;
		}

		// Note that we cannot only check Entity->RemoveFromParentNative() == false here because if the Entity has no parent the call to RemoveFromParentNative will return false.
		entity* PreviousParent = Entity->GetParentNative();
		if (PreviousParent == nullptr)
		{
			// GetParentNative() does not report an outer that is not valid, but that outer can still list this entity as owned (e.g. after the outer's level was streamed out).
			// The entity is not initialized in that case, so it is removed from the outer like from any other parent; otherwise Rename rejects the reparent.
			if (entity* OuterEntity = Cast<entity>(Entity->GetOuter());
				OuterEntity && !IsValid(OuterEntity) && FEntitySerializedDataAccess::ContainsOwnedEntity(OuterEntity, Entity))
			{
				UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' removing '%ls(0x%p)' from its invalid outer '%ls(0x%p)'",
					__FUNCTION__, *GetName(), this, *Entity->GetName(), NotNullGet(Entity), *OuterEntity->GetName(), OuterEntity);
				PreviousParent = OuterEntity;
			}
		}

		if (PreviousParent != nullptr && PreviousParent != this)
		{
			const EOperationResult Result = PreviousParent->RemoveEntityInternal(Entity);
			if (Result == EOperationResult::Failed)
			{
				bResult = false;
				UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' while adding '%ls(0x%p)' it failed being removed from its previous parent '%ls(0x%p).",
					__FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity), *PreviousParent->GetName(), PreviousParent);
				continue;
			}
			else if (Result == EOperationResult::Queued)
			{
				UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' pending move '%ls(0x%p)'", __FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity));
				PendingMoveEntities.Emplace(Entity, PreviousParent);
				continue;
			}
			else if (entity* OtherParent = Entity->GetParentNative())
			{
				bResult = false;
				UE_LOGF(LogEntity, Warning, "%s: '%ls(0x%p)' while adding '%ls(0x%p)' it was removed from its parent, but re-added to '%ls(0x%p) possibly during deinitialization.",
					__FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity), *OtherParent->GetName(), OtherParent);
				continue;
			}
		}

		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' adding '%ls(0x%p)'", __FUNCTION__, *GetName(), this, *Entity->GetName(), static_cast<entity*>(Entity));
		Entity->SetParentInternal(this);

		// Apply the access now so no lifetime notification below can observe the child with its previous access.
		// A child added with its own access is reached through this entity rather than a declared field, so it drops the field's declaring class.
		if (AccessLevel)
		{
			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(NotNullGet(Entity), FVerseAccessSpecifier(*AccessLevel), UE::Core::InvalidVersePathHandle);
		}

#if WITH_EDITOR
		// ensure consistency of settings. A preview leaves packages as authored, so its spawns and moves need not match.
		ensureMsgf(!GetWorld() || GetWorld()->IsGameWorld() || GetSaveOwnedEntitiesAsExternalFiles() == !!Entity->GetExternalPackage() || Entity->HasAllFlags(RF_Transient)
			|| ::UE::SceneGraphUtil::IsInEditorPreviewWrites(this), TEXT("Adding sub entity %s with inconsistent external packaging to %s"), *Entity->GetFullName(), *GetFullName());
#endif

		ValidatedEntities.Emplace(Entity);

		bShouldMarkPackageDirty |= !Entity->HasAllFlags(RF_Transient) && Entity->GetPackage() == ThisPackage;
	}

	// Handle pending moves here.
	for (const TPair<TNotNull<entity*>, TNotNull<entity*>>& PendingMove : PendingMoveEntities)
	{
		// Need to queue the operation on the previous parent because it needs to happen after the entity is removed from it.
		// The previous parent is recorded rather than read back, since an invalid outer is not reported by GetParentNative().
		QueueOperationForEntity(PendingMove.Value,
			FEntityPendingOperation([NewParent=this, EntityToAdd=NotNullGet(PendingMove.Key), AccessLevel](TNotNull<entity*>)
			{
				NewParent->AddEntityInternal(EntityToAdd, AccessLevel);
			}));
	}

	if (ValidatedEntities.IsEmpty())
	{
		bResult = false;
		return bResult;
	}

	// Note that the entities/components are added synchronously or to the pending operations, but
	// in both cases we call the required notifications immediately.
	// This approach is different from RemoveEntities/RemoveComponents where the whole operation can be queued,
	// so we might need to reconsider to unify.
	Modify(bShouldMarkPackageDirty);
	for (TNotNull<entity*> Entity : ValidatedEntities)
	{
		Entity->Modify(bShouldMarkPackageDirty);
	}
	
	// Need to call before opening a scope which will change the NotificationState.
	const bool bShouldQueueAdd = IsProcessingOperation();

	// Calling lifetime methods can result in reentrant calls, so we open a scoped operation.
	// This scope creation will also set up NotificationStateForReentrance
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::AddingEntity);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::AddEntitiesInternal), this);

	bool bShouldNotifyInitialize = false;
	bool bShouldNotifyAddedToScene = false;
	bool bShouldNotifyBeginSimulation = false;
	GetRequiredNotifications(NotificationStateForReentrance, bShouldNotifyInitialize, bShouldNotifyAddedToScene, bShouldNotifyBeginSimulation);

	// No need to test 'bShouldNotifyAddedToScene' and 'bShouldNotifyBeginSimulation' since 'bShouldNotifyInitialize' already covers that case
	const bool bCanAdd = bShouldNotifyInitialize || bShouldQueueAdd || NotificationStateForReentrance == EEntityNotificationState::Created || NotificationStateForReentrance == EEntityNotificationState::Uninitialized;
	if (!bCanAdd)
	{
		checkf(false, TEXT("The entity isn't in a state that allow adding entities"));
		return false;
	}
	
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddEntitiesInternal_AddOwned);

#if WITH_EDITOR
		const bool bIsTemplate = IsTemplate();
#else
		check(!IsTemplate());
#endif
		// Add all entities as owned children
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			if (bShouldQueueAdd)
			{
				QueueOperationForEntity(this, FEntityPendingOperation(Entity, EEntityOperationType::Entity, EEntityOperationAction::Add));
			}
			else
			{
				FEntitySerializedDataAccess::AddOwnedEntity(this, Entity);
			}

			Entity->SetParentInternal(this);

			// Make sure that the entity has the same weak world pointer as its parent. Dynamic entities don't have a world before this point.
			Entity->World = World;

#if WITH_EDITOR
			// Adding an entity to a template object, makes it an archetype.
			if (bIsTemplate)
			{
				Entity->SetFlags(RF_Public | RF_ArchetypeObject);
				ForEachObjectWithOuter(Entity, [](UObject* SubObject)
				{
					SubObject->SetFlags(RF_Public | RF_ArchetypeObject);
				});
			}
#endif
		}
	}

#if WITH_EDITOR
	// An editor preview world creates its Mass core for the first entities added to its scene, before they pick their presentation.
	// Every other add stops at UMassSubsystemBase::IsCoreAwaitingRequest: on the world's type, or on the recorded request of a preview world.
	if (bShouldNotifyInitialize)
	{
		UWorld* EntityWorld = UE::EntityWorldHelpers::GetWorldFromEntity(this);
		if (UMassSubsystemBase::IsCoreAwaitingRequest(EntityWorld) && UE::SceneGraphAPI::Mass::IsMassEnabled())
		{
			UE::SceneGraphAPI::Mass::RequestMassCore(EntityWorld);
		}
	}
#endif // WITH_EDITOR

	if (bShouldNotifyInitialize)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddEntitiesInternal_Initialize);

		// Move all entities to the 'initialized' state
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			Entity->Initialize(this);
		}
	}

	if (bShouldNotifyAddedToScene)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddEntitiesInternal_AddedToScene);

		// One creation batch across all sibling subtrees: their Mass entities build grouped when this block ends, instead of one flush per AddedToScene call.
		// A notified component can find the owner's build still pending: contribute, do not read the Mass entity back.
		UE::SceneGraphAPI::Mass::FScopedEntityCreationBatch MassCreationBatch;

		// Move all entities to the 'added to scene' state
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			Entity->AddedToScene(GetWorldChecked());
		}
	}

	if (bShouldNotifyBeginSimulation)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::AddEntitiesInternal_BeginSimulation);

		// Move all entities to the 'simulating' state
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			Entity->BeginSimulation();
		}
	}

	return bResult;
}

bool entity::AddEntitiesNative(TArrayView<const TNotNull<entity*>> NewChildEntities, TOptional<EVerseAccessLevel> AccessLevel)
{
	return AddEntitiesInternal(NewChildEntities, AccessLevel);
}

bool entity::RemoveEntitiesNative(TArrayView<const TNotNull<entity*>> ChildEntities)
{
	return RemoveEntitiesInternal(ChildEntities) == EOperationResult::Succeeded;
}

entity::EOperationResult entity::RemoveEntitiesInternal(TArrayView<const TNotNull<entity*>> Entities)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal);
	CSV_SCOPED_TIMING_STAT_EXCLUSIVE(SG_RemoveEntities);

	EOperationResult Result = EOperationResult::Succeeded;
	if (Entities.IsEmpty())
	{
		return Result;
	}

	auto PendOperation = [this, Entities, &Result]()->EOperationResult
	{
		TArray<TNotNull<entity*>> EntitiesToQueue;
		EntitiesToQueue.Reserve(Entities.Num());
		for (TNotNull<entity*> Entity : Entities)
		{
			if (FEntitySerializedDataAccess::ContainsOwnedEntity(this, Entity)
					|| IsOperationPendingForEntity(this, FEntityPendingOperation(Entity, EEntityOperationType::Entity, EEntityOperationAction::Add)))
			{
				EntitiesToQueue.Emplace(Entity);
			}
			else
			{
				// Mark operation as failed but keep removing other entities
				Result = EOperationResult::Failed;
			}
		}

		if (!EntitiesToQueue.IsEmpty())
		{
			if (Result != EOperationResult::Failed)
			{
				Result = EOperationResult::Queued;
			}
			
			for (TNotNull<entity*> Entity : EntitiesToQueue)
			{
				const EEntityOperationMode Mode = (Entity != EntitiesToQueue.Last()) ? EEntityOperationMode::BatchInProgress : EEntityOperationMode::BatchDone;
				QueueOperationForEntity(this, FEntityPendingOperation(Entity, EEntityOperationType::Entity, EEntityOperationAction::Remove, Mode));
			}
		}
		return Result;
	};

	// Check to see if this operation needs to be pending
	if (IsProcessingOperation())
	{
		return PendOperation();
	}

	bool bShouldMarkPackageDirty = false;
	UPackage* ThisPackage = GetPackage();

	TArray<TNotNull<entity*>> ValidatedEntities;
	ValidatedEntities.Reserve(Entities.Num());
	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal_Validate);
		for (TNotNull<entity*> Entity : Entities)
		{
			if (!FEntitySerializedDataAccess::ContainsOwnedEntity(this, Entity))
			{
				continue;
			}

			// Check any descendent if they have pending operations
			bool bHasPendingOperation = false;
			FForEachEntityHelper::ForEachEntityAndDescendants(Entity, [&bHasPendingOperation](TNotNull<entity*> Descendant)
			{
				if (Descendant->IsProcessingOperation())
				{
					bHasPendingOperation = true;
					return false;
				}
				return true;
			});

			if (bHasPendingOperation)
			{
				return PendOperation();
			}

			ValidatedEntities.Push(Entity);
			bShouldMarkPackageDirty |= !Entity->HasAllFlags(RF_Transient) && Entity->GetPackage() == ThisPackage;
		}
	}

	if (ValidatedEntities.IsEmpty())
	{
		Result = EOperationResult::Failed;
		return Result;
	}

	Modify(bShouldMarkPackageDirty);
	for (TNotNull<entity*> Entity : ValidatedEntities)
	{
		Entity->Modify(bShouldMarkPackageDirty);
	}
	
	// Calling lifetime methods can result in reentrant calls, so we open a scoped operation.
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::RemovingEntity);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::RemoveEntitiesInternal), this);

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal_EndSimulation);
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			if (Entity->NotificationState == EEntityNotificationState::BeganSimulation)
			{
				Entity->EndSimulation();
			}
		}
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal_RemovingFromScene);
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			if (Entity->NotificationState == EEntityNotificationState::AddedToScene
				|| Entity->NotificationState == EEntityNotificationState::EndedSimulation)
			{
				Entity->RemovingFromScene(GetWorldChecked());
			}
		}
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal_Uninitialize);
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			if (Entity->NotificationState == EEntityNotificationState::Initialized
				|| Entity->NotificationState == EEntityNotificationState::RemovedFromScene)
			{
				Entity->Uninitialize();
			}
		}
	}

	{
		TRACE_CPUPROFILER_EVENT_SCOPE(entity::RemoveEntitiesInternal_RemoveOwned);
		for (TNotNull<entity*> Entity : ValidatedEntities)
		{
			if (Entity->NotificationState == EEntityNotificationState::Created ||
				Entity->NotificationState == EEntityNotificationState::Uninitialized ||
				Entity->NotificationState == EEntityNotificationState::ReInstantiated ||
				Entity->NotificationState == EEntityNotificationState::TearedDown)
			{
				FEntitySerializedDataAccess::RemoveOwnedEntity(this, Entity);

				// An entity that was Created but not initialized yet might also have its parent set. Make sure to clear it.
				Entity->SetParentInternal(nullptr);
			}
			else
			{
				Result = EOperationResult::Failed;
			}
		}
	}

	return Result;
}

component* entity::CreateComponentNative(TSubclassOf<component> Type)
{
	component* Component = UE::SceneGraphAPI::ConstructComponent(this, Type);
	if (Component)
	{
		AddComponentsNative({ Component });
	}
	return Component;
}

entity::EAddComponentResult entity::CanAddComponent(TNotNull<const component*> NewComponent, TArrayView<const TNotNull<component*>> OtherComponentsToAdd) const
{
	// Checked first, as in CanAddEntity, so an invalid component is never reported for any other reason.
	if (!IsValidChecked(NewComponent))
	{
		return EAddComponentResult::Invalid;
	}

	if (NewComponent->NotificationState != EEntityNotificationState::Created && NewComponent->NotificationState != EEntityNotificationState::Uninitialized)
	{
		return EAddComponentResult::Initialized;
	}

	const entity* ExistingEntity = NewComponent->GetEntity();
	if (UE::Entity::Private::WouldReparentComponent(NewComponent, ExistingEntity, this)
		&& UE::Entity::Private::GetComponentReparentingBehavior() == UE::Entity::Private::EComponentReparentingBehavior::Error)
	{
		return EAddComponentResult::Reparenting;
	}

	// For now, we only support one component per type or derived type
	if (HasComponentOfType(NewComponent->GetComponentKeyType()))
	{
		return EAddComponentResult::TypeAlreadyPresent;
	}

	if (ComponentArrayHasComponentOfType(OtherComponentsToAdd, NewComponent->GetComponentKeyType()))
	{
		return EAddComponentResult::TypeAlreadyInList;
	}

	return EAddComponentResult::Ok;
}

bool entity::AddComponentsNative(TArrayView<const TNotNull<component*>> NewComponents, TOptional<EVerseAccessLevel> AccessLevel)
{
	// All components that are valid to be added will be added. Other components are rejected.
	TArray<TNotNull<component*>> ValidComponentsToAdd;
	ValidComponentsToAdd.Reserve(NewComponents.Num());
	for (TNotNull<component*> NewComponent : NewComponents)
	{
		const entity* ExistingEntity = NewComponent->GetEntity();
		switch (CanAddComponent(NewComponent, ValidComponentsToAdd))
		{
		case EAddComponentResult::Invalid:
			UE_LOGF(LogEntity, Warning, "The component(%ls) is not valid and cannot be added to the entity(%ls)", *NewComponent->GetName(), *GetName());
			continue;
		case EAddComponentResult::Initialized:
			UE_LOGF(LogEntity, Error, "The component(%ls) is not in a state to be added to the entity(%ls)", *NewComponent->GetName(), *GetName());
			continue;
		case EAddComponentResult::Reparenting:
			UE_LOGF(LogEntity, Error, "The component(%ls) belongs to entity(%ls) and cannot be moved to entity(%ls). Components cannot be reparented.",
				*NewComponent->GetName(), *GetNameSafe(ExistingEntity), *GetName());
			continue;
		case EAddComponentResult::TypeAlreadyPresent:
			UE_LOGF(LogEntity, Warning, "A component of type(%ls) already exist on this entity(%ls)", *NewComponent->GetClass()->GetName(), *GetName());

			// Access only changes through a remove and re-add, which replicates it; an in-place update would leave clients on the old level.
			if (AccessLevel && ExistingEntity == this && UE::AccessSpecifier::GetOwningFieldAccessSpecifier(NotNullGet(NewComponent)).GetAccess().Get(EVerseAccessLevel::Public) != *AccessLevel)
			{
				UE_LOGF(LogEntity, Warning, "Adding component(%ls) with access %ls to entity(%ls) ignored (already owned); remove and re-add the component to change its access.", *NewComponent->GetClass()->GetName(), *LexToString(*AccessLevel), *GetName());
			}
			continue;
		case EAddComponentResult::TypeAlreadyInList:
			UE_LOGF(LogEntity, Warning, "A component of type(%ls) already exist on NewComponents array passed to entity(%ls)", *NewComponent->GetClass()->GetName(), *GetName());
			continue;
		case EAddComponentResult::Ok:
			break;
		default:
			UE_LOGF(LogEntity, Error, "The component(%ls) cannot be added to the entity(%ls)", *NewComponent->GetName(), *GetName());
			continue;
		}

		if (UE::Entity::Private::WouldReparentComponent(NewComponent, ExistingEntity, this)
			&& UE::Entity::Private::GetComponentReparentingBehavior() == UE::Entity::Private::EComponentReparentingBehavior::Warn)
		{
			UE_LOGF(LogEntity, Error, "The component(%ls) belongs to entity(%ls) and should not be moved to entity(%ls)."
			 						   " This is an unsupported workflow that will be disallowed in future versions! Please update the calling code.",
				*NewComponent->GetName(), *GetNameSafe(ExistingEntity), *GetName());
		}

		ValidComponentsToAdd.Emplace(NewComponent);
	}
	AddComponentsInternal(ValidComponentsToAdd, AccessLevel);

	return ValidComponentsToAdd.Num() == NewComponents.Num();
}

void entity::AddComponentsInternal(TArrayView<const TNotNull<component*>> NewComponents, TOptional<EVerseAccessLevel> AccessLevel)
{

	// Note that the entities/components are added synchronously or to the pending operations, but
	// in both cases we call the required notifications immediately.
	// This is currently required to make sure calls to Get/CreateComponent during Initialize, AddedToScene and BeginSimulation 
	// phases returns created component that has achieved the corresponding phase.
	// This approach is different from RemoveEntities/RemoveComponents where the whole operation can be queued,
	// so we might need to reconsider to unify.
	bool bShouldMarkDirty = false;
	#if WITH_EDITOR
	const bool bIsTemplate = IsTemplate();
	#else
	check(!IsTemplate());
	#endif
	for (TNotNull<component*> NewComponent : NewComponents)
	{
		checkf(IsValid(NewComponent), TEXT("Expecting valid components"));

		UE_LOGF(LogEntity, Verbose, "%s: '%ls(0x%p)' adding '%ls(0x%p)'", __FUNCTION__, *GetName(), this, *NewComponent->GetName(), static_cast<component*>(NewComponent));

		if (IsProcessingOperation())
		{
			QueueOperationForEntity(this, FEntityPendingOperation(NewComponent, EEntityOperationType::Component, EEntityOperationAction::Add));
		}
		else
		{
			switch (NotificationState)
			{
			case EEntityNotificationState::Created:
			case EEntityNotificationState::Initialized:
			case EEntityNotificationState::AddedToScene:
			case EEntityNotificationState::BeganSimulation:
			case EEntityNotificationState::EndedSimulation:
			case EEntityNotificationState::RemovedFromScene:
			case EEntityNotificationState::Uninitialized:
				checkf(!HasComponentOfType(NewComponent->GetComponentKeyType()), TEXT("Component '%s' already exists '(0x%p)' on entity '%s(0x%p)'"), *(NewComponent->GetComponentKeyType()->GetName()), NotNullGet(NewComponent), *GetName(), this);
				FEntitySerializedDataAccess::AddComponent(this, NewComponent);
				break;
			default:
				checkf(false, TEXT("The entity isn't in a state that allow creating entities"));
				return;
			}
		}

		NewComponent->InitializeEntityPropertyInternal(this);

		// Apply the access now so no lifetime notification below can observe the component with its previous access.
		// A component added with its own access is reached through this entity rather than a declared field, so it drops the field's declaring class.
		if (AccessLevel)
		{
			UE::AccessSpecifier::SetOwningFieldAccessSpecifier(NotNullGet(NewComponent), FVerseAccessSpecifier(*AccessLevel), UE::Core::InvalidVersePathHandle);
		}

		// Only take ownership if the outer is not already the current entity
		if (NewComponent->GetOuter() != this)
		{
			NewComponent->Rename(nullptr, this, REN_DontCreateRedirectors); // @todo do we need to create or not redirector here?
		}

#if WITH_EDITOR
		if (bIsTemplate)
		{
			NewComponent->SetFlags(RF_Public | RF_ArchetypeObject);
			ForEachObjectWithOuter(NewComponent, [](UObject* SubObject)
			{
				SubObject->SetFlags(RF_Public | RF_ArchetypeObject);
			});
		}
#endif

		if (!NewComponent->HasAnyFlags(RF_Transient))
		{
			bShouldMarkDirty = true;
		}
	}

	if (bShouldMarkDirty)
	{
		Modify();
	}

	// Calling lifetime methods can result in reentrant calls, so we open a scoped operation.
	// This scope creation will also set up NotificationStateForReentrance
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::AddingComponent);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::AddComponentsInternal), this);

	bool bShouldNotifyInitialize = false;
	bool bShouldNotifyAddedToScene = false;
	bool bShouldNotifyBeginSimulation = false;
	GetRequiredNotifications(NotificationStateForReentrance, bShouldNotifyInitialize, bShouldNotifyAddedToScene, bShouldNotifyBeginSimulation);

	// When initializing dependent components we only init ones after our starting index. This way if we're
	// recursing through AddComponent calls we only initialize the new dependencies, not components being added
	// up the callstack. If we didn't do this, then recursively adding a component in one call might mistakenly
	// init other components in the NewComponents queue further up the callstack.
	const int NewlyAddedComponentStartIndex = GetComponentsInternal().Num();
	const int NewlyAddedEntityStartIndex = GetEntitiesInternal().Num();

	if (bShouldNotifyInitialize)
	{
		// This will limit the newly added components created while notifying the to Initialized 
		// and the rest of the notification for the newly added will also be handled in the next phase
		NotificationStateForReentrance = EEntityNotificationState::Initializing;
		for (TNotNull<component*> NewComponent : NewComponents)
		{
			NewComponent->NotifyInitialized(this);
		}
	}

	if (bShouldNotifyAddedToScene)
	{
		// This will limit the newly added component to AddedToScene
		// and the rest of the notification for the newly added components will also be handled in the next phase
		NotificationStateForReentrance = EEntityNotificationState::AddingToScene;
		TNotNull<UWorld*> WorldRef = GetWorldChecked();

		// One creation batch across the consume point below and the pulled-through children:
		// the component notifications contribute into the pending composition and the builds run grouped when this block ends.
		// A notified component can find the owner's build still pending under a surrounding scope: contribute, do not read the Mass entity back.
		UE::SceneGraphAPI::Mass::FScopedEntityCreationBatch MassCreationBatch;

		// Consume the contributions accumulated during NotifyInitialized, mirroring AddedToScene.
		UE::SceneGraphAPI::Mass::EnsureMassEntityCreated(this);

		for (TNotNull<component*> NewComponent : NewComponents)
		{
			NewComponent->NotifyAddedToScene(WorldRef);
		}

		// Entities and components could have been added as a result of the previous NotifyInitialized
		// We now pull them through the AddedToScene phase in lockstep with the other newly 
		// added components.
		TArray<TNonNullPtr<component>> CurrentComponents = GetComponentsInternal();
		for (int I = NewlyAddedComponentStartIndex; I < CurrentComponents.Num(); I++)
		{
			component* Component = CurrentComponents[I];
			if (Component->NotificationState < EEntityNotificationState::AddingToScene)
			{
				Component->NotifyAddedToScene(WorldRef);
			}
		}

		TArray<TNonNullPtr<entity>> CurrentEntities = GetEntitiesInternal();
		for (int I = NewlyAddedEntityStartIndex; I < CurrentEntities.Num(); I++)
		{
			entity* AddedEntity = CurrentEntities[I];
			if (AddedEntity->NotificationState < EEntityNotificationState::AddingToScene)
			{
				AddedEntity->AddedToScene(WorldRef);
			}
		}
	}

	if (bShouldNotifyBeginSimulation)
	{
		// This will limit the newly added component to BeganSimulation 
		NotificationStateForReentrance = EEntityNotificationState::BeginningSimulation;

		const TArray<TNonNullPtr<component>> CurrentComponents = GetComponentsInternal();

		// Check for a replication_component and make sure to call PreBeginSimulation on it
		{
			bool bRepCompFound = false;

			for (TNotNull<component*> NewComponent : NewComponents)
			{
				if (NewComponent->IsA<replication_component>())
				{
					UE::Net::FEntityNetAccess::PreBeginSimulation(CastChecked<replication_component>(NewComponent));
					bRepCompFound = true;
					break;
				}
			}

			// Look at the newly added components too
			for (int32 NewCompIndex = NewlyAddedComponentStartIndex; !bRepCompFound && NewCompIndex < CurrentComponents.Num(); NewCompIndex++)
			{
				component* Component = CurrentComponents[NewCompIndex];
				if (Component->IsA<replication_component>() && Component->NotificationState < EEntityNotificationState::BeginningSimulation)
				{
					UE::Net::FEntityNetAccess::PreBeginSimulation(CastChecked<replication_component>(Component));
					bRepCompFound = true;
				}
			}
		}

		// Now call BeginSimulation on the new components
		for (TNotNull<component*> NewComponent : NewComponents)
		{
			NewComponent->NotifyBeginSimulation();
		}

		// Entities and components could have been added as a result of the previous NotifyInitialized
		// or NotifyAddedToScene calls. We now pull them through the BeginSimulation phase
		// in lockstep with the other newly added components.
		for (int I = NewlyAddedComponentStartIndex; I < CurrentComponents.Num(); I++)
		{
			component* Component = CurrentComponents[I];
			if (Component->NotificationState < EEntityNotificationState::BeginningSimulation)
			{
				Component->NotifyBeginSimulation();
			}
		}

		TArray<TNonNullPtr<entity>> CurrentEntities = GetEntitiesInternal();
		for (int I = NewlyAddedEntityStartIndex; I < CurrentEntities.Num(); I++)
		{
			entity* AddedEntity = CurrentEntities[I];
			if (AddedEntity->NotificationState < EEntityNotificationState::BeginningSimulation)
			{
				AddedEntity->BeginSimulation();
			}
		}
	}
}

entity::EOperationResult entity::RemoveComponentsInternal(TArrayView<const TNotNull<component*>> ComponentsToRemove)
{
	EOperationResult Result = EOperationResult::Succeeded;
	if (ComponentsToRemove.IsEmpty())
	{
		return Result;
	}

	// Check to see if this operation needs to be pending
	if (IsProcessingOperation())
	{
		TArray<TNotNull<component*>> ComponentsToQueue;
		ComponentsToQueue.Reserve(ComponentsToRemove.Num());
		for (TNotNull<component*> Component : ComponentsToRemove)
		{
			if (FEntitySerializedDataAccess::ContainsComponent(this, Component)
					|| IsComponentOperationPendingForEntity(this, FEntityPendingOperation(Component, EEntityOperationType::Component, EEntityOperationAction::Add)))
			{
				ComponentsToQueue.Add(Component);
			}
			else
			{
				// Mark operation as failed but keep removing other components
				Result = EOperationResult::Failed;
			}
		}

		if (!ComponentsToQueue.IsEmpty())
		{
			if (Result != EOperationResult::Failed)
			{
				Result = EOperationResult::Queued;
			}
			
			for (TNotNull<component*> Component : ComponentsToQueue)
			{
				const EEntityOperationMode Mode = (Component != ComponentsToQueue.Last()) ? EEntityOperationMode::BatchInProgress : EEntityOperationMode::BatchDone;
				QueueOperationForEntity(this, FEntityPendingOperation(Component, EEntityOperationType::Component, EEntityOperationAction::Remove, Mode));
			}
		}
		return Result;
	}

	TArray<TNotNull<component*>> ValidatedComponents;
	ValidatedComponents.Reserve(ComponentsToRemove.Num());
	for (TNotNull<component*> Component : ComponentsToRemove)
	{
		if (FEntitySerializedDataAccess::ContainsComponent(this, Component))
		{
			ValidatedComponents.Push(Component);
		}
	}

	if (ValidatedComponents.IsEmpty())
	{
		Result = EOperationResult::Failed;
		return Result;
	}

	Modify();

	// Calling lifetime can result in reentrant calls, so we open a scoped operation.
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::RemovingComponent);

	UE::SceneGraphAPI::FSceneGraphScope SceneGraphScope(SG_SCOPE_NAME(entity::RemoveComponentsInternal), this);

	// End Simulation
	{
		// Cache the replication component
		replication_component* ReplicationComponent = nullptr;

		// Trigger EndSimulation on every component
		for (TNotNull<component*> Component : ValidatedComponents)
		{
			if (Component->NotificationState == EEntityNotificationState::BeganSimulation)
			{
				Component->NotifyEndSimulation();

				if (Component->IsA<replication_component>())
				{
					ReplicationComponent = CastChecked<replication_component>(Component);
				}
			}
		}

		// Finally stop replication here
		if (ReplicationComponent)
		{
			UE::Net::FEntityNetAccess::PostEndSimulation(ReplicationComponent);
		}
	}
	

	for (TNotNull<component*> Component : ValidatedComponents)
	{
		if (Component->NotificationState == EEntityNotificationState::AddedToScene
			|| Component->NotificationState == EEntityNotificationState::EndedSimulation)
		{
			Component->NotifyRemovingFromScene(GetWorldChecked());
		}
	}

	for (TNotNull<component*> Component : ValidatedComponents)
	{
		if (Component->NotificationState == EEntityNotificationState::Initialized
			|| Component->NotificationState == EEntityNotificationState::RemovedFromScene)
		{
			Component->NotifyUninitializing();
		}
	}

	if (ValidatedComponents.Num())
	{
		// Tell replication_component about the removed components
		UE::Net::FEntityNetAccess::UnregisterReplicatedComponents(this, ValidatedComponents);
	}

	for (TNotNull<component*> Component : ValidatedComponents)
	{

#if WITH_EDITOR
		if (UE::EntityEditor::VerseFields::IsEnabled())
		{
			// Destroy or keep the field this component is the value of. Must run before the
			// data-side RemoveComponent so the row mapping is still resolvable.
			if (UE::Editor::DataStorage::ICoreProvider* Storage = UE::Editor::DataStorage::GetMutableDataStorageFeature<UE::Editor::DataStorage::ICoreProvider>(UE::Editor::DataStorage::StorageFeatureName))
			{
				if (UE::Editor::DataStorage::ICompatibilityProvider* Compat = UE::Editor::DataStorage::GetMutableDataStorageFeature<UE::Editor::DataStorage::ICompatibilityProvider>(UE::Editor::DataStorage::CompatibilityFeatureName))
				{
				const UE::Editor::DataStorage::RowHandle ComponentRow = Compat->FindRowWithCompatibleObject(Component);
				if (Storage->IsRowAssigned(ComponentRow))
				{
					UE::EntityEditor::VerseFields::RemoveFieldValue(*Storage, ComponentRow, *Component);
				}
				}
			}
		}
#endif // WITH_EDITOR

		// Finally remove it from our array
		FEntitySerializedDataAccess::RemoveComponent(this, Component);
	}

	return Result;
}

bool entity::RemoveComponentInternal(const TSubclassOf<component> ComponentType)
{
	if (component* CompToRemove = GetComponentByType(ComponentType))
	{
		return RemoveComponentInternal(CompToRemove);
	}

	return false;
}

component* entity::GetComponentByClass(const UClass* ComponentClass) const
{
	if (!ComponentClass)
	{
		return nullptr;
	}

	check(ComponentClass->IsChildOf(verse::component::StaticClass()));
	if (GEntityOperationLists != nullptr)
	{
		TOptional<component*> Result;

		auto CheckOperation = [ComponentClass, &Result](const FEntityPendingOperation& Operation) -> EIteration
		{
			if (Operation.Object && Operation.Object->IsA(ComponentClass))
			{
				if (Operation.Type == EEntityOperationType::Component)
				{
					if (Operation.Action == EEntityOperationAction::Remove)
					{
						Result = nullptr;
					}
					else if (Operation.Action == EEntityOperationAction::Add)
					{
						Result = CastChecked<component>(Operation.Object);
					}
				}
			}
			return !Result.IsSet() ? EIteration::Continue : EIteration::Break;
		};

		// CheckOperation does not test the operation type. The links visit only component operations, and in the legacy walk
		// an operation on an object that is not a component of ComponentClass fails the IsA test.
		if (bUseComponentOperationLinks)
		{
			ForEachPendingComponentOperationReverse(this, CheckOperation);
		}
		else
		{
			ForEachEntityOperationReverse(this, CheckOperation);
		}

		if (Result)
		{
			return *Result;
		}
	}

	return FEntitySerializedDataAccess::FindComponentByClass(this, ComponentClass);
}

transform_component* entity::GetTransformComponent() const
{
	// TransformComponentIndexHint must stay in the padding ahead of World: entity must not grow.
	static_assert(STRUCT_OFFSET(entity, World) == Align(STRUCT_OFFSET(entity, NotificationStateForReentrance) + sizeof(EEntityNotificationState), alignof(TWeakObjectPtr<UWorld>)));

	const UClass* TransformClass = transform_component::StaticClass();

	// A pending operation can add or remove the component ahead of the serialized list.
	if (GEntityOperationLists != nullptr)
	{
		return static_cast<transform_component*>(GetComponentByClass(TransformClass));
	}

	return static_cast<transform_component*>(FEntitySerializedDataAccess::FindComponentByClass(this, TransformClass, &TransformComponentIndexHint));
}

void entity::SyncComponentNotificationState(TNotNull<component*> ComponentToSync)
{
	// Calling lifetime can result in reentrant calls, so we open a scoped operation.
	FScopedEntityOperation ScopedEntityOperation(this, EEntityNotificationState::SyncingComponent);

	bool bShouldNotifyInitialize = false;
	bool bShouldNotifyAddedToScene = false;
	bool bShouldNotifyBeginSimulation = false;
	GetRequiredNotifications(NotificationStateForReentrance, bShouldNotifyInitialize, bShouldNotifyAddedToScene, bShouldNotifyBeginSimulation);

	const int NewlyAddedComponentStartIndex = GetComponentsInternal().Num();
	const int NewlyAddedEntityStartIndex = GetEntitiesInternal().Num();

	switch (ComponentToSync->NotificationState)
	{
	case EEntityNotificationState::Created:
	case EEntityNotificationState::ReInstantiated:
		// Initialize component now so it'll be initializer for the caller
		if (bShouldNotifyInitialize)
		{
			// This will limit the newly added components created while notifying the to Initialized 
			// and the rest of the notification for the newly added will also be handled in the next phase
			NotificationStateForReentrance = EEntityNotificationState::Initializing;

			ComponentToSync->NotifyInitialized(this);
		}
		[[fallthrough]];
	case EEntityNotificationState::Initialized:
		if (bShouldNotifyAddedToScene)
		{
			TNotNull<UWorld*> WorldRef = GetWorldChecked();

			// This will limit the newly added component to AddedToScene
			// and the rest of the notification for the newly added components will also be handled in the next phase
			NotificationStateForReentrance = EEntityNotificationState::AddingToScene;

			// Same batching and read-back contract as AddComponentsInternal: the consume point below and the pulled-through children build grouped when this block ends.
			UE::SceneGraphAPI::Mass::FScopedEntityCreationBatch MassCreationBatch;

			// Same consume point as AddComponentsInternal.
			UE::SceneGraphAPI::Mass::EnsureMassEntityCreated(this);

			ComponentToSync->NotifyAddedToScene(GetWorldChecked());
	
			// Entities and components could have been added as a result of the previous NotifyInitialized
			// We now pull them through the AddedToScene phase in lockstep with the other newly 
			// added components.
			TArray<TNonNullPtr<component>> CurrentComponents = GetComponentsInternal();
			for (int I = NewlyAddedComponentStartIndex; I < CurrentComponents.Num(); I++)
			{
				component* CurrentComponent = CurrentComponents[I];
				if (CurrentComponent->NotificationState < EEntityNotificationState::AddingToScene)
				{
					CurrentComponent->NotifyAddedToScene(WorldRef);
				}
			}

			TArray<TNonNullPtr<entity>> CurrentEntities = GetEntitiesInternal();
			for (int I = NewlyAddedEntityStartIndex; I < CurrentEntities.Num(); I++)
			{
				entity* AddedEntity = CurrentEntities[I];
				if (AddedEntity->NotificationState < EEntityNotificationState::AddingToScene)
				{
					AddedEntity->AddedToScene(WorldRef);
				}
			}
		}
		[[fallthrough]];
	case EEntityNotificationState::AddedToScene:
		if (bShouldNotifyBeginSimulation)
		{
			// This will limit the newly added component to BeganSimulation 
			NotificationStateForReentrance = EEntityNotificationState::BeginningSimulation;
	
			ComponentToSync->NotifyBeginSimulation();
	
			// Entities and components could have been added as a result of the previous NotifyInitialized
			// or NotifyAddedToScene calls. We now pull them through the BeginSimulation phase
			// in lockstep with the other newly added components.
			TArray<TNonNullPtr<component>> CurrentComponents = GetComponentsInternal();
			for (int I = NewlyAddedComponentStartIndex; I < CurrentComponents.Num(); I++)
			{
				component* CurrentComponent = CurrentComponents[I];
				if (CurrentComponent->NotificationState < EEntityNotificationState::BeginningSimulation)
				{
					CurrentComponent->NotifyBeginSimulation();
				}
			}

			TArray<TNonNullPtr<entity>> CurrentEntities = GetEntitiesInternal();
			for (int I = NewlyAddedEntityStartIndex; I < CurrentEntities.Num(); I++)
			{
				entity* AddedEntity = CurrentEntities[I];
				if (AddedEntity->NotificationState < EEntityNotificationState::BeginningSimulation)
				{
					AddedEntity->BeginSimulation();
				}
			}
		}
		break;
	default:
		// Nothing to do
		break;
	}
}

component* entity::GetOrCreateComponentByType(TSubclassOf<component> Type)
{
	if (component* Component = GetComponentByType(component::GetComponentKeyType(Type)))
	{
		if (Component->IsA(Type))
		{
			// Ensure component matches the init phase of the requesting call
			SyncComponentNotificationState(Component);
			return Component;
		}
		else
		{
			// We have a component of the base type key, but not the exact type we're looking for.
			// We cannot create the requested component since it would violate the one
			// component of a type rule.
			return nullptr;
		}
	}
	else
	{
		// CreateComponent will initialize the component state
		return CreateComponentNative(Type);
	}
}

bool entity::HasComponentOfType(TSubclassOf<component> Type) const
{
	return GetComponentByType(Type) != nullptr;
}

bool entity::ComponentArrayHasComponentOfType(TArrayView<const TNotNull<component*>> TestComponents, TSubclassOf<component> Type) const
{
	for (TNotNull<component*> Component : TestComponents)
	{
		if (Component->IsA(Type))
		{
			return true;
		}
	}

	return false;
}

#if WITH_EDITOR

void entity::OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext)
{
	Super::OnCookEvent(CookEvent, CookContext);

	if (CookEvent == UE::Cook::ECookEvent::PlatformCookDependencies && CookContext.IsCooking())
	{
		// An entity instantiated from a prefab (including an inherited child entity whose own class is native
		// verse::entity and therefore not covered by GetSavedExportClassChainPackages) depends transitively on its
		// archetype's prefab package so edits to OFPE child entities or nested prefabs invalidate this package too.
		if (const UObject* Archetype = GetArchetype())
		{
			const UObject* ArchetypeRoot = Archetype->GetOutermostObject();
			const UPackage* ArchetypeRootPackage = ArchetypeRoot ? ArchetypeRoot->GetPackage() : Archetype->GetPackage();
			const UObject* SelfRoot = GetOutermostObject();
			const UPackage* SelfRootPackage = SelfRoot ? SelfRoot->GetPackage() : GetPackage();

			if (ArchetypeRootPackage
				&& ArchetypeRootPackage != SelfRootPackage
				&& ArchetypeRootPackage != GetPackage()
				&& ArchetypeRootPackage != GetTransientPackage()
				&& !ArchetypeRootPackage->HasAnyPackageFlags(PKG_InMemoryOnly))
			{
				const FName ArchetypeRootPackageName = !ArchetypeRootPackage->GetLoadedPath().IsEmpty()
					? ArchetypeRootPackage->GetLoadedPath().GetPackageFName()
					: ArchetypeRootPackage->GetFName();

				const FNameBuilder PackageNameBuilder(ArchetypeRootPackageName);
				if (!ArchetypeRootPackageName.IsNone()
					&& !FPackageName::IsScriptPackage(PackageNameBuilder)
					&& !FPackageName::IsVersePackage(PackageNameBuilder))
				{
					CookContext.AddLoadBuildDependency(UE::Cook::FCookDependency::TransitiveBuild(ArchetypeRootPackageName));
				}
			}
		}
	}
}

void entity::PreSave(FObjectPreSaveContext SaveContext)
{
	Super::PreSave(SaveContext);

	// Verify consistency of bSaveOwnedEntitiesAsExternalFiles and RF_HasDynamicImports
	const bool bDynamicImportsConsistent = (HasAnyFlags(RF_HasDynamicImports) == bSaveOwnedEntitiesAsExternalFiles);
	if (!ensureMsgf(bDynamicImportsConsistent,
			TEXT("About to save Entity \"%s\" which had inconsistent RF_HasDynamicImports (%s) and bSaveOwnedEntitiesAsExternalFiles (%s)"),
			*GetName(),
			HasAnyFlags(RF_HasDynamicImports) ? TEXT("True") : TEXT("False"),
			bSaveOwnedEntitiesAsExternalFiles ? TEXT("True") : TEXT("False")))
	{
		bSaveOwnedEntitiesAsExternalFiles = HasAnyFlags(RF_HasDynamicImports);
	}
}

void entity::PreEditChange(FEditPropertyChain& PropertyChainAboutToChange)
{
	Super::PreEditChange(PropertyChainAboutToChange);

	// Nothing special to do with garbaged objects
	if (!IsValidChecked(this))
	{
		return;
	}

	// Handle the last entity that gets notified in the chain
	if (!PropertyChainAboutToChange.GetActiveNode() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>() ||
		!PropertyChainAboutToChange.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>()->IsChildOf(StaticClass()))
	{
		// Any modification to the array of Entities does not need the parent to be removed from the scene
		if (PropertyChainAboutToChange.GetActiveNode() && !PropertyChainAboutToChange.GetActiveNode()->GetNextNode())
		{
			FProperty* ChangedProperty = PropertyChainAboutToChange.GetActiveNode()->GetValue();
			if (ChangedProperty == StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName()))
			{
				return;
			}
		}

		FChangeInfo Info;
		EPropertyChangeType::Type ChangeType;
		if (UE::Editor::EditChangeInfoUtil::GetChangeType(this, ChangeType))
		{
			Info.ChangeType = ChangeType;
		}
		OnPreEditChange(Info);
	}
}

void entity::PostEditChangeChainProperty(FPropertyChangedChainEvent& PropertyChangedEvent)
{
	Super::PostEditChangeChainProperty(PropertyChangedEvent);

	// Nothing special to do with garbaged objects
	if (!IsValidChecked(this))
	{
		return;
	}

	// Handle the last entity that gets notified in the chain
	if (!PropertyChangedEvent.PropertyChain.GetActiveNode() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>() ||
		!PropertyChangedEvent.PropertyChain.GetActiveNode()->GetPrevNode()->GetValue()->GetOwner<UClass>()->IsChildOf(StaticClass()) )
	{
		// Any modification to the array of Entities does not need the parent to be removed from the scene
		if (PropertyChangedEvent.PropertyChain.GetActiveNode() && !PropertyChangedEvent.PropertyChain.GetActiveNode()->GetNextNode())
		{
			FProperty* ChangedProperty = PropertyChangedEvent.PropertyChain.GetActiveNode()->GetValue();
			if (ChangedProperty == StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName()))
			{
				return;
			}
		}

		FChangeInfo Info;
		Info.ChangeType = PropertyChangedEvent.ChangeType;
		OnPostEditChange(Info);
	}
}

bool entity::Modify(bool bAlwaysMarkDirty)
{
	return Super::Modify(bAlwaysMarkDirty && !UE::SceneGraphUtil::IsInEditorPreviewWrites(this));
}

bool entity::IsCapturingAsRootObjectForTransaction() const
{
	return true;
}

void entity::PreEditUndo()
{
	Super::PreEditUndo();

	OnPreEditChange(FChangeInfo());
}

void entity::PostEditUndo()
{
	Super::PostEditUndo();

	// Undo can re-add this entity's or a component's value row after CleanUp dropped its field link, so let both owners rescan.
	if (UE::EntityEditor::VerseFields::IsEnabled())
	{
		using namespace UE::Editor::DataStorage;
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		ICompatibilityProvider* Compat = GetMutableDataStorageFeature<ICompatibilityProvider>(CompatibilityFeatureName);
		if (Storage && Compat)
		{
			UE::EntityEditor::VerseFields::MarkFieldOwnerMayHaveOrphans(*Storage, Compat->FindRowWithCompatibleObject(this));
			if (const entity* ParentEntity = GetParentNative())
			{
				UE::EntityEditor::VerseFields::MarkFieldOwnerMayHaveOrphans(*Storage, Compat->FindRowWithCompatibleObject(ParentEntity));
			}
		}
	}

	OnPostEditChange(FChangeInfo());
}

TSharedPtr<ITransactionObjectAnnotation> entity::FactoryTransactionAnnotation(const ETransactionAnnotationCreationMode InCreationMode) const
{
	if (!UE::EntityEditor::VerseFields::IsEnabled())
	{
		return Super::FactoryTransactionAnnotation(InCreationMode);
	}
	if (InCreationMode == ETransactionAnnotationCreationMode::DefaultInstance)
	{
		return UE::EntityEditor::VerseFields::MakeFieldTransactionAnnotation(nullptr);
	}
	return UE::EntityEditor::VerseFields::MakeFieldTransactionAnnotation(this);
}

void entity::PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation)
{
	if (UE::EntityEditor::VerseFields::IsEnabled() && TransactionAnnotation.IsValid())
	{
		UE::EntityEditor::VerseFields::RestoreFieldTransactionAnnotation(*this, *TransactionAnnotation);
	}

	PostEditUndo();
}

void entity::OnPreEditChange(const FChangeInfo& Info)
{
	if (UE::EntityConfig::bAvoidInteractiveReinitialization && (Info.ChangeType & EPropertyChangeType::Interactive) != 0)
	{
		// Skip the remove/re-add teardown for an in-progress interactive edit (i.e. a slider drag). The
		//  entity will be reinitialized at the final non-interactive PreEditChange/PostEditChange pair.
		UE_LOGF(LogEntity, Verbose, "%s: %ls(0x%p) Skipping teardown due to interactive change.", __FUNCTION__, *GetNameSafe(this), this);
		return;
	}

	entity* ParentPtr = Parent.Get();

	const bool bShouldRemoveForReadd =
		// Don't need to readd entities that are deleted(not valid)
		IsValidChecked(this) &&
		// The parent is also valid
		IsValid(ParentPtr) &&
		// We are not in the middle of another chain
		!bSuppressReAdds;

	UE_LOGF(LogEntity, Verbose, "%s: %ls(0x%p) parent:%ls:(0x%p) Removing:%ls", __FUNCTION__, *GetNameSafe(this), this, *GetNameSafe(ParentPtr), ParentPtr, bShouldRemoveForReadd ? TEXT("true") : TEXT("false"))
	if (bShouldRemoveForReadd)
	{
		Parent->RemoveEntityInternal(this);
		SetRestoreParent(ParentPtr);  // Removing the entity de-initializes it, clearing RestoreParent, so we have to reset it after.
	}
}

void entity::OnPostEditChange(const FChangeInfo& Info)
{
	entity* RestoreParentPtr = GetRestoreParent();
	const bool bShouldReAddEntity =
		// If the parent not valid
		!Parent.IsValid() && 
		// Don't need to readd entities that are deleted(not valid)
		IsValidChecked(this) &&
		// Only need to initialize if we came from a state that saw it as a possibility
		IsValid(RestoreParentPtr) &&
		// And not in another chain
		!bSuppressReAdds;

	UE_LOGF(LogEntity, Verbose, "%s: %ls(0x%p) parent:%ls:(0x%p) ReAdd:%ls", __FUNCTION__, *GetNameSafe(this), this, *GetNameSafe(RestoreParentPtr), RestoreParentPtr, bShouldReAddEntity? TEXT("true") : TEXT("false"))
	if (bShouldReAddEntity)
	{
		// Note that we don't blindly skip reinitialization for interactive changes even if bAvoidInteractiveReinitialization
		//  was true, because a detail customization might not have passed down ChangeType to PreEditChange, failing to
		//  prevent teardown. But if bShouldReAddEntity was true and so was bAvoidInteractiveReinitialization, we can
		//  optionally complain to catch these cases.
		if (UE::EntityConfig::bAvoidInteractiveReinitialization && UE::EntityConfig::bEnsureAgainstInteractiveReinitialization)
		{
			ensureMsgf((Info.ChangeType & EPropertyChangeType::Interactive) == 0, 
				TEXT("Do not expect entity to have been torn down in an interactive change. Did a detail customization not "
					"pass down the change type through EditChangeInfoUtil?"));
		}

		// Suppress chains where field edits during the add chain can trigger further removals and re-adds.
		bSuppressReAdds = true;

		// TODO: This block is a hack to work around UE-199168, where undoing the deletion of a component to the CDO
		// mistakenly adds a dead version of the component to entities in the world. It can be removed once that bug
		// is fixed at the source. Note that the workaround assumes that we don't edit other entities in the hierarchy
		// at the same time (valid for the delete component case), otherwise we'd need to check the whole hierarchy here
		// or move this outside of the bShouldReinitialize block.
#if WITH_EDITOR
		FEntitySerializedDataAccess::RemoveComponentByPredicate(this, [this](component* Component)
		{
			return !Component || !IsValid(Component);
		}, /*bSkipValidCheck =*/ true);

		// This is used as a safety against UE-202028, force delete of a prefab creates null entries in the array of entities
		FEntitySerializedDataAccess::RemoveOwnedEntityByPredicate(this, [this](entity* Entity)
		{
			return !Entity || !IsValid(Entity);
		}, /*bSkipValidCheck =*/ true);
#endif // WITH_EDITOR

		// Make sure the entity is not already in the restore parent because of the undo operation.
		// By removing it from here we force it to go through the lifetime operation,
		// otherwise they will be skipped.
		FEntitySerializedDataAccess::RemoveOwnedEntityByPredicate(RestoreParentPtr, [this](entity* Entity)
		{
			return this == Entity;
		});
		Parent = RestoreParentPtr;
		RestoreParentPtr->AddEntityInternal(this);
		bSuppressReAdds = false;
	}
}


void entity::InjectDynamicImportsFor(const FLinkerLoad& Linker, const FObjectExport& Export, TArray<FDynamicImport>& OutDynamicImports)
{
	FEntityExternalObjectsOverrideHelper::ImportExternalOverrides(Linker, Export, OutDynamicImports);
}

void entity::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const
{
	Super::GetAssetRegistryTags(Context);

	if (IsAsset())
	{	
		if (verse::entity* Outer = Cast<verse::entity>(GetOuter()))
		{
			FEntityExternalObjectsOverrideHelper Helper(Outer);
			Helper.GetAssetRegistryTags(this, Context);
		}
	}	
}

#endif // WITH_EDITOR

#if WITH_EDITORONLY_DATA
void entity::GetPackageStructuredMetadata(FPackageStructuredMetadataContext& Context)
{
	Super::GetPackageStructuredMetadata(Context);

	if (!::UE::EntityConfig::bPackageStructuredMetadataEnabled)
	{
		return;
	}

	const entity* Entity = CastChecked<entity>(Context.GetObject());

	// Entity metadata is written on the game thread only: the override record reads the entity's components and archetype chain, which the
	// game thread owns, and calls into Verse and uses caches, game thread only. UPackage::SaveAsync harvests a package without a map on a
	// task worker, so none of its entity packages gets metadata (map packages are harvested on the game thread). UPackage::SaveConcurrent
	// harvests in a ParallelFor, on workers and on the game thread for the iterations it runs itself, so it writes the metadata of some of its
	// entity packages and not of the others. A package saved without it has no package marker, so the scan flags its entities
	// MetaDataUnreadable and they read Unavailable rather than as inheriting everything.
	// No editor workflow saves entity packages off the game thread.
	// @todo_sg_metadata Saves off the game thread write no entity metadata: support them before the feature is enabled by default. The save queries exist only inside this hook and on its thread, so build the record on the game thread before the harvest (PreSave) and only check it against the queries and add it here.
	if (!IsInGameThread())
	{
		UE_LOGF(LogEntity, Warning, "Package '%ls' was saved off the game thread, so it holds no entity metadata: its entities read Unavailable until it is saved on the game thread.", *Context.GetPackage()->GetName());
		return;
	}

	// The entity's metadata: its override record, and the package marker on the package's outermost entities (UE::EntityMetaData::Write::ContributeEntityMetaData)
	UE::EntityMetaData::Write::ContributeEntityMetaData(*Entity, Context);
}

/**
 * Entities store a reflected parent reference ("RestoreParent") that is used for
 * 1. Restoring its parent after the Pre/PostEditChange de-initialization scope.
 * 2. Restoring its parent after a transaction, e.g. undoing the deletion of the entity. Thus, the property is transactional.
 * When opening a Prefab in the Prefab Editor, the CDO entity will be added to a temporary world. This would assign the level entity to "RestoreParent".
 * If the Prefab Editor is now closed or reopened and an undo transaction is executed, the CDO entity would try to re-attach itself to the old level
 * entity. Instead, we want the CDO to re-attach itself to nothing or to the level entity of the currently opened Prefab Editor.
 *
 * To solve this issue, CDOs do not use the transactional "RestoreParent" property but a non-transactional annotation to cache and restore their parent instead.
 */
struct FClassDefaultRestoreParentCache
{
	bool IsDefault() const { return Parent == nullptr; }
	TObjectPtr<UObject> Parent;
};
static FUObjectAnnotationSparse<FClassDefaultRestoreParentCache, true> ClassDefaultRestoreParentAnnotations;

entity* entity::GetRestoreParent() const
{
	UObject* Object = HasAnyFlags(RF_ClassDefaultObject) ? ClassDefaultRestoreParentAnnotations.GetAnnotation(this).Parent : RestoreParent;
	return CastChecked<entity>(Object, ECastCheckedType::NullAllowed);
}

void entity::SetRestoreParent(entity* InRestoreParent)
{
	if (HasAnyFlags(RF_ClassDefaultObject))
	{
		ClassDefaultRestoreParentAnnotations.AddAnnotation(this, { InRestoreParent });
	}
	else
	{
		RestoreParent = InRestoreParent;
	}
}
#endif // WITH_EDITORONLY_DATA

FVerseTagKey entity::AddTag(TNonNullPtr<tag> Tag)
{
	return EntityTagFunctions::AddTag(this, Tag);
}

void entity::AddTag(TNonNullPtr<tag> Tag, FVerseTagKey& KeyOut)
{
	KeyOut = EntityTagFunctions::AddTag(this, Tag);
}

TOptional<EVerseTrue> entity::RemoveTag(const FVerseTagKey& Key)
{
	return EntityTagFunctions::RemoveTag(this, Key);
}

TOptional<EVerseTrue> entity::RemoveAllTags(castable_subtype<tag> tag_type)
{
	return EntityTagFunctions::RemoveAllTags(this, tag_type);
}

TOptional<EVerseTrue> entity::RemoveAllTagsExcept(castable_subtype<tag> tag_type)
{
	return EntityTagFunctions::RemoveAllTagsExcept(this, tag_type);
}

TOptional<EVerseTrue> entity::RemoveAllTagsExcept(TArray<castable_subtype<tag>> const& tag_types)
{
	return EntityTagFunctions::RemoveAllTagsExcept(this, tag_types);
}

TOptional<EVerseTrue> entity::ContainsTag(castable_subtype<tag> tag_type) const
{
	return EntityTagFunctions::ContainsTag(this, tag_type);
}

TOptional<EVerseTrue> entity::ContainsAllTags(TArray<castable_subtype<tag>> const& tag_types) const
{
	return EntityTagFunctions::ContainsAllTags(this, tag_types);
}

TOptional<EVerseTrue> entity::ContainsAnyTag(TArray<castable_subtype<tag>> const& tag_types) const
{
	return EntityTagFunctions::ContainsAnyTag(this, tag_types);
}

TNonNullPtr<diagnostic> entity::GetDiagnostic()
{
	return diagnostic::New(FStringToVerseString(GetFullNameSafe(this)));
}

bool entity::IsValidParent(TNonNullPtr<verse::entity> Entity) const
{
	return true;
}

void entity::CollectReferencedAssets(TArray<TObjectPtr<UVerseAssetPtr>>& OutReferencedAssets, const verse::Assets::EReferencedAssetsFlags Flags) const
{
	TArray<TNonNullPtr<const verse::entity>> Entities{ this };
	int32 EntityIndex = 0;

	do
	{
		const verse::entity* CurrentEntity = Entities[EntityIndex];
		FForEachEntityComponentHelper::ForEachComponent(CurrentEntity, [&OutReferencedAssets, Flags](TNotNull<const verse::component*> Component)
		{
			verse::Assets::CollectReferencedAssets(Component, OutReferencedAssets, Flags);
			return true;
		});

		FForEachEntityHelper::ForEachEntity(CurrentEntity, [&Entities](const verse::entity* OwnedEntity)
		{
			Entities.Add(OwnedEntity);
			return true;
		});
	}
	while (Entities.IsValidIndex(++EntityIndex));
}

namespace SceneGraph
{

// 'operator_U_2e * _U' is the mangler for every native extension method it seems
/**
 * Gets the assets on the server of every component on the entity and all of its children entities and preloads and stores refs to them in the verse assets.
 */
FVerseResult operator_U_2ePreload_U(TVerseCall<bool> Call, TNonNullPtr<verse::entity> Entity)
{
	// If this is called on the same entity twice, we still allow it to 'load' the assets so it can suspend and return at the correct time.
	verse::Assets::FPreloadAssetsAsyncDelegate FinishedLoadingCallback = verse::Assets::FPreloadAssetsAsyncDelegate::CreateLambda([StrongCall = TStrongVerseCall{ Call }](const EAsyncLoadingResult::Type InResult)
		{
			if (StrongCall)
			{
				StrongCall.Return(verse::FExecutionContext::GetActiveContext(), InResult == EAsyncLoadingResult::Succeeded);
			}
		}
	);

	if (!UE::SceneGraphAPI::PreloadEntityNative(Entity, FinishedLoadingCallback))
	{
		// We can safely call Return twice (in the case of the callback being executed before this)
		return Call.Return(verse::FExecutionContext::GetActiveContext(), true);
	}

	return Call.Suspend(verse::FExecutionContext::GetActiveContext());
}
TOptional<EVerseTrue> operator_U_2eIsInScene_U(TNonNullPtr<verse::entity> Entity)
{
	return Entity->IsInScene() ? TOptional<EVerseTrue>{EVerseTrue::Value} : NullOpt;
}

} // SceneGraph

} // verse

/*************************
* FForEachEntityComponentHelper
**************************/

#if WITH_EDITORONLY_DATA
void UBaseEntity::PostInitProperties()
{
	Super::PostInitProperties();

	// Because we add the CDOs directly into a prefab editor world, some transient values are set. 
	// But when creating an object, we are copying all the transient values from the CDO to the instance and 
	// that creates problems with the following values. So make sure they reset.
	RestoreParent = nullptr;
	RestoreParentForPaste.Reset();

	// By default, don't store owned entities as external files
	bSaveOwnedEntitiesAsExternalFiles = false;
}

void UBaseEntity::SetSaveOwnedEntitiesAsExternalFiles(bool bInSaveOwnedEntitiesAsExternalFiles)
{
	// Set both the boolean flag bSaveOwnedEntitiesAsExternalFiles which is mainly used for pre-RF_HasDynamicImports loading paths.
	// RF_HasDynamicImports will eventually fully replace the flag if it proves to fix reinstanciation issues, asserts, etc. linked to loading external entities dynamically through virtual methods.
	bSaveOwnedEntitiesAsExternalFiles = bInSaveOwnedEntitiesAsExternalFiles;
	if (bInSaveOwnedEntitiesAsExternalFiles)
	{
		SetFlags(RF_HasDynamicImports);
	}
	else
	{
		ClearFlags(RF_HasDynamicImports);
	}

	// Manually flag the overrides for this object
	if (FOverriddenPropertySet* OverriddenSet = FOverridableManager::Get().GetOverriddenProperties(this))
	{
		// Look the override node associated with the property
		FProperty* Property = verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName());
		FOverriddenPropertyNodeID OverriddenID(Property);
		OverriddenSet->SetExternalizedOverriddenProperty(OverriddenID, bInSaveOwnedEntitiesAsExternalFiles);
	}
}
#endif //WITH_EDITORONLY_DATA

/*******************************
* FForEachEntityComponentHelper
********************************/

template<typename FunctorType>
static void ForEachComponentInternalImpl(TNotNull<verse::entity*> Entity, FunctorType&& Functor, EEntityIterationFlags Flags)
{
	const bool bSkipValidCheck = !!(Flags & EEntityIterationFlags::SkipValidCheck);
	const bool bIncludePending = !!(Flags & EEntityIterationFlags::IncludePending);

	if (bIncludePending)
	{
		// Relying on GetComponents to consider pending operations
		TArray<TNonNullPtr<verse::component>> Components;
		Entity->GetComponents(Components, Flags);

		for (verse::component* Component : Components)
		{
			if (bSkipValidCheck || ensureMsgf(IsValid(Component), TEXT("Expecting all components to be valid pointers")))
			{
				if (!Functor(Component))
				{
					break;
				}
			}
		}
	}
	else
	{
		FEntitySerializedDataAccess::ForEachComponent(Entity, [&Functor, bSkipValidCheck](verse::component* Component)
		{
			if ((bSkipValidCheck || Component) && !Functor(Component))
			{
				return EIteration::Break;
			}
			return EIteration::Continue;
		}
		, bSkipValidCheck);
	}
}

#if UE_ENABLE_NOTNULL_WRAPPER
template<typename FunctorType>
static void ForEachComponentInternalChecked(TNotNull<verse::entity*> Entity, FunctorType&& Functor, EEntityIterationFlags Flags)
{
	checkf(!(Flags & EEntityIterationFlags::SkipValidCheck),
		TEXT("FForEachEntityComponentHelper::ForEachComponent() should not use TNotNull as the functor argument type with EEntityIterationFlags::SkipValidCheck"));
	ForEachComponentInternalImpl(Entity, Forward<FunctorType>(Functor), Flags);
}

void FForEachEntityComponentHelper::ForEachComponentInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(TNotNull<verse::component*>)> Functor, EEntityIterationFlags Flags)
{
	ForEachComponentInternalChecked(Entity, Functor, Flags);
}

void FForEachEntityComponentHelper::ForEachComponentInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(TNotNull<const verse::component*>)> Functor, EEntityIterationFlags Flags)
{
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity));
	ForEachComponentInternalChecked(VisitEntity, Functor, Flags);
}
#endif

void FForEachEntityComponentHelper::ForEachComponentInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(verse::component*)> Functor, EEntityIterationFlags Flags)
{
	ForEachComponentInternalImpl(Entity, Functor, Flags);
}

void FForEachEntityComponentHelper::ForEachComponentInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(const verse::component*)> Functor, EEntityIterationFlags Flags)
{
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity));
	ForEachComponentInternalImpl(VisitEntity, Functor, Flags);
}

/*************************
* FForEachEntityHelper
**************************/

template<typename FunctorType>
static void ForEachEntityInternalImpl(TNotNull<verse::entity*> Entity, FunctorType&& Functor, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath = nullptr)
{
	const bool bSkipValidCheck = !!(Flags & EEntityIterationFlags::SkipValidCheck);
	const bool bIncludePending = !!(Flags & EEntityIterationFlags::IncludePending);

	// Pending operations and access filtering both need the full GetEntities path rather than the raw serialized data.
	if (bIncludePending || CallerPath)
	{
		TArray<TNonNullPtr<verse::entity>> OwnedEntities;
		FForEachEntityHelper::GetOwnedEntities(Entity, OwnedEntities, Flags, CallerPath);

		for (UObject* OwnedEntityPtr : OwnedEntities)
		{
			verse::entity* OwnedEntity = CastChecked<verse::entity>(OwnedEntityPtr, ECastCheckedType::NullAllowed);
			if (bSkipValidCheck || ensureMsgf(IsValid(OwnedEntity), TEXT("Expecting all owned entities to be valid pointers")))
			{
				if (!Functor(OwnedEntity))
				{
					break;
				}
			}
		}
	}
	else
	{
		FEntitySerializedDataAccess::ForEachOwnedEntity(Entity, [&Functor](verse::entity* OwnedEntity)
		{
			if (!Functor(OwnedEntity))
			{
				return EIteration::Break;
			}
			return EIteration::Continue;
		}
		, bSkipValidCheck);
	}
}

#if UE_ENABLE_NOTNULL_WRAPPER
template<typename FunctorType>
static void ForEachEntityInternalChecked(TNotNull<verse::entity*> Entity, FunctorType&& Functor, EEntityIterationFlags Flags)
{
	checkf(!(Flags & EEntityIterationFlags::SkipValidCheck),
		TEXT("FForEachEntityHelper::ForEachEntity() should not use TNotNull as the functor argument type with EEntityIterationFlags::SkipValidCheck"));
	ForEachEntityInternalImpl(Entity, Forward<FunctorType>(Functor), Flags);
}

void FForEachEntityHelper::ForEachEntityInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(TNotNull<verse::entity*>)> Functor, EEntityIterationFlags Flags)
{
	ForEachEntityInternalChecked(Entity, Functor, Flags);
}

void FForEachEntityHelper::ForEachEntityInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(TNotNull<const verse::entity*>)> Functor, EEntityIterationFlags Flags)
{
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity));
	ForEachEntityInternalChecked(VisitEntity, Functor, Flags);
}
#endif

void FForEachEntityHelper::ForEachEntityInternal(TNotNull<verse::entity*> Entity, TFunctionRef<bool(verse::entity*)> Functor, EEntityIterationFlags Flags)
{
	ForEachEntityInternalImpl(Entity, Functor, Flags);
}

void FForEachEntityHelper::ForEachEntityInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<bool(const verse::entity*)> Functor, EEntityIterationFlags Flags)
{
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity));
	ForEachEntityInternalImpl(VisitEntity, Functor, Flags);
}

void FForEachEntityHelper::GetOwnedEntities(TNotNull<const verse::entity*> Entity, TArray<TNonNullPtr<verse::entity>>& OutEntities, EEntityIterationFlags Flags, const UE::Core::FWeakVersePath* CallerPath)
{
	if (CallerPath)
	{
		Entity->GetEntities(OutEntities, Flags, *CallerPath);
	}
	else
	{
		Entity->GetEntities(OutEntities, Flags);
	}
}

bool FForEachEntityHelper::IsDescendantAccessible(TNotNull<const verse::entity*> Root, const verse::entity* Entity, const UE::Core::FWeakVersePath& CallerPath)
{
	const verse::entity* RootEntity = Root;
	for (; Entity && Entity != RootEntity; Entity = Entity->GetParentNative())
	{
		if (!Entity->IsDirectlyAccessible(CallerPath))
		{
			return false;
		}
	}
	return true;
}

void FForEachEntityHelper::VisitDescendantsInternal(TNotNull<verse::entity*> Entity, TFunctionRef<EControlFlow(TNotNull<verse::entity*> Entity)> Functor, const UE::Core::FWeakVersePath* CallerPath)
{
	auto VisitEntity = [Functor, CallerPath](TNotNull<verse::entity*> VisitedEntity, auto VisitDescendant) -> EControlFlow
	{
		EControlFlow RetValue = EControlFlow::StepOver;
		ForEachEntityInternalImpl(VisitedEntity, [&Functor, &RetValue, VisitDescendant](TNotNull<verse::entity*> Descendant)
		{
			RetValue = Functor(Descendant);
			switch(RetValue)
			{
				case EControlFlow::Stop:
					return false;
				case EControlFlow::StepOut:
					RetValue = EControlFlow::StepOver;
					return false;
				case EControlFlow::StepInto:
					if (VisitDescendant(Descendant, VisitDescendant) == EControlFlow::Stop)
					{
						RetValue = EControlFlow::Stop;
						return false;
					}
					// Continue to next descendant
					RetValue = EControlFlow::StepOver;
					return true;
				case EControlFlow::StepOver:
					// Continue to next descendant
					return true;
				default:
					checkf(false, TEXT("Unhandled control flow"));
					return true;
			}
		}
		, EEntityIterationFlags::IncludePending, CallerPath);
		return RetValue;
	};
	VisitEntity(Entity, VisitEntity);
}

void FForEachEntityHelper::VisitDescendantsInternal(TNotNull<const verse::entity*> Entity, TFunctionRef<EControlFlow(TNotNull<const verse::entity*> Entity)> Functor, const UE::Core::FWeakVersePath* CallerPath)
{
	// Defer to the non-const overload
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(Entity));
	VisitDescendantsInternal(VisitEntity, [&Functor](TNotNull<verse::entity*> VisitedEntity)
	{
		return Functor(VisitedEntity);
	}, CallerPath);

}

void FForEachEntityHelper::ForEachEntityAndDescendantsInternal(TNotNull<verse::entity*> StartEntity,
	TFunctionRef<bool /*bShouldContinue*/(TNotNull<verse::entity*> Entity)> Functor,
	bool bIncludeStartingEntity)
{
	if (bIncludeStartingEntity)
	{
		if (!Functor(StartEntity))
		{
			return;
		}
	}
	VisitDescendantsInternal(StartEntity, [&Functor](TNotNull<verse::entity*> VisitedEntity)
	{
		return !Functor(VisitedEntity) ? EControlFlow::Stop : EControlFlow::StepInto;
	});
}

void FForEachEntityHelper::ForEachEntityAndDescendantsInternal(TNotNull<const verse::entity*> StartEntity,
	TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*> Entity)> Functor,
	bool bIncludeStartingEntity)
{
	// Defer to the non-const overload
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(StartEntity));
	ForEachEntityAndDescendantsInternal(VisitEntity, [&Functor](TNotNull<verse::entity*> VisitedEntity)
	{
		return Functor(VisitedEntity);
	}, bIncludeStartingEntity);
}

void FForEachEntityHelper::ForEachAncestorEntityInternal(TNotNull<const verse::entity*> StartEntity,
	TFunctionRef<bool /*bShouldContinue*/(TNotNull<verse::entity*> Entity)> Functor)
{
	verse::entity* ParentEntity = StartEntity->GetParentNative();
	while (ParentEntity != nullptr)
	{
		const bool Continue = Functor(ParentEntity);
		if (Continue == false)
		{
			return;
		}
		checkf(ParentEntity != ParentEntity->GetParentNative(), TEXT("Entity is not allowed to have itself as a parent."));
		ParentEntity = ParentEntity->GetParentNative();
	}
}

void FForEachEntityHelper::ForEachAncestorEntityInternal(TNotNull<const verse::entity*> StartEntity,
	TFunctionRef<bool /*bShouldContinue*/(TNotNull<const verse::entity*> Entity)> Functor)
{
	// Defer to the non-const overload
	TNotNull<verse::entity*> VisitEntity = const_cast<verse::entity*>(static_cast<const verse::entity*>(StartEntity));
	ForEachAncestorEntityInternal(VisitEntity, [&Functor](TNotNull<verse::entity*> VisitedEntity)
		{
			return Functor(VisitedEntity);
		});
}

bool FForEachEntityHelper::IsAncestor(TNotNull<const verse::entity*> Entity, TNotNull<const verse::entity*> Ancestor)
{
	bool Result = false;
	ForEachAncestorEntity(Entity, [&Result, Ancestor](TNotNull<const verse::entity*> Other)
		{
			Result = Other == Ancestor;
			return !Result;
		});
	return Result;
}

void FForEachEntityHelper::CopyOwnedEntitiesToArray(TNotNull<const verse::entity*> Entity, TArray<TObjectPtr<verse::entity>>& OutArray, bool bSkipValidCheck)
{
	FEntitySerializedDataAccess::CopyOwnedEntitiesToArray(Entity, OutArray, bSkipValidCheck);
}

/*************************
* SceneGraphAPI
**************************/

static TMap<TNotNull<UWorld*>, uint32> GBatchOperationCounter;

void UE::SceneGraphAPI::BeginBatchOperation(TNotNull<UWorld*> InWorld)
{
	uint32& WorldCounter = GBatchOperationCounter.FindOrAdd(InWorld, 0);
	check(WorldCounter != MAX_uint32);

	WorldCounter++;
}

void UE::SceneGraphAPI::EndBatchOperation(TNotNull<UWorld*> InWorld)
{
	uint32& WorldCounter = GBatchOperationCounter[InWorld];
	check(WorldCounter > 0);

	if (!--WorldCounter)
	{
#if WITH_EDITOR
		if (!FUObjectThreadContext::Get().IsRoutingPostLoad)
		{
			// Keep WorldCounter to 1 because the following call will also push batch operation scopes during actor proxies recreation.
			WorldCounter = 1;
			NotifyLevelEntityOfEntityChange(InWorld);
			check(WorldCounter == 1);
		}

		if (GEditor)
		{
			GEditor->RedrawLevelEditingViewports(false);
		}
#endif // WITH_EDITOR

		GBatchOperationCounter.Remove(InWorld);
	}
}

UE::SceneGraphAPI::FBatchOperationScope::FBatchOperationScope(TNotNull<UWorld*> InWorld)
	: World(InWorld)
{
	BeginBatchOperation(World);
}

UE::SceneGraphAPI::FBatchOperationScope::FBatchOperationScope(TNotNull<verse::entity*> InEntity)
{
	if (const ULevel* Level = InEntity->GetLevel())
	{
		if (World = Level->GetTypedOuter<UWorld>(); World)
		{
			BeginBatchOperation(World);
		}
	}
}

UE::SceneGraphAPI::FBatchOperationScope::~FBatchOperationScope()
{
	if (World)
	{
		EndBatchOperation(World);
	}
}

#if WITH_EDITOR

TUniqueFunction<void(TNotNull<UWorld*>)> verse::entity::NotifyLevelEntityOfEntityChange_Connector;

void UE::SceneGraphAPI::NotifyLevelEntityOfEntityChange(TNotNull<UWorld*> InWorld)
{
	const TUniqueFunction<void(TNotNull<UWorld*>)>& UpdateFunction = verse::entity::GetNotifyLevelEntityChangeConnector();
	if (ensure(UpdateFunction))
	{
		if (!InWorld->bIsTearingDown)
		{
			UpdateFunction(InWorld);
		}
	}
}

bool UE::SceneGraphAPI::GetReferencedEntities(TNotNull<const verse::entity*> InEntity, TArray<TNotNull<const verse::entity*>>& OutReferencedEntities)
{
	static FName NAME_OwnedEntities(verse::entity::GetOwnedEntitiesPropertyFName());
	TSet<TNotNull<const verse::entity*>> UniqueReferencedEntities;

	verse::entity* RootObject = const_cast<verse::entity*>(NotNullGet(InEntity));
	TSet<UObject*> VisitedObjects { RootObject };

	RootObject->GetClass()->Visit(RootObject, [&UniqueReferencedEntities, &VisitedObjects, &RootObject, &InEntity](const FPropertyVisitorContext& Context) -> EPropertyVisitorControlFlow
	{
		const FPropertyVisitorPath& Path = Context.Path;
		const FPropertyVisitorData& Data = Context.Data;
		const FProperty* Property = Path.Top().Property;

		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			if (ObjectProperty->HasAnyPropertyFlags(CPF_Transient | CPF_EditorOnly))
			{
				return EPropertyVisitorControlFlow::StepOver;
			}
			
			if (ObjectProperty->GetFName() == NAME_OwnedEntities)
			{
				return EPropertyVisitorControlFlow::StepOver;
			}
			
			if (UObject* PropertyObject = ObjectProperty->GetObjectPropertyValue(Data.PropertyData))
			{
				bool bWasAlreadyInSet;
				VisitedObjects.Add(PropertyObject, &bWasAlreadyInSet);

				if (bWasAlreadyInSet)
				{
					return EPropertyVisitorControlFlow::StepOver;
				}

				if (PropertyObject->HasAnyFlags(RF_Transient) || PropertyObject->IsEditorOnly())
				{
					return EPropertyVisitorControlFlow::StepOver;
				}

				verse::entity* Entity = Cast<verse::entity>(PropertyObject);

				if (!Entity)
				{
					Entity = PropertyObject->GetTypedOuter<verse::entity>();
				}

				if (Entity && Entity != InEntity)
				{
					UniqueReferencedEntities.Add(Entity);
					return EPropertyVisitorControlFlow::StepOver;
				}

				if (!PropertyObject->IsIn(RootObject))
				{
					return EPropertyVisitorControlFlow::StepOver;
				}
			}
		}

		return EPropertyVisitorControlFlow::StepInto;
	}, FPropertyVisitorContext::EScope::ObjectRefs);
	
	if (UniqueReferencedEntities.Num())
	{
		OutReferencedEntities = UniqueReferencedEntities.Array();
		return true;
	}

	return false;
}
#endif // WITH_EDITOR

TNotNull<verse::entity*> UE::SceneGraphAPI::ConstructEntity(TNotNull<verse::entity*> Entity, TNotNull<TSubclassOf<verse::entity>> EntityClass, FName NamePrefix, const FUniversallyUniqueObjectNameGenerator* NameGenerator)
{
	// Entity names become Verse field names and package path segments, so keep them legal.
	const FName BaseName = UE::EntityNameHelpers::MakeValidEntityName(NamePrefix.IsNone() ? EntityClass->GetFName() : NamePrefix);
	const FName NewEntityName = MakeUniversallyUniqueObjectName(Entity, BaseName, NameGenerator);
	verse::entity* NewEntity = NewObject<verse::entity>(Entity, NotNullGet(EntityClass), NewEntityName, RF_Transactional | Entity->GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	return NewEntity;
}

TNotNull<verse::entity*> UE::SceneGraphAPI::CreateEntity(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::entity>& EntityType, FName NamePrefix, const FUniversallyUniqueObjectNameGenerator* NameGenerator)
{
	const TSubclassOf<verse::entity> EntityClass = EntityType.Get() ? EntityType.Get() : verse::entity::StaticClass();
	verse::entity* NewEntity = ConstructEntity(Entity, EntityClass, NamePrefix, NameGenerator);

#if WITH_EDITOR
	if (Entity->GetSaveOwnedEntitiesAsExternalFiles() && !SceneGraphUtil::IsInEditorPreviewWrites(Entity))
	{
		FEntityExternalObjectsOverrideHelper Helper(Entity);
		Helper.CreateExternalObjectPackage(NewEntity, true);
	}
#endif
	
	verifyf(AddEntity(Entity, NewEntity), TEXT("Expecting the entity to be always be added"));

	return NewEntity;
}

bool UE::SceneGraphAPI::AddEntity(TNotNull<verse::entity*> Entity, TNotNull<verse::entity*> EntityToAdd)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		const verse::entity* PreviousOuter = Cast<verse::entity>(EntityToAdd->GetOuter());
		if (PreviousOuter && PreviousOuter != Entity)
		{
			// Only RemoveEntity calls NotifyRemove, a move does not: release the external packages of the subtree the same way, while the hierarchy
			// and the paths are still the old ones. NotifyAdd recreates them at the new paths.
			UE::Entity::Private::CheckExternalEntitiesLoaded(EntityToAdd, TEXT("Move"));
			FForEachEntityHelper::ForEachEntityAndDescendants(EntityToAdd, [](TNotNull<verse::entity*> OwnedEntity)
			{
				if (OwnedEntity->GetSaveOwnedEntitiesAsExternalFiles())
				{
					FEntityExternalObjectsOverrideHelper Helper(OwnedEntity);
					Helper.RemoveExternalPackages(true);
				}
				return true;
			}, true);
		}

		UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Entity);

		FArrayProperty* OwnedEntitiesArrayProperty = CastFieldChecked<FArrayProperty>(verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName()));
		FScriptArrayHelper ArrayHelper(OwnedEntitiesArrayProperty, OwnedEntitiesArrayProperty->ContainerPtrToValuePtr<uint8>(Entity));

		FEditPropertyChain Chain;
		Chain.AddTail(OwnedEntitiesArrayProperty);

		const bool bShouldNotDirtyEntity = !Entity->HasAllFlags(RF_Transient) && (EntityToAdd->HasAllFlags(RF_Transient) || EntityToAdd->IsPackageExternal());
		const bool bEntityPackageWasDirty = Entity->GetPackage()->IsDirty();

		Entity->PreEditChange(Chain);

		if (bShouldNotDirtyEntity && !bEntityPackageWasDirty)
		{
			Entity->GetPackage()->ClearDirtyFlag();
		}

		if (Entity->AddEntitiesNative({EntityToAdd}))
		{
			FPropertyChangedEvent Event(OwnedEntitiesArrayProperty);
			TMap<FPropertyChangeEventContainerKey, int32> ArrayIndex;
			ArrayIndex.Add(OwnedEntitiesArrayProperty, ArrayHelper.Num() - 1); // Assuming we are adding it to the end, might want to revisit this later
			Event.SetArrayIndexPerObject(MakeArrayView(&ArrayIndex, 1));
			Event.ChangeType = EPropertyChangeType::ArrayAdd;
			Event.ObjectIteratorIndex = 0;
			FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
			Entity->PostEditChangeChainProperty(ChangedChainEvent);

			return true;
		}

		return false;
	}
	else
#endif // WITH_EDITOR
	{
		return Entity->AddEntitiesNative({EntityToAdd});
	}
}

bool UE::SceneGraphAPI::RemoveOwnedEntity(TNotNull<verse::entity*> Entity, TNotNull<verse::entity*> EntityToRemove)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		FArrayProperty* OwnedEntitiesArrayProperty = CastFieldChecked<FArrayProperty>(verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetOwnedEntitiesPropertyFName()));
		FScriptArrayHelper ArrayHelper(OwnedEntitiesArrayProperty, OwnedEntitiesArrayProperty->ContainerPtrToValuePtr<uint8>(Entity));
		FObjectProperty* InnerObjectProperty = CastFieldChecked<FObjectProperty>(OwnedEntitiesArrayProperty->Inner);

		int32 Index = INDEX_NONE;
		for (int i = 0; i < ArrayHelper.Num(); ++i)
		{
			const UObject* CurrentObject = InnerObjectProperty->GetObjectPropertyValue(ArrayHelper.GetElementPtr(i));
			if (CurrentObject == EntityToRemove)
			{
				Index = i;
				break;
			}
		}
		if (Index != INDEX_NONE)
		{
			UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Entity);

			FEditPropertyChain Chain;
			Chain.AddTail(OwnedEntitiesArrayProperty);

			const bool bShouldNotDirtyEntity = !Entity->HasAllFlags(RF_Transient) && (EntityToRemove->HasAllFlags(RF_Transient) || EntityToRemove->IsPackageExternal());
			const bool bEntityPackageWasDirty = Entity->GetPackage()->IsDirty();

			Entity->PreEditChange(Chain);

			if (bShouldNotDirtyEntity && !bEntityPackageWasDirty)
			{
				Entity->GetPackage()->SetDirtyFlag(false);
			}

			verifyf(EntityToRemove->RemoveFromParentNative(), TEXT("Expecting the entity to be removed!"));

			FPropertyChangedEvent Event(OwnedEntitiesArrayProperty);
			TMap<FPropertyChangeEventContainerKey, int32> ArrayIndex;
			ArrayIndex.Add(OwnedEntitiesArrayProperty, Index);
			Event.SetArrayIndexPerObject(MakeArrayView(&ArrayIndex, 1));
			Event.ChangeType = EPropertyChangeType::ArrayRemove;
			Event.ObjectIteratorIndex = 0;
			FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
			Entity->PostEditChangeChainProperty(ChangedChainEvent);

			// Destroy or keep the field EntityToRemove is the value of. Relation CleanUp would
			// only drop its value link, and not until the next Mass tick.
			if (UE::EntityEditor::VerseFields::IsEnabled())
			{
				if (UE::Editor::DataStorage::ICoreProvider* Storage = UE::Editor::DataStorage::GetMutableDataStorageFeature<UE::Editor::DataStorage::ICoreProvider>(UE::Editor::DataStorage::StorageFeatureName))
				{
					if (UE::Editor::DataStorage::ICompatibilityProvider* Compat = UE::Editor::DataStorage::GetMutableDataStorageFeature<UE::Editor::DataStorage::ICompatibilityProvider>(UE::Editor::DataStorage::CompatibilityFeatureName))
					{
					const UE::Editor::DataStorage::RowHandle EntityRow = Compat->FindRowWithCompatibleObject(EntityToRemove);
					if (Storage->IsRowAssigned(EntityRow))
					{
						UE::EntityEditor::VerseFields::RemoveFieldValue(*Storage, EntityRow, *EntityToRemove);
					}
					}
				}
			}

			return true;
		}

		return false;
	}
	else
#endif // WITH_EDITOR
	{
		if (verse::entity* Parent = EntityToRemove->GetParentNative(); Entity == Parent)
		{
			return EntityToRemove->RemoveFromParentNative();
		}
	}

	return false;
}

verse::component* UE::SceneGraphAPI::ConstructComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
{
	// For now we only support one component per type or derived type
	if (Entity->HasComponentOfType(verse::component::GetComponentKeyType(ComponentType)))
	{
		UE_LOGF(LogEntity, Log, "The component of that type(%ls) already exist on this entity(%ls)", *ComponentType.Get()->GetName(), *Entity->GetName());
		return nullptr;
	}

	verse::component* NewComponent = NewObject<verse::component>(Entity, ComponentType.Get(), NAME_None, RF_Transactional | Entity->GetMaskedFlags(RF_Public | RF_ArchetypeObject));
	checkf(NewComponent, TEXT("Expecting the component to be created"));

	// Important to initialize entity as the user might call API on the component that will make use of the Entity.
	// It is also done in the AddComponent as a fallback, but should really be done upon construction.
	// There just not easy way that I know of to force that initialization with UObject ATM.
	NewComponent->Entity.Init(TNonNullPtr<verse::entity>(Entity), NewComponent);

	return NewComponent;
}

verse::component* UE::SceneGraphAPI::CreateComponent(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
{
	// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class

	if (verse::component* NewComponent = ConstructComponent(Entity, ComponentType))
	{
		if (AddComponent(Entity, NewComponent))
		{
			return NewComponent;
		}
	}

	return nullptr;
}

verse::component* UE::SceneGraphAPI::GetOrCreateComponentByType(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
{
	// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
	if (verse::component* Component = Entity->GetComponentByType(verse::component::GetComponentKeyType(ComponentType)))
	{
		if (Component->IsA(ComponentType))
		{
			// Ensure component matches the init phase of the requesting call
			Entity->SyncComponentNotificationState(Component);
			return Component;
		}
		else
		{
			// We have a component of the base type key, but not the exact type we're looking for.
			// We cannot create the requested component since it would violate the one
			// component of a type rule.
			return nullptr;
		}
	}
	else
	{
		Component = CreateComponent(Entity, ComponentType);
		checkf(Component, TEXT("There should not be any reason for that component to not be created!"));
		return Component;
	}
}

verse::component* UE::SceneGraphAPI::GetOrCreateTransientComponentByType(TNotNull<verse::entity*> Entity, const TSubclassOf<verse::component>& ComponentType)
{
	if (verse::component* Component = Entity->GetComponentByType(verse::component::GetComponentKeyType(ComponentType)))
	{
		if (Component->IsA(ComponentType))
		{
			// Ensure component matches the init phase of the requesting call
			Entity->SyncComponentNotificationState(Component);
			return Component;
		}
		else
		{
			// We have a component of the base type key, but not the exact type we're looking for.
			// We cannot create the requested component since it would violate the one
			// component of a type rule.
			return nullptr;
		}
	}
	else
	{
		verse::component* NewComponent = NewObject<verse::component>(Entity, ComponentType.Get(), NAME_None, RF_Transient);

		// Calling AddComponentsNative directly here so that we do not record in the overridable manager this transient component.
		if (Entity->AddComponentsNative({NewComponent}))
		{
			return NewComponent;
		}
	}

	return nullptr;
}

bool UE::SceneGraphAPI::AddComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToAdd)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		// Refuse up front what AddComponentsNative would reject, so the entity is not torn down and re-added for nothing.
		if (Entity->CanAddComponent(ComponentToAdd) != verse::entity::EAddComponentResult::Ok)
		{
			return false;
		}

		UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Entity);

		FArrayProperty* ComponentsProperty = CastFieldChecked<FArrayProperty>(verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName()));

		Entity->RunOrPendOperation([ComponentsProperty](TNotNull<verse::entity*> Entity, const bool bRanImmediately)
		{
			FEditPropertyChain Chain;
			Chain.AddTail(ComponentsProperty);
			bRanImmediately ? Entity->PreEditChange(Chain) : Entity->UBaseEntity::PreEditChange(Chain);
		});

		const bool bAdded = Entity->AddComponentsNative({ComponentToAdd});
		ensureMsgf(bAdded, TEXT("Expecting the component(%s) to be added to the entity(%s) here."), *ComponentToAdd->GetName(), *Entity->GetName());

		Entity->RunOrPendOperation([ComponentsProperty, ComponentToAdd, bAdded](TNotNull<verse::entity*> Entity, const bool bRanImmediately)
		{
			// A refused add changed nothing, so no property change is reported. Only the teardown done in PreEditChange is undone.
			if (!bAdded)
			{
				if (bRanImmediately)
				{
					Entity->OnPostEditChange(verse::entity::FChangeInfo());
				}
				return;
			}

			FScriptArrayHelper ArrayHelper(ComponentsProperty, ComponentsProperty->ContainerPtrToValuePtr<uint8>(Entity));

			FEditPropertyChain Chain;
			Chain.AddTail(ComponentsProperty);
			FPropertyChangedEvent Event(ComponentsProperty);
			TMap<FPropertyChangeEventContainerKey, int32> ArrayIndex;

			// Find the new component in the array, more than one could have been added
			const FObjectPropertyBase* InnerObjectProperty = CastField<FObjectPropertyBase>(ComponentsProperty->Inner);
			int32 Index = INDEX_NONE;
			for (int32 i = ArrayHelper.Num()-1; i >= 0 ; --i)
			{
				if (InnerObjectProperty->GetObjectPropertyValue(ArrayHelper.GetElementPtr(i)) == ComponentToAdd)
				{
					Index = i;
					break;
				}
			}
			checkf(Index != INDEX_NONE, TEXT("Unable to find the new component in the array, expecting the component to be added by this point"))

			ArrayIndex.Add(ComponentsProperty, Index);
			Event.SetArrayIndexPerObject(MakeArrayView(&ArrayIndex, 1));
			Event.ChangeType = EPropertyChangeType::ArrayAdd;
			Event.ObjectIteratorIndex = 0;
			FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
			bRanImmediately ? Entity->PostEditChangeChainProperty(ChangedChainEvent) : Entity->UBaseEntity::PostEditChangeChainProperty(ChangedChainEvent);
		});

		return bAdded;
	}
	else
#endif // WITH_EDITOR
	{
		return Entity->AddComponentsNative({ComponentToAdd});
	}
}

bool UE::SceneGraphAPI::RemoveComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToRemove)
{
#if WITH_EDITOR
	if (SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		FArrayProperty* ComponentsProperty = CastFieldChecked<FArrayProperty>(verse::entity::StaticClass()->FindPropertyByName(verse::entity::GetComponentsPropertyFName()));
		FObjectProperty* InnerObjectProperty = CastFieldChecked<FObjectProperty>(ComponentsProperty->Inner);
		FScriptArrayHelper ArrayHelper(ComponentsProperty, ComponentsProperty->ContainerPtrToValuePtr<uint8>(Entity));

		int32 Index = INDEX_NONE;
		for (int i = 0; i < ArrayHelper.Num(); ++i)
		{
			const UObject* CurrentObject = InnerObjectProperty->GetObjectPropertyValue(ArrayHelper.GetElementPtr(i));
			if (CurrentObject == ComponentToRemove)
			{
				Index = i;
				break;
			}
		}
		if (Index != INDEX_NONE)
		{
			UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Entity);

			FEditPropertyChain Chain;
			Chain.AddTail(ComponentsProperty);
			Entity->PreEditChange(Chain);

			verifyf(Entity->RemoveComponent(ComponentToRemove), TEXT("Expecting the component to be removed"));

			FPropertyChangedEvent Event(ComponentsProperty);
			TMap<FPropertyChangeEventContainerKey, int32> ArrayIndex;
			ArrayIndex.Add(ComponentsProperty, Index);
			Event.SetArrayIndexPerObject(MakeArrayView(&ArrayIndex, 1));
			Event.ChangeType = EPropertyChangeType::ArrayRemove;
			Event.ObjectIteratorIndex = 0;
			FPropertyChangedChainEvent ChangedChainEvent(Chain, Event);
			Entity->PostEditChangeChainProperty(ChangedChainEvent);

			return true;
		}
		return false;
	}
	else
#endif // WITH_EDITOR
	{
		return Entity->RemoveComponent(ComponentToRemove);
	}
}

bool UE::SceneGraphAPI::DestroyComponent(TNotNull<verse::entity*> Entity, TNotNull<verse::component*> ComponentToDestroy, UE::SceneGraphAPI::FScopedEntityReferenceCleanup* ReferenceCleanup /* = nullptr */)
{
	// Not using Entity.<ThisMethod>(...) because we must reuse the notification built-in this utility class
	bool bRemoved = RemoveComponent(Entity, ComponentToDestroy);

#if WITH_EDITOR
	if (bRemoved && SceneGraphUtil::IsAuthoringEntityData(Entity))
	{
		// Append the component's garbage objects to the cleanup batch; their live references are nulled
		// in a single pass when the batch goes out of scope.
		UE::SceneGraphAPI::FScopedEntityReferenceCleanup TempReferenceCleanup;
		FComponentEditorAccess::EditorDestroy(ComponentToDestroy, ReferenceCleanup ? *ReferenceCleanup : TempReferenceCleanup);
	}
#endif // WITH_EDITOR

	return bRemoved;
}

namespace UE::SceneGraphAPI
{
	
EAddEntityResult CanAddEntity(TNotNull<const verse::entity*> Parent, TNotNull<const verse::entity*> Child)
{
	// Checked first so an invalid entity is never reported as already parented. Adding one would notify it into the scene,
	// after which it could be destroyed (e.g. when its level is streamed out) without ever being removed from it.
	if (!IsValidChecked(Child))
	{
		return EAddEntityResult::InvalidChild;
	}

	if (Parent == Child->GetParentNative())
	{
		return EAddEntityResult::Ok;
	}
	
	if (Parent == Child)
	{
		return EAddEntityResult::SameEntity;
	}

	// Detect if this will create circular ownership. For non-CDOs we check the outer chain, for CDOs we check the parent chain. 
	// This is because the outer hierarchy is equivalent to the parent hierarchy for all entities except CDOs.
	if (Parent->HasAnyFlags(RF_ClassDefaultObject))
	{
		if (FForEachEntityHelper::IsAncestor(Parent, Child))
		{
			return EAddEntityResult::RecursiveHierarchy;
		}
	}
	else
	{
		if (Parent->IsInOuter(Child))
		{
			return EAddEntityResult::RecursiveHierarchy;
		}
	}

	// Check the default entity first, so that we can be sure that the GetArchetype calls below return a valid entity, so we don't need to cast.
	TNotNull<const verse::entity*> DefaultEntity = GetDefault<verse::entity>();
	if (Parent == DefaultEntity || Child == DefaultEntity)
	{
		return EAddEntityResult::RecursiveInheritance;
	}

	// Check that the >>parent's archetype is not derived from the child<<.
	TNotNull<const verse::entity*> ParentArchetype = CastChecked<verse::entity>(Parent->GetArchetype());
	if (UE::Entity::Private::IsEntityHierarchyDerivedFromArchetype(Child, ParentArchetype))
	{
		return EAddEntityResult::RecursiveInheritance;
	}

	// Check that the >>child's archetype is not derived from the parent<<.
	TNotNull<const verse::entity*> ChildArchetype = CastChecked<verse::entity>(Child->GetArchetype());
	if (UE::Entity::Private::IsEntityHierarchyDerivedFromArchetype(Parent, ChildArchetype))
	{
		return EAddEntityResult::RecursiveInheritance;
	}

	return EAddEntityResult::Ok;
}

EAddEntityResult CanCreateEntity(TNotNull<const verse::entity*> Parent, TNotNull<TSubclassOf<verse::entity>> ChildClass)
{
	if (ChildClass->HasAnyClassFlags(CLASS_Abstract))
	{
		return EAddEntityResult::AbstractChildClass;
	}

	TNotNull<const verse::entity*> ChildArchetype = GetDefault<verse::entity>(*ChildClass);
	if (UE::Entity::Private::IsEntityHierarchyDerivedFromArchetype(Parent, ChildArchetype))
	{
		return EAddEntityResult::RecursiveInheritance;
	}

	return EAddEntityResult::Ok;
}

EAddEntityResult CanCreateEntity(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<const verse::entity*> Child)
{
	if (ParentClass->HasAnyClassFlags(CLASS_Abstract))
	{
		return EAddEntityResult::AbstractParentClass;
	}
	
	TNotNull<const verse::entity*> ParentArchetype = GetDefault<verse::entity>(*ParentClass);
	if (UE::Entity::Private::IsEntityHierarchyDerivedFromArchetype(Child, ParentArchetype))
	{
		return EAddEntityResult::RecursiveInheritance;
	}

	return EAddEntityResult::Ok;
}

EAddEntityResult CanCreateEntities(TNotNull<TSubclassOf<verse::entity>> ParentClass, TNotNull<TSubclassOf<verse::entity>> ChildClass)
{
	if (ParentClass->HasAnyClassFlags(CLASS_Abstract))
	{
		return EAddEntityResult::AbstractParentClass;
	}
	
	if (ChildClass->HasAnyClassFlags(CLASS_Abstract))
	{
		return EAddEntityResult::AbstractChildClass;
	}

	return EAddEntityResult::Ok;
}

bool PreloadEntityNative(TNonNullPtr<const verse::entity> Entity, const verse::Assets::FPreloadAssetsAsyncDelegate& FinishedLoadingCallback)
{
	// No SkipLoaded, we need to make sure to reference all the assets the entity needs so they are not GCed.
	verse::Assets::EReferencedAssetsFlags AssetFlags = verse::Assets::EReferencedAssetsFlags::None;

	if (IsRunningDedicatedServer())
	{
		UE_LOGF(LogEntity, Log, "UE::SceneGraphAPI::PreloadEntityNative is running on the server, forcing SkipClientOnly asset flag");

		AssetFlags |= verse::Assets::EReferencedAssetsFlags::SkipClientOnly;
	}

	TArray<TObjectPtr<UVerseAssetPtr>> AssetsToPreload;
	Entity->CollectReferencedAssets(AssetsToPreload, AssetFlags);

	UE_LOGF(LogEntity, Verbose, "UE::SceneGraphAPI::PreloadEntityNative entity: %ls will preload %i assets", *GetNameSafe(Entity), AssetsToPreload.Num());

	return verse::Assets::PreloadAssets(AssetsToPreload, FinishedLoadingCallback);
}

#if WITH_AUTOMATION_WORKER
bool PreloadEntityTest(TNonNullPtr<const verse::entity> Entity, verse::Assets::EReferencedAssetsFlags AssetFlags, const verse::Assets::FPreloadAssetsAsyncDelegate& FinishedLoadingCallback)
{
	TArray<TObjectPtr<UVerseAssetPtr>> AssetsToPreload;
	Entity->CollectReferencedAssets(AssetsToPreload, AssetFlags);

	return verse::Assets::PreloadAssets(AssetsToPreload, FinishedLoadingCallback);
}
#endif

void EditOwningFieldAccessSpecifier(TNotNull<UBaseVerseSubobject*> Subobject, const FVerseAccessSpecifier& InSpec)
{
	// VerseAccessibility is private to CoreUObject, so it is resolved by name; re-derived each call
	// because a cached FProperty can dangle across reinstancing.
	const FProperty* Property = Subobject->GetClass()->FindPropertyByName(FName(TEXT("VerseAccessibility")));
	if (ensureMsgf(Property, TEXT("UBaseVerseSubobject::VerseAccessibility not found; the authored access specifier will not persist.")))
	{
		const FPropertyVisitorPath Path{FPropertyVisitorInfo(Property)};
		UE::SendPreOverridePropertyEvent(Subobject, Path);
		UE::AccessSpecifier::SetOwningFieldAccessSpecifier(Subobject, InSpec);
		UE::SendPostOverridePropertyEvent(Subobject, Path);
		return;
	}
	UE::AccessSpecifier::SetOwningFieldAccessSpecifier(Subobject, InSpec);
}
} //  UE::SceneGraphAPI

#if WITH_EDITOR

bool UE::EntityPackage::IsOneFilePerEntityEnabled()
{
	return UE::EntityConfig::bOneFilePerEntityEnabled;
}

bool UE::EntityPackage::IsOneFilePerEntityEnabledOnAllInstances()
{	
	return UE::EntityConfig::bOneFilePerEntityOnAllInstancesEnabled && IsOneFilePerEntityEnabled();
}

bool UE::EntityPackage::IsOneFilePerPrefabEntityEnabled()
{
	return UE::EntityConfig::bOneFilePerPrefabEntityEnabled && IsOneFilePerEntityEnabled();
}


FString UE::EntityPackage::GetEntityPackageName(FName PackageName, FName EntityName)
{
	const FString OuterPackageName = PackageName.ToString();
	const FString EntityPackageName = FPaths::Combine(OuterPackageName, EntityName.ToString());
	return EntityPackageName;
}

FString UE::EntityPackage::GetEntityPackageName(TNotNull<const verse::entity*> Entity)
{
	const verse::entity* TopLevelEntity = NotNullGet(Entity);
	while (TopLevelEntity && TopLevelEntity->GetOuter()->IsA<verse::entity>())
	{
		TopLevelEntity = (const verse::entity*)TopLevelEntity->GetOuter();
	}
	const FString RootPackageName = Entity->GetOutermostObject()->GetPackage()->GetName();
	const FString TopLevelPath = Entity->GetPathName(TopLevelEntity);
	if (Entity != TopLevelEntity)
	{
		return RootPackageName / TopLevelPath.Replace(TEXT("."), TEXT("/"));
	}
	else
	{
		return RootPackageName;	// Sometimes we get the path the top entity directly so there's no path to add (LevelEntity/PrefabCDO) 
	}
}

UPackage* UE::EntityPackage::CreateEntityPackage(const FString& EntityPackageName, bool bForTemplate)
{
	// An entity moving back to a path it left earlier in the session finds its old package still holding the placeholder that
	// would delete the file on save; it takes the package over instead
	UPackage* EntityPackage = FExternalObjectsOverrideHelper::CreateOrTakeOverExternalPackage(EntityPackageName, bForTemplate);

	if (EntityPackage)
	{
		bool bPackageIsEmpty = true;
		// ensure pacakge is empty
		ForEachObjectWithPackage(EntityPackage, [&EntityPackageName, &bPackageIsEmpty](UObject* InObject)
		{
			UE_LOGF(LogEntity, Error, "Newly created Entity package: %ls already contains object %ls, should have been empty", *EntityPackageName, *InObject->GetFullName());
			bPackageIsEmpty = false;
			return true;
		}, EGetObjectsFlags::None);

		ensureAlwaysMsgf(bPackageIsEmpty, TEXT("Newly created Entity package: %s already contains objects but it should have been empty"), *EntityPackageName);
		
		EntityPackage->MarkPackageDirty();
	}

	return EntityPackage;
}

UPackage* UE::EntityPackage::CreateEntityPackage(TNotNull<const verse::entity*> Entity)
{
	const FString EntityPackageName = GetEntityPackageName(Entity);
	return CreateEntityPackage(EntityPackageName, Entity->IsTemplate());
}

bool UE::EntityPackage::ShouldCreateEntityPackage(TNotNull<const verse::entity*> Entity)
{
	return !Entity->GetOutermostObject()->GetPackage()->HasAnyPackageFlags(PKG_PlayInEditor);
}

FName UE::EntityPackage::GetDontLoadExternalEntitiesTag()
{
	static FName NAME_DontLoadExternalEntitiesTag(TEXT("DontLoadExternalEntitiesTag"));
	return NAME_DontLoadExternalEntitiesTag;
}
#endif

#if WITH_EDITOR
namespace UE::EntityOverrideHelpers
{
	void CreateExternalObjectPackage(TNonNullPtr<verse::entity> ParentEntity, TNonNullPtr<verse::entity> Entity, bool bCanDirty)
	{
		FEntityExternalObjectsOverrideHelper Helper(ParentEntity);
		Helper.CreateExternalObjectPackage(Entity, bCanDirty);
	}

	void CreateExternalPackages(TNonNullPtr<verse::entity> Entity, bool bCanDirty)
	{
		FEntityExternalObjectsOverrideHelper Helper(Entity);
		Helper.CreateExternalPackages(bCanDirty);
	}

	void RemoveExternalPackages(TNonNullPtr<verse::entity> Entity, bool bCanDirty)
	{
		UE::Entity::Private::CheckExternalEntitiesLoaded(Entity.Get(), TEXT("Removal of the external packages"));
		FEntityExternalObjectsOverrideHelper Helper(Entity);
		Helper.RemoveExternalPackages(bCanDirty);
	}
}
#endif //#if WITH_EDITOR


#undef LOCTEXT_NAMESPACE

namespace verse
{
component* entity::GetComponentByType(const TSubclassOf<component>& ComponentType) const
{
	return GetComponentByClass(ComponentType.Get());
}
}
