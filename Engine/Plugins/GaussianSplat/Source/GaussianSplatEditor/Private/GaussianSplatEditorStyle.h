// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

class FSlateStyleSet;
class ISlateStyle;

/** Slate style set of the Gaussian splat editor */
class FGaussianSplatEditorStyle
{
public:
	/** Creates and registers the style set. Does nothing if already registered. */
	static void Initialize();

	/** Unregisters and destroys the style set. */
	static void Shutdown();

	/** Returns the style set. Only valid between Initialize and Shutdown. */
	static const ISlateStyle& Get();

	static FName GetStyleSetName();

	/** Name of the FToolBarStyle used by the mode palette: the editor's palette toolbar style with a visible separator */
	static FName GetPaletteToolBarStyleName();

private:
	static TSharedPtr<FSlateStyleSet> StyleSet;
};
