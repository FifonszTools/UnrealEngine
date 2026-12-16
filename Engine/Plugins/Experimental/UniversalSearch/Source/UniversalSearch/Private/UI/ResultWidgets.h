// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class SWidget;
struct FSlateFontInfo;
class UScriptStruct;

namespace UE::Editor::DataStorage { class ICoreProvider; }

namespace UE::UniversalSearch::UI
{
	/** Creates the "UniversalSearch.SearchResult.Label" widget for a result row, followed by what or where the result is. */
	TSharedRef<SWidget> MakeResultLabel(UE::Editor::DataStorage::RowHandle Item);

	/**
	 * The thumbnail of the result's asset, Size by Size: an asset row's own, or the asset a Verse class stands for (its own or its direct
	 * supertype's, as Open finds it). Without one, the result's icon. An empty box of the same size when there's neither, so labels line up.
	 */
	TSharedRef<SWidget> MakeResultThumbnail(UE::Editor::DataStorage::RowHandle Item, float Size);

	/** The font of a result's name and the text after it, matching the palette's pills. */
	const FSlateFontInfo& GetResultFont();

	/** The column with a Verse path registry row's name, or null if the registry isn't loaded. */
	const UScriptStruct* GetVersePathNameColumn();
	/** The name of a Verse path registry row, such as a Verse class's. */
	FName GetVersePathName(const UE::Editor::DataStorage::ICoreProvider& Storage, UE::Editor::DataStorage::RowHandle Row);
} // namespace UE::UniversalSearch::UI
