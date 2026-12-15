// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Delegates/Delegate.h"

/**
 * Editor authoring capabilities. Ask these instead of checking for an editor profile.
 * Backed by the cvars Editor.Features.ActorAuthoring and Editor.Features.BlueprintAuthoring (default on).
 * Both are also off while the Editor.UE6 profile (also -ue6) is on, whatever those cvars say. Cheap; don't cache the result.
 */
namespace UE::Editor::Features
{
	/**
	 * Creating actors (placement, drops, spawning from the UI), restructuring them (group, attach, levels, merge, replace, convert)
	 * and actor-only authoring modes and tools. Selecting, transforming, deleting and editing existing actors are not covered.
	 */
	EDITORFRAMEWORK_API bool IsActorAuthoringEnabled();

	/**
	 * Creating Blueprint-based content (Blueprint asset types, Create Child, Add Script, Convert to Blueprint)
	 * and the Blueprint tools. Opening and editing existing Blueprints is not covered.
	 */
	EDITORFRAMEWORK_API bool IsBlueprintAuthoringEnabled();

	/**
	 * Broadcast on the game thread when a feature cvar or Editor.UE6 is set. The answers above may be unchanged
	 * (same value set again, or a flag set while the profile is on), so listeners ask them again.
	 */
	EDITORFRAMEWORK_API FSimpleMulticastDelegate& OnChanged();

	/**
	 * Whether startup asks for the Editor.UE6 profile: -ue6, or [ConsoleVariables] Editor.UE6 in the Engine or Editor ini.
	 * Reads those sources directly, so it is already valid in a PostConfigInit module, before the ini console variables are applied.
	 * A later change of Editor.UE6 is not followed. Only for code that applies the profile itself; feature code asks the flags above.
	 */
	EDITORFRAMEWORK_API bool IsUE6ProfileRequested();
}
