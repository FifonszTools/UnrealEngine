// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"

/*
* Internal Verse-side wrapper for the PropertyStateTracking API. All types are forward-declared
* since this code will be included in every TVal and TPtr Verse property.
*/
class UStruct;
class UObject;

namespace verse
{
#if WITH_EDITORONLY_DATA
	struct FScopeSuspendAutomaticPropertyEvents
	{
		VERSENATIVE_API FScopeSuspendAutomaticPropertyEvents();
		VERSENATIVE_API ~FScopeSuspendAutomaticPropertyEvents();
	};

VERSENATIVE_API void SetPropertyValuePreInitializeInternal(UObject* Owner, const void* Field);
VERSENATIVE_API void SetPropertyValueInitializedInternal(UObject* Owner, const void* Field);

#else // WITH_EDITORONLY_DATA

inline void SetPropertyValuePreInitializeInternal(UObject* Owner, const void* Field) {}
inline void SetPropertyValueInitializedInternal(UObject* Owner, const void* Field) {}

#endif // WITH_EDITORONLY_DATA

} // namespace verse