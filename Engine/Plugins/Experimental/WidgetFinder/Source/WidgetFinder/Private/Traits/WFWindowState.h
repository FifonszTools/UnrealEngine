// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WFExtensions.h"

class SWidget;
class SWindow;

namespace UE::WidgetFinder::Private
{
	class IWidgetWatcher;

	/**
	 * Emits, for a top-level window only, what tells windows apart: whether it is the active one,
	 * whether it is a regular window (not a popup, tooltip or cursor decorator), and its type.
	 * Any other widget emits nothing, a virtual window among them: it renders off screen and is not a window on the desktop.
	 */
	void EmitWindowStateMeta(const SWidget& Widget, FTraitOutput& Out);

	/**
	 * The text the windowtype field holds for a window, eg: Menu, which also tells untitled windows apart in a selector.
	 * Empty for a virtual window, which has no such field.
	 */
	const TCHAR* GetWindowTypeText(const SWindow& Window);

	/** Has the window that lost the active state and the one that gained it extracted again, activation invalidating neither. */
	IWidgetWatcher& GetWindowStateWatcher();
}
