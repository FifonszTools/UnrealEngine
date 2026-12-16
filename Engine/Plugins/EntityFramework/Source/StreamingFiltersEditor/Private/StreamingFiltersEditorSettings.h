// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"

#include "StreamingFiltersEditorSettings.generated.h"

/** The Streaming Filters editor's gear menu choices, saved per user and project. */
UCLASS(config = EditorPerProjectUserSettings)
class UStreamingFiltersEditorSettings : public UObject
{
	GENERATED_BODY()

public:
	UPROPERTY(config)
	bool bHideEntities = false;

	UPROPERTY(config)
	bool bShowOnlySelected = false;

	UPROPERTY(config)
	bool bHighlightSelected = false;
};
