// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FSlateStyleSet;

/** The Verse Class Editor's own icons and styles. */
class FVerseClassEditorStyle
{
public:
	static void Register();
	static void Unregister();

	static FName GetStyleSetName();

	/** The Open Tabs menu's icon. */
	static const FName OpenTabsIconName;

	/** The navigation bar's style: the large one, with no background of its own, so the bar blends into the toolbar. */
	static const FName NavigationBarStyleName;

private:
	static TSharedPtr<FSlateStyleSet> StyleSet;
};
