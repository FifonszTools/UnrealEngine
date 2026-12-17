// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/Blueprint.h"
#include "Engine/BlueprintGeneratedClass.h"
#include "Misc/Optional.h"
#include "VerseVM/VVMVerseAccessSpecifier.h"
#include "Templates/SharedPointer.h"

#include "EntityPrefab.generated.h"

struct FAssetData;
#if WITH_EDITOR
class ITransactionObjectAnnotation;
#endif

namespace EntityPrefabMetaData
{
	ENTITY_API extern const FLazyName Name_EntityPrefabMetaDataAssetRegistryTag;
	ENTITY_API extern const FLazyName Name_SimulationPrefabAssetRegistryTag;
}

/** Metadata about entity prefab returned in serialized form by GetAssetRegistryTags */
USTRUCT(MinimalAPI)
struct FEntityPrefabMetaData
{
	GENERATED_BODY()

	UPROPERTY()
	bool bIsConcrete = false;

	/**
	 * Mirrored from UEntityPrefab::ReadAccess / ::ConstructAccess so the verse asset reflection
	 * pipeline can emit access decorators without synchronously loading the prefab asset.
	 * Older assets that predate these fields deserialize to default (Unspecified).
	 */
	UPROPERTY()
	FVerseAccessSpecifier ReadAccess;

	UPROPERTY()
	FVerseAccessSpecifier ConstructAccess;

	/** Parses the EntityPrefabMetaData asset registry tag. Returns false when the tag is absent or unreadable. */
	ENTITY_API static bool TryReadFromAssetData(const FAssetData& AssetData, FEntityPrefabMetaData& OutMetaData);
};

/**
 * A prefab is essentially a specialized Blueprint class for verse::entity
 */
UCLASS(MinimalAPI, BlueprintType)
class  UEntityPrefab : public UBlueprint
{
	GENERATED_BODY()

	UPROPERTY()
	FVerseAccessSpecifier ReadAccess;

	UPROPERTY()
	FVerseAccessSpecifier ConstructAccess;

	/**
	 * Whether the generated class was <concrete> at the last save. The asset registry tag mirrors this instead of the
	 * live class so a loaded prefab reports what its package header says. Unset until the first save.
	 * NonTransactional: a save does not Modify(), so undo would otherwise roll it back behind the header on disk.
	 */
	UPROPERTY(NonTransactional)
	TOptional<bool> bIsConcreteAtLastSave;

public:
	const FVerseAccessSpecifier& GetReadAccess() const { return ReadAccess; }
	const FVerseAccessSpecifier& GetConstructAccess() const { return ConstructAccess; }
	void SetReadAccess(FVerseAccessSpecifier InAccess) { ReadAccess = MoveTemp(InAccess); }
	void SetConstructAccess(FVerseAccessSpecifier InAccess) { ConstructAccess = MoveTemp(InAccess); }

	/**
	 * Maps a prefab's read access to the UAssetManager::GetPublicCookRootAssetTagName asset registry tag.
	 * Returns true for public, false for internal/protected/private, and unset otherwise.
	 */
	ENTITY_API static TOptional<bool> IsPublicCookRoot(const FVerseAccessSpecifier& InReadAccess);

#if WITH_EDITOR

private:
	// UBlueprint interface
	virtual bool SupportedByDefaultBlueprintFactory() const override
	{
		// The generic blueprint factory does not work for this blueprint
		return false;
	}
	// End of UBlueprint interface

	ENTITY_API virtual void GetAssetRegistryTags(FAssetRegistryTagsContext Context) const override;

public:
	/** The concreteness captured at the last save, or the generated class's current concreteness for a prefab that has never been saved. */
	ENTITY_API bool IsConcrete() const;

	/** Whether the asset is the one its package is named after. A package holding more than one prefab only legitimately owns that one. */
	ENTITY_API static bool IsPackageMainAsset(FName AssetName, FName PackageName);

	/**
	 * Objects saved in this prefab's package that belong to another prefab: other entity prefabs, and generated classes
	 * whose prefab is another one or is gone.
	 */
	ENTITY_API TArray<UObject*> FindStrayPackageObjects() const;

	/**
	 * Entity prefabs and generated classes already in the package of that name, loaded or recorded on disk, that are neither
	 * the prefab named AssetName nor InPrefab. A prefab created or renamed into such a package under that name would share
	 * its file with them. Returns their names.
	 */
	ENTITY_API static TArray<FString> FindOtherPrefabObjectsInPackage(FName PackageName, FName AssetName, const UBlueprint* InPrefab = nullptr);

	/**
	 * Moves the stray objects, and the default objects of stray classes, out of this prefab's package into the transient package
	 * so a save no longer writes them. Returns how many were moved. A package holding them is invalid content, so nothing puts
	 * them back if the save then fails: they stay in the transient package for the session and the file keeps them until a save
	 * goes through.
	 */
	ENTITY_API int32 RemoveStrayPackageObjects();

	// Add extra required flags for prefabs
	ENTITY_API virtual EBlueprintCompileOptions GetDefaultCompileOptions() const override;
	ENTITY_API virtual void PostLoad() override;
	ENTITY_API virtual void OnCookEvent(UE::Cook::ECookEvent CookEvent, UE::Cook::FCookEventContext& CookContext) override;
	ENTITY_API virtual void PreSaveRoot(FObjectPreSaveRootContext ObjectSaveContext) override;
	ENTITY_API virtual void PostSaveRoot(FObjectPostSaveRootContext ObjectSaveContext) override;

	ENTITY_API virtual void GeneratedClassPreSaveRoot(FObjectPreSaveRootContext ObjectSaveContext) override;
	ENTITY_API virtual void GeneratedClassPostSaveRoot(FObjectPostSaveRootContext ObjectSaveContext) override;

	//~ UObject undo/redo wiring for TEDS-backed verse access state.
	// FactoryTransactionAnnotation captures the current TEDS access state (two access enums,
	// two grant lists, and the FVersePathAccessAuthoredTag) into an annotation that rides on
	// the transaction record. PostEditUndo then replays the annotation back into TEDS. This
	// is necessary because the access state lives in TEDS rows and relations rather than on
	// UEntityPrefab UPROPERTYs, so the standard transaction serializer cannot see it.
	// After restoring TEDS state, the prefab editor toolkit's PostUndo / PostRedo overrides
	// rebuild the grants list widgets to reflect the restored relations.
	ENTITY_API virtual TSharedPtr<ITransactionObjectAnnotation> FactoryTransactionAnnotation(const ETransactionAnnotationCreationMode InCreationMode) const override;
	ENTITY_API virtual void PostEditUndo(TSharedPtr<ITransactionObjectAnnotation> TransactionAnnotation) override;

private:

	FAssetRegistryTag GetPrefabMetaDataTag() const;

	/** The value bIsConcreteAtLastSave had before the save in progress, put back if that save fails. */
	TOptional<bool> IsConcreteBeforeSave;

	/** External child entity packages captured in GeneratedClassPreSaveRoot() before DetachExternalPackage() runs during a cook save. */
	TArray<FName> CookExternalEntityPackages;
#endif // WITH_EDITOR

};