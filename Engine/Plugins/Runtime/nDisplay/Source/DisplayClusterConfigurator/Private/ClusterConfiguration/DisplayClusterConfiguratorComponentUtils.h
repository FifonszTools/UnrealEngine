// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

class UActorComponent;
class UClass;
class UDisplayClusterBlueprint;
class UDisplayClusterConfigurationData;
class USCS_Node;

/** The components of an nDisplay asset that config values name by component name. */
namespace UE::DisplayClusterConfiguratorComponentUtils
{
	/** Projection policy parameter keys of PolicyType (case-insensitive) whose values name a component of the asset. */
	TArray<const TCHAR*> GetComponentKeys(const FString& PolicyType);

	/**
	 * The component named Name: added in Blueprint or a parent Blueprint, or native to the root actor class. Null if none.
	 * OutNode receives the SCS node of a Blueprint-added component, and null for a native one.
	 */
	UActorComponent* FindComponentTemplate(const UDisplayClusterBlueprint* Blueprint, FName Name, USCS_Node** OutNode = nullptr);

	/** Names of the asset's non-transient components of ComponentClass (all when null): native first, then Blueprint-added. */
	TArray<FString> GetComponentNames(const UDisplayClusterBlueprint* Blueprint, const UClass* ComponentClass);

	/**
	 * Config property paths (as GetStageConfigOverrides writes them) whose value is the component name Name: component
	 * parameters of non-custom projection policies, view points, display devices and output remapping meshes.
	 */
	TArray<FString> FindComponentReferences(const UDisplayClusterConfigurationData* Config, const FString& Name);
}
