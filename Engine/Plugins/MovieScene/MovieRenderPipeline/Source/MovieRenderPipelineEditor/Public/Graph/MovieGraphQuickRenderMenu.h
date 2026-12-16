// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "Textures/SlateIcon.h"

class IMovieGraphQuickRenderSource;
class UToolMenu;

/** The level editor's Quick Render toolbar controls, for another editor that shows its own Quick Render button and options drop-down. */
namespace UE::MovieGraph::QuickRenderMenu
{
	/**
	 * Adds the sections of the level editor's Quick Render options drop-down to InMenu: the Quick Render modes, the configuration summary, the
	 * output and the settings. Leaves out the choice between Movie Render Queue and Quick Render, which is the level editor button's own. Call
	 * LoadSettings() each time before the menu is shown, as the entries show the active mode's settings. With InSource, Open Output Directory
	 * and the settings window's Quick Render button use that source, as BeginQuickRender(InSource) does.
	 */
	MOVIERENDERPIPELINEEDITOR_API void AddOptionsSections(UToolMenu* InMenu, const IMovieGraphQuickRenderSource* InSource = nullptr);

	/** Loads the saved settings of the active Quick Render mode, which the options menu shows and edits. */
	MOVIERENDERPIPELINEEDITOR_API void LoadSettings();

	/**
	 * Starts a Quick Render as the level editor's button does in Quick Render mode, with the mode and settings the options menu chose: of InSource
	 * in place of the current level sequence when it is given (see UMovieGraphQuickRenderSubsystem::BeginQuickRenderFromSource()). Opens the
	 * settings window instead when Show Settings Before Quick Render is on; its Quick Render button starts the render, of InSource too.
	 */
	MOVIERENDERPIPELINEEDITOR_API void BeginQuickRender(const IMovieGraphQuickRenderSource* InSource = nullptr);

	/** The icon of the active Quick Render mode, which the level editor's button shows in Quick Render mode. Read it each frame, as the mode can change. */
	MOVIERENDERPIPELINEEDITOR_API FSlateIcon GetQuickRenderModeIcon();
}
