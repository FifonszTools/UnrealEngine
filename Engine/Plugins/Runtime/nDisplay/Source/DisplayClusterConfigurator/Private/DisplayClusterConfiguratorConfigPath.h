// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Templates/Function.h"

class ADisplayClusterRootActor;
class FProperty;
class UDisplayClusterConfigurationData;
class UObject;
class UStruct;

/** Property paths ("A.B[2].C") into an nDisplay config object tree or a component, used by the Configurator subsystem. */
namespace UE::DisplayClusterConfigurator::ConfigPath
{
	enum class EResolveFlags : uint8
	{
		None = 0,

		/** A last segment that is a key the map doesn't have resolves to the map, with NewMapKey set. */
		AllowNewMapKey = 1 << 0,
	};
	ENUM_CLASS_FLAGS(EResolveFlags);

	/** The struct (or class) that a chain property is a field of, and that struct's (or object's) memory. */
	struct FChainContainer
	{
		const UStruct* Struct = nullptr;
		void* Memory = nullptr;
	};

	/** A config property path resolved on one config object tree. */
	struct FResolvedConfigPath
	{
		/** The config object (root config or one of its subobjects) whose member the path ends in. */
		UObject* Owner = nullptr;

		/** Properties from Owner's member property down to Property; a container element adds no entry. */
		TArray<FProperty*> Chain;

		/** What each Chain entry is a field of, in Chain order. */
		TArray<FChainContainer> ChainContainers;

		/** The property (or container element property) the path ends at, and its value. */
		FProperty* Property = nullptr;
		void* Value = nullptr;

		/** Set when the path ends at a key its map doesn't have (AllowNewMapKey); Property and Value are then the map. */
		TOptional<FString> NewMapKey;
	};

	/** Whether a property is compared and resolved: not transient, per-user config, deprecated or the export list. */
	bool IsConfigDataProperty(const FProperty* Property);

	/** The text of a map key as a path segment: the string itself for FString and FName keys. */
	FString GetMapKeyText(const FProperty* KeyProperty, const void* KeyValue);

	/** The subobject of the config tree under Root that an object property value points to, or null. */
	UObject* GetConfigSubobject(const FProperty* Property, const void* Value, const UObject* Root);

	/**
	 * Resolves Path on the config tree under Root. Segments are property names (C++ or snake_case), map keys and array
	 * indices; object properties that point to subobjects of Root (Cluster, nodes, viewports) are followed.
	 * The path must end at a value, not at a subobject. On failure, OutError names the segment that failed and
	 * OutResolved keeps what resolved before it.
	 */
	bool ResolveConfigPath(UObject* Root, const FString& Path, FResolvedConfigPath& OutResolved, FString& OutError, EResolveFlags Flags = EResolveFlags::None);

	/** Edits a resolved value as the details panel does: Modify, PreEditChange, Write, then PostEditChangeChainProperty with the full chain. */
	void EditResolvedValue(const FResolvedConfigPath& Path, TFunctionRef<void()> Write);

	/** The stage's own config and its asset's config. Raises and returns false unless RootActor is a placed stage of an nDisplay asset with a config of its own. */
	bool GetStageAndAssetConfigs(const TCHAR* FunctionName, ADisplayClusterRootActor* RootActor, UDisplayClusterConfigurationData*& OutStageConfig, UDisplayClusterConfigurationData*& OutAssetConfig);
}
