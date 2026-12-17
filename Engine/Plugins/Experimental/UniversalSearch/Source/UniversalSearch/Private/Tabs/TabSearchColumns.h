// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/CommonTypes.h"
#include "Internationalization/Text.h"
#include "Textures/SlateIcon.h"

#include "TabSearchColumns.generated.h"

/** A tab the focused editor's Window or Tools menu opens, which Universal Search finds and opens. */
USTRUCT(meta = (DisplayName = "Universal Search tab"))
struct FUniversalSearchTabColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	FText Label;
	/** The menu and its submenus that lead to the tab, e.g. "Tools > Debug". */
	FText Path;
	FText ToolTip;
	/** With its style set, as icon names repeat across style sets. */
	FSlateIcon Icon;
};

namespace UE::UniversalSearch::Tabs
{
	inline const FName TabTableName = TEXT("UniversalSearch.Tabs");
	inline const FName GroupName = TEXT("Tabs");
}
