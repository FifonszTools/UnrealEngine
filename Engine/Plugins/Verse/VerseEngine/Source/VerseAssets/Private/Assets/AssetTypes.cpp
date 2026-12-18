// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Assets/AssetTypes.h"
#include "Assets/VerseMaterialReflection.h"
#include "Animation/AnimationAsset.h"
#include "Animation/AnimBlueprint.h"
#include "Animation/AnimInstance.h"
#include "Animation/AnimSequence.h"
#include "Assets/VerseFontFamily.h"
#include "Assets/VerseFontTypes.h"
#include "Assets/VerseMaterialInstanceDynamic.h"
#include "Colors/VerseColor.h"
#include "Components/DecalComponent.h"
#include "Components/PrimitiveComponent.h"
#include "ControlRigRuntimeAsset.h"
#include "Module/AnimNextModule.h"
#include "Variables/AnimNextSharedVariables.h"
#include "Core/CameraRigAsset.h"
#include "Core/CameraVariableAssets.h"
#include "Engine/AssetManager.h"
#include "Engine/Font.h"
#include "Engine/Level.h"
#include "Engine/SkeletalMesh.h"
#include "Engine/StaticMesh.h"
#include "Engine/StreamableManager.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Engine/World.h"

#include "Iris/ReplicationSystem/ReplicationFragment.h"
#include "Iris/ReplicationSystem/ReplicationFragmentUtil.h"
#include "InputAction.h"
#include "InputMappingContext.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "LandscapeHeightfieldCollisionComponent.h"
#include "Materials/Material.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialParameterCollectionInstance.h"
#include "Misc/App.h"
#include "Misc/ScopeLock.h"
#include "Misc/TransactionallySafeCriticalSection.h"
#include "Net/Core/PushModel/PushModel.h"
#include "Net/UnrealNetwork.h"
#include "NiagaraSystem.h"
#include "ObjectCacheContext.h"
#include "Physics/NetworkPhysicsSettingsComponent.h"
#include "Replication/VerseAssetRootReplication.h"
#include "Sound/SoundBase.h"
#include "Sound/SoundWaveProcedural.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/UObjectIterator.h"
#include "VerseAssetsModule.h"
#include "VerseAssetReplicationSubsystem.h"
#include "VerseStickyEvent.h"
#include "VerseString.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMInstantiationContext.h"

#include "Assets.animation_asset.gen.ipp"
#include "Assets.animation_sequence.gen.ipp"
#include "Assets.asset.gen.ipp"
#include "Assets.asset_base.gen.ipp"
#include "Assets.camera_rig_asset.gen.ipp"
#include "Assets.client_asset.gen.ipp"
#include "Assets.font_face_desc.gen.ipp"
#include "Assets.font_family.gen.ipp"
#include "Assets.font_metrics.gen.ipp"
#include "Assets.image_dimensions.gen.ipp"
#include "Assets.control_rig.gen.ipp"
#include "Assets.control_rig_blueprint.gen.ipp"
#include "Assets.uaf_system.gen.ipp"
#include "Assets.uaf_shared_variables.gen.ipp"
#include "Assets.input_action.gen.ipp"
#include "Assets.input_mapping.gen.ipp"
#include "Assets.landscape_mesh.gen.ipp"
#include "Assets.level.gen.ipp"
#include "Assets.material.gen.ipp"
#include "Assets.material_like.gen.ipp"
#include "Assets.mesh.gen.ipp"
#include "Assets.metasound.gen.ipp"
#include "Assets.network_physics_settings_data.gen.ipp"
#include "Assets.particle_system.gen.ipp"
#include "Assets.skeletal_mesh.gen.ipp"
#include "Assets.sound.gen.ipp"
#include "Assets.sound_wave.gen.ipp"
#include "Assets.texture.gen.ipp"
#include "Assets.texture_base.gen.ipp"
#include "Assets.has_icon.gen.ipp"
#include "VerseAssets.Assets.gen.ipp"

#if WITH_EDITOR
#include "AssetRegistry/AssetData.h"
#include "AssetRegistry/IAssetRegistry.h"
#include "Assets/ManifestGenerationUtils.h"
#include "ControlRigBlueprintLegacy.h"
#include "Math/Vector2D.h"
#include "SpatialMath/Vector3.h"
#include "SpatialMath/VerseScreenCoords.h"
#include "VerseLogging.h"
#endif

#include "MetasoundSource.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AssetTypes)

bool CVar_VerseMaterial_ReCheckForWorldOnLevelAdded = true;
static FAutoConsoleVariableRef CVarVerseMaterial_ReCheckForWorldOnLevelAdded(TEXT("Verse.Material.ReCheckForWorldOnLevelAdded"), CVar_VerseMaterial_ReCheckForWorldOnLevelAdded, TEXT(""), ECVF_Default);

bool CVar_VerseMaterial_InitMIDOnServer = false;
static FAutoConsoleVariableRef CVarVerseMaterial_InitMIDOnServer(TEXT("Verse.Material.InitMIDOnServer"), CVar_VerseMaterial_InitMIDOnServer, TEXT(""), ECVF_Default);

bool CVar_VerseMaterial_SetInternalMaterialParamsOnServer = false;
static FAutoConsoleVariableRef CVarVerseMaterial_SetInternalMaterialParamsOnServer(TEXT("Verse.Material.SetInternalMaterialParamsOnServer"), CVar_VerseMaterial_SetInternalMaterialParamsOnServer, TEXT(""), ECVF_Default);

bool CVar_VerseMaterial_AlwaysUseMIDs = false;
static FAutoConsoleVariableRef CVarVerseMaterial_AlwaysUseMIDs(TEXT("Verse.Material.AlwaysUseMIDs"), CVar_VerseMaterial_AlwaysUseMIDs, TEXT(""), ECVF_Default);

bool CVar_VerseMaterial_ForceSynchronousMIDInit = true;
static FAutoConsoleVariableRef CVarVerseMaterial_ForceSynchronousMIDInit(TEXT("Verse.Material.ForceSynchronousMIDInit"), CVar_VerseMaterial_ForceSynchronousMIDInit, TEXT(""), ECVF_Default);

bool CVar_VerseMaterial_SkipAsyncLoadCallbackIfLoaded = true;
static FAutoConsoleVariableRef CVarVerseMaterial_SkipAsyncLoadCallbackIfLoaded(TEXT("Verse.Material.SkipAsyncLoadCallbackIfLoaded"), CVar_VerseMaterial_SkipAsyncLoadCallbackIfLoaded, TEXT(""), ECVF_Default);

// Delete once this has shipped and been proven stable in live
bool CVar_VerseMaterial_EnableNestedReplicationLinks = true;
static FAutoConsoleVariableRef CVarVerseMaterial_EnableNestedReplicationLinks(TEXT("Verse.Material.EnableNestedReplicationLinks"), CVar_VerseMaterial_EnableNestedReplicationLinks, TEXT(""), ECVF_Default);

bool CVar_VerseAssets_ClearAssetOnObjectForceDelete = true;
static FAutoConsoleVariableRef CVarVerseAssets_ClearAssetOnObjectForceDelete(TEXT("Verse.Assets.ClearAssetOnObjectForceDelete"), CVar_VerseAssets_ClearAssetOnObjectForceDelete, TEXT(""), ECVF_Default);

bool CVar_VerseAssets_RootObjectReplication = true;
static FAutoConsoleVariableRef CVarVerseAssets_RootObjectReplication(
	TEXT("Verse.Assets.RootObjectReplication"),
	CVar_VerseAssets_RootObjectReplication,
	TEXT("Enables the verse assets to be root objects instead of replicating as always relevant subobjects of the VerseAssetReplicator"),
	ECVF_Default
);
namespace AssetTypesPrivate
{
#if WITH_EDITOR
	// MetaSound sources derive from USoundWaveProcedural and would pass the USoundWave class filter, but only actual wave assets are valid wave references.
	// sound and sound_wave share USoundWave as their native class and the editor picker filter keeps one representative verse class per native class, so both types must apply the same check.
	static bool IsProceduralWaveAsset(const FAssetData& InAssetData)
	{
		return InAssetData.IsInstanceOf(USoundWaveProcedural::StaticClass(), EResolveClass::Yes);
	}
#endif // WITH_EDITOR
}

namespace verse {
	ASSET_IMPL()
	CLIENT_ASSET_IMPL()
	CAMERA_RIG_ASSET_IMPL()
	CONTROL_RIG_IMPL()
	CONTROL_RIG_BLUEPRINT_IMPL()
	UAF_SYSTEM_IMPL()
	UAF_SHARED_VARIABLES_IMPL()
	INPUT_ACTION_IMPL()
	INPUT_MAPPING_IMPL()
	MATERIAL_IMPL()
	PARTICLE_SYSTEM_IMPL()
	SKELETAL_MESH_IMPL()
	LANDSCAPE_MESH_IMPL()
	MESH_IMPL()
	SOUND_IMPL()
	METASOUND_IMPL()
	SOUND_WAVE_IMPL()
	FONT_FAMILY_IMPL()
	LEVEL_IMPL();
	TEXTURE_BASE_IMPL()
	TEXTURE_IMPL()
}

UObject* UVerseAssetPtr::Get(bool bLoadIfNotFound)
{
	if (!Object && bLoadIfNotFound)
	{
		Load();
	}

	return Object;
}

void UVerseAssetPtr::UpdateSoftObjectPtr()
{
	// AssetForEditor written directly, without SetAssetPath (property importers, tools): the cached asset follows it
#if WITH_VERSE_ASSET_PATH_CHECKS
	// A net client gets its path through replication, and OnRep_AssetForEditor reports that change from the previous value, so a
	// read there (e.g. by PostNetReceive callbacks before the rep notify) doesn't report it again
	const UWorld* World = NumSnapshotConsumers > 0 ? GetWorld() : nullptr;
	SyncAssetPath(/*bReportToSnapshotConsumers*/ World == nullptr || World->GetNetMode() != NM_Client);
#else
	SyncAssetPath();
#endif // WITH_VERSE_ASSET_PATH_CHECKS
}

bool UVerseAssetPtr::SyncAssetPath(bool bReportToSnapshotConsumers, const FSoftObjectPath* PreviousPath)
{
	const FSoftObjectPath& Path = AssetForEditor.ToSoftObjectPath();

	// The cached asset stands for the path it was resolved from, so one that AssetForEditor no longer resolves to shows a direct write.
	const bool bObjectIsStale = Object && !ResolvesTo(Object);
	const bool bChanged = bObjectIsStale || (PreviousPath && *PreviousPath != Path);
	if (bChanged)
	{
#if WITH_VERSE_ASSET_PATH_CHECKS
		if (bReportToSnapshotConsumers)
		{
			ReportPathChangeUnderSnapshotConsumers(bObjectIsStale ? FSoftObjectPath(Object) : *PreviousPath, Path);
		}
#endif // WITH_VERSE_ASSET_PATH_CHECKS

		MARK_PROPERTY_DIRTY_FROM_NAME(UVerseAssetPtr, AssetForEditor, this);
	}

	// Only an asset resolved for another path is dropped, so one already resolved for a changed path (e.g. by PostNetReceive
	// callbacks before the rep notify) is kept.
	if (bObjectIsStale)
	{
		Object = nullptr;
	}

	return bChanged;
}

bool UVerseAssetPtr::ResolvesTo(const UObject* InObject) const
{
	// A path through a redirector resolves to the redirect's destination, whose own path differs, so a miss is checked against
	// what the soft pointer resolves to. The order is intentional: the path compare is cheap (no string for a top-level asset),
	// while resolving the soft pointer can mean an object lookup.
	const FSoftObjectPath ObjectPath(InObject);
	if (ObjectPath == AssetForEditor.ToSoftObjectPath())
	{
		return true;
	}
	const UObject* Resolved = AssetForEditor.Get();
	if (Resolved == InObject)
	{
		return true;
	}

#if WITH_EDITOR
	// A redirector collected since the soft pointer last resolved no longer leads to its destination: in PIE the soft pointer
	// resolves its path again instead of using its cached object, and a load or undo of the same path resets that cache. The asset
	// registry still knows where a saved redirector points. Only asked when nothing resolves, as only then can that be the case.
	IAssetRegistry* AssetRegistry = Resolved == nullptr ? IAssetRegistry::Get() : nullptr;
	if (AssetRegistry != nullptr)
	{
		return AssetRegistry->GetRedirectedObjectPath(AssetForEditor.ToSoftObjectPath()) == ObjectPath;
	}
#endif // WITH_EDITOR

	return false;
}

void UVerseAssetPtr::InitializeDefaultAssetPath(const FString& InAssetPath)
{
	AssetForEditor = TSoftObjectPtr<UObject>(FSoftObjectPath(InAssetPath));
}

UObject* UVerseAssetPtr::Load()
{
	UpdateSoftObjectPtr();

	// First, lookup if the object is already loaded before triggering a load request.
	Object = AssetForEditor.Get();
	if (Object && GUObjectArray.IsDisregardForGC(this))
	{
		Object->AddToRoot();
	}

	if (Object)
	{
		return Object;
	}

#if !UE_BUILD_SHIPPING
	if (const UWorld* World = GetWorld())
	{
		const ENetMode NetMode = World->GetNetMode();
		if (NetMode != NM_DedicatedServer && NetMode != NM_ListenServer)
		{
			if (World->IsGameWorld() && World->HasBegunPlay())
			{
				UE_LOGF(LogVerseAssets, Warning, "Sync loading Verse asset '%ls' during gameplay", *AssetForEditor.ToString());
			}
		}
	}
#endif // !UE_BUILD_SHIPPING

	Object = AssetForEditor.LoadSynchronous();
	if (Object && GUObjectArray.IsDisregardForGC(this))
	{
		Object->AddToRoot();
	}

	return Object;
}

TSharedPtr<FStreamableHandle> UVerseAssetPtr::AsyncLoad(FStreamableDelegate DelegateToCall)
{
	UpdateSoftObjectPtr();

	TWeakObjectPtr<UVerseAssetPtr> WeakThis(this);
	return UAssetManager::GetStreamableManager().RequestAsyncLoad(
		AssetForEditor.ToSoftObjectPath(),
		[WeakThis, DelegateToCall]()
		{
			if (UVerseAssetPtr* StrongThis = WeakThis.Get())
			{
				StrongThis->Object = StrongThis->AssetForEditor.Get();
				if (StrongThis->Object && GUObjectArray.IsDisregardForGC(StrongThis))
				{
					StrongThis->Object->AddToRoot();
				}
			}

			DelegateToCall.ExecuteIfBound();
		});
}

FName UVerseAssetPtr::GetAssetPath() const
{
	// A path too long for one FName will fail.
	FNameBuilder PathString;
	GetSoftObjectPath().AppendString(PathString);
	return FName(PathString.ToView());
}

void UVerseAssetPtr::SetAssetPath(const FSoftObjectPath& InObjectPath)
{
	const FSoftObjectPath PreviousPath = AssetForEditor.ToSoftObjectPath();
	// An unchanged path keeps the soft pointer, and with it the object it resolved, e.g. through a redirector since collected.
	if (PreviousPath != InObjectPath)
	{
		AssetForEditor = TSoftObjectPtr<UObject>(InObjectPath);
	}

	SyncAssetPath(/*bReportToSnapshotConsumers*/ true, &PreviousPath);

	// Marked even when unchanged here, since the path may have been written without marking it; replication only sends a change.
	MARK_PROPERTY_DIRTY_FROM_NAME(UVerseAssetPtr, AssetForEditor, this);

	// Allow subtypes to further handle the path change.
	PostSetAssetPath();
}

void UVerseAssetPtr::SetFromAsset(const UObject* InAsset)
{
	SetAssetPath(FSoftObjectPath(InAsset));
}

#if WITH_VERSE_ASSET_PATH_CHECKS
#if WITH_DEV_AUTOMATION_TESTS
// Lets a test take the reports itself rather than raise real ensures, which would need an ensure cap override, expected errors
// and the ensure delegate. Locked since reports can come from any thread, and a reset has to wait for one in flight.
namespace UE::VerseAssets::Private
{
	FTransactionallySafeCriticalSection SnapshotReportHandlerLock;
	TFunction<void(const UVerseAssetPtr&, const FSoftObjectPath&, const FSoftObjectPath&, int32)> SnapshotReportHandlerForTests;
}

void UVerseAssetPtr::SetSnapshotReportHandlerForTests(TFunction<void(const UVerseAssetPtr& Asset, const FSoftObjectPath& PreviousPath, const FSoftObjectPath& NewPath, int32 NumConsumers)> Handler)
{
	UE::TScopeLock ScopeLock(UE::VerseAssets::Private::SnapshotReportHandlerLock);
	UE::VerseAssets::Private::SnapshotReportHandlerForTests = MoveTemp(Handler);
}
#endif // WITH_DEV_AUTOMATION_TESTS

void UVerseAssetPtr::UnregisterSnapshotConsumer()
{
	ensureMsgf(NumSnapshotConsumers > 0, TEXT("'%s' has no registered snapshot consumer to unregister"), *GetPathName());
	NumSnapshotConsumers = FMath::Max(NumSnapshotConsumers - 1, 0);
}

void UVerseAssetPtr::ReportPathChangeUnderSnapshotConsumers(const FSoftObjectPath& InPreviousAssetPath, const FSoftObjectPath& InNewAssetPath) const
{
#if WITH_DEV_AUTOMATION_TESTS
	// A test that set a handler takes the report instead of the ensure below. Called under the lock, so a reset waits for it.
	if (NumSnapshotConsumers > 0)
	{
		UE::TScopeLock ScopeLock(UE::VerseAssets::Private::SnapshotReportHandlerLock);
		if (UE::VerseAssets::Private::SnapshotReportHandlerForTests)
		{
			UE::VerseAssets::Private::SnapshotReportHandlerForTests(*this, InPreviousAssetPath, InNewAssetPath, NumSnapshotConsumers);
			return;
		}
	}
#endif // WITH_DEV_AUTOMATION_TESTS

	// A registered consumer's snapshot is not refreshed (see RegisterSnapshotConsumer), so a late path change is a bug in
	// the assigning code, not a supported flow.
	// Every occurrence names a different stale consumer, hence ensureAlways rather than the once-per-site ensure.
	ensureAlwaysMsgf(NumSnapshotConsumers == 0, TEXT("Asset path of '%s' changed from '%s' to '%s' while %d consumer(s) hold a snapshot of the previous resolution"),
		*GetPathName(), *InPreviousAssetPath.ToString(), *InNewAssetPath.ToString(), NumSnapshotConsumers);
}
#endif // WITH_VERSE_ASSET_PATH_CHECKS

void UVerseAssetPtr::UpdateAssetForEditor()
{
	SyncAssetPath();
}

const TSoftObjectPtr<UObject>& UVerseAssetPtr::GetSoftObjectPtr()
{
	UpdateSoftObjectPtr();
	return AssetForEditor;
}

bool UVerseAssetPtr::CanBindToFirstReplicatedPath(TNotNull<const UObject*> Listener) const
{
	const UObject* ListenerObject = Listener;
	if (!GetSoftObjectPath().IsNull() || OnAssetPathNameReplicated.IsBoundToObject(ListenerObject))
	{
		return false;
	}

	// Only a client receives the path of an asset after the asset exists.
	const UWorld* World = ListenerObject->GetWorld();
	return World && World->IsNetMode(NM_Client);
}

void FVerseAssetFirstPathBindings::Rebind(
	TNotNull<const UObject*> Listener,
	TConstArrayView<UVerseAssetPtr*> InAssets,
	TFunctionRef<void(UVerseAssetPtr& Asset)> Bind)
{
	const UObject* ListenerObject = Listener;
	for (int32 Index = BoundAssets.Num() - 1; Index >= 0; --Index)
	{
		UVerseAssetPtr* BoundAsset = BoundAssets[Index].Get();
		if (BoundAsset != nullptr && InAssets.Contains(BoundAsset))
		{
			continue;
		}

		if (BoundAsset != nullptr)
		{
			BoundAsset->GetOnAssetPathNameReplicated().RemoveAll(ListenerObject);
		}
		BoundAssets.RemoveAtSwap(Index);
	}

	for (UVerseAssetPtr* Asset : InAssets)
	{
		if (Asset != nullptr && Asset->CanBindToFirstReplicatedPath(Listener))
		{
			Bind(*Asset);
			BoundAssets.Add(Asset);
		}
	}
}

void UVerseAssetPtr::OnRep_AssetForEditor(const TSoftObjectPtr<UObject>& PreviousAssetForEditor)
{
	// Replication has already written AssetForEditor, so the rep notify's previous value is the path a change is reported from.
	// An asset PostNetReceive callbacks already resolved for the received path is kept; one cached for the previous path is dropped.
	// The first path is not reported for an asset whose consumers are refreshed on it (see AreConsumersRefreshedOnReplicatedPath).
	const bool bReportToSnapshotConsumers = !AreConsumersRefreshedOnReplicatedPath() || !PreviousAssetForEditor.IsNull();
	SyncAssetPath(bReportToSnapshotConsumers, &PreviousAssetForEditor.ToSoftObjectPath());

	PostSetAssetPath();
	OnAssetPathNameReplicated.Broadcast();
}

void UVerseAssetPtr::OnRep_GroupedVerseAssetProperty(const FGroupedRepNotifyInfo& Info)
{
	ensureMsgf(false, TEXT("%s replicates %s a GroupedRepNotify, but no class overrides this functions."), *GetPathName(), Info.Property ? *Info.Property->GetName() : TEXT("<none>"));
}

void UVerseAssetPtr::OnRep_GroupedVerseAssetPropertyPreserveColorAlpha(const FGroupedRepNotifyInfo& Info)
{
	OnRep_GroupedVerseAssetProperty(Info);
}

void UVerseAssetPtr::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	FDoRepLifetimeParams Params;
	Params.bIsPushBased = true;
	DOREPLIFETIME_WITH_PARAMS_FAST(UVerseAssetPtr, AssetForEditor, Params);
}

#if WITH_EDITOR
namespace UE::VerseAssets::Private
{
	// Sparse editor-only storage for UVerseAssetPtr redirect listeners so unbound assets pay zero per-instance bytes.
	static TMap<FObjectKey, FSimpleMulticastDelegate>& GetAssetRedirectedDelegates()
	{
		static TMap<FObjectKey, FSimpleMulticastDelegate> Delegates;
		return Delegates;
	}
}

FDelegateHandle UVerseAssetPtr::AddOnAssetRedirected(FSimpleMulticastDelegate::FDelegate&& Delegate)
{
	check(IsInGameThread());
	if (!Delegate.IsBound())
	{
		return FDelegateHandle();
	}
	return UE::VerseAssets::Private::GetAssetRedirectedDelegates().FindOrAdd(FObjectKey(this)).Add(MoveTemp(Delegate));
}

void UVerseAssetPtr::RemoveOnAssetRedirected(const FDelegateHandle Handle)
{
	check(IsInGameThread());
	TMap<FObjectKey, FSimpleMulticastDelegate>& Delegates = UE::VerseAssets::Private::GetAssetRedirectedDelegates();
	const FObjectKey Key(this);
	if (FSimpleMulticastDelegate* Delegate = Delegates.Find(Key))
	{
		Delegate->Remove(Handle);
		if (!Delegate->IsBound())
		{
			Delegates.Remove(Key);
		}
	}
}

void UVerseAssetPtr::RemoveAllOnAssetRedirected(const void* const UserObject)
{
	check(IsInGameThread());
	TMap<FObjectKey, FSimpleMulticastDelegate>& Delegates = UE::VerseAssets::Private::GetAssetRedirectedDelegates();
	const FObjectKey Key(this);
	if (FSimpleMulticastDelegate* Delegate = Delegates.Find(Key))
	{
		Delegate->RemoveAll(UserObject);
		if (!Delegate->IsBound())
		{
			Delegates.Remove(Key);
		}
	}
}

void UVerseAssetPtr::BeginDestroy()
{
	if (IsInGameThread())
	{
		UE::VerseAssets::Private::GetAssetRedirectedDelegates().Remove(FObjectKey(this));
	}
	Super::BeginDestroy();
}

void UVerseAssetPtr::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	const bool bRedirected = PropertyChangedEvent.ChangeType == EPropertyChangeType::Redirected;
	const bool bNamedObjectRedirect = bRedirected && PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UVerseAssetPtr, Object);
	// Package reload and null-property ForceReplaceReferences fallbacks pass a null Property with Redirected.
	const bool bNullPropertyRedirect = bRedirected && PropertyChangedEvent.Property == nullptr;
	const bool bObjectRedirected = bNamedObjectRedirect || bNullPropertyRedirect;
	bool bClearedAssetPath = false;
	if (!Object && !AssetForEditor.IsNull() && bObjectRedirected)
	{
		bool bShouldClearAssetPath = bNamedObjectRedirect;
		if (bNullPropertyRedirect)
		{
			// On a null-property redirect (package reload), FArchiveUObject::SerializeSoftObjectPtr leaves AssetForEditor's weak
			// cache pointing at the pre-GC RF_NewerVersionExists object when the replacement is null. Reset a stale weak cache
			// and re-resolve through the soft path (following any UObjectRedirector) before deciding whether the target is gone.
			const UObject* CachedAsset = AssetForEditor.Get();
			const bool bHadStaleCache = CachedAsset != nullptr && CachedAsset->HasAnyFlags(RF_NewerVersionExists);
			if (bHadStaleCache)
			{
				AssetForEditor.ResetWeakPtr();
			}

			UObject* ResolvedAsset = AssetForEditor.Get();
			if (ResolvedAsset && ResolvedAsset->HasAnyFlags(RF_NewerVersionExists))
			{
				AssetForEditor.ResetWeakPtr();
				ResolvedAsset = nullptr;
			}

			if (ResolvedAsset != nullptr)
			{
				// Only rebind when a reload invalidated the previous weak cache so a non-reload ForceReplaceReferences fallback
				// cannot rebind a force-deleted asset. Leave an incompatible-class path intact without clearing.
				if (bHadStaleCache)
				{
					const UClass* ExpectedClass = GetAssetClass();
					if (!ExpectedClass || ResolvedAsset->IsA(ExpectedClass))
					{
						Object = ResolvedAsset;
						if (GUObjectArray.IsDisregardForGC(this))
						{
							Object->AddToRoot();
						}
					}
				}
			}
			else
			{
				// Nothing resolves: clear only when the target package is fully loaded in memory so unloaded-on-disk wrappers
				// keep their path.
				const UPackage* LoadedPackage = FindPackage(nullptr, *AssetForEditor.ToSoftObjectPath().GetLongPackageName());
				bShouldClearAssetPath = LoadedPackage != nullptr && LoadedPackage->IsFullyLoaded();
			}
		}

		if (bShouldClearAssetPath && CVar_VerseAssets_ClearAssetOnObjectForceDelete)
		{
			// Force delete or a reload that drops the asset nulls Object while AssetForEditor still holds the old path.
			// Clear AssetForEditor so future reads do not try to reload the missing asset.
			// Assigned like SetAssetPath without reporting to snapshot consumers: the deleted asset no longer resolves.
			const FSoftObjectPath PreviousPath = AssetForEditor.ToSoftObjectPath();
			AssetForEditor.Reset();
			SyncAssetPath(/*bReportToSnapshotConsumers*/ false, &PreviousPath);
			PostSetAssetPath();
			bClearedAssetPath = true;
		}
	}
	else if (bNullPropertyRedirect && Object != nullptr && !AssetForEditor.IsNull())
	{
		// Re-warm AssetForEditor's weak cache after a non-null reload replacement so a subsequent redirector reload sees bHadStaleCache.
		(void)AssetForEditor.Get();
	}

	if (PropertyChangedEvent.GetMemberPropertyName() == GET_MEMBER_NAME_CHECKED(UVerseAssetPtr, AssetForEditor))
	{
		// An edit in the details panel has already written AssetForEditor, so its previous path is gone: assigning the written path
		// does the setter's work, but only an asset still cached for the old path can show that the edit changed it
		SetAssetPath(AssetForEditor.ToSoftObjectPath());
	}

	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (bObjectRedirected && (Object != nullptr || bClearedAssetPath))
	{
		// Broadcast only when AssetForEditor matches Object (repointed by consolidation/reload, or cleared above).
		if (const FSimpleMulticastDelegate* Delegate = UE::VerseAssets::Private::GetAssetRedirectedDelegates().Find(FObjectKey(this)))
		{
			// Copy before broadcasting so re-entrant bind/unbind on this or another asset cannot invalidate the map entry.
			const FSimpleMulticastDelegate DelegateCopy = *Delegate;
			DelegateCopy.Broadcast();
		}
	}
}

void UVerseAssetPtr::SetFromAsset(const FAssetData& AssetData)
{
	SetAssetPath(AssetData.GetSoftObjectPath());
}

bool UVerseAssetPtr::IsAssetDataSupported(const FAssetData& InAssetData) const
{
	return InAssetData.IsInstanceOf(GetAssetClass(), EResolveClass::Yes);
}
#endif // WITH_EDITOR

UClass* UVerseAssetPtr::GetAssetStaticClass() const
{
	// Most asset types should override this method and return a dedicated StaticClass.
	return nullptr;
}

void UVerseAssetPtr::PostInitProperties()
{
	Super::PostInitProperties();

	AssetClass = GetAssetStaticClass();

	// The cached asset is transient: an instance starts with its class default's and takes its archetype's AssetForEditor
	SyncAssetPath(/*bReportToSnapshotConsumers*/ false);
}

void UVerseAssetPtr::Serialize(FArchive& Ar)
{
	const FSoftObjectPath PreviousPath = Ar.IsLoading() ? AssetForEditor.ToSoftObjectPath() : FSoftObjectPath();
	Super::Serialize(Ar);

	// Load, duplication, copies between objects and undo write AssetForEditor after PostInitProperties, and the transient
	// cached asset does not always travel with it. A changed path (e.g. undo, or a copy onto a live object) replicates. The legacy
	// path is folded here rather than waiting for PostLoad, so the path is valid for other objects of the package that resolve it
	// from their own PostLoad first.
	if (Ar.IsLoading())
	{
		FoldLegacyAssetPath();
		SyncAssetPath(/*bReportToSnapshotConsumers*/ false, &PreviousPath);
	}
}

void UVerseAssetPtr::FoldLegacyAssetPath()
{
#if WITH_EDITORONLY_DATA
	if (!AssetPathName_DEPRECATED.IsNone())
	{
		// Packages saved before AssetForEditor became the only saved path: their path fills in an unset AssetForEditor. A set
		// AssetForEditor wins over a differing path, as it did on load before.
		if (AssetForEditor.IsNull())
		{
			const FString LegacyPath = AssetPathName_DEPRECATED.ToString();
			AssetForEditor = TSoftObjectPtr<UObject>(FSoftObjectPath(LegacyPath));
		}
		AssetPathName_DEPRECATED = NAME_None;
	}
#endif // WITH_EDITORONLY_DATA
}

#if WITH_EDITOR
void UVerseAssetPtr::PostEditImport()
{
	Super::PostEditImport();

	// Pasted text sets AssetForEditor without going through Serialize
	SyncAssetPath(/*bReportToSnapshotConsumers*/ false);
}
#endif // WITH_EDITOR

void UVerseAssetPtr::PostLoad()
{
	Super::PostLoad();

	// Serialize folds the legacy path already; this covers loads that set the property without it
	FoldLegacyAssetPath();
	SyncAssetPath(/*bReportToSnapshotConsumers*/ false);
}

void UVerseAssetPtr::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	SIZE_T DelegateAllocatedSize = OnAssetPathNameReplicated.GetAllocatedSize();
#if WITH_EDITOR
	if (const FSimpleMulticastDelegate* RedirectDelegate = UE::VerseAssets::Private::GetAssetRedirectedDelegates().Find(FObjectKey(this)))
	{
		DelegateAllocatedSize += sizeof(TPair<FObjectKey, FSimpleMulticastDelegate>) + RedirectDelegate->GetAllocatedSize();
	}
#endif // WITH_EDITOR
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(UE::VerseAssets::Private::FVerseAssetRootReplication::GetAllocatedSize(this) + DelegateAllocatedSize);
}

UWorld* verse::asset::GetWorld() const
{
	UWorld* World = Super::GetWorld();
	if (!World)
	{
		// If outered to a component the entity will override a null world if it hasn't reached a certain point in its logic
		if (ULevel* Level = GetTypedOuter<ULevel>())
		{
			World = Level->GetWorld();
		}
	}

	return World;
}

bool verse::asset::IsReplicatedAsRootObject() const
{
	// Specific types need to opt-in to be replicated as root objects instead of subobjects of the VerseAssetReplicator
	return false;
}

void verse::asset::CreateReplicationLink(const UObject* RootObject)
{
	if (IsReplicatedAsRootObject())
	{
		//TODO: We will need to find the level/package linked to this asset when SG streaming is added
		if (UE::VerseAssets::Private::FVerseAssetRootReplication::AddLink(this, RootObject))
		{
			OnFirstReplicationLinkCreated();
		}
	}
}

void verse::asset::RemoveReplicationLink(const UObject* RootObject)
{
	if (IsReplicatedAsRootObject())
	{
		if (UE::VerseAssets::Private::FVerseAssetRootReplication::RemoveLink(this, RootObject))
		{
			OnLastReplicationLinkRemoved();
		}
	}
}

bool verse::asset::HasRootReplicationLinks() const
{
	return UE::VerseAssets::Private::FVerseAssetRootReplication::HasLinks(this);
}

void verse::asset::OnPostWorldInitialized(UWorld* InWorld, const FWorldInitializationValues)
{
	if (IsReplicatedAsRootObject())
	{
		return;
	}

	if (InWorld == GetWorld())
	{
		FWorldDelegates::OnPostWorldInitialization.RemoveAll(this);
		AddToGlobalReplicationList();
	}
}

void verse::asset::OnLevelAddedToWorld(ULevel* InLevel, UWorld* InWorld)
{
	if (IsReplicatedAsRootObject())
	{
		return;
	}

	if (InLevel == GetTypedOuter<ULevel>() && InWorld == GetWorld())
	{
		FWorldDelegates::LevelAddedToWorld.RemoveAll(this);
		AddToGlobalReplicationList();
	}
}

void verse::asset::InitializeNetworkReplication()
{
	if (!IsReplicatedAsRootObject())
	{
		if (const UWorld* World = GetWorld())
		{
			if (World->bIsWorldInitialized)
			{
				AddToGlobalReplicationList();
			}
			else
			{
				FWorldDelegates::OnPostWorldInitialization.AddUObject(this, &verse::asset::OnPostWorldInitialized);
			}
		}
		else if (CVar_VerseMaterial_ReCheckForWorldOnLevelAdded)
		{
			FWorldDelegates::LevelAddedToWorld.AddUObject(this, &verse::asset::OnLevelAddedToWorld);
		}
	}
}

void verse::asset::AddToGlobalReplicationList(UWorld* InWorld /*= nullptr*/)
{
	if (IsReplicatedAsRootObject())
	{
		return;
	}

	if (IsValid(InWorld) == false)
	{
		InWorld = GetWorld();
		if (IsValid(InWorld) == false)
		{
			ensureMsgf(false, TEXT("Trying to add asset [%s] to global replication while the world is being destroyed or isn't ready."), *GetNameSafe(this));
			return;
		}
	}

	// The UVerseAssetReplicationSubsystem is only created on the server, so clients need to go away.
	const ENetMode NetMode = InWorld->GetNetMode();
	if (NetMode != NM_DedicatedServer && NetMode != NM_ListenServer)
	{
		return;
	}

	if (HasAnyFlags(RF_BeginDestroyed))
	{
		ensureMsgf(false, TEXT("Trying to add asset [%s] to global replication while being destroyed."), *GetNameSafe(this));
		return;
	}

	UVerseAssetReplicationSubsystem* AssetReplicationSubsystem = InWorld->GetSubsystem<UVerseAssetReplicationSubsystem>();
	if (!AssetReplicationSubsystem)
	{
		ensureMsgf(false, TEXT("Trying to add asset [%s] to global replication while AssetReplicationSubsystem isn't valid in world [%s]."), *GetNameSafe(this), *GetNameSafe(InWorld));
		return;
	}

	AssetReplicationSubsystem->AddReplicatedAsset(this);
}

void verse::asset::RemoveFromGlobalReplicationList()
{
	if (IsReplicatedAsRootObject())
	{
		return;
	}

	UVerseAssetReplicationSubsystem::RemoveFromOwningSubsystem(this);
}

void verse::asset::BeginDestroy()
{
	RemoveFromGlobalReplicationList();

	if (IsInGameThread() && HasRootReplicationLinks())
	{
		ensureMsgf(false, TEXT("Asset %s is still replicating before destroying itself. Some objects forgot to remove the replication link."), *GetNameSafe(this));
		UE::VerseAssets::Private::FVerseAssetRootReplication::StopReplication(this);
	}

	Super::BeginDestroy();
}

void verse::asset::SetPath(const verse::string& InAssetPath)
{
	SetAssetPath(VerseStringToFString(InAssetPath));
}

TOptional<verse::subtype<verse::asset>> verse::asset::GetAssetType()
{
	TOptional<verse::subtype<verse::asset>> ReturnType;

	if (UObject* LoadedObject = Get())
	{
		if (UBlueprint* BP = Cast<UBlueprint>(LoadedObject))
		{
			ReturnType = verse::subtype<verse::asset>(BP->GeneratedClass);
		}
		else
		{
			ReturnType = verse::subtype<verse::asset>(LoadedObject->GetClass());
		}
	}

	return ReturnType;
}

UObject* verse::client_asset::Load()
{
	if (!IsRunningDedicatedServer())
	{
		return Super::Load();
	}

	return Object;
}

TSharedPtr<FStreamableHandle> verse::client_asset::AsyncLoad(FStreamableDelegate DelegateToCall)
{
	if (!IsRunningDedicatedServer())
	{
		return Super::AsyncLoad(DelegateToCall);
	}

	return {};
}

//------------------------------------------------------------------------
// verse::material
//------------------------------------------------------------------------

verse::material::material()
	: material_like(this)
{
	if (!HasAnyFlags(RF_ClassDefaultObject | RF_ArchetypeObject))
	{
		bool bInstantiateMID = CVar_VerseMaterial_AlwaysUseMIDs;
		if (!bInstantiateMID)
		{
			UVerseClass* CurrentClass = Cast<UVerseClass>(GetClass());
			while (CurrentClass && CurrentClass != material::StaticClass())
			{
				if(TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It)
				{
					//If a single reflected property exists on the subclass, then we know this is a parameterized material and require an MID.
					bInstantiateMID = true;
					break;
				}

				// Check all classes in the hierarchy in case this inherits from another strong type class with material properties
				CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
			}
		}

		if (bInstantiateMID)
		{
			MID = CreateDefaultSubobject<UVerseMaterialInstanceDynamic>(FName(TEXT("VM_MID")));
			MID->SetFlags(RF_Transient | RF_DuplicateTransient);

			MID->OnAssigned.AddUObject(this, &material::OnMIDAssigned);
			MID->OnRemoved.AddUObject(this, &material::OnMIDRemoved);
		}
	}
#if WITH_EDITOR
	else if (!ObjectsReInstantiatedHandle.IsValid())
	{
		ObjectsReInstantiatedHandle = FCoreUObjectDelegates::OnObjectsReinstanced.AddStatic(&material::HandleObjectsReInstantiated);
	}

	// The Verse constructor may not run in some editor situations (prefabs) make sure we catch that here.
	// Note: We use the ticker to avoid initializing the MID before the values are ready
	if (!HasAnyFlags(RF_NeedLoad))
	{
		FTSTicker::GetCoreTicker().AddTicker(
			FTickerDelegate::CreateLambda(
				[WeakThis=MakeWeakObjectPtr(this)](float /*DeltaTime*/) -> bool
				{
					if (material* StrongThis = WeakThis.Get())
					{
						StrongThis->ResolveAssetPathFromMaterialPath();
					}
					return false;
				}
			)
		);
	}
#endif // WITH_EDITOR
}

UClass* verse::material::GetAssetStaticClass() const
{
	return UMaterialInterface::StaticClass();
}

void verse::material::PostSetAssetPath()
{
	Super::PostSetAssetPath();

	// Use this for now since AsyncLoad is not thread-safe
	UpdateSoftObjectPtr();

	for (const UObject* TestOuter = this; TestOuter; TestOuter = TestOuter->GetOuter())
	{
		if (TestOuter->HasAnyFlags(RF_ClassDefaultObject|RF_ArchetypeObject))
		{
			return;
		}
	}

	if ((CVar_VerseMaterial_InitMIDOnServer || FApp::CanEverRender()) && !AssetForEditor.IsNull())
	{
		if (CVar_VerseMaterial_SkipAsyncLoadCallbackIfLoaded && AssetForEditor.Get() != nullptr)
		{
			// If already loaded just call InitializeMID directly. LoadAsync always delays by a frame.
			// Get() caches the resolved object for the non-loading queries, with Load's disregard-for-GC rooting.
			Get();
			InitializeMID();
		}
		else
		{
			AssetForEditor.LoadAsync(
				FLoadSoftObjectPathAsyncDelegate::CreateWeakLambda(this,
					[this](const FSoftObjectPath& InSoftObjectPath, UObject* InObject)
					{
						// Only overwrite Object if nothing changed since we issued the load
						if (InSoftObjectPath == AssetForEditor.ToSoftObjectPath())
						{
							Object = InObject;
							InitializeMID();
						}
					}
				));
		}
	}
}

void verse::material::RegisterReplicationFragments(UE::Net::FFragmentRegistrationContext& Context, UE::Net::EFragmentRegistrationFlags RegistrationFlags)
{
	// Materials are net dynamic so we need to use the CDO as net default state because archetypes are not used for net initializing subobjects
	RegistrationFlags |= UE::Net::EFragmentRegistrationFlags::InitializeDefaultStateFromClassDefaults;

	UE::Net::FReplicationFragmentUtil::CreateAndRegisterFragmentsForObject(this, Context, RegistrationFlags);
}

void verse::material::AddToGlobalReplicationList(UWorld* InWorld)
{
	if (MID)
	{
		Super::AddToGlobalReplicationList(InWorld);
	}
}

void verse::material::PostLoad()
{
	Super::PostLoad();

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	// This is called by the Verse constructor, but also needs to run for instances created by the loader.
	InitializeNetworkReplication();
#endif

	ResolveAssetPathFromMaterialPath();
}

UObject* verse::material::Load()
{
	UObject* LoadedObject = Super::Load();

	// Consumers that take a verse::material as an IMaterial may cache GetRenderProxy() right after Load, so the MID must be
	// initialized when Load returns.
	// Only when the asset loaded: InitializeMID calls Get, which calls Load again while Object is null, so a failed load
	// would recurse. Only on the game thread: Get is also called from worker threads (VersePCGPhysicsHelper), and
	// initializing the MID there is not safe. Consumers that cache the render proxy must therefore call Load on the game
	// thread first.
	if (LoadedObject && IsInGameThread())
	{
		InitializeMID();
	}
	return LoadedObject;
}

TSharedPtr<FStreamableHandle> verse::material::AsyncLoad(FStreamableDelegate DelegateToCall)
{
	// UVerseAssetPtr::AsyncLoad's callback sets Object before it runs the delegate passed in, so calling InitializeMID in
	// the completion lambda below, before DelegateToCall, gives DelegateToCall the same state as after Load. If the load
	// failed (Object is null), skip InitializeMID: its Get would retry the load synchronously and log InitializeMID's
	// "No ParentMaterial loaded" warning. As in UVerseAssetPtr::AsyncLoad, DelegateToCall runs even if this material was
	// destroyed.
	TWeakObjectPtr<material> WeakThis(this);
	return Super::AsyncLoad(FStreamableDelegate::CreateLambda([WeakThis, DelegateToCall]()
	{
		material* StrongThis = WeakThis.Get();
		if (StrongThis && StrongThis->Object)
		{
			StrongThis->InitializeMID();
		}
		DelegateToCall.ExecuteIfBound();
	}));
}

void verse::material::PostDuplicate(bool bDuplicateForPIE)
{
	Super::PostDuplicate(bDuplicateForPIE);

	ResolveAssetPathFromMaterialPath();
}

UVerseMaterialInstanceDynamic* verse::material::GetWritableMID()
{
	if (!(CVar_VerseMaterial_SetInternalMaterialParamsOnServer || FApp::CanEverRender()))
	{
		return nullptr;
	}

	if (!MID)
	{
		UE_LOGF(LogVerseAssets, Verbose, "Parameter write ignored: %ls has no MID.", *GetPathName());
		return nullptr;
	}

	if (!MID->IsInitialized())
	{
		InitializeMID();
	}

	return MID;
}

void verse::material::SetScalarParameterValue(FName ParameterName, float Value)
{
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		WritableMID->SetScalarParameterValue(ParameterName, Value);
	}
}

void verse::material::SetVectorParameterValue(FName ParameterName, FLinearColor Value)
{
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		WritableMID->SetVectorParameterValue(ParameterName, Value);
	}
}

void verse::material::OnAssignedAsOverride(const UObject* Owner)
{
	// What the internal MID did when it was the slot's override: replicate this material to the owner.
	if (MID)
	{
		OnMIDAssigned(MID, Owner);
	}
}

void verse::material::OnRemovedAsOverride(const UObject* Owner)
{
	if (MID)
	{
		OnMIDRemoved(MID, Owner);
	}
}

void verse::material::SetDoubleVectorParameterValue(FName ParameterName, FVector4 Value)
{
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		WritableMID->SetDoubleVectorParameterValue(ParameterName, Value);
	}
}

void verse::material::SetTextureParameterValue(FName ParameterName, UTexture* Value)
{
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		WritableMID->SetTextureParameterValue(ParameterName, Value);
	}
}

void verse::material::CopyInterpParameters(const material* Source)
{
	// A self-copy would append to the parameter arrays UMaterialInstanceDynamic::CopyInterpParameters iterates.
	if (Source && Source != this)
	{
		// Parameter overrides live on UMaterialInstances: the source's internal MID when it has one, else
		// its source asset when that is a UMaterialInstanceConstant, whose authored overrides copy too,
		// matching UMaterialInstanceDynamic::CopyInterpParameters. A plain UMaterial has nothing to copy.
		if (UMaterialInstance* SourceInstance = Cast<UMaterialInstance>(Source->GetBackingMaterial()))
		{
			if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
			{
				// An uninitialized MID holds no Verse parameter values yet, so there is nothing of them to copy.
				ensureMsgf(!Source->MID || Source->MID->IsInitialized(),
					TEXT("CopyInterpParameters: the MID of %s is not initialized, so its Verse parameter values are not copied."), *Source->GetPathName());
				WritableMID->CopyInterpParameters(SourceInstance);
			}
		}
	}
}

void verse::material::ClearParameterValues()
{
	// No IsInitialized gate: the writers reach an uninitialized MID too (GetWritableMID returns it
	// even when initialization could not run yet), and whatever they could write must be clearable.
	if (MID)
	{
		MID->ClearParameterValues();
	}
}

void verse::material::SetFloatProperty(verse::string const& PropertyName, double NewFloat)
{
	SetScalarParameterValue(FName(PropertyName), NewFloat);
}

void verse::material::SetColorProperty(verse::string const& PropertyName, verse::color const& NewColor)
{
	SetColorPropertyInternal(PropertyName, NewColor, false);
}

void verse::material::SetColorPropertyPreservingAlpha(verse::string const& PropertyName, verse::color const& NewColor)
{
	SetColorPropertyInternal(PropertyName, NewColor, true);
}

void verse::material::SetColorPropertyInternal(verse::string const& PropertyName, verse::color const& NewColor, bool bPreserveAlpha)
{
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		FName UEPropertyName(PropertyName);
		FLinearColor LinearColor = verse::Colors::ToFLinearColor(NewColor);
		verse::MaterialReflection::ConditionallySetColorAlphaFromMaterial(WritableMID, bPreserveAlpha, UEPropertyName, LinearColor);
		WritableMID->SetVectorParameterValue(UEPropertyName, LinearColor);
	}
}

void verse::material::SetTextureProperty(verse::string const& PropertyName, TNonNullPtr<verse::texture> NewTexture)
{
	// Resolve (and load) the texture only when the write can land: GetWritableMID returns null on a
	// process that cannot render and for a material without a MID.
	if (UVerseMaterialInstanceDynamic* WritableMID = GetWritableMID())
	{
		if (UTexture* Texture = NewTexture.IsInitialized() ? NewTexture->Get<UTexture>() : nullptr)
		{
			WritableMID->SetTextureParameterValue(FName(PropertyName), Texture);
		}
	}
}

void verse::material::BeginDestroy()
{
	FWorldDelegates::OnPostWorldInitialization.RemoveAll(this);

	if (CVar_VerseMaterial_EnableNestedReplicationLinks && IsReplicatedAsRootObject())
	{
		if (!NestedMaterialLinks.IsEmpty())
		{
			UE_LOGF(LogVerseAssets, Warning, "Material %ls still has nested replication links before destroying itself. Some objects failed to remove their replication link to this material.", *GetNameSafe(this));
		}

		RemoveNestedMaterialLinks();
	}

	Super::BeginDestroy();
}

void verse::material::GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize)
{
	Super::GetResourceSizeEx(CumulativeResourceSize);
	CumulativeResourceSize.AddDedicatedSystemMemoryBytes(NestedMaterialLinks.GetAllocatedSize());
}

bool verse::material::IsNameStableForNetworking() const
{
	if (IsTemplate())
	{
		return true;
	}

	//TODO: Comment why this is required...
	if (MID)
	{
		return false;
	}

	const bool bIsStable = Super::IsNameStableForNetworking();
	
	// Root objects can only be stable if their entire outer chain is stable
	if (bIsStable && IsRootObjectReplicationEnabled() && GetOuter() && !GetOuter()->IsFullNameStableForNetworking())
	{
		// Force the stable object to be dynamic if any of it's outer is dynamic.
		// This will cause the replicated object to have a different Outer on the client side.
		return false;
	}

	return bIsStable;
}

void verse::material::GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const
{
	Super::GetLifetimeReplicatedProps(OutLifetimeProps);

	UVerseClass* CurrentClass = Cast<UVerseClass>(GetClass());

	while (CurrentClass && CurrentClass != material::StaticClass())
	{
		for (TFieldIterator<FProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			FProperty* Prop = *It;
			if (Prop != NULL && Prop->GetPropertyFlags() & CPF_Net)
			{
				OutLifetimeProps.AddUnique(FLifetimeProperty(Prop->RepIndex, COND_None, REPNOTIFY_OnChanged, true));
			}
		}

		CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
	}
}

bool verse::material::IsRootObjectReplicationEnabled()
{
	return CVar_VerseAssets_RootObjectReplication;
}

bool verse::material::IsReplicatedAsRootObject() const
{
	return IsRootObjectReplicationEnabled();
}

void verse::material::OnFirstReplicationLinkCreated()
{
	if (CVar_VerseMaterial_EnableNestedReplicationLinks)
	{
		if (NestedMaterialLinks.IsEmpty())
		{
			CreateNestedMaterialLinks();
		}
	}
}

void verse::material::OnLastReplicationLinkRemoved()
{
	if (CVar_VerseMaterial_EnableNestedReplicationLinks)
	{
		RemoveNestedMaterialLinks();
	}
}

void verse::material::PostNetReceive()
{
	Super::PostNetReceive();
	if (CVar_VerseMaterial_ForceSynchronousMIDInit)
	{
		InitializeMID();
	}
}

void verse::material::AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(InThis, Collector);

	verse::material* TypedThis = (verse::material*)InThis;
	Collector.AddReferencedObject(TypedThis->MID);
}

void verse::material::OnPropertyChangedFromVerse(verse::string const& PropertyName)
{
	if (const FProperty* Property = GetClass()->FindPropertyByName(Verse::Names::VersePropToUEFName(FString(PropertyName))))
	{
		OnPropertyChanged(Property);
	}
}

void verse::material::OnRep_GroupedVerseAssetProperty(const FGroupedRepNotifyInfo& Info)
{
	OnPropertyChanged(Info.Property);
}

void verse::material::OnPropertyChanged(const FProperty* Property)
{
	MARK_PROPERTY_DIRTY(this, Property);

	if (MID)
	{
		if ((CVar_VerseMaterial_SetInternalMaterialParamsOnServer || FApp::CanEverRender()) && MID->IsInitialized())
		{
			verse::MaterialReflection::SetMaterialParameterFromProperty(MID, this, Property);
		}
	}

	if (CVar_VerseMaterial_EnableNestedReplicationLinks && IsReplicatedAsRootObject() && HasRootReplicationLinks())
	{
		RefreshNestedMaterialLink(Property);
	}
}

#if WITH_EDITOR
void verse::material::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	// Push editor-driven UPROPERTY edits through to the MID via the same path Verse-driven
	// changes use, so detail-panel edits update the rendered material live.
	const FProperty* FieldProperty = PropertyChangedEvent.MemberProperty ? PropertyChangedEvent.MemberProperty : PropertyChangedEvent.Property;
	if (FieldProperty)
	{
		MARK_PROPERTY_DIRTY(this, FieldProperty);

		if (MID)
		{
			if ((CVar_VerseMaterial_SetInternalMaterialParamsOnServer || FApp::CanEverRender()) && MID->IsInitialized())
			{
				verse::MaterialReflection::SetMaterialParameterFromProperty(MID, this, FieldProperty);
			}
		}

		if (CVar_VerseMaterial_EnableNestedReplicationLinks && IsReplicatedAsRootObject() && HasRootReplicationLinks())
		{
			RefreshNestedMaterialLink(FieldProperty);
		}
	}
	// An empty event means an unspecified set of properties changed (e.g. undo/redo via PostEditUndo -> PostEditChange), so push all parameters.
	else if (MID)
	{
		if ((CVar_VerseMaterial_SetInternalMaterialParamsOnServer || FApp::CanEverRender()) && MID->IsInitialized())
		{
			verse::MaterialReflection::SetMaterialParametersFromVerseMaterial(MID, this);
		}
	}
}
#endif

void verse::material::ConditionalCreateMID()
{
	// Same gate as InitializeMID: a MID that cannot be initialized would render the default material.
	if (!MID && (CVar_VerseMaterial_InitMIDOnServer || FApp::CanEverRender()))
	{
		MID = NewObject<UVerseMaterialInstanceDynamic>(this, NAME_None, RF_Transient | RF_DuplicateTransient);
		MID->OnAssigned.AddUObject(this, &material::OnMIDAssigned);
		MID->OnRemoved.AddUObject(this, &material::OnMIDRemoved);

		InitializeMID();
	}
}

UMaterialInterface* verse::material::GetMaterialInterface()
{
	if (MID)
	{
		// If the MID is not initialized yet, do so
		InitializeMID();
		return MID;
	}

	//Return the base material if no MID is present.
	return Get<UMaterialInterface>();
}

UMaterialInterface* verse::material::GetBackingMaterial() const
{
	if (MID)
	{
		return MID;
	}
	return Cast<UMaterialInterface>(Object);
}

UMaterialInterface* verse::material::GetSourceAsset()
{
	return Cast<UMaterialInterface>(Object);
}

const UMaterialInterface* verse::material::GetSourceAsset() const
{
	return Cast<UMaterialInterface>(Object);
}

FMaterialRenderProxy* verse::material::GetRenderProxy() const
{
	UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial ? RenderMaterial->GetRenderProxy() : nullptr;
}

TSharedPtr<const FMaterialCachedTexturesSamplingInfo> verse::material::GetCachedTexturesSamplingInfo() const
{
	UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial ? RenderMaterial->GetCachedTexturesSamplingInfo() : TSharedPtr<const FMaterialCachedTexturesSamplingInfo>();
}

void verse::material::GetUsedTextures(TArray<UTexture*>& OutTextures, TOptional<EMaterialQualityLevel::Type> InSpecificQualityLevel, TOptional<EShaderPlatform> InSpecificShaderPlatform) const
{
	if (UMaterialInterface* RenderMaterial = GetBackingMaterial())
	{
		RenderMaterial->GetUsedTextures(OutTextures, InSpecificQualityLevel, InSpecificShaderPlatform);
	}
}

float verse::material::GetTextureDensity(FName TextureName, const FMeshUVChannelInfo& UVChannelData) const
{
	UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial ? RenderMaterial->GetTextureDensity(TextureName, UVChannelData) : 0.0f;
}

bool verse::material::GetScalarParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, float& OutValue, bool bOveriddenOnly) const
{
	const UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial && RenderMaterial->GetScalarParameterValue(ParameterInfo, OutValue, bOveriddenOnly);
}

bool verse::material::GetVectorParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, FLinearColor& OutValue, bool bOveriddenOnly) const
{
	const UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial && RenderMaterial->GetVectorParameterValue(ParameterInfo, OutValue, bOveriddenOnly);
}

bool verse::material::GetTextureParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, UTexture*& OutValue, bool bOveriddenOnly) const
{
	const UMaterialInterface* RenderMaterial = GetBackingMaterial();
	return RenderMaterial && RenderMaterial->GetTextureParameterValue(ParameterInfo, OutValue, bOveriddenOnly);
}

void verse::material::InitializeMID()
{
	if (CVar_VerseMaterial_InitMIDOnServer || FApp::CanEverRender())
	{
		if (!MID || MID->IsInitialized())
		{
			return;
		}

		// A material without an asset path has nothing to load, such as a replicated copy read before its own state is applied.
		// PostSetAssetPath initializes the MID once the path arrives.
		if (GetSoftObjectPtr().IsNull())
		{
			return;
		}

		// Get<> can initialize the MID before it returns: when Object is null it calls verse::material::Load, which
		// calls InitializeMID once the asset resolves, and LoadSynchronous inside that Load can also complete
		// PostSetAssetPath's pending LoadAsync request, whose callback calls InitializeMID. So check IsInitialized()
		// again before initializing or warning.
		UMaterialInterface* ParentMaterial = Get<UMaterialInterface>();
		if (MID->IsInitialized())
		{
			return;
		}

		if (!ParentMaterial)
		{
			UE_LOGF(LogVerseAssets, Warning, "No ParentMaterial loaded for %ls, default material will be used.", *MID->GetPathName());
			return;
		}

		MID->Initialize(ParentMaterial);

		if (CVar_VerseMaterial_SetInternalMaterialParamsOnServer || FApp::CanEverRender())
		{
			verse::MaterialReflection::SetMaterialParametersFromVerseMaterial(MID, this);
		}

	}
}

void verse::material::ResolveAssetPathFromMaterialPath()
{
	// There are many paths through editor code where the Verse AssetPath is not set from the MaterialPath
	// as the Verse constructor block is not run.  This can leave the UI in a confusing state where the material
	// shows as 'none' but will work as expected at runtime.
	if (GetSoftObjectPath().IsNull() && !MaterialPath.Get().IsEmpty())
	{
		SetAssetPath(VerseStringToFString(MaterialPath.Get()));
	}
}

void verse::material::OnMIDAssigned(const UVerseMaterialInstanceDynamic* MaterialInstance, const UObject* Owner)
{
	if (ensure(Owner))
	{
		const UWorld* World = GetWorld();
		if (!World)
		{
			World = Owner->GetWorld();
		}

		if (World && World->IsGameWorld() && !World->IsNetMode(NM_Client))
		{
			CreateReplicationLink(Owner);
		}
	}
}

void verse::material::OnMIDRemoved(const UVerseMaterialInstanceDynamic* MaterialInstance, const UObject* Owner)
{
	if (ensure(Owner))
	{
		const UWorld* World = GetWorld();
		if (!World)
		{
			World = Owner->GetWorld();
		}

		if (World && World->IsGameWorld() && !World->IsNetMode(NM_Client))
		{
			RemoveReplicationLink(Owner);
		}
	}
}

void verse::material::CreateNestedMaterialLinks()
{
	UVerseClass* CurrentClass = Cast<UVerseClass>(GetClass());
	while (CurrentClass && CurrentClass != material::StaticClass())
	{
		for (TFieldIterator<FObjectProperty> It(CurrentClass, EFieldIteratorFlags::ExcludeSuper); It; ++It)
		{
			FObjectProperty* Prop = *It;
			if (Prop && (Prop->GetPropertyFlags() & CPF_Net))
			{
				if (texture* Texture = Cast<texture>(Prop->GetObjectPropertyValue_InContainer(this)))
				{
					if (material* OuterMaterial = Cast<material>(Texture->GetOuter()))
					{
						if (OuterMaterial != this)
						{
							OuterMaterial->CreateReplicationLink(this);
							NestedMaterialLinks.Add(Prop->GetFName(), OuterMaterial);
						}
					}
				}
			}
		}

		CurrentClass = Cast<UVerseClass>(CurrentClass->GetSuperClass());
	}
}

void verse::material::RemoveNestedMaterialLinks()
{
	for (const TPair<FName, TWeakObjectPtr<material>>& Pair : NestedMaterialLinks)
	{
		if (material* OuterMat = Pair.Value.Get())
		{
			OuterMat->RemoveReplicationLink(this);
		}
	}
	NestedMaterialLinks.Reset();
}

void verse::material::RefreshNestedMaterialLink(const FProperty* Property)
{
	const FObjectProperty* ObjProp = CastField<FObjectProperty>(Property);
	if (!ObjProp || !(ObjProp->GetPropertyFlags() & CPF_Net))
	{
		return;
	}

	const FName PropName = Property->GetFName();

	// Drop any link we previously established for this property before evaluating the new value.
	if (TWeakObjectPtr<material>* ExistingWeak = NestedMaterialLinks.Find(PropName))
	{
		if (material* ExistingOuterMat = ExistingWeak->Get())
		{
			ExistingOuterMat->RemoveReplicationLink(this);
		}
		NestedMaterialLinks.Remove(PropName);
	}

	if (texture* Texture = Cast<texture>(ObjProp->GetObjectPropertyValue_InContainer(this)))
	{
		if (material* OuterMaterial = Cast<material>(Texture->GetOuter()))
		{
			if (OuterMaterial != this)
			{
				OuterMaterial->CreateReplicationLink(this);
				NestedMaterialLinks.Add(PropName, OuterMaterial);
			}
		}
	}
}

#if WITH_EDITOR
FDelegateHandle verse::material::ObjectsReInstantiatedHandle;

void verse::material::HandleObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap)
{
	// Ignore paths off the game thread, as it is safe to run this code (i.e. from async loading).
	if (!IsInGameThread())
	{
		return;
	}

	auto GetMaterialInterface =
		[](material* Material) -> UMaterialInterface*
		{
			if (Material)
			{
				if (Material->MID && Material->MID->IsInitialized())
				{
					return Material->MID;
				}
				return Cast<UMaterialInterface>(Material->Get(false));
			}
			return nullptr;
		};

	TSet<UMaterialInterface*> NewMaterialInterfaces;
	FObjectCacheContextScope ObjectCacheScope;
	for (const auto& ReplacedPair : OldToNewInstanceMap)
	{
		// Track for decal component dirtying
		// Also ensure we update parameters post reinstancing or they can be left in the archetype state not the object state, see UE-386191
		if (material* NewVerseMaterial = Cast<material>(ReplacedPair.Value))
		{
			if ( UMaterialInterface* NewMaterialInterface = GetMaterialInterface(NewVerseMaterial) )
			{
				NewMaterialInterfaces.Add(NewMaterialInterface);
			}

			if (NewVerseMaterial->MID && NewVerseMaterial->MID->IsInitialized())
			{
				NewVerseMaterial->MID->ClearParameterValues();
				verse::MaterialReflection::SetMaterialParametersFromVerseMaterial(NewVerseMaterial->MID, NewVerseMaterial);
			}
		}

		// Mark dirty any primitives using the old material
		if (material* OldVerseMaterial = Cast<material>(ReplacedPair.Key))
		{
			// Used-material lists are asset-keyed; holders of the internal MID are still matched,
			// since the affected-by walk includes instances of the asset.
			if (UMaterialInterface* OldMaterialAsset = OldVerseMaterial->GetSourceAsset())
			{
				for (IPrimitiveComponent* PrimitiveComponent : ObjectCacheScope.GetContext().GetPrimitivesAffectedByMaterial(OldMaterialAsset))
				{
					PrimitiveComponent->MarkRenderStateDirty();
				}
			}
		}
	}

	// Skipped when no material was reinstanced, so unrelated reinstancing does not resolve every loaded decal's material.
	if (!NewMaterialInterfaces.IsEmpty())
	{
		// Ideally the decal would also use the FObjectCache, but just to unblock this problem we are looping on all decals here directly
		for (UDecalComponent* DecalComp : TObjectRange<UDecalComponent>())
		{
			if (NewMaterialInterfaces.Contains(DecalComp->GetDecalMaterial()))
			{
				DecalComp->MarkRenderStateDirty();
			}
		}
	}
}

#endif // WITH_EDITOR

verse::particle_system::particle_system()
{
	static const FString DefaultAssetPath = TEXT("/Niagara/DefaultAssets/DefaultSystem.DefaultSystem");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::particle_system::GetAssetStaticClass() const
{
	return UNiagaraSystem::StaticClass();
}

verse::skeletal_mesh::skeletal_mesh()
{
	static const FString DefaultAssetPath = TEXT("/Engine/EngineMeshes/SkeletalCube.SkeletalCube");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::skeletal_mesh::GetAssetStaticClass() const
{
	return USkeletalMesh::StaticClass();
}

verse::mesh::mesh()
{
	static const FString DefaultAssetPath = TEXT("/Engine/BasicShapes/Cube.Cube");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::mesh::GetAssetStaticClass() const
{
	return UStaticMesh::StaticClass();
}

verse::landscape_mesh::landscape_mesh()
{
	UObject* CDO = ULandscapeHeightfieldCollisionComponent::StaticClass()->GetDefaultObject();
	InitializeDefaultAssetPath(CDO->GetPathName());
}

UClass* verse::landscape_mesh::GetAssetStaticClass() const
{
	return ULandscapeHeightfieldCollisionComponent::StaticClass();
}

verse::sound::sound()
{
	static const FString DefaultAssetPath = TEXT("");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::sound::GetAssetStaticClass() const
{
	return USoundWave::StaticClass();
}

#if WITH_EDITOR
bool verse::sound::IsAssetDataSupported(const FAssetData& InAssetData) const
{
	using namespace AssetTypesPrivate;

	return !IsProceduralWaveAsset(InAssetData) && client_asset::IsAssetDataSupported(InAssetData);
}
#endif // WITH_EDITOR

verse::sound_wave::sound_wave()
{
	static const FString DefaultAssetPath = TEXT("");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::sound_wave::GetAssetStaticClass() const
{
	return USoundWave::StaticClass();
}

#if WITH_EDITOR
bool verse::sound_wave::IsAssetDataSupported(const FAssetData& InAssetData) const
{
	using namespace AssetTypesPrivate;

	return !IsProceduralWaveAsset(InAssetData) && client_asset::IsAssetDataSupported(InAssetData);
}
#endif // WITH_EDITOR

verse::metasound::metasound()
{
	static const FString DefaultAssetPath = TEXT("");
	InitializeDefaultAssetPath(DefaultAssetPath);
}

UClass* verse::metasound::GetAssetStaticClass() const
{
	return UMetaSoundSource::StaticClass();
}

UClass* verse::font_family::GetAssetStaticClass() const
{
	return UFont::StaticClass();
}

UClass* verse::level::GetAssetStaticClass() const
{
	return UWorld::StaticClass();
}

UClass* verse::texture_base::GetAssetStaticClass() const
{
	return UTexture::StaticClass();
}

UClass* verse::texture::GetAssetStaticClass() const
{
	return UTexture2D::StaticClass();
}

#if WITH_EDITOR
void verse::texture::InitializeFromAssetData(const FAssetData& AssetData)
{
#if WITH_VERSE_COMPILER
	int32 PixelWidth = 0;
	int32 PixelHeight = 0;
	if (!VerseAssetsReflection::TryParseTextureDimensions(AssetData, PixelWidth, PixelHeight))
	{
		UE_LOGF(LogVerseFramework, Warning, "Unable to extract texture dimensions for %ls", *AssetData.GetObjectPathString());
		return;
	}

	const FVVector3 SizeInCentimetres = VerseScreenCoords::SizePixelsToCm(FVector2D(PixelWidth, PixelHeight), 1.0f);
	Width.Init(SizeInCentimetres.Left, this);
	Height.Init(SizeInCentimetres.Up, this);
#endif // WITH_VERSE_COMPILER
}
#endif // WITH_EDITOR

UClass* verse::animation_sequence::GetAssetStaticClass() const
{
	return UAnimSequence::StaticClass();
}

UClass* verse::network_physics_settings_data::GetAssetStaticClass() const
{
	return UNetworkPhysicsSettingsDataAsset::StaticClass();
}

UClass* verse::control_rig::GetAssetStaticClass() const
{
	return UControlRigRuntimeAsset::StaticClass();
}

UClass* verse::control_rig_blueprint::GetAssetStaticClass() const
{
	// Handled by instanced reflection override
	return nullptr;
}

UClass* verse::uaf_system::GetAssetStaticClass() const
{
	return UUAFSystem::StaticClass();
}

UClass* verse::uaf_shared_variables::GetAssetStaticClass() const
{
	return UUAFSharedVariables::StaticClass();
}

UClass* verse::camera_rig_asset::GetAssetStaticClass() const
{
	return UCameraRigAsset::StaticClass();
}

UClass* verse::input_action::GetAssetStaticClass() const
{
	return UInputAction::StaticClass();
}

void verse::input_action::OnInputActionConstructed()
{
	// The class block runs after the archetype's AssetForEditor is copied in (prefab instancing, duplication), so an
	// empty Path must not clear it; SetAssetPath would, now that AssetForEditor is the only saved path.
	if (!Path.Get().IsEmpty())
	{
		SetAssetPath(VerseStringToFString(Path.Get()));
	}
}

bool verse::input_action::IsInGlobalReplicationList() const
{
	if (const UWorld* World = GetWorld())
	{
		if (const UVerseAssetReplicationSubsystem* Sys = World->GetSubsystem<UVerseAssetReplicationSubsystem>())
		{
			return Sys->IsAssetReplicated(this);
		}	
	}
	
	return false;
}

UClass* verse::input_mapping::GetAssetStaticClass() const
{
	return UInputMappingContext::StaticClass();
}

TNonNullPtr<verse::asset> verse::Assets::MakeAsset(verse::subtype<verse::asset> AssetType, verse::string const& AssetPath)
{
	UClass* Class = AssetType.AsUEClassChecked();
	UObject* Outer = verse::GetInstantiationOuter();
	EObjectFlags SetFlags = verse::GetInstantiationFlags();

	FName Name = NAME_None;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	if (EnumHasAnyFlags(SetFlags, RF_DefaultSubObject) || Verse::FInstantiationScope::Get().bModuleTopLevel)
	{
		Name = Verse::MakeUniqueObjectNameForDefaultSubObject(Outer, Class);
	}
#endif

	asset* Asset = NewObject<asset>(Outer, Class, Name, SetFlags);
	checkf(Asset, TEXT("Expecting the asset to be created."));
	Asset->SetAssetPath(FString(AssetPath));

	return Asset;
}

TNonNullPtr<verse::texture> verse::Assets::MakeTextureAsset(verse::string const& AssetPath, double Width, double Height)
{
	UClass* Class = texture::StaticClass();
	UObject* Outer = verse::GetInstantiationOuter();
	EObjectFlags SetFlags = verse::GetInstantiationFlags();

	FName Name = NAME_None;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	if (EnumHasAnyFlags(SetFlags, RF_DefaultSubObject) || Verse::FInstantiationScope::Get().bModuleTopLevel)
	{
		Name = Verse::MakeUniqueObjectNameForDefaultSubObject(Outer, Class);
	}
#endif

	texture* Texture = NewObject<texture>(Outer, Class, Name, SetFlags);
	checkf(Texture, TEXT("Expecting the texture to be created."));
	Texture->SetAssetPath(FString(AssetPath));
	Texture->Width.Init(Width, Texture);
	Texture->Height.Init(Height, Texture);

	return Texture;
}

TNonNullPtr<verse::font_family> verse::Assets::MakeFontFamilyAsset(verse::subtype<verse::font_family> FamilyType,
	verse::string const& AssetPath, TArray<verse::font_face_desc> const& Faces)
{
	using namespace UE::VerseAssets::Fonts;

	UClass* Class = FamilyType.AsUEClassChecked();
	UObject* Outer = verse::GetInstantiationOuter();
	EObjectFlags SetFlags = verse::GetInstantiationFlags();

	FName Name = NAME_None;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	if (EnumHasAnyFlags(SetFlags, RF_DefaultSubObject) || Verse::FInstantiationScope::Get().bModuleTopLevel)
	{
		Name = Verse::MakeUniqueObjectNameForDefaultSubObject(Outer, Class);
	}
#endif

	font_family* FontFamily = NewObject<font_family>(Outer, Class, Name, SetFlags);
	checkf(FontFamily, TEXT("Expecting the font family to be created."));
	const FString AssetPathString(AssetPath);
	FontFamily->SetAssetPath(AssetPathString);

	TSharedRef<FFontFamilyDesc> Desc = MakeShared<FFontFamilyDesc>();
	Desc->Faces.Reserve(Faces.Num());
	for (const verse::font_face_desc& Face : Faces)
	{
		FFontFaceDesc& FaceDesc = Desc->Faces.AddDefaulted_GetRef();
		FaceDesc.TypefaceName = FName(FString(Face.TypefaceName));
		FaceDesc.Weight = static_cast<float>(Face.Weight);
		FaceDesc.Style = Face.Italic ? EVerseFontStyle::Italic : EVerseFontStyle::Normal;
		FaceDesc.Width = static_cast<float>(Face.Width);
		FaceDesc.Metrics.UnitsPerEm = static_cast<int32>(Face.UnitsPerEm);
		FaceDesc.Metrics.LineHeight = static_cast<int32>(Face.LineHeight);
		FaceDesc.Metrics.CapHeight = static_cast<int32>(Face.CapHeight);
		FaceDesc.Metrics.ExHeight = static_cast<int32>(Face.ExHeight);
		FaceDesc.Metrics.ZeroAdvance = static_cast<int32>(Face.ZeroAdvance);
	}
	FNameBuilder FontFamilyPath;
	FontFamily->GetSoftObjectPath().AppendString(FontFamilyPath);
	RegisterFontFamily(FName(FontFamilyPath.ToView()), MoveTemp(Desc));

	return FontFamily;
}

void verse::Assets::CollectReferencedAssets(TNonNullPtr<const UObject> InRootObject, TArray<TObjectPtr<UVerseAssetPtr>>& OutReferencedAssets, const EReferencedAssetsFlags Flags)
{
	UObject* RootObject = const_cast<UObject*>(InRootObject.Get());
	TSet<UObject*> VisitedObjects{ RootObject };

	RootObject->GetClass()->Visit(RootObject, [&OutReferencedAssets, &VisitedObjects, &RootObject, Flags](const FPropertyVisitorContext& Context) -> EPropertyVisitorControlFlow
	{
		const FPropertyVisitorPath& Path = Context.Path;
		const FPropertyVisitorData& Data = Context.Data;
		const FProperty* Property = Path.Top().Property;

		if (const FObjectPropertyBase* ObjectProperty = CastField<FObjectPropertyBase>(Property))
		{
			UE_LOGF(LogVerseAssets, VeryVerbose, "CollectReferencedAssets visiting: %ls::%ls", *GetNameSafe(RootObject), *GetNameSafe(ObjectProperty));

			if (UObject* PropertyObject = ObjectProperty->GetObjectPropertyValue(Data.PropertyData))
			{
				bool bWasAlreadyInSet;
				VisitedObjects.Add(PropertyObject, &bWasAlreadyInSet);

				if (bWasAlreadyInSet)
				{
					return EPropertyVisitorControlFlow::StepOver;
				}

				if (UVerseAssetPtr* VerseAssetPtr = Cast<UVerseAssetPtr>(PropertyObject))
				{
					const TSoftObjectPtr<UObject>& SoftAssetPtr = VerseAssetPtr->GetSoftObjectPtr();

					UE_LOGF(LogVerseAssets, VeryVerbose, "CollectReferencedAssets visiting: %ls::%ls '%ls' containing: %ls", *GetNameSafe(RootObject), *GetNameSafe(ObjectProperty), *GetNameSafe(PropertyObject), *SoftAssetPtr.ToSoftObjectPath().ToString());

					if (EnumHasAnyFlags(Flags, EReferencedAssetsFlags::SkipClientOnly) && VerseAssetPtr->ShouldLoadOnServer() == false)
					{
						return EPropertyVisitorControlFlow::StepOver;
					}

					if (!SoftAssetPtr.IsNull())
					{
						const FSoftObjectPath ObjectPath = SoftAssetPtr.ToSoftObjectPath();
						if (ObjectPath.IsAsset() == false)
						{
							ensureMsgf(false, TEXT("Object %ls::%ls '%ls' was not an asset but tried to be loaded like one"), *GetNameSafe(RootObject), *GetNameSafe(ObjectProperty), *GetNameSafe(PropertyObject));
							return EPropertyVisitorControlFlow::StepOver;
						}

						if (EnumHasAnyFlags(Flags, EReferencedAssetsFlags::SkipLoaded) && SoftAssetPtr.IsPending() == false)
						{
							return EPropertyVisitorControlFlow::StepOver;
						}

						UE_LOGF(LogVerseAssets, Verbose, "CollectReferencedAssets visiting: %ls::%ls '%ls' ADDED: %ls", *GetNameSafe(RootObject), *GetNameSafe(ObjectProperty), *GetNameSafe(PropertyObject), *ObjectPath.GetAssetPath().ToString());

						OutReferencedAssets.Emplace(VerseAssetPtr);
					}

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
}

bool verse::Assets::PreloadAssets(const TArray<TObjectPtr<UVerseAssetPtr>>& AssetsToPreload, const FPreloadAssetsAsyncDelegate& OnAssetsLoadedCallback)
{
	if (AssetsToPreload.IsEmpty())
	{
		return false;
	}

	TArray<FSoftObjectPath> Paths;
	Paths.Reserve(AssetsToPreload.Num());

	TMap<FSoftObjectPath, TArray<TWeakObjectPtr<UVerseAssetPtr>>> WeakAssets;
	WeakAssets.Reserve(AssetsToPreload.Num());

	for (UVerseAssetPtr *const Asset : AssetsToPreload)
	{
		if (Asset)
		{
			FSoftObjectPath Path = Asset->GetSoftObjectPtr().ToSoftObjectPath();
			if (TArray<TWeakObjectPtr<UVerseAssetPtr>> *const Assets = WeakAssets.Find(Path))
			{
				Assets->Emplace(TWeakObjectPtr{ Asset });
			}
			else
			{
				Paths.Emplace(Path);
				WeakAssets.Emplace(MoveTemp(Path), TArray{ TWeakObjectPtr{ Asset } });
			}
		}
	}

     //TODO: We should add an option to the StreamableManager request where it is allowed to call the delegate in-inline if the loading assets are already in memory.
	// This way we could have no latency for these requests

	TSharedPtr<FStreamableHandle> Handle = UAssetManager::GetStreamableManager().RequestAsyncLoad(MoveTemp(Paths), FStreamableDelegateWithHandle::CreateLambda(
		[WeakAssetsToGet = MoveTemp(WeakAssets), OnAssetsLoadedCallback](TSharedPtr<FStreamableHandle> Handle)
		{
			if (Handle)
			{
				TArray<UObject*> TempData;
				Handle->GetLoadedAssets(TempData);
				for (const UObject *const Asset : TempData)
				{
					if (Asset) // Make sure the asset was loaded (In the case of an error)
					{
						// The loaded object's path is not guaranteed to match a requested path, so don't assume it does (FORT-1182466)
						const TArray<TWeakObjectPtr<UVerseAssetPtr>>* WeakVerseAssets = WeakAssetsToGet.Find(FSoftObjectPath{ Asset });
						if (WeakVerseAssets == nullptr)
						{
							UE_LOGF(LogVerseAssets, Warning, "PreloadAssets loaded asset '%ls' that did not match any requested path, skipping", *GetPathNameSafe(Asset));
							continue;
						}

						for (const TWeakObjectPtr<UVerseAssetPtr>& WeakAsset : *WeakVerseAssets)
						{
							if (WeakAsset.IsValid())
							{
								// Should already be loaded in memory and not cause a sync load, so it just sets the asset's Object member to keep a ref and avoid GC
								// Need true or it won't try to pull from the soft obj
								WeakAsset->Get(/* bLoadIfNotFound = */ true);
							}
						}
					}
				}

				OnAssetsLoadedCallback.ExecuteIfBound(Handle->HasError() == false ? EAsyncLoadingResult::Succeeded : EAsyncLoadingResult::Failed);
			}
			else
			{
				OnAssetsLoadedCallback.ExecuteIfBound(EAsyncLoadingResult::Failed);
			}
		}
	));

	// We may have finished all the loading by the time we got here, but the completion delegate will be called in a later Tick.
	return Handle && !(Handle->WasCanceled() || Handle->HasError());
}
