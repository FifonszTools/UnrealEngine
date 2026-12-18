// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Defines WITH_AUTOMATION_TESTS, so it has to come before the guard rather than inside it.
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"

class FVerseCodeModelClass;

namespace UE::VerseCodeModel::Tests
{

/**
 * The class as the next save writes it, one line per fact, in an order that depends on nothing but the declaration:
 * two models that describe a class alike agree on everything a save and a build carry. Members on their way out are
 * left out, as the save leaves them out. A function's signature is left out too: it is the overload as last built, which
 * changes at the build by design (see FVerseCodeModelFunction::GetSignature); its parameters are described instead.
 */
FString DescribeClass(const FVerseCodeModelClass& Class);

FString JoinSortedVersePaths(TArray<UE::Core::FVersePath> VersePaths);

/**
 * What tells two descriptions apart: the first line that differs, then both in full, so a long description points at the
 * one fact that changed. Empty when no line differs.
 */
FString FindDescriptionDifference(const FString& What, const FString& Expected, const FString& Actual);

/** Fails with FindDescriptionDifference when there is one. False when they differ. */
bool TestSameDescription(FAutomationTestBase& Test, const FString& What, const FString& Expected, const FString& Actual);

} // namespace UE::VerseCodeModel::Tests

#endif // WITH_AUTOMATION_TESTS
