// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "VerseAsset.h"
#include "Colors/VerseColor.h" 
#include "Engine/StreamableManager.h"
#include "Engine/WorldInitializationValues.h"
#include "Net/Core/GroupedRepNotify.h"
#include "Materials/IMaterial.h"
#include "UObject/SoftObjectPtr.h"
#include "VerseAssetsDefines.h"

#include "Assets.animation_asset.gen.h"
#include "Assets.animation_sequence.gen.h"
#include "Assets.asset.gen.h"
#include "Assets.camera_rig_asset.gen.h"
#include "Assets.client_asset.gen.h"
#include "Assets.control_rig.gen.h"
#include "Assets.control_rig_blueprint.gen.h"
#include "Assets.uaf_system.gen.h"
#include "Assets.uaf_shared_variables.gen.h"
#include "Assets.font_family.gen.h"
#include "Assets.image_dimensions.gen.h"
#include "Assets.input_action.gen.h"
#include "Assets.input_mapping.gen.h"
#include "Assets.landscape_mesh.gen.h"
#include "Assets.level.gen.h"
#include "Assets.material.gen.h"
#include "Assets.material_like.gen.h"
#include "Assets.mesh.gen.h"
#include "Assets.metasound.gen.h"
#include "Assets.network_physics_settings_data.gen.h"
#include "Assets.particle_system.gen.h"
#include "Assets.skeletal_mesh.gen.h"
#include "Assets.sound.gen.h"
#include "Assets.sound_wave.gen.h"
#include "Assets.texture.gen.h"
#include "Assets.texture_base.gen.h"
#include "Assets.has_icon.gen.h"
#include "VerseAssets.Assets.gen.h"
#include "AssetTypes.generated.h"

#define UE_API VERSEASSETS_API

class UMaterialInterface;
class UVerseMaterialInstanceDynamic;

UCLASS(MinimalAPI)
class UVerseAssetPtr : public UVerseAsset
{
	GENERATED_BODY()

public:
	UE_API UObject* Get(bool bLoadIfNotFound = true);

	template<class T = UObject>
	T* Get()
	{
		return Cast<T>(Get());
	}

	virtual bool IsSupportedForNetworking() const override { return true; }
	virtual bool CanBeInCluster() const override { return false; }
	virtual bool ShouldLoadOnServer() const { return true; }

	/**
	 * The path AssetForEditor names, as one combined name. It is built from FSoftObjectPath's package and asset names on each
	 * call rather than cached, so it takes their casing, which can differ from the authored string on builds that do not
	 * preserve name case. NAME_None when the path is unset.
	 */
	UE_DEPRECATED(6.0, "Use GetSoftObjectPath() instead.")
	UE_API FName GetAssetPath() const;

	/**
	 * Assigns AssetForEditor. Like any property set from code, the change is only kept by saves and copies under overridable
	 * serialization when the caller records it as an override (FOverridableManager), as the details customization does.
	 */
	void SetAssetPath(const FString& InAssetPath)
	{
		SetAssetPath(FSoftObjectPath(InAssetPath));
	}

	/**
	 * Whether the consumers of this asset resolve it again when its first path is received by replication (see GetOnAssetPathNameReplicated).
	 * That first path is then a supported flow and is not reported to the snapshot consumers.
	 */
	virtual bool AreConsumersRefreshedOnReplicatedPath() const { return false; }

	/**
	 * Assigns AssetForEditor from an object path. A NULL path resets it.
	 */
	UE_API void SetAssetPath(const FSoftObjectPath& InObjectPath);

	/** Assigns AssetForEditor from an asset already in memory. */
	UE_API void SetFromAsset(const UObject* InAsset);

	template<typename T>
	void SetFromAsset(TObjectPtr<T> InAsset)
	{
		SetFromAsset(static_cast<const UObject*>(InAsset.Get()));
	}

	/** Brings the cached asset in line with AssetForEditor, e.g. after a direct write of it. */
	UE_API void UpdateAssetForEditor();

	UE_API const TSoftObjectPtr<UObject>& GetSoftObjectPtr();
	
	const FSoftObjectPath& GetSoftObjectPath() const
	{
		return AssetForEditor.ToSoftObjectPath();
	}

#if WITH_EDITOR
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
	UE_API void SetFromAsset(const FAssetData& AssetData);

	// Whether the given asset may be referenced by this verse asset type; used by editor pickers, drag/drop, and paste filtering.
	UE_API virtual bool IsAssetDataSupported(const FAssetData& InAssetData) const;

	/**
	 * Sets the asset-type properties only knowable from the asset's registry data. Runs once on a fresh wrapper,
	 * before its asset path is set; init-once properties must not be assigned anywhere else.
	 */
	virtual void InitializeFromAssetData(const FAssetData& AssetData) {}
#endif

	/** For code that needs the property itself, e.g. the details customization's property handle. */
	static FName GetSoftObjectPathPropertyName()
	{
		return GET_MEMBER_NAME_CHECKED(UVerseAssetPtr, AssetForEditor);
	}

	UE_API virtual UClass* GetAssetStaticClass() const;

	UE_API virtual void Serialize(FArchive& Ar) override;
	UE_API virtual void PostInitProperties() override;
	UE_API virtual void PostLoad() override;
#if WITH_EDITOR
	UE_API virtual void PostEditImport() override;
	UE_API virtual void BeginDestroy() override;
#endif
	UE_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;

	UE_API virtual UObject* Load();
	UE_API virtual TSharedPtr<FStreamableHandle> AsyncLoad(FStreamableDelegate DelegateToCall = FStreamableDelegate());

	/**
	 * Broadcast on a replicated copy once its path is applied.
	 * A client can apply the reference to an asset before the asset's first path.
	 * A holder that keeps what it resolved from an asset without a path listens here and resolves it again.
	 */
	FSimpleMulticastDelegate& GetOnAssetPathNameReplicated() { return OnAssetPathNameReplicated; }

#if WITH_EDITOR
	/**
	 * Registers a callback invoked after an editor redirect: consolidation, package reload, or force delete.
	 * Verse.Assets.ClearAssetOnObjectForceDelete gates clearing the path on force delete and dropped-asset reload.
	 * Consumers that cache the resolved UObject re-read it here.
	 * Backed by a sparse editor-only side-table so UVerseAssetPtr pays zero per-instance storage when unbound.
	 */
	UE_API FDelegateHandle AddOnAssetRedirected(FSimpleMulticastDelegate::FDelegate&& Delegate);
	UE_API void RemoveOnAssetRedirected(FDelegateHandle Handle);
	UE_API void RemoveAllOnAssetRedirected(const void* UserObject);
#endif // WITH_EDITOR

	/**
	 * Whether a listener has a first path to wait for on GetOnAssetPathNameReplicated.
	 * That is an asset still without its path, in the client world of a listener that is not bound to it yet.
	 */
	UE_API bool CanBindToFirstReplicatedPath(TNotNull<const UObject*> Listener) const;

	/** Empty UFunction necessary for verse classes that want to use GroupedRepNotify */
	UFUNCTION()
	UE_API virtual void OnRep_GroupedVerseAssetProperty(const FGroupedRepNotifyInfo& Info);

	/**
	 * Same as OnRep_GroupedVerseAssetProperty. Material reflection names it instead for content uploaded at 44.00 or later, so the
	 * property's RepNotifyFunc marks colors that keep the material's alpha (see verse::MaterialReflection::ShouldPreserveColorAlpha).
	 */
	UFUNCTION()
	UE_API void OnRep_GroupedVerseAssetPropertyPreserveColorAlpha(const FGroupedRepNotifyInfo& Info);

	/**
	 * Consumers that resolve the asset once and keep that resolution (mesh_component snapshots its slot materials) register while they hold it.
	 * The asset path is expected to be final by then: the lazy assignments (verse::material::ResolveAssetPathFromMaterialPath, PostLoad)
	 * all run before the instance reaches a consumer, so a later change is reported rather than propagated.
	 * See AreConsumersRefreshedOnReplicatedPath for the first path received by replication.
	 * The tracking exists only to feed that validation.
	 * @see ReportPathChangeUnderSnapshotConsumers
	 */
#if WITH_VERSE_ASSET_PATH_CHECKS
	void RegisterSnapshotConsumer()
	{
		++NumSnapshotConsumers;
	}
	UE_API void UnregisterSnapshotConsumer();
#if WITH_DEV_AUTOMATION_TESTS
	/** Test only: reports a path change under snapshot consumers to Handler instead of raising an ensure, until reset with an empty one. */
	UE_API static void SetSnapshotReportHandlerForTests(TFunction<void(const UVerseAssetPtr& Asset, const FSoftObjectPath& PreviousPath, const FSoftObjectPath& NewPath, int32 NumConsumers)> Handler);
#endif // WITH_DEV_AUTOMATION_TESTS
#endif // WITH_VERSE_ASSET_PATH_CHECKS

protected:

	/** For subtypes: runs after AssetForEditor is assigned (setters, details panel edits, replication), even with an unchanged path. */
	virtual void PostSetAssetPath() {}

	/** For reads: syncs the cached asset with AssetForEditor, which may have been written directly since the last sync. */
	UE_API void UpdateSoftObjectPtr();

	/**
	 * Drops the cached asset (Object) when AssetForEditor no longer resolves to it. Returns whether the path changed: from
	 * PreviousPath, AssetForEditor's path before an assignment the caller made, or from the cached asset's own path, the only
	 * record of it without one. Snapshot consumers are not told when the values arrived wholesale (construction, load,
	 * duplication, copy, undo): the cache only catches up with them.
	 */
	UE_API bool SyncAssetPath(bool bReportToSnapshotConsumers = true, const FSoftObjectPath* PreviousPath = nullptr);

	/** Whether InObject is the asset AssetForEditor resolves to, so a cached Object for it is kept. */
	UE_API virtual bool ResolvesTo(const UObject* InObject) const;

	/** Moves AssetPathName_DEPRECATED into an unset AssetForEditor and clears it. */
	UE_API void FoldLegacyAssetPath();

	/** For constructors: the class default path, which instances replace with their archetype's AssetForEditor. */
	UE_API void InitializeDefaultAssetPath(const FString& InAssetPath);

	UFUNCTION()
	UE_API void OnRep_AssetForEditor(const TSoftObjectPtr<UObject>& PreviousAssetForEditor);

#if WITH_VERSE_ASSET_PATH_CHECKS
	// Called from both the local and the replicated assignment, and from a sync that finds a direct write; the caller supplies
	// both paths. A direct write is only found while an asset is cached, as that asset's path is the only record of the previous
	// one, so a direct write made while nothing is cached is not reported.
	UE_API void ReportPathChangeUnderSnapshotConsumers(const FSoftObjectPath& InPreviousAssetPath, const FSoftObjectPath& InNewAssetPath) const;
#endif // WITH_VERSE_ASSET_PATH_CHECKS

	/**
	 * The asset, and its only path: saved and replicated. Saves, copies and prefab instancing under overridable serialization carry
	 * only overridden properties, so a second copy of the path could not stay in step with it. Replication is push based, so writes
	 * go through SetAssetPath. A direct write reaches the cached asset at the next sync (Load, AsyncLoad, GetSoftObjectPtr). Hidden
	 * from the details panel.
	 */
	UPROPERTY(EditAnywhere, SaveGame, ReplicatedUsing = OnRep_AssetForEditor, Category = Asset, meta = (EditCondition = "false", EditConditionHides))
	TSoftObjectPtr<UObject> AssetForEditor;

#if WITH_EDITORONLY_DATA
	/** Saved next to AssetForEditor by older packages; Serialize and PostLoad fold it into AssetForEditor. */
	UPROPERTY(meta = (DeprecatedProperty, DeprecationMessage = "AssetForEditor is the only saved path"))
	FName AssetPathName_DEPRECATED;
#endif // WITH_EDITORONLY_DATA

	UPROPERTY(Transient)
	TObjectPtr<UObject> Object = nullptr;

	FSimpleMulticastDelegate OnAssetPathNameReplicated;

#if WITH_VERSE_ASSET_PATH_CHECKS
	int32 NumSnapshotConsumers = 0;
#endif // WITH_VERSE_ASSET_PATH_CHECKS
};

/**
 * The assets one client consumer listens to for their first replicated path (see UVerseAssetPtr::GetOnAssetPathNameReplicated).
 * The consumer rebinds with the assets it uses now, which also stops it listening to the ones it no longer uses.
 */
class FVerseAssetFirstPathBindings
{
public:
	/**
	 * Calls Bind for each asset of InAssets the listener can bind to (see UVerseAssetPtr::CanBindToFirstReplicatedPath).
	 * Removes the listener from every asset bound by an earlier call that InAssets does not hold.
	 */
	UE_API void Rebind(TNotNull<const UObject*> Listener, TConstArrayView<UVerseAssetPtr*> InAssets, TFunctionRef<void(UVerseAssetPtr& Asset)> Bind);

	/** Rebind for a consumer of a single asset, which can be null. */
	void Rebind(TNotNull<const UObject*> Listener, UVerseAssetPtr* InAsset, TFunctionRef<void(UVerseAssetPtr& Asset)> Bind)
	{
		Rebind(Listener, MakeArrayView(&InAsset, 1), Bind);
	}

	/** Removes the listener from every asset bound by an earlier Rebind. */
	void Reset(TNotNull<const UObject*> Listener)
	{
		Rebind(Listener, TConstArrayView<UVerseAssetPtr*>(), [](UVerseAssetPtr& /*Asset*/) {});
	}

private:
	TArray<TWeakObjectPtr<UVerseAssetPtr>> BoundAssets;
};

namespace verse {

class asset : public UVerseAssetPtr
{
	ASSET_DEF()

public:

	UE_API virtual void BeginDestroy() override;

	UE_API virtual UWorld* GetWorld() const override;

	// Can be used for dynamically created instances which need replication. Should not be used for assets already in the digest.
	UE_API void InitializeNetworkReplication();
	UE_API virtual void AddToGlobalReplicationList(UWorld* InWorld = nullptr);
	UE_API void RemoveFromGlobalReplicationList();

	/**
 	* This function allows us to set the asset path directly from the constructor of the Verse asset object class declaration.
 	* This is healthier for class declarations in asset digests and works with both the VVM and legacy BPVM
 	*/
	UE_API void SetPath(const verse::string& InPath);

	// Link the asset to a root object (actor/entity/etc.) so the asset is relevant only when the root object is relevant to a client.
    // Note: An asset can be linked to multiple entities at the same time and it is critical for every created link to also be removed explicitely.
	UE_API void CreateReplicationLink(const UObject* RootObject);

    // Remove a replication link now that it's no longer necessary. If it's the lask link the verse asset will remove itself from the replication system until a new link is created.
    UE_API void RemoveReplicationLink(const UObject* RootObject);

protected:
	/** Function used know if the asset is replicated autonomously or through the VerseAssetReplicator */
	UE_API virtual bool IsReplicatedAsRootObject() const;
	virtual void OnFirstReplicationLinkCreated() {}
	virtual void OnLastReplicationLinkRemoved() {}

	void OnPostWorldInitialized(UWorld* InWorld, const FWorldInitializationValues);
	void OnLevelAddedToWorld(ULevel* InLevel, UWorld* InWorld);

	// Verse API
	UE_API TOptional<verse::subtype<verse::asset>> GetAssetType();

	/** Whether the asset has root object replication links (server only). */
	UE_API bool HasRootReplicationLinks() const;
};

/** 
 * Client assets are assets that only need to be loaded on the clients 
 * On a dedicated server the TSoftObjectPtr reference will not be manually loaded on-demand
 */
class client_asset : public asset
{
	CLIENT_ASSET_DEF()

public:
	virtual bool ShouldLoadOnServer() const override { return false; }

protected:

	UE_API virtual UObject* Load() override;
	UE_API virtual TSharedPtr<FStreamableHandle> AsyncLoad(FStreamableDelegate DelegateToCall = FStreamableDelegate()) override;
};

class camera_rig_asset : public asset
{
	CAMERA_RIG_ASSET_DEF()

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class input_action : public asset
{
	INPUT_ACTION_DEF()

public:
	UE_API virtual UClass* GetAssetStaticClass() const override;

	/**
	 * Class-block entry: assigns Path as the asset path when it is set. An empty Path (the base class default; the
	 * editor picker never sets it) leaves AssetForEditor alone, so a wrapper instanced from an archetype keeps the
	 * archetype's asset.
	 */
	UE_API void OnInputActionConstructed();
	UE_API bool IsInGlobalReplicationList() const;
	

private:
	TVal<verse::string> Path;
};

class input_mapping : public asset
{
	INPUT_MAPPING_DEF()

private:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class material : public asset, public material_like, public IMaterial
{
	MATERIAL_DEF()

public:
	TVal<string> MaterialPath;

	UE_API material();

	UE_API virtual UClass* GetAssetStaticClass() const override;
	virtual bool AreConsumersRefreshedOnReplicatedPath() const override { return true; }
	UE_API virtual void PostLoad() override;
	/**
	 * Load (when called on the game thread) and AsyncLoad's completion delegate also call InitializeMID once the source
	 * asset is loaded, so GetRenderProxy() returns the initialized MID's proxy. InitializeMID only acts when
	 * FApp::CanEverRender() or Verse.Material.InitMIDOnServer is true.
	 */
	UE_API virtual UObject* Load() override;
	UE_API virtual TSharedPtr<FStreamableHandle> AsyncLoad(FStreamableDelegate DelegateToCall = FStreamableDelegate()) override;
	UE_API virtual void PostDuplicate(bool bDuplicateForPIE) override;
	UE_API virtual void BeginDestroy() override;
	UE_API virtual void GetResourceSizeEx(FResourceSizeEx& CumulativeResourceSize) override;
	UE_API virtual bool IsNameStableForNetworking() const override;
	UE_API virtual void GetLifetimeReplicatedProps(TArray<FLifetimeProperty>& OutLifetimeProps) const override;
	UE_API virtual void PostNetReceive() override;
	UE_API static void AddReferencedObjects(UObject* InThis, FReferenceCollector& Collector);
	UE_API virtual void AddToGlobalReplicationList(UWorld* InWorld = nullptr) override;

	UE_API virtual void RegisterReplicationFragments(UE::Net::FFragmentRegistrationContext& Context, UE::Net::EFragmentRegistrationFlags RegistrationFlags) override;

	UE_API  void SetFloatProperty(verse::string const& PropertyName, double NewFloat);
	UE_API  void SetColorProperty(verse::string const& PropertyName, color const& NewColor);
	/** Keeps the parameter's current alpha; the setter of getter/setter reflected colors for content uploaded at 44.00 or later. */
	UE_API  void SetColorPropertyPreservingAlpha(verse::string const& PropertyName, color const& NewColor);
	UE_API  void SetTextureProperty(verse::string const& PropertyName, TNonNullPtr<verse::texture> NewTexture);

	UE_API virtual void OnPropertyChangedFromVerse(verse::string const& PropertyName);

	UE_API virtual void OnRep_GroupedVerseAssetProperty(const FGroupedRepNotifyInfo& Info) override;

#if WITH_EDITOR
	UE_API virtual void PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent) override;
#endif

	/**
	 * Creates and initializes a MID if the material has none, so parameter writes have something to land
	 * on: the constructor only creates one for classes with reflected parameters. Meant for materials
	 * built in C++, right after their asset path is set. Do not call it on a material that is already
	 * rendered or replicated: consumers keep the render proxy they cached, and a material with a MID is
	 * not name-stable for networking. Editor preview worlds call it on the archetype materials they render.
	 */
	UE_API void ConditionalCreateMID();

	UE_API UMaterialInterface* GetMaterialInterface();
	UE_API void InitializeMID();

	//~ Begin IMaterial Interface. These queries never load the source asset or mutate: loading and MID
	//~ initialization belong to the lifecycle paths (PostSetAssetPath / Load / AsyncLoad / InitializeMID).
	virtual UObject* GetUObject() override { return this; }
	virtual const UObject* GetUObject() const override { return this; }
	UE_API virtual UMaterialInterface* GetSourceAsset() override;
	UE_API virtual const UMaterialInterface* GetSourceAsset() const override;
	UE_API virtual FMaterialRenderProxy* GetRenderProxy() const override;
	UE_API virtual TSharedPtr<const FMaterialCachedTexturesSamplingInfo> GetCachedTexturesSamplingInfo() const override;
	UE_API virtual void GetUsedTextures(TArray<UTexture*>& OutTextures, TOptional<EMaterialQualityLevel::Type> InSpecificQualityLevel = TOptional<EMaterialQualityLevel::Type>(), TOptional<EShaderPlatform> InSpecificShaderPlatform = TOptional<EShaderPlatform>()) const override;
	UE_API virtual float GetTextureDensity(FName TextureName, const FMeshUVChannelInfo& UVChannelData) const override;
	UE_API virtual bool GetScalarParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, float& OutValue, bool bOveriddenOnly = false) const override;
	UE_API virtual bool GetVectorParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, FLinearColor& OutValue, bool bOveriddenOnly = false) const override;
	UE_API virtual bool GetTextureParameterValue(const FHashedMaterialParameterInfo& ParameterInfo, UTexture*& OutValue, bool bOveriddenOnly = false) const override;
	/** True when the material has an internal MID, the only place the Set*ParameterValue writes below land. */
	virtual bool IsWritable() const override { return MID != nullptr; }
	/** A writable material overriding a mesh component slot replicates to the component's owner, as its MID did. */
	UE_API virtual void OnAssignedAsOverride(const UObject* Owner) override;
	UE_API virtual void OnRemovedAsOverride(const UObject* Owner) override;
	//~ End IMaterial Interface

	/**
	 * Parameter writes, named like UMaterialInstanceDynamic's so writer code reads the same for either runtime
	 * material. They land on the internal MID, deliberately not on the reflected Verse fields: C++ callers
	 * locally override what Verse last wrote, and a later Verse write of the same parameter replaces the
	 * override. A material without a MID ignores them (see ConditionalCreateMID). Writes before the asset path
	 * is set land on an uninitialized MID; initializing it then sets every parameter with a Verse field to
	 * the Verse value.
	 */
	UE_API virtual void SetScalarParameterValue(FName ParameterName, float Value) override;
	UE_API virtual void SetVectorParameterValue(FName ParameterName, FLinearColor Value) override;
	UE_API virtual void SetDoubleVectorParameterValue(FName ParameterName, FVector4 Value) override;
	UE_API virtual void SetTextureParameterValue(FName ParameterName, UTexture* Value) override;

	/** Copies the other material's parameter overrides onto this one, like UMaterialInstanceDynamic::CopyInterpParameters. */
	UE_API void CopyInterpParameters(const material* Source);

	/** Clears this material's parameter overrides, like UMaterialInstanceDynamic::ClearParameterValues. */
	UE_API void ClearParameterValues();

	/** Materials are replicated autnomously when Verse.Assets.RootObjectReplication is true */
	UE_API static bool IsRootObjectReplicationEnabled();
	
	/** Material assets don't need to load on the server */
	virtual bool ShouldLoadOnServer() const override { return false; }

protected:
	UE_API virtual void PostSetAssetPath() override;
	UE_API virtual bool IsReplicatedAsRootObject() const override;
	UE_API virtual void OnFirstReplicationLinkCreated() override;
	UE_API virtual void OnLastReplicationLinkRemoved() override;

private:
	void ResolveAssetPathFromMaterialPath();

	void SetColorPropertyInternal(verse::string const& PropertyName, color const& NewColor, bool bPreserveAlpha);

	void OnPropertyChanged(const FProperty* Property);

	void OnMIDAssigned(const UVerseMaterialInstanceDynamic* MaterialInstance, const UObject* Owner);
	void OnMIDRemoved(const UVerseMaterialInstanceDynamic* MaterialInstance, const UObject* Owner);

	// When a CPF_Net property on this material references a verse::texture whose outer is a different
	// verse::material, that outer material needs to be replicated alongside this one. We track each
	// such link here keyed by property name so we can balance Create/Remove calls on the outer material
	// when properties change or this material is destroyed.
	void CreateNestedMaterialLinks();
	void RemoveNestedMaterialLinks();
	void RefreshNestedMaterialLink(const FProperty* Property);

	TMap<FName, TWeakObjectPtr<material>> NestedMaterialLinks;

	// The UMaterialInterface backing the IMaterial queries: the internal MID when the material has one,
	// else the source asset if resolved. Never loads or mutates.
	UMaterialInterface* GetBackingMaterial() const;

	// The MID a parameter write goes to, initialized when the asset allows. Null when the material has
	// none, and when this process never renders and server-side parameter pushes are disabled, matching
	// how writes have always been gated.
	UVerseMaterialInstanceDynamic* GetWritableMID();

	TObjectPtr<UVerseMaterialInstanceDynamic> MID;

#if WITH_EDITOR
	static FDelegateHandle ObjectsReInstantiatedHandle;
	static void HandleObjectsReInstantiated(const TMap<UObject*, UObject*>& OldToNewInstanceMap);
#endif // WITH_EDITOR
};

class particle_system : public client_asset
{
	PARTICLE_SYSTEM_DEF()

public:
	particle_system();

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class mesh : public asset
{
	MESH_DEF()

public:

	UE_API mesh();

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class skeletal_mesh : public mesh
{
	SKELETAL_MESH_DEF()

public:

	UE_API skeletal_mesh();

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class landscape_mesh : public mesh
{
	LANDSCAPE_MESH_DEF()

public:

	UE_API landscape_mesh();

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class sound : public client_asset
{
	SOUND_DEF()

public:

	UE_API sound();

	UE_API virtual UClass* GetAssetStaticClass() const override;

#if WITH_EDITOR
	UE_API virtual bool IsAssetDataSupported(const FAssetData& InAssetData) const override;
#endif
};

class sound_wave : public client_asset
{
	SOUND_WAVE_DEF()

public:

	UE_API sound_wave();

	UE_API virtual UClass* GetAssetStaticClass() const override;

#if WITH_EDITOR
	UE_API virtual bool IsAssetDataSupported(const FAssetData& InAssetData) const override;
#endif
};

class metasound : public client_asset
{
	METASOUND_DEF()

public:

	UE_API metasound();

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class font_family : public client_asset
{
	FONT_FAMILY_DEF()

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class level : public asset
{
	LEVEL_DEF();

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class texture_base : public asset
{
	TEXTURE_BASE_DEF()

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class texture : public texture_base, public material_like, public image_dimensions
{
	TEXTURE_DEF()

public:

	texture()
		: material_like(this)
		, image_dimensions(this)
	{}

	UE_API virtual UClass* GetAssetStaticClass() const override;

#if WITH_EDITOR
	UE_API virtual void InitializeFromAssetData(const FAssetData& AssetData) override;
#endif

	TVal<double> Width;
	TVal<double> Height;
};

class animation_sequence : public asset
{
	ANIMATION_SEQUENCE_BODY()

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class network_physics_settings_data : public asset
{
	NETWORK_PHYSICS_SETTINGS_DATA_BODY()

public:

	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class control_rig : public asset
{
	CONTROL_RIG_DEF()

public:
	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class control_rig_blueprint : public asset
{
	CONTROL_RIG_BLUEPRINT_DEF()

public:
	UE_API virtual UClass* GetAssetStaticClass() const override;
};

class uaf_system : public asset
{
	UAF_SYSTEM_DEF()

public:
	UE_API virtual UClass* GetAssetStaticClass() const override;
};

// Base of every variable-carrying (non-System) UAF asset (AnimGraph, AnimTree, ...)
class uaf_shared_variables : public asset
{
	UAF_SHARED_VARIABLES_DEF()

public:
	UE_API virtual UClass* GetAssetStaticClass() const override;
};

namespace Assets
{

enum class EReferencedAssetsFlags : uint8
{
	None = 0,

	SkipClientOnly	= 0x1 << 0,
	SkipLoaded		= 0x1 << 1,
};
ENUM_CLASS_FLAGS(EReferencedAssetsFlags)

/**
 * Create an asset reference to the given internal asset path
 */
UE_API TNonNullPtr<verse::asset> MakeAsset(verse::subtype<verse::asset> AssetType, verse::string const& AssetPath);

/**
 * Create a texture asset reference with dimensions.
 * Width and Height are expected to be in centimetres.
 */
UE_API TNonNullPtr<verse::texture> MakeTextureAsset(verse::string const& AssetPath, double Width, double Height);

/**
 * Collects the referenced assets from the specified object, including all references from subobjects.
 * @param InRootObject: The object to find the verse assets for.
 * @param OutReferencedAssets: An array in which to append all found assets.
 * @param Flags: The flags that determine what assets to consider, @see EReferencedAssetsFlags.
 */
UE_API void CollectReferencedAssets(TNonNullPtr<const UObject> InRootObject, TArray<TObjectPtr<UVerseAssetPtr>>& OutReferencedAssets, EReferencedAssetsFlags Flags = EReferencedAssetsFlags::None);

/**
 * Delegate that is used by PreloadAssets to notify that the assets have been preloaded.
 * @param EAsyncLoadingResult::Type Result of the preload request.
 */
DECLARE_DELEGATE_OneParam(FPreloadAssetsAsyncDelegate, EAsyncLoadingResult::Type /*Result*/);

/**
 * Loads all the passed in assets, calling OnAssetsLoadedCallback once the last asset is loaded or an error occurred.
 * If the assets are already loaded the callback will still be triggered in the next frame.
 * @param AssetsToPreload The assets to trigger preloading on.
 * @param OnAssetsLoadedCallback The callback to trigger once all assets are loaded.
 *
 * @return False if the preloading request could not be created or no preloadable assets were passed to the function.
 */
UE_API bool PreloadAssets(const TArray<TObjectPtr<UVerseAssetPtr>>& AssetsToPreload, const FPreloadAssetsAsyncDelegate& OnAssetsLoadedCallback);
} // namespace Assets
} // namespace verse

#undef UE_API
