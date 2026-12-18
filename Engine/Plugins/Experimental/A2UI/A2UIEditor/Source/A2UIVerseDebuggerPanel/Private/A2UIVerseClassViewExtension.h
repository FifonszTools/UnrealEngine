// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "IVerseCodeModelDebuggerModule.h"
#include "UObject/NameTypes.h"

namespace UE::A2UI
{

/** The surface drawn from a class's layout file, as A2UIVerse registers its provider. */
const FName& GetVerseLayoutSurfaceId();

const FName& GetVerseLayoutClassViewExtensionName();

/**
 * The class view extension that shows the Verse layout surface of a class beside its code and details: it claims
 * every class that has a layout file, its own or a supertype's, and no other.
 */
FVerseClassViewExtension MakeVerseLayoutClassViewExtension();

} // namespace UE::A2UI
