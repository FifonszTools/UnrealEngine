// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"

#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMType.h"
#include "VerseVM/VVMValue.h"

class FJsonObject;
class FJsonValue;
class FProperty;
class UClass;
class UObject;

namespace Verse
{
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
using FPersistentContext = FRunningContext;
#else
struct FPersistentContext {};
#endif

SOLARIS_API FPersistentContext MakePersistentContext();

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) SOLARIS_API TSharedPtr<FJsonValue> ToPersistentJson(FPersistentContext, const FProperty*, void*);

SOLARIS_API bool FromPersistentJson(FPersistentContext, const FJsonValue&, const FProperty*, void*);

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
SOLARIS_API TSharedPtr<FJsonValue> ToPersistentJson(FPersistentContext, VValue Value);
#endif

AUTORTFM_DISABLE_IF(WITH_VERSE_VM) SOLARIS_API TSharedPtr<FJsonObject> ObjectToPersistentJson(FPersistentContext, UObject*);

SOLARIS_API UObject* ObjectFromPersistentJson(FPersistentContext, const FJsonValue&, const UClass*);
}
