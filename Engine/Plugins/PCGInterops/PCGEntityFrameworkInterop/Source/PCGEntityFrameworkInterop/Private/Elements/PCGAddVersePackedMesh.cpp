// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Elements/PCGAddVersePackedMesh.h"

#include "PCGEntityManagedResource.h"

#include "Containers/Set.h"
#include "Elements/PCGMeshSpawnerContextBase.h"
#include "Engine/Level.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "Graph/PCGStackContext.h"
#include "Hash/CityHash.h"
#include "Helpers/PCGEntityHelpers.h"
#include "Helpers/PCGEntityOverride.h"
#include "InstanceDataPackers/PCGInstanceDataPackerBase.h"
#include "LevelEntity.h"
#include "Materials/MaterialInterface.h"
#include "Math/Box.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"
#include "PackedMesh.h"
#include "PackedMeshBuilder.h"
#include "MeshEntityComponent.h"
#include "MeshSelectors/PCGISMDescriptor.h"
#include "MeshSelectors/PCGMeshDescriptorWrapper.h"
#include "MeshSelectors/PCGMeshSelectorBase.h"
#include "Misc/NotNull.h"
#include "Misc/Optional.h"
#include "Misc/PackageName.h"
#include "PCGContext.h"
#include "PCGData.h"
#include "PCGManagedResourceContainer.h"
#include "PCGNode.h"
#include "PCGPin.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "TransformEntityComponent.h"
#include "UObject/OverridableManager.h"
#include "UObject/Package.h"
#include "UObject/PropertyVisitor.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/SoftObjectPtr.h"
#include "Utils/PCGLogErrors.h"
#include "VersePackedMesh.h"
#include "VerseVM/VVMNames.h"

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(PCGAddVersePackedMesh)

#define LOCTEXT_NAMESPACE "PCGAddVersePackedMesh"

namespace PCGAddVersePackedMesh
{
	struct FGenerationSite
	{
		UWorld* World = nullptr;
		ULevel* Level = nullptr;
		UObject* ExecutionSourceObject = nullptr;
	};

	/** Where the node generates. Unset when it cannot generate; a cause the graph can fix is reported on the graph. */
	static TOptional<FGenerationSite> ResolveGenerationSite(const UPCGAddVersePackedMeshSettings& Settings, FPCGContext& Context)
	{
		if (!Context.ExecutionSource.IsValid())
		{
			return {};
		}

		FGenerationSite Site;
		Site.World = Context.ExecutionSource->GetExecutionState().GetWorld();
		Site.Level = Site.World ? Site.World->GetCurrentLevel() : nullptr;
		Site.ExecutionSourceObject = Context.ExecutionSource.GetWeakObjectPtr().Get();
		if (!Site.Level || !Site.ExecutionSourceObject)
		{
			return {};
		}

		// A packed mesh baked at runtime is a new standalone transient asset, which is not replicated.
PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
		const bool bOutputWouldReplicate = !Site.World->IsNetMode(NM_Client) && Context.ExecutionSource->GetExecutionState().ShouldGeneratedOutputBeReplicated();
PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
		if (Site.World->IsGameWorld() && !Site.World->IsNetMode(NM_Standalone) && bOutputWouldReplicate)
		{
			PCGLog::LogErrorOnGraph(LOCTEXT("RuntimePackedMeshNotReplicated", "Packed meshes generated at runtime are not replicated: in a networked game, generate them on every machine instead"), &Context);
			return {};
		}

		// A root entity that is set but does not resolve would otherwise fall back silently to another target, and the
		// output would be parented and streamed there.
		if (!Settings.RootEntity.IsNull() && !Cast<verse::entity>(Settings.RootEntity.Get()))
		{
			PCGLog::LogErrorOnGraph(FText::Format(LOCTEXT("UnresolvedRootEntity", "Root entity '{0}' is not loaded or is not an entity, so no packed mesh was generated."), FText::FromString(Settings.RootEntity.ToString())), &Context);
			return {};
		}

		return Site;
	}

	/** The entity that owns the generated packed mesh entity: the root entity override, else the execution target entity, else the level entity. */
	static verse::entity* ResolveParentEntity(const UPCGAddVersePackedMeshSettings& Settings, FPCGContext& Context, TNotNull<ULevel*> Level)
	{
		if (verse::entity* RootEntity = Cast<verse::entity>(Settings.RootEntity.Get()))
		{
			return RootEntity;
		}

		if (verse::entity* ExecutionTargetEntity = Context.GetTypedExecutionTarget<verse::entity>())
		{
			return ExecutionTargetEntity;
		}

		return ALevelEntity::GetOrCreateLevelEntityActor(Level)->GetLevelEntity();
	}

	/**
	 * Fills OutInput with the selected instances whose mesh resolves, keeping their transforms in world space for now.
	 * Returns the bounds of their pivots.
	 */
	static FBox GatherInstances(const UPCGAddVersePackedMeshSettings& Settings, FPCGMeshSpawnerContextBase& Context, FPackedMeshBuildInput& OutInput)
	{
		FBox PointBounds(ForceInit);

		// A mesh that thousands of instances share is reported at most once.
		TSet<FSoftObjectPath> ReportedMeshes;

		// One reservation for the instances of every list, so the array is not reallocated as the lists are appended.
		int32 NumSelectedInstances = 0;
		for (const FPCGMeshSpawnerContextBase::FPackedInstanceListData& InstanceListData : Context.MeshInstancesData)
		{
			for (const FPCGMeshInstanceList& InstanceList : InstanceListData.MeshInstances)
			{
				NumSelectedInstances += InstanceList.Instances.Num();
			}
		}
		OutInput.Instances.Reserve(NumSelectedInstances);

		for (const FPCGMeshSpawnerContextBase::FPackedInstanceListData& InstanceListData : Context.MeshInstancesData)
		{
			for (int32 ListIndex = 0; ListIndex < InstanceListData.MeshInstances.Num(); ++ListIndex)
			{
				const FPCGMeshInstanceList& InstanceList = InstanceListData.MeshInstances[ListIndex];
				const FPCGStaticMeshDescriptorWrapper* DescriptorWrapper = InstanceList.DescriptorWrapper.GetPtr<FPCGStaticMeshDescriptorWrapper>();
				if (!DescriptorWrapper || InstanceList.Instances.IsEmpty())
				{
					continue;
				}

				// Preparing the data has every mesh and override material in memory already, unless the settings ask for a
				// synchronous load, which then happens here.
				const FPCGSoftISMComponentDescriptor& Descriptor = DescriptorWrapper->Descriptor;
				UStaticMesh* Mesh = Descriptor.StaticMesh.LoadSynchronous();
				if (Mesh == nullptr)
				{
					bool bAlreadyReported = false;
					ReportedMeshes.Add(Descriptor.StaticMesh.ToSoftObjectPath(), &bAlreadyReported);
					if (!bAlreadyReported && !Settings.bMuteOnEmptyMesh)
					{
						PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("InvalidMesh", "Invalid static mesh from path '{0}'."), FText::FromString(Descriptor.StaticMesh.ToString())), &Context);
					}
					continue;
				}

				// Like Add Static Mesh Entities, the node only takes a mesh that has a Verse class.
				if (!PCGEntityHelpers::FindMeshComponentClassForMesh(Mesh))
				{
					bool bAlreadyReported = false;
					ReportedMeshes.Add(Descriptor.StaticMesh.ToSoftObjectPath(), &bAlreadyReported);
					if (!bAlreadyReported)
					{
						PCGLog::LogWarningOnGraph(FText::Format(LOCTEXT("InvalidAssetComponentClass", "Invalid asset component class from path '{0}'. Mesh might not have a corresponding verse class."), FText::FromString(Descriptor.StaticMesh.ToString())), &Context);
					}
					continue;
				}

				// An unset or unresolvable override keeps the mesh default.
				TArray<TObjectPtr<UMaterialInterface>> MaterialOverrides;
				MaterialOverrides.Reserve(Descriptor.OverrideMaterials.Num());
				for (const TSoftObjectPtr<UMaterialInterface>& OverrideMaterial : Descriptor.OverrideMaterials)
				{
					MaterialOverrides.Add(OverrideMaterial.LoadSynchronous());
				}

				// Every table entry costs the builder a bake and a hash, so the instances of a list share one entry
				// instead of each adding its own copy of the same descriptor.
				const int32 DescriptorIndex = OutInput.AddDescriptor(Descriptor);

				const FPCGPackedCustomData* PackedCustomData = InstanceListData.PackedCustomData.IsValidIndex(ListIndex) ? &InstanceListData.PackedCustomData[ListIndex] : nullptr;

				for (int32 InstanceIndex = 0; InstanceIndex < InstanceList.Instances.Num(); ++InstanceIndex)
				{
					const FTransform& WorldTransform = InstanceList.Instances[InstanceIndex];
					PointBounds += WorldTransform.GetLocation();

					FPackedMeshBuildInput::FInstance& Instance = OutInput.Instances.AddDefaulted_GetRef();
					Instance.Mesh = Mesh;
					// Kept in world space here; re-expressed in the packed mesh entity frame once its location is known.
					Instance.Transform = WorldTransform;
					Instance.DescriptorIndex = DescriptorIndex;
					Instance.MaterialOverrides = MaterialOverrides;
					if (PackedCustomData)
					{
						Instance.CustomData.Append(PackedCustomData->GetViewForIndex(InstanceIndex));
					}
				}
			}
		}

		return PointBounds;
	}

	struct FBuiltPackedMeshEntity
	{
		verse::entity* Entity = nullptr;
		UPackedMesh* PackedMesh = nullptr;
		bool bPersistentPackage = false;
	};

	static void DiscardStandalonePackedMesh(UPackedMesh* PackedMesh, bool bPersistentPackage)
	{
		if (PackedMesh == nullptr)
		{
			return;
		}
#if WITH_EDITOR
		if (bPersistentPackage)
		{
			FAssetRegistryModule::AssetDeleted(PackedMesh);
		}
#endif // WITH_EDITOR
		UPackage* Package = PackedMesh->GetPackage();
		PackedMesh->ClearFlags(RF_Standalone | RF_Public);
		PackedMesh->MarkAsGarbage();
		if (Package != nullptr)
		{
			Package->SetDirtyFlag(false);
		}
	}

	static void ApplyMeshComponentSettings(verse::mesh_component& MeshComponent, const UPCGAddVersePackedMeshSettings& Settings)
	{
		// Only the runtime gates are set on the component; its appearance stays at the class defaults so the batch
		// descriptors decide shadows, decals, lighting channels and the rest.
		MeshComponent.SetCollidable(Eaccessor{}, Settings.bCollidable);
		MeshComponent.SetQueryable(Eaccessor{}, Settings.bQueryable);
		MeshComponent.SetIsVisible(Eaccessor{}, Settings.bVisible);
		MeshComponent.SetHiddenInGame(Settings.bHiddenInGame);
	}

	static FPCGCrc ComputeManagedResourceCrc(const UPCGAddVersePackedMeshSettings& Settings, const FPCGContext& Context, TNotNull<const verse::entity*> ParentEntity)
	{
		const FString NodeKey = Context.Node ? Context.Node->GetName() : Settings.GetName();
		const FString ParentPath = FSoftObjectPath(ParentEntity).ToString();
		const uint32 StackCrc = Context.GetStack() ? Context.GetStack()->GetCrc().GetValue() : 0u;
		const FString Combined = FString::Printf(TEXT("%s|%s|%08X"), *NodeKey, *ParentPath, StackCrc);
		return FPCGCrc(CityHash32(reinterpret_cast<const char*>(*Combined), Combined.Len() * sizeof(TCHAR)));
	}

	static FString MakeDeterministicSuffix(const UObject* ExecutionSourceObject, const UPCGAddVersePackedMeshSettings& Settings, const FPCGContext& Context, TNotNull<const verse::entity*> ParentEntity)
	{
		const FString SourcePath = ExecutionSourceObject ? ExecutionSourceObject->GetPathName() : FString();
		const FString NodeKey = Context.Node ? Context.Node->GetName() : Settings.GetName();
		const FString ParentPath = FSoftObjectPath(ParentEntity).ToString();
		const uint32 StackCrc = Context.GetStack() ? Context.GetStack()->GetCrc().GetValue() : 0u;
		const FString Key = FString::Printf(TEXT("%s|%s|%s|%08X"), *SourcePath, *NodeKey, *ParentPath, StackCrc);
		const uint32 Hash = CityHash32(reinterpret_cast<const char*>(*Key), Key.Len() * sizeof(TCHAR));
		return FString::Printf(TEXT("%08X"), Hash);
	}

	static verse::entity* CreateEntityForPackedMesh(const UPCGAddVersePackedMeshSettings& Settings, TNotNull<verse::entity*> ParentEntity, const FTransform& EntityWorldTransform, TNotNull<UPackedMesh*> PackedMesh)
	{
		// Constructed directly under its parent, so the entity already has its final outer and adding it renames nothing.
		verse::entity* PackedMeshEntity = UE::SceneGraphAPI::ConstructEntity(ParentEntity, verse::entity::StaticClass(), FName("PackedMeshEntity"));

		const FTransform ParentGlobalTransform = UE::SceneGraphAPI::GetGlobalFTransform(ParentEntity);
		const FTransform EntityLocalTransform = EntityWorldTransform.GetRelativeTransform(ParentGlobalTransform);
		verse::transform_component* TransformComponent = UE::SceneGraphAPI::AddTransformComponent(PackedMeshEntity, &EntityLocalTransform);
		check(TransformComponent);

		verse::mesh_component* MeshComponent = UE::SceneGraphAPI::ConstructComponent<verse::mesh_component>(PackedMeshEntity);
		check(MeshComponent);
		verse::packed_mesh* Wrapper = NewObject<verse::packed_mesh>(MeshComponent, NAME_None, RF_Transactional);
		Wrapper->SetAssetPath(PackedMesh->GetPathName());
		FOverridableManager::Get().OverrideAllObjectProperties(Wrapper);
		MeshComponent->Mesh.Init(Wrapper, MeshComponent);
		const FProperty* MeshField = MeshComponent->GetClass()->FindPropertyByName(::Verse::Names::VersePropToUEFName(TEXT("Mesh")));
		if (MeshField == nullptr)
		{
			MeshField = MeshComponent->GetClass()->FindPropertyByName(TEXT("Mesh"));
		}
		if (MeshField != nullptr)
		{
			FPropertyVisitorPath MeshFieldPath;
			MeshFieldPath.Push(FPropertyVisitorInfo(MeshField));
			FOverridableManager::Get().OverrideProperty(MeshComponent, MeshFieldPath);
		}
		checkf(MeshComponent->GetUEAsset() == PackedMesh, TEXT("Mesh component must resolve its standalone packed mesh asset"));

		ApplyMeshComponentSettings(*MeshComponent, Settings);

		// An entity that refused its mesh_component would reach the level with nothing to draw.
		const bool bAddedMeshComponent = UE::SceneGraphAPI::AddComponent(PackedMeshEntity, MeshComponent);
		if (!ensure(bAddedMeshComponent))
		{
			return nullptr;
		}

		return PackedMeshEntity;
	}

	/**
	 * Creates the packed mesh entity under ParentEntity without adding it to it: a transform_component, a standalone
	 * UPackedMesh asset in its own UPackage, and a mesh_component whose packed_mesh wrapper references that asset by path.
	 * Returns an empty result, after reporting it on the graph, when the builder has nothing to bake.
	 */
	static FBuiltPackedMeshEntity BuildPackedMeshEntity(const UPCGAddVersePackedMeshSettings& Settings, FPCGContext& Context, FPackedMeshBuildInput& Input, TNotNull<ULevel*> Level, TNotNull<verse::entity*> ParentEntity, const FTransform& EntityWorldTransform, const UObject* ExecutionSourceObject)
	{
		FBuiltPackedMeshEntity Result;

		for (FPackedMeshBuildInput::FInstance& Instance : Input.Instances)
		{
			Instance.Transform = Instance.Transform.GetRelativeTransform(EntityWorldTransform);
		}

		Input.Settings = Settings.BuildSettings;

#if WITH_EDITOR
		const UPackage* LevelPackage = Level->GetOutermost();
		const bool bCanCreatePersistentPackage = LevelPackage != nullptr && !LevelPackage->HasAnyFlags(RF_Transient) && !(Level->GetWorld() != nullptr && Level->GetWorld()->IsGameWorld());
		const FString LevelPackageName = bCanCreatePersistentPackage ? LevelPackage->GetName() : FString();
#else
		const FString LevelPackageName;
#endif
		const FString BaseSuffix = MakeDeterministicSuffix(ExecutionSourceObject, Settings, Context, ParentEntity);

		FString PackageName;
		UPackage* PackedMeshPackage = nullptr;
		UPackedMesh* RevivedPackedMesh = nullptr;
		bool bCreatedNewPackage = false;
		for (int32 CollisionIndex = 0; ; ++CollisionIndex)
		{
			const FString Suffix = CollisionIndex == 0 ? BaseSuffix : FString::Printf(TEXT("%s_%d"), *BaseSuffix, CollisionIndex);
			const FString CandidateName = FPackedMeshBuilder::MakeEntityOwnedPackageName(LevelPackageName, TEXT("PackedMeshEntity"), Suffix);
			const FName CandidateAssetName(*FPackageName::GetShortName(CandidateName));

			UPackage* ExistingPackage = FindPackage(nullptr, *CandidateName);
#if WITH_EDITOR
			if (ExistingPackage == nullptr && !CandidateName.StartsWith(TEXT("/Temp/")) && CandidateName != TEXT("/Engine/Transient") && !CandidateName.StartsWith(TEXT("/Engine/Transient/")) && FPackageName::DoesPackageExist(CandidateName))
			{
				ExistingPackage = LoadPackage(nullptr, *CandidateName, LOAD_Quiet | LOAD_NoWarn);
			}
#endif // WITH_EDITOR

			if (ExistingPackage != nullptr)
			{
				if (UPackedMesh* ExistingPackedMesh = FindObject<UPackedMesh>(ExistingPackage, *CandidateAssetName.ToString()))
				{
					if (!IsValid(ExistingPackedMesh))
					{
						// A discarded unsaved asset marked as garbage and awaiting GC: move it aside so Build can
						// create a fresh UPackedMesh at the same deterministic package & asset name.
						ExistingPackedMesh->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
					}
					else if (ExistingPackedMesh->HasAnyFlags(RF_Public))
					{
						// Actively owned by another live entity; disambiguate instead of overwriting it.
						continue;
					}
#if WITH_EDITOR
					else
					{
						// A saved asset whose RF_Public was cleared by a prior hard Release before Save: revive in place.
						ExistingPackage->FullyLoad();
						PackedMeshPackage = ExistingPackage;
						RevivedPackedMesh = ExistingPackedMesh;
						PackageName = CandidateName;
						break;
					}
#else
					else
					{
						ExistingPackedMesh->Rename(nullptr, GetTransientPackage(), REN_DontCreateRedirectors | REN_NonTransactional | REN_DoNotDirty);
					}
#endif // WITH_EDITOR
				}
			}

			PackageName = CandidateName;
			bCreatedNewPackage = ExistingPackage == nullptr;
			PackedMeshPackage = ExistingPackage ? ExistingPackage : CreatePackage(*PackageName);
			break;
		}

		const bool bPersistentPackage =
#if WITH_EDITOR
			bCanCreatePersistentPackage && !PackageName.StartsWith(TEXT("/Temp/")) && PackageName != TEXT("/Engine/Transient") && !PackageName.StartsWith(TEXT("/Engine/Transient/"));
#else
			false;
#endif
		if (PackedMeshPackage == nullptr)
		{
			PCGLog::LogErrorOnGraph(FText::Format(LOCTEXT("PackageCreationFailed", "Failed to create package '{0}' for packed mesh."), FText::FromString(PackageName)), &Context);
			return Result;
		}
		if (!bPersistentPackage)
		{
			PackedMeshPackage->SetFlags(RF_Transient);
		}
		PackedMeshPackage->MarkAsFullyLoaded();

		const FName AssetName(*FPackageName::GetShortName(PackageName));

		// The builder leaves some instances out, the ones with an editor-only descriptor for example, so it can end up
		// with nothing to bake even though every gathered instance has a mesh.
		UPackedMesh* PackedMesh = nullptr;
#if WITH_EDITOR
		if (RevivedPackedMesh != nullptr)
		{
			RevivedPackedMesh->SetFlags(RF_Public | RF_Standalone);
			if (FPackedMeshBuilder::RebuildInPlace(Input, *RevivedPackedMesh))
			{
				PackedMesh = RevivedPackedMesh;
			}
			else
			{
				RevivedPackedMesh->ClearFlags(RF_Public | RF_Standalone);
			}
		}
		else
#endif // WITH_EDITOR
		{
			PackedMesh = FPackedMeshBuilder::Build(Input, PackedMeshPackage, AssetName);
		}

		if (!PackedMesh)
		{
			if (bCreatedNewPackage)
			{
				PackedMeshPackage->SetDirtyFlag(false);
			}
			PCGLog::LogWarningOnGraph(LOCTEXT("NothingToBake", "No instance can be baked into a packed mesh (instances with an editor-only descriptor are left out), so no packed mesh was generated."), &Context);
			return Result;
		}

		// Keep the generated asset alive across GC until UPCGManagedEntities::Release clears RF_Standalone,
		// and mark it transactional in the editor so deferred deletion on hard release participates in Undo/Redo.
#if WITH_EDITOR
		PackedMesh->SetFlags(RF_Standalone | RF_Transactional);
#else
		PackedMesh->SetFlags(RF_Standalone);
#endif

		verse::entity* PackedMeshEntity = CreateEntityForPackedMesh(Settings, ParentEntity, EntityWorldTransform, PackedMesh);
		if (!PackedMeshEntity)
		{
			if (RevivedPackedMesh == nullptr)
			{
				DiscardStandalonePackedMesh(PackedMesh, /*bPersistentPackage=*/false);
			}
			else
			{
				PackedMesh->ClearFlags(RF_Public | RF_Standalone);
			}
			return Result;
		}

		Result.Entity = PackedMeshEntity;
		Result.PackedMesh = PackedMesh;
		Result.bPersistentPackage = bPersistentPackage;
		return Result;
	}

	/**
	 * Adds the packed mesh entity to its parent. The entity is complete by then, so this one add puts it in the scene
	 * with its packed mesh and is the only change its parent sees. Returns false when the parent refuses the entity.
	 */
	static bool AttachPackedMeshEntity(const FPCGContext& Context, const UWorld& World, TNotNull<verse::entity*> ParentEntity, TNotNull<verse::entity*> PackedMeshEntity)
	{
		const TArray<TNonNullPtr<verse::entity>> ConstructedEntities = { PackedMeshEntity };
		return !PCGEntityHelpers::AddConstructedEntitiesForWorld(Context.ExecutionSource.Get(), World, ParentEntity, ConstructedEntities).IsEmpty();
	}
}

void UPCGAddVersePackedMeshSettings::PostLoad()
{
	Super::PostLoad();

	// FBodyInstance keeps its per-channel collision responses in a transient container rebuilt from the serialized
	// array; without this the mesh selector's descriptors revert to their class defaults every time the settings are loaded.
	PostLoadMeshSelector();

	if (!InstancePackerParameters)
	{
		RefreshInstancePacker();
	}
	else
	{
		InstancePackerParameters->SetFlags(GetMaskedFlags(RF_PropagateToSubObjects) | RF_Transactional);
	}
}

#if WITH_EDITOR
bool UPCGAddVersePackedMeshSettings::CanEditChange(const FProperty* InProperty) const
{
	// These only apply to the instanced mesh components the mesh spawners create on an actor.
	const FName PropertyName = InProperty->GetFName();
	if (PropertyName == GET_MEMBER_NAME_CHECKED(UPCGMeshSpawnerSettingsBase, PostProcessFunctionNames)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UPCGMeshSpawnerSettingsBase, bAllowMergeDifferentDataInSameInstancedComponents)
		|| PropertyName == GET_MEMBER_NAME_CHECKED(UPCGMeshSpawnerSettingsBase, bWarnOnIdenticalSpawn))
	{
		return false;
	}

	return Super::CanEditChange(InProperty);
}

TArray<FPCGSettingsOverridableParam> UPCGAddVersePackedMeshSettings::GatherOverridableParams() const
{
	// Packed meshes do not animate, and they are not instanced mesh components that inputs could share.
	TArray<FPCGSettingsOverridableParam> OverridableParams = Super::GatherOverridableParams();
	OverridableParams.RemoveAll([](const FPCGSettingsOverridableParam& Param)
	{
		if (Param.PropertiesNames.IsEmpty())
		{
			return false;
		}
		const FName PropertyName = Param.PropertiesNames[0];
		return PropertyName == GET_MEMBER_NAME_CHECKED(UPCGMeshSpawnerSettingsBase, SequenceIndexAttribute)
			|| PropertyName == GET_MEMBER_NAME_CHECKED(UPCGMeshSpawnerSettingsBase, bAllowMergeDifferentDataInSameInstancedComponents);
	});
	return OverridableParams;
}
#endif // WITH_EDITOR

FPCGElementPtr UPCGAddVersePackedMeshSettings::CreateElement() const
{
	return MakeShared<FPCGAddVersePackedMeshElement>();
}

UObject* FPCGAddVersePackedMeshElement::GetTargetEntity(FPCGMeshSpawnerContextBase* Context) const
{
	check(Context);
	const UPCGAddVersePackedMeshSettings* Settings = Context->GetInputSettings<UPCGAddVersePackedMeshSettings>();
	check(Settings);

	UWorld* World = Context->ExecutionSource.IsValid() ? Context->ExecutionSource->GetExecutionState().GetWorld() : nullptr;
	ULevel* Level = World ? World->GetCurrentLevel() : nullptr;
	return Level ? PCGAddVersePackedMesh::ResolveParentEntity(*Settings, *Context, Level) : nullptr;
}

bool FPCGAddVersePackedMeshElement::PrepareDataInternal(FPCGContext* InContext) const
{
	check(InContext);

	FPCGMeshSpawnerContextBase* Context = static_cast<FPCGMeshSpawnerContextBase*>(InContext);
	const UPCGAddVersePackedMeshSettings* Settings = Context->GetInputSettings<UPCGAddVersePackedMeshSettings>();
	check(Settings);

	// Nothing is selected or loaded for a node that cannot generate; the points go through untouched.
	if (!PCGAddVersePackedMesh::ResolveGenerationSite(*Settings, *Context).IsSet())
	{
		Context->OutputData.TaggedData = Context->InputData.GetInputsByPin(PCGPinConstants::DefaultInputLabel);
		return true;
	}

	// Selects the mesh instances, packs their custom data, forwards the points and loads the meshes and materials.
	return FPCGMeshSpawnerElementBase::PrepareDataInternal(Context);
}

bool FPCGAddVersePackedMeshElement::ExecuteInternal(FPCGContext* InContext) const
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FPCGAddVersePackedMeshElement::Execute);
	check(InContext);
	check(IsInGameThread());

	using namespace PCGAddVersePackedMesh;

	FPCGMeshSpawnerContextBase* Context = static_cast<FPCGMeshSpawnerContextBase*>(InContext);
	const UPCGAddVersePackedMeshSettings* Settings = Context->GetInputSettings<UPCGAddVersePackedMeshSettings>();
	check(Settings);

	// Nothing was selected, or preparing the data already reported why nothing can be generated.
	if (Context->MeshInstancesData.IsEmpty())
	{
		return true;
	}

	const TOptional<FGenerationSite> Site = ResolveGenerationSite(*Settings, *Context);
	if (!Site.IsSet())
	{
		return true;
	}

	FPackedMeshBuildInput Input;
	const FBox PointBounds = GatherInstances(*Settings, *Context, Input);

	// After the instances are gathered, which is when a synchronous load brings the meshes in.
	ApplyMeshBoundsToOutputPoints(Context);

	if (Input.Instances.IsEmpty())
	{
		return true;
	}

	// Every input of an execution is prepared with the same target entity. Loading can span several frames, so the
	// entity is looked up again rather than assumed to still be there.
	verse::entity* ParentEntity = Cast<verse::entity>(Context->MeshInstancesData[0].TargetEntity.Get());
	if (!ParentEntity)
	{
		PCGLog::LogErrorOnGraph(LOCTEXT("TargetEntityGone", "The entity the packed mesh was to be added to no longer exists, so no packed mesh was generated."), Context);
		return true;
	}

	// Checked before anything is created: an entity its execution source cannot track would never be cleaned up.
	FPCGManagedResourceContainerHelper ContainerHelper(Context->ExecutionSource.Get());
	if (!ensure(ContainerHelper.IsValid()))
	{
		return true;
	}

	UE::SceneGraphAPI::FBatchOperationScope BatchOperationScope(Site->World);

	const FTransform EntityWorldTransform(FQuat::Identity, PointBounds.GetCenter());
	const FPCGCrc ResourceCrc = ComputeManagedResourceCrc(*Settings, *Context, ParentEntity);

#if WITH_EDITOR
	// On regenerate in the editor, reclaim an unused managed packed mesh resource for this node & parent and rebuild its UPackedMesh
	// in place rather than minting a new package and deleting the previous one.
	UPCGManagedEntities* ReusableManaged = nullptr;
	if (!Site->World->IsGameWorld())
	{
		ContainerHelper.ForEachManagedResource([&](UPCGManagedResource* Resource)
		{
			if (ReusableManaged != nullptr || Resource == nullptr || !Resource->IsMarkedUnused())
			{
				return;
			}
			UPCGManagedEntities* Candidate = Cast<UPCGManagedEntities>(Resource);
			if (Candidate != nullptr && Candidate->bSupportsReset && Candidate->GetCrc() == ResourceCrc && Candidate->RootEntity == TSoftObjectPtr<UObject>(ParentEntity))
			{
				ReusableManaged = Candidate;
			}
		});
	}

	if (ReusableManaged != nullptr && ReusableManaged->GeneratedAssets.Num() == 1)
	{
		UPackedMesh* ExistingPackedMesh = Cast<UPackedMesh>(ReusableManaged->GeneratedAssets[0].LoadSynchronous());
		const UPackage* LevelPackage = Site->Level->GetOutermost();
		const bool bExpectPersistent = LevelPackage && !LevelPackage->HasAnyFlags(RF_Transient) && !LevelPackage->GetName().StartsWith(TEXT("/Temp/"));
		const bool bExistingIsPersistent = ExistingPackedMesh != nullptr
			&& !ExistingPackedMesh->GetPackage()->GetName().StartsWith(TEXT("/Temp/"))
			&& ExistingPackedMesh->GetPackage()->GetName() != TEXT("/Engine/Transient")
			&& !ExistingPackedMesh->GetPackage()->GetName().StartsWith(TEXT("/Engine/Transient/"));

		if (ExistingPackedMesh != nullptr && bExpectPersistent == bExistingIsPersistent)
		{
			ExistingPackedMesh->GetPackage()->FullyLoad();
			ExistingPackedMesh->SetFlags(RF_Public | RF_Standalone);

			for (FPackedMeshBuildInput::FInstance& Instance : Input.Instances)
			{
				Instance.Transform = Instance.Transform.GetRelativeTransform(EntityWorldTransform);
			}
			Input.Settings = Settings->BuildSettings;

			if (!FPackedMeshBuilder::RebuildInPlace(Input, *ExistingPackedMesh))
			{
				PCGLog::LogWarningOnGraph(LOCTEXT("NothingToBake", "No instance can be baked into a packed mesh (instances with an editor-only descriptor are left out), so no packed mesh was generated."), Context);
				return true;
			}

			verse::entity* ExistingEntity = ReusableManaged->GeneratedEntities.Num() == 1
				? Cast<verse::entity>(ReusableManaged->GeneratedEntities[0].Get())
				: nullptr;
			const bool bCanReuseEntity = ExistingEntity != nullptr
				&& ExistingEntity->GetParentNative() == ParentEntity
				&& ExistingEntity->GetComponentByType<verse::transform_component>() != nullptr
				&& ExistingEntity->GetComponentByType<verse::mesh_component>() != nullptr
				&& ExistingEntity->GetComponentByType<verse::mesh_component>()->GetUEAsset() == ExistingPackedMesh;

			if (bCanReuseEntity)
			{
				const FTransform ParentGlobalTransform = UE::SceneGraphAPI::GetGlobalFTransform(ParentEntity);
				const FTransform EntityLocalTransform = EntityWorldTransform.GetRelativeTransform(ParentGlobalTransform);
				UE::SceneGraphAPI::SetLocalTransformOnComponent(ExistingEntity->GetComponentByType<verse::transform_component>(), EntityLocalTransform);
				ApplyMeshComponentSettings(*ExistingEntity->GetComponentByType<verse::mesh_component>(), *Settings);
				ExistingPackedMesh->OwnerEntity = FSoftObjectPath(ExistingEntity);
				ReusableManaged->MarkAsReused();
				return true;
			}

			if (verse::entity* RecreatedEntity = CreateEntityForPackedMesh(*Settings, ParentEntity, EntityWorldTransform, ExistingPackedMesh))
			{
				if (ensure(AttachPackedMeshEntity(*Context, *Site->World, ParentEntity, RecreatedEntity)))
				{
					// Detach any stale entity that was still parented before replacing the tracked reference.
					if (ExistingEntity != nullptr && ExistingEntity->GetParentNative() == ParentEntity)
					{
						UE::SceneGraphAPI::RemoveOwnedEntity(ParentEntity, ExistingEntity);
					}
					ExistingPackedMesh->OwnerEntity = FSoftObjectPath(RecreatedEntity);
					ReusableManaged->GeneratedEntities.Reset();
					ReusableManaged->GeneratedEntities.Emplace(RecreatedEntity);
					ReusableManaged->MarkAsReused();
					return true;
				}
			}
		}
	}
#endif // WITH_EDITOR

	// The entity gets its packed mesh before its parent gets the entity, so a bake that yields nothing leaves nothing
	// in the level.
	const FBuiltPackedMeshEntity Built = BuildPackedMeshEntity(*Settings, *Context, Input, Site->Level, ParentEntity, EntityWorldTransform, Site->ExecutionSourceObject);
	if (!Built.Entity || !Built.PackedMesh)
	{
		return true;
	}

	const bool bAttached = AttachPackedMeshEntity(*Context, *Site->World, ParentEntity, Built.Entity);
	if (!ensure(bAttached))
	{
		DiscardStandalonePackedMesh(Built.PackedMesh, /*bPersistentPackage=*/false);
		return true;
	}

#if WITH_EDITORONLY_DATA
	// Stamp OwnerEntity after attach so externally packaged child entities already have their final external path.
	Built.PackedMesh->OwnerEntity = FSoftObjectPath(Built.Entity);
#endif // WITH_EDITORONLY_DATA
#if WITH_EDITOR
	if (Built.bPersistentPackage)
	{
		Built.PackedMesh->MarkPackageDirty();
		FAssetRegistryModule::AssetCreated(Built.PackedMesh);
	}
#endif // WITH_EDITOR

	UPCGManagedEntities* ManagedEntities = NewObject<UPCGManagedEntities>(Site->ExecutionSourceObject);
	ManagedEntities->SetCrc(ResourceCrc);
	ManagedEntities->bSupportsReset = !Site->World->IsGameWorld();
	ManagedEntities->RootEntity = TSoftObjectPtr<UObject>(ParentEntity);
	ManagedEntities->GeneratedEntities.Emplace(Built.Entity);
	ManagedEntities->GeneratedAssets.Emplace(Built.PackedMesh);
	ContainerHelper.AddManagedResource(ManagedEntities);

	return true;
}

#undef LOCTEXT_NAMESPACE
