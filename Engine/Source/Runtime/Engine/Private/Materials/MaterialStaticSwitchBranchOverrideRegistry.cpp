// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Materials/MaterialStaticSwitchBranchOverrideRegistry.h"

#if WITH_EDITORONLY_DATA
#include "Misc/ScopeRWLock.h"
#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR
#include "AssetRegistry/AssetRegistryModule.h"
#include "Async/Async.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "MaterialShared.h"
#include "Materials/Material.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/CoreDelegates.h"
#include "Misc/PackageName.h"
#include "UObject/ObjectKey.h"
#include "UObject/Package.h"
#include "UObject/SoftObjectPath.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/TopLevelAssetPath.h"
#include <atomic>
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(MaterialStaticSwitchBranchOverrideRegistry)

#if WITH_EDITORONLY_DATA

namespace MaterialStaticSwitchBranchOverrideRegistry
{
	// Guards the stored entries of every registry and the transient overrides. Edits are rare, so readers rarely wait.
	static FRWLock Lock;
}

void UMaterialStaticSwitchBranchOverrideRegistry::Serialize(FArchive& Ar)
{
	// Loading, undo and soft path fixup write the stored entries through serialization.
	FWriteScopeLock WriteLock(MaterialStaticSwitchBranchOverrideRegistry::Lock);
	Super::Serialize(Ar);
}

#endif // WITH_EDITORONLY_DATA

#if WITH_EDITOR

namespace MaterialStaticSwitchBranchOverrideRegistry
{
	static const TCHAR* ConfigSection = TEXT("MaterialStaticSwitchBranchOverrides");
	static const TCHAR* ConfigKey = TEXT("RegistryPath");

	// Owns the configured registry; Registry mirrors it for reads off the game thread.
	static TStrongObjectPtr<UMaterialStaticSwitchBranchOverrideRegistry> RegistryOwner;
	static std::atomic<UMaterialStaticSwitchBranchOverrideRegistry*> Registry = nullptr;
	static TMap<TObjectKey<UMaterial>, TArray<FMaterialStaticSwitchBranchOverride>> TransientOverrides;

	// True while a registry is loaded or transient overrides exist. Written on the game thread, which also owns both.
	static std::atomic<bool> bMayHaveOverrides = false;

	// Game thread only.
	static FSoftObjectPath ResolvedPath;
	static bool bResolved = false;

	static FSoftObjectPath GetConfiguredPath()
	{
		FString Path;
		GConfig->GetString(ConfigSection, ConfigKey, Path, GEngineIni);
		return FSoftObjectPath(Path);
	}

	static int32 FindSetIndex(TConstArrayView<FMaterialStaticSwitchBranchOverrideSet> Sets, const FTopLevelAssetPath& MaterialPath)
	{
		return Sets.IndexOfByPredicate(
			[&MaterialPath](const FMaterialStaticSwitchBranchOverrideSet& Candidate)
			{
				return Candidate.Material.ToSoftObjectPath().GetAssetPath() == MaterialPath;
			});
	}

	// Finds the stored entry SetOverride edits. Entries are keyed by parameter name and exact shader platform name, so every
	// switch expression with that parameter name shares one entry.
	static int32 FindEntryIndex(TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides, FName ParameterName, FName ShaderPlatform)
	{
		return Overrides.IndexOfByPredicate(
			[ParameterName, ShaderPlatform](const FMaterialStaticSwitchBranchOverride& Entry)
			{
				return Entry.ParameterName == ParameterName && Entry.ShaderPlatform == ShaderPlatform;
			});
	}

	static void UpdateMayHaveOverrides()
	{
		bMayHaveOverrides.store(Registry.load(std::memory_order_acquire) != nullptr || !TransientOverrides.IsEmpty(), std::memory_order_release);
	}

	// The previous registry stays loaded through RF_Standalone, so its unsaved edits can still be saved.
	static void SetRegistry(UMaterialStaticSwitchBranchOverrideRegistry* NewRegistry)
	{
		Registry.store(NewRegistry, std::memory_order_release);
		RegistryOwner.Reset(NewRegistry);
		UpdateMayHaveOverrides();
	}

	static void OnConfigSectionsChanged(const FString& IniFilename, const TSet<FString>& SectionNames)
	{
		if (IniFilename != GEngineIni || !SectionNames.Contains(ConfigSection))
		{
			return;
		}

		if (IsInGameThread())
		{
			UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig();
		}
		else
		{
			AsyncTask(ENamedThreads::GameThread, []()
				{
					UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig();
				});
		}
	}

	// Resolving once per path keeps a missing asset from costing a load attempt on every shader map id.
	static void Resolve()
	{
		if (!bResolved)
		{
			FCoreDelegates::TSOnConfigSectionsChanged().AddStatic(&OnConfigSectionsChanged);
		}

		bResolved = true;
		ResolvedPath = GetConfiguredPath();
		SetRegistry(ResolvedPath.IsAsset()
			? LoadObject<UMaterialStaticSwitchBranchOverrideRegistry>(nullptr, *ResolvedPath.ToString(), nullptr, LOAD_NoWarn | LOAD_Quiet)
			: nullptr);
	}
}

UMaterialStaticSwitchBranchOverrideRegistry* UMaterialStaticSwitchBranchOverrideRegistry::Get()
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;

	if (IsInGameThread() && !bResolved)
	{
		Resolve();
	}
	return Registry.load(std::memory_order_acquire);
}

UMaterialStaticSwitchBranchOverrideRegistry* UMaterialStaticSwitchBranchOverrideRegistry::GetOrCreate()
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;
	check(IsInGameThread());

	if (UMaterialStaticSwitchBranchOverrideRegistry* Existing = Get())
	{
		return Existing;
	}

	const FSoftObjectPath& Path = ResolvedPath;
	if (!Path.IsAsset())
	{
		UE_LOGF(LogMaterial, Warning, "No static switch branch override registry path is configured in [%ls] %ls.", ConfigSection, ConfigKey);
		return nullptr;
	}

	// A package that exists but failed to load as a registry is reported, and the caller gets null.
	const FString PackageName = Path.GetLongPackageName();
	if (FPackageName::DoesPackageExist(PackageName))
	{
		UE_LOGF(LogMaterial, Warning, "Static switch branch override registry %ls exists but could not be loaded.", *Path.ToString());
		return nullptr;
	}

	UPackage* Package = CreatePackage(*PackageName);
	UMaterialStaticSwitchBranchOverrideRegistry* NewRegistry = NewObject<UMaterialStaticSwitchBranchOverrideRegistry>(Package, Path.GetAssetFName(), RF_Public | RF_Standalone | RF_Transactional);
	SetRegistry(NewRegistry);
	FAssetRegistryModule::AssetCreated(NewRegistry);
	Package->MarkPackageDirty();
	return NewRegistry;
}

void UMaterialStaticSwitchBranchOverrideRegistry::RefreshFromConfig()
{
	check(IsInGameThread());
	MaterialStaticSwitchBranchOverrideRegistry::Resolve();
}

bool UMaterialStaticSwitchBranchOverrideRegistry::MayHaveOverrides()
{
	Get();
	return MaterialStaticSwitchBranchOverrideRegistry::bMayHaveOverrides.load(std::memory_order_acquire);
}

void UMaterialStaticSwitchBranchOverrideRegistry::ReadOverrides(const UMaterial& Material, TFunctionRef<void(TConstArrayView<FMaterialStaticSwitchBranchOverride>)> Reader)
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;

	// A first load serializes the registry under the write lock, so it has to happen before the read lock is taken.
	const UMaterialStaticSwitchBranchOverrideRegistry* ConfiguredRegistry = Get();
	if (!bMayHaveOverrides.load(std::memory_order_acquire))
	{
		Reader(TConstArrayView<FMaterialStaticSwitchBranchOverride>());
		return;
	}

	FReadScopeLock ReadLock(Lock);
	if (const TArray<FMaterialStaticSwitchBranchOverride>* Transient = TransientOverrides.Find(&Material))
	{
		Reader(*Transient);
		return;
	}

	// A linear scan only compares names and stays correct when redirector fixup rewrites a path.
	const int32 SetIndex = ConfiguredRegistry ? FindSetIndex(ConfiguredRegistry->MaterialOverrides, FTopLevelAssetPath(&Material)) : INDEX_NONE;
	Reader(SetIndex != INDEX_NONE
		? TConstArrayView<FMaterialStaticSwitchBranchOverride>(ConfiguredRegistry->MaterialOverrides[SetIndex].Overrides)
		: TConstArrayView<FMaterialStaticSwitchBranchOverride>());
}

EMaterialStaticSwitchBranchOverride UMaterialStaticSwitchBranchOverrideRegistry::GetOverride(const UMaterial& Material, FName ParameterName, FName ShaderPlatform)
{
	bool bForcedDynamic = false;
	ReadOverrides(Material,
		[ParameterName, ShaderPlatform, &bForcedDynamic](TConstArrayView<FMaterialStaticSwitchBranchOverride> Overrides)
		{
			bForcedDynamic = Overrides.ContainsByPredicate(
				[ParameterName, ShaderPlatform](const FMaterialStaticSwitchBranchOverride& Entry)
				{
					return Entry.Override == EMaterialStaticSwitchBranchOverride::ForceDynamic && Entry.AppliesTo(ParameterName, ShaderPlatform);
				});
		});
	return bForcedDynamic ? EMaterialStaticSwitchBranchOverride::ForceDynamic : EMaterialStaticSwitchBranchOverride::Inherit;
}

void UMaterialStaticSwitchBranchOverrideRegistry::SetTransientOverrides(const UMaterial& Material, TArray<FMaterialStaticSwitchBranchOverride> Overrides)
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;
	check(IsInGameThread());

	FWriteScopeLock WriteLock(Lock);
	if (Overrides.IsEmpty())
	{
		TransientOverrides.Remove(&Material);
	}
	else
	{
		TransientOverrides.Add(&Material, MoveTemp(Overrides));
	}
	UpdateMayHaveOverrides();
}

void UMaterialStaticSwitchBranchOverrideRegistry::ClearTransientOverrides(const UMaterial& Material)
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;
	check(IsInGameThread());

	FWriteScopeLock WriteLock(Lock);
	TransientOverrides.Remove(&Material);
	UpdateMayHaveOverrides();
}

bool UMaterialStaticSwitchBranchOverrideRegistry::SetOverride(const UMaterial& Material, FName ParameterName, FName ShaderPlatform, EMaterialStaticSwitchBranchOverride Override)
{
	using namespace MaterialStaticSwitchBranchOverrideRegistry;
	check(IsInGameThread());

	const FTopLevelAssetPath MaterialPath(&Material);
	{
		FReadScopeLock ReadLock(Lock);
		const int32 SetIndex = FindSetIndex(MaterialOverrides, MaterialPath);
		const int32 EntryIndex = SetIndex != INDEX_NONE ? FindEntryIndex(MaterialOverrides[SetIndex].Overrides, ParameterName, ShaderPlatform) : INDEX_NONE;
		const EMaterialStaticSwitchBranchOverride Current = EntryIndex != INDEX_NONE
			? MaterialOverrides[SetIndex].Overrides[EntryIndex].Override
			: EMaterialStaticSwitchBranchOverride::Inherit;
		if (Current == Override)
		{
			return false;
		}
	}

	// Modify serializes the registry into the transaction buffer, which takes the write lock.
	Modify();

	FWriteScopeLock WriteLock(Lock);
	int32 SetIndex = FindSetIndex(MaterialOverrides, MaterialPath);
	const int32 EntryIndex = SetIndex != INDEX_NONE ? FindEntryIndex(MaterialOverrides[SetIndex].Overrides, ParameterName, ShaderPlatform) : INDEX_NONE;

	if (Override == EMaterialStaticSwitchBranchOverride::Inherit)
	{
		if (EntryIndex != INDEX_NONE)
		{
			TArray<FMaterialStaticSwitchBranchOverride>& Overrides = MaterialOverrides[SetIndex].Overrides;
			Overrides.RemoveAt(EntryIndex);
			if (Overrides.IsEmpty())
			{
				MaterialOverrides.RemoveAt(SetIndex);
			}
		}
		return true;
	}

	if (SetIndex == INDEX_NONE)
	{
		SetIndex = MaterialOverrides.Num();
		MaterialOverrides.AddDefaulted_GetRef().Material = &Material;
	}
	TArray<FMaterialStaticSwitchBranchOverride>& Overrides = MaterialOverrides[SetIndex].Overrides;
	FMaterialStaticSwitchBranchOverride& Entry = EntryIndex != INDEX_NONE ? Overrides[EntryIndex] : Overrides.AddDefaulted_GetRef();
	Entry.ShaderPlatform = ShaderPlatform;
	Entry.ParameterName = ParameterName;
	Entry.Override = Override;
	return true;
}

#endif // WITH_EDITOR
