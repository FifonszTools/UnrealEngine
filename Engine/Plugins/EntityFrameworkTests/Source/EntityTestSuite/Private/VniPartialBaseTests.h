// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "UObject/Object.h"

#include "EntityTestSuite.test_vni_partial_derived.gen.h"

#include "VniPartialBaseTests.generated.h"

/** Base of a VNI-bound Verse class. Its partial sits in front of the object, at a negative PropertiesStartOffset. */
UCLASS(MinimalAPI, Partial)
class UTestVniPartialBase : public UObject
{
	GENERATED_BODY()
};

UPARTIAL(UTestVniPartialBase)
struct FTestVniPartialBaseData
{
	GENERATED_BODY()

	UPROPERTY()
	int64 PartialValueA = 0;

	UPROPERTY()
	int64 PartialValueB = 0;
};

namespace verse
{

class test_vni_partial_derived : public UTestVniPartialBase
{
	TEST_VNI_PARTIAL_DERIVED_DEF();

public:
	verse::TPtr<int64> DerivedInt;
};

} // namespace verse
