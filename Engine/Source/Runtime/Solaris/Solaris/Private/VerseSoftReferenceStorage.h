// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "UObject/ObjectMacros.h"
#include "UObject/SoftObjectPtr.h"

#include "VerseSoftReferenceStorage.generated.h"

/**
 * The storage of a Verse `soft_object_reference`: a TSoftObjectPtr<UObject> and nothing else, so a TSoftObjectPtr<T> field,
 * parameter, return value or container element is one of these in place (VerseScriptReflection.cpp, storage types). A
 * native struct rather than one made at build time because a generated Verse class names it by import, and a cooked game
 * has to find it: /Script/Solaris is always there, a struct in the transient package never is.
 *
 * Unlike FVerseTextStorage it has no intrusive unset optional state, and must not get it: `?soft_object_reference` is laid
 * out as it always was, an FOptionalProperty over a struct without CppStructOps, the pointer followed by a set flag. An
 * FSoftObjectPtr has no unset state of its own to borrow, and the trait would change that layout.
 */
USTRUCT()
struct FVerseSoftObjectReferenceStorage
{
	GENERATED_BODY()

	UPROPERTY()
	TSoftObjectPtr<UObject> Reference;
};

/** The storage of a Verse `soft_class_reference`: a TSoftClassPtr<UObject>, native for the reasons, and without the trait for the layout, given above. */
USTRUCT()
struct FVerseSoftClassReferenceStorage
{
	GENERATED_BODY()

	UPROPERTY()
	TSoftClassPtr<UObject> Reference;
};
