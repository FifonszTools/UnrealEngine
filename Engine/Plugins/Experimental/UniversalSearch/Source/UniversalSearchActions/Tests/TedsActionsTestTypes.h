// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"

#include "TedsActionsTestTypes.generated.h"

/** Marks rows the test operations accept, so they never handle real editor data. */
USTRUCT(meta = (DisplayName = "Test Action Target", Hidden))
struct FTedsActionsTestTargetTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/** Target the test operations accept but refuse to run on. */
USTRUCT(meta = (DisplayName = "Test Action Blocked", Hidden))
struct FTedsActionsTestBlockedTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

/** Option tag a caller passes to Apply. */
USTRUCT(meta = (DisplayName = "Test Action Option", Hidden))
struct FTedsActionsTestOptionTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};
