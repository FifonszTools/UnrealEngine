// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"

/**
 * Editor authoring capabilities. Ask these instead of checking for an editor profile.
 * Backed by the cvars Editor.Features.ActorAuthoring and Editor.Features.BlueprintAuthoring (default on).
 * The UE6 profile (-ue6) turns both off at startup. They are startup settings: read-only in the console, fixed for the session.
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
	 * Whether startup asks for the UE6 profile: -ue6, or [EditorFeatures] bUE6Profile in the Editor ini. Fixed for the
	 * session, and already valid in a PostConfigInit module. The profile turns both features off at startup. Only for
	 * code that applies the profile itself; feature code asks the flags above.
	 */
	EDITORFRAMEWORK_API bool IsUE6ProfileRequested();
}
