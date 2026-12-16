// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Elements/Interfaces/TypedElementDataStorageUiInterface.h"

#include "UniversalSearchWidgetColumns.generated.h"

/** Tag added to widget rows displayed in the universal search results to support displaying a decorator widget for them */
USTRUCT(meta = (DisplayName = "Universal Search Decorator Widget"))
struct FUniversalSearchDecoratorWidgetTag : public FEditorDataStorageTag
{
	GENERATED_BODY()
};