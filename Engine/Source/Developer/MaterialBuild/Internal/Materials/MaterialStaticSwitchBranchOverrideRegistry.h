// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPtr.h"

#include "MaterialStaticSwitchBranchOverrideRegistry.generated.h"

#define UE_API MATERIALBUILD_API

class UMaterial;

/** Override for how MIR translates a static bool parameter. */
UENUM()
enum class EMaterialStaticSwitchBranchOverride : uint8
{
	Inherit,
	ForceDynamic,
};

/**
 * Overrides whether a static switch parameter is static or dynamic for one base material on one shader platform. An
 * entry is identified by parameter name and shader platform name, and applies to every static switch expression with
 * that parameter name in the material, its functions and its layers.
 */
USTRUCT()
struct FMaterialStaticSwitchBranchOverride
{
	GENERATED_BODY()

	/** Returns true if this entry applies to a static switch parameter on a shader platform name. */
	bool AppliesTo(FName InParameterName, FName InShaderPlatform) const
	{
		return ParameterName == InParameterName && (ShaderPlatform.IsNone() || ShaderPlatform == InShaderPlatform);
	}

	/** Shader platform name the override applies to, e.g. PCD3D_SM6. None applies to every shader platform. */
	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	FName ShaderPlatform;

	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	FName ParameterName;

	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	EMaterialStaticSwitchBranchOverride Override = EMaterialStaticSwitchBranchOverride::Inherit;
};

/** Static switch branch overrides for one base material. */
USTRUCT()
struct FMaterialStaticSwitchBranchOverrideSet
{
	GENERATED_BODY()

	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	TSoftObjectPtr<UMaterial> Material;

	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	TArray<FMaterialStaticSwitchBranchOverride> Overrides;
};

/**
 * Static switch branch overrides for every base material in a project, kept in one asset separate from the materials.
 * The registry is the asset named by [MaterialStaticSwitchBranchOverrides] RegistryPath in the engine config. Editor only: cooked shader maps already reflect the overrides.
 * Older saved registries name /Script/Engine paths for these types; BaseCoreRedirects.ini maps them here.
 */
UCLASS(MinimalAPI, HideDropdown, NotBlueprintable)
class UMaterialStaticSwitchBranchOverrideRegistry : public UObject
{
	GENERATED_BODY()

public:
	//~ Begin UObject Interface
	virtual bool IsEditorOnly() const override
	{
		return true;
	}
#if WITH_EDITORONLY_DATA
	virtual void Serialize(FArchive& Ar) override;
#endif // WITH_EDITORONLY_DATA
	//~ End UObject Interface

#if WITH_EDITOR
	/**
	 * Returns the configured registry, or null when none is configured or the asset does not exist. The game thread
	 * resolves the configured path on first use; other threads only see a registry the game thread already resolved.
	 */
	static UE_API UMaterialStaticSwitchBranchOverrideRegistry* Get();

	/**
	 * Returns the configured registry, creating it in memory at the configured path when no asset exists there.
	 * The caller saves a created package. Returns null when no valid path is configured. Game thread only.
	 */
	static UE_API UMaterialStaticSwitchBranchOverrideRegistry* GetOrCreate();

	/**
	 * Resolves the configured path again and switches to the registry it names, including one that appeared at an unchanged
	 * path after a failed load. Loaded materials pick up the change the next time they cache shaders. Runs automatically
	 * when a config layer change reloads the registry's config section; call it after setting the path any other way.
	 * Game thread only.
	 */
	static UE_API void RefreshFromConfig();

	/**
	 * Returns true while a registry is loaded or any material has transient overrides. When it returns false no material
	 * has overrides, so callers can skip work that only overrides need. Safe on any thread.
	 */
	static UE_API bool MayHaveOverrides();

	/**
	 * Calls Reader with the overrides that apply to a base material: its transient overrides when it has any, otherwise
	 * the entries stored in the configured registry, otherwise an empty view. Reader runs under the registry's read lock
	 * and must not call back into the registry. Safe on any thread.
	 */
	static UE_API void ReadOverrides(const UMaterial& Material, TFunctionRef<void(TConstArrayView<FMaterialStaticSwitchBranchOverride>)> Reader);

	/**
	 * Returns the override that applies to a static switch parameter name on a shader platform name, including entries
	 * for every shader platform, or Inherit when none does. Safe on any thread.
	 */
	static UE_API EMaterialStaticSwitchBranchOverride GetOverride(const UMaterial& Material, FName ParameterName, FName ShaderPlatform);

	/**
	 * Sets in-memory overrides for a material, e.g. for transient duplicates and tests. They take precedence over stored
	 * entries until cleared; an empty array clears them. Callers recompile the material when needed and clear the
	 * overrides before the material is destroyed. Game thread only.
	 */
	static UE_API void SetTransientOverrides(const UMaterial& Material, TArray<FMaterialStaticSwitchBranchOverride> Overrides);
	static UE_API void ClearTransientOverrides(const UMaterial& Material);

	/**
	 * Sets or clears the entry for a static switch parameter name on a shader platform name; Inherit removes it.
	 * Returns true if the registry changed. Game thread only.
	 */
	UE_API bool SetOverride(const UMaterial& Material, FName ParameterName, FName ShaderPlatform, EMaterialStaticSwitchBranchOverride Override);
#endif // WITH_EDITOR

private:
#if WITH_EDITORONLY_DATA
	UPROPERTY(VisibleAnywhere, Category = "Dynamic Branch Overrides")
	TArray<FMaterialStaticSwitchBranchOverrideSet> MaterialOverrides;
#endif // WITH_EDITORONLY_DATA
};

#undef UE_API
