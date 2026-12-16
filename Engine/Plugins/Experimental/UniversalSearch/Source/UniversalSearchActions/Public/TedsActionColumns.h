// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Textures/SlateIcon.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "TedsActionColumns.generated.h"

class UClass;

/** Unique name of the action's verb, e.g. "Delete". */
USTRUCT(meta = (DisplayName = "Action Name"))
struct FActionNameColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	FName Value;
};

/** How the action is presented to users and agents. */
USTRUCT(meta = (DisplayName = "Action Display"))
struct FActionDisplayColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	FText Label;
	FText Tooltip;
	FSlateIcon Icon;
};

/** Class of the operation system whose operations carry out the action. */
USTRUCT(meta = (DisplayName = "Action Operation System"))
struct FActionOperationSystemColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	TWeakObjectPtr<UClass> Value;
};

/** Applying the action is recorded as one undoable transaction. */
USTRUCT(meta = (DisplayName = "Transacted Action"))
struct FActionTransactedTag final : public FEditorDataStorageTag
{
	GENERATED_BODY()
};

namespace UE::Editor::DataStorage::Actions
{
	using FNameColumn = FActionNameColumn;
	using FDisplayColumn = FActionDisplayColumn;
	using FOperationSystemColumn = FActionOperationSystemColumn;
	using FTransactedTag = FActionTransactedTag;
}
