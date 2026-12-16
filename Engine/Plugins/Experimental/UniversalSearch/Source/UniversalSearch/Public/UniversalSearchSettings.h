// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "UObject/ObjectMacros.h"
#include "UObject/Object.h"

#include "UniversalSearchSettings.generated.h"

UCLASS(config = EditorPerProjectUserSettings, MinimalAPI)
class UUniversalSearchSettings : public UObject
{
	GENERATED_BODY()

public:
	// If enabled, also searches the online Unreal Engine documentation. (Requires an editor restart.)
	UPROPERTY(Config, EditAnywhere, Category = "Universal Search", meta = (ConfigRestartRequired = true))
	bool bSearchOnlineDocumentation = false;
};
