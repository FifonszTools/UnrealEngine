// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Internationalization/Text.h"

class UWorld;

namespace UE::UniversalSearch
{
	/**
	 * The name of a world shown in an editor: the level's name, or the asset of an editor that edits its class default in a world of
	 * its own, such as a prefab editor. Empty if no editor shows the world.
	 */
	UNIVERSALSEARCH_API FText GetEditorWorldDisplayName(const UWorld* World);

	/** Whether the world is the level open in the level editor. */
	UNIVERSALSEARCH_API bool IsEditorLevelWorld(const UWorld* World);
}
