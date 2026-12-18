// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"
#include "UObject/NameTypes.h"

namespace UE::VerseClassEditor
{
	/** The surface whose features and spaces make up the editor. */
	inline const FName SurfaceId("verse_class");

	/** The name of the TEDS Open operation that shows a Verse class or interface in the editor. */
	inline constexpr const TCHAR* OpenOperationName = TEXT("OpenInVerseClassEditor");
}
