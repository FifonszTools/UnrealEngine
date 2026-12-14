// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once 

#include "Engine/DataAsset.h"
#include "MassEntityTemplate.h"
#include "MassEntityConfigAsset.generated.h"

class UMassEntityConfigAsset;
class UMassEntityTraitBase;
struct FMassEntityTemplateBuildContext;

#if WITH_EDITOR
/**
 * A resolved combined trait exposed for in-editor modification, paired with the config asset that
 * owns the winning instance. Use OwningConfigAsset to Modify()/save the right package after editing
 * Trait. OwningConfigAsset is null when the owning config is embedded on a non-asset object
 * (e.g. a spawner actor) rather than stored in a UMassEntityConfigAsset.
 *
 * Do not hold on to these pointers: they are valid only for immediate, synchronous use. We make no
 * guarantee about their lifespan - the referenced objects may be garbage collected or removed from
 * the config at any later point. Re-fetch via GetCombinedEditableTraits when you need them again.
 */
struct FMassEditableTraitInstance
{
	UMassEntityTraitBase* Trait = nullptr;
	UMassEntityConfigAsset* OwningConfigAsset = nullptr;
};
#endif // WITH_EDITOR

/**
 * Describes a Mass agent to spawn. The struct can be embedded to allow last minute changes to the agent (i.e. for debugging).
 * The agent config describes a unique list of features which are used to create an entity template.
 * Derived configs can override parent features.
 */
USTRUCT()
struct FMassEntityConfig
{
	friend class UMassTemplateRegistry;

	GENERATED_BODY()

	MASSSPAWNER_API FMassEntityConfig();
	MASSSPAWNER_API FMassEntityConfig(UObject& InOwner);

	/** Create entity template based on the features included in this config.
	 *  @param World in which we are creating the template.
	 */
	MASSSPAWNER_API const FMassEntityTemplate& GetOrCreateEntityTemplate(const UWorld& World) const;

	MASSSPAWNER_API void DestroyEntityTemplate(const UWorld& World) const;

	/** 
	 * Fetches the EntityTemplate for given World, fails a check if one cannot be found.
	 */
	MASSSPAWNER_API const FMassEntityTemplate& GetEntityTemplateChecked(const UWorld& World) const;

	/** @return Parent config */
	const UMassEntityConfigAsset* GetParent() const { return Parent; }

	void SetParentAsset(const UMassEntityConfigAsset& InParent) { Parent = &InParent; }

	/** Removes the parent config, so no traits are inherited */
	void ClearParent() { Parent = nullptr; }

	/** @return View to the array of features defined on this config */
	TConstArrayView<UMassEntityTraitBase*> GetTraits() const { return Traits; }

	/** Looks for a trait of the indicated type, accepting all child classes as well, unless bExactMatch == true */
	const UMassEntityTraitBase* FindTrait(TSubclassOf<UMassEntityTraitBase> TraitClass, const bool bExactMatch = false) const
	{
		return FindTraitInternal(TraitClass, bExactMatch);
	}

	/** Adds Trait to the collection of traits hosted by this FMassEntityConfig instance */
	MASSSPAWNER_API void AddTrait(UMassEntityTraitBase& Trait);

	/** Validates if the entity template is well built */
	MASSSPAWNER_API bool ValidateEntityTemplate(const UWorld& World);

	/**
	 * Validates if the entity template is well built, building it once per validation target UMassGameplaySettings selects,
	 * or once unfiltered when none is selected.
	 * @param World The world the template is built for.
	 * @param OnTargetBuildStarting Called right before each target's build with that target's flags,
	 * or with EProcessorExecutionFlags::None before the unfiltered build.
	 * @return Whether every build succeeded.
	 */
	MASSSPAWNER_API bool ValidateEntityTemplate(const UWorld& World, TFunctionRef<void(EProcessorExecutionFlags TargetFlags)> OnTargetBuildStarting);

	void SetOwner(UObject& InOwner) { ConfigOwner = &InOwner; }

	bool IsEmpty() const { return Parent == nullptr && Traits.Num() == 0; }

	const FGuid& GetGuid() const { return ConfigGuid; }
	
#if WITH_EDITOR
	/** Needs to be called when the given config is being duplicated - ensured the ConfigGuid remains unique */
	MASSSPAWNER_API void PostDuplicate(bool bDuplicateForPIE);
	MASSSPAWNER_API void ForceRegenerateGUID();

	MASSSPAWNER_API UMassEntityTraitBase* FindMutableTrait(TSubclassOf<UMassEntityTraitBase> TraitClass, const bool bExactMatch = false);

	/** Combined traits resolved across the parent chain, each paired with its owning asset, for editor tooling that modifies trait properties. */
	MASSSPAWNER_API TArray<FMassEditableTraitInstance> GetCombinedEditableTraits() const;

	/**
	 * Finds this config's own trait of the exact given class.
	 * Inherited traits do not count.
	 * @return the trait's index in GetTraits(), INDEX_NONE if the config owns none
	 */
	MASSSPAWNER_API int32 FindOwnTraitIndex(TSubclassOf<UMassEntityTraitBase> TraitClass) const;

	/** Removes this config's own trait of the exact given class. Returns true if one was removed. Inherited traits are not affected. */
	MASSSPAWNER_API bool RemoveTrait(TSubclassOf<UMassEntityTraitBase> TraitClass);
#endif // WITH_EDITOR
	
protected:
	/**
	 * Combines traits based on the config hierarchy and returns list of unique traits
	 * @param BuildContext if provided, will be used to store additional information for reporting back to the user
	 */
	MASSSPAWNER_API void GetCombinedTraits(TArray<UMassEntityTraitBase*>& OutTraits, FMassEntityTemplateBuildContext* BuildContext = nullptr) const;

	/** Looks for a trait of the indicated type, accepting all child classes as well, unless bExactMatch == true.
	 *  Walks the parent chain iteratively and detects cycles - logs an error and returns nullptr if a parent is reached twice. */
	MASSSPAWNER_API UMassEntityTraitBase* FindTraitInternal(TSubclassOf<UMassEntityTraitBase> TraitClass, const bool bExactMatch = false) const;

	/** Reference to parent config asset */
	UPROPERTY(Category = "Derived Traits", EditAnywhere)
	TObjectPtr<const UMassEntityConfigAsset> Parent = nullptr;

	/** Array of unique traits of this config */
	UPROPERTY(Category = "Traits", EditAnywhere, Instanced)
	TArray<TObjectPtr<UMassEntityTraitBase>> Traits;

	UPROPERTY(transient)
	TObjectPtr<UObject> ConfigOwner = nullptr;

private:
	UPROPERTY(VisibleAnywhere, Category="Mass", meta = (IgnoreForMemberInitializationTest))
	FGuid ConfigGuid;

private:
	/** GetCombinedTraits with this config's overridden traits returned rather than registered on a build context. */
	void GetCombinedTraitsAndOverrides(TArray<UMassEntityTraitBase*>& OutTraits, TArray<UMassEntityTraitBase*>& OutOverriddenTraits) const;
	MASSSPAWNER_API void GetCombinedTraitsInternal(TArray<UMassEntityTraitBase*>& OutTraits, TArray<const UObject*>& Visited
		, TArray<UMassEntityTraitBase*>* OutOverriddenTraits) const;
	MASSSPAWNER_API const FMassEntityTemplate* GetEntityTemplateInternal(const UWorld& World, FMassEntityTemplateID& TemplateIDOut) const;
};

/**
 * Agent Config asset allows to create shared configs that can be used as base for derived configs.
 * The asset can be used as is i.e. on a spawner, or you can use FMassEntityConfig to allow last minute changes at use site.
 */
UCLASS(MinimalAPI, BlueprintType)
class UMassEntityConfigAsset : public UDataAsset
{
	GENERATED_BODY()

public:
	UMassEntityConfigAsset()
		: Config(*this)
	{}

	/** @return Agent config stored in this asset */
	const FMassEntityConfig& GetConfig() const { return Config; }

	/** @return Mutable agent config stored in this asset */
	FMassEntityConfig& GetMutableConfig() { return Config; }

	const FMassEntityTemplate& GetOrCreateEntityTemplate(const UWorld& World) const
	{
		return Config.GetOrCreateEntityTemplate(World);
	}

	void DestroyEntityTemplate(const UWorld& World) const
	{
		Config.DestroyEntityTemplate(World);
	}

	/** Looks for a trait of the indicated type, accepting all child classes as well, unless bExactMatch == true */
	const UMassEntityTraitBase* FindTrait(TSubclassOf<UMassEntityTraitBase> TraitClass, const bool bExactMatch = false) const
	{
		return Config.FindTrait(TraitClass, bExactMatch);
	}

#if WITH_EDITOR
	/** Called upon asset's dupllication. Ensured the underlying config's ConfigGuid remains unique */
	MASSSPAWNER_API virtual void PostDuplicate(bool bDuplicateForPIE) override;

	UFUNCTION(CallInEditor, Category = "Entity Config")
	MASSSPAWNER_API void ValidateEntityConfig();

	/**
	 * Returns a mutable instance of given trait class. If an instance of the given class can be found in
	 * the hosted FMassEntityConfig then that instance is returned. Otherwise one will be created, added to
	 * the FMassEntityConfig and returned.
	 */
	MASSSPAWNER_API UMassEntityTraitBase* AddTrait(TSubclassOf<UMassEntityTraitBase> TraitClass);

	/**
	 * Removes the config's own trait of the given exact class. Returns true if a trait was removed, false
	 * if none was present. Inherited (parent-config) traits are not affected.
	 * A removal is wrapped in an undo transaction.
	 * When the config owns no such trait the asset is left untouched: no transaction, and the package is not dirtied.
	 */
	MASSSPAWNER_API bool RemoveTrait(TSubclassOf<UMassEntityTraitBase> TraitClass);
#endif // WITH_EDITOR

protected:
	/** The config described in this asset. */
	UPROPERTY(Category = "Entity Config", EditAnywhere)
	FMassEntityConfig Config;
};
