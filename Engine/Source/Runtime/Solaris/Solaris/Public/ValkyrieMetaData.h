// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "UObject/NameTypes.h"
#include "UObject/Object.h"
#include "UObject/ObjectMacros.h"

#include "ValkyrieMetaData.generated.h"

class UStruct;

/**
 * The metadata keys and values that mark the development and deprecation status of a class for Valkyrie. The Verse class
 * generator writes the development and deprecation status on the classes it generates; UnrealHeaderTool writes them on
 * native classes from its own read of the same config section.
 */
UCLASS(MinimalAPI, Config = Editor, DefaultConfig)
class UValkyrieMetaData : public UObject
{
	GENERATED_BODY()

public:

	UPROPERTY(config)
	FName DevelopmentStatusKey{"Valkyrie_DevelopmentStatus"};
	FString DevelopmentStatusValue_Experimental{"Experimental"};

	UPROPERTY(config)
	FName DeprecationStatusKey{"Valkyrie_DeprecationStatus"};
	FString DeprecationStatusValue_Deprecated{"Deprecated"};

	UPROPERTY(config)
	FName DeviceDeprecationStatusKey{"Valkyrie_DeviceDeprecationStatus"};
	FString DeviceDeprecationStatusValue_Deprecated{"Deprecated"};

#if WITH_EDITOR
	/**
	 * Check if this struct is experimental for Valkyrie
	 * @param Struct the struct to inspect
	 * @return true if it is experimental, otherwise false
	 */
	SOLARIS_API static bool IsStructExperimentalForValkyrie(const UStruct& Struct);

	/**
	 * Check if this struct is a Creative device deprecated for Valkyrie
	 * @param Struct the struct to inspect
	 * @return true if it is a deprecated device, otherwise false
	 */
	SOLARIS_API static bool IsStructDeprecatedDeviceForValkyrie(const UStruct& Struct);
#endif // WITH_EDITOR

	//~ Begin UObject interface
	/** The keys are configured in [/Script/Engine.ValkyrieMetaData], the section UnrealHeaderTool reads them from. */
	virtual void OverrideConfigSection(FString& SectionName) override;
	//~ End UObject interface
};
