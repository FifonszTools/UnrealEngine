// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "CoreTypes.h"
#include "SceneViewOwner.h"

#include "TestHarness.h"

namespace UE::RenderScene::Private::SceneViewOwnerTests
{
	// Stands in for a UObject: the owner takes any type with GetUniqueID()
	struct FTestObject
	{
		uint32 UniqueId;
		uint32 GetUniqueID() const { return UniqueId; }
	};

	TEST_CASE("RenderScene::SceneViewOwner::FromObject", "[RenderScene][SceneViewOwner]")
	{
		const FTestObject Object{ 42 };
		const FTestObject OtherObject{ 7 };
		const FTestObject* NullObject = nullptr;

		const FSceneViewOwner Owner = &Object;
		CHECK(Owner.IsSet());
		CHECK(Owner.OwnerId == 42u);
		CHECK(Owner == FSceneViewOwner(&Object));
		CHECK(Owner != FSceneViewOwner(&OtherObject));

		// A null object and no owner are the same: both are id 0
		CHECK(!FSceneViewOwner().IsSet());
		CHECK(!FSceneViewOwner(nullptr).IsSet());
		CHECK(!FSceneViewOwner(NullObject).IsSet());
		CHECK(FSceneViewOwner() == FSceneViewOwner(NullObject));
		CHECK(Owner != FSceneViewOwner(NullObject));

		FSceneViewOwner Assigned;
		Assigned = &OtherObject;
		CHECK(Assigned.OwnerId == 7u);
		Assigned = nullptr;
		CHECK(!Assigned.IsSet());
	}

	// Stands in for TObjectPtr: a smart pointer with Get()
	struct FTestObjectPtr
	{
		const FTestObject* Object;
		const FTestObject* Get() const { return Object; }
	};

	TEST_CASE("RenderScene::SceneViewOwner::FromSmartPointer", "[RenderScene][SceneViewOwner]")
	{
		const FTestObject Object{ 42 };
		CHECK(FSceneViewOwner(FTestObjectPtr{ &Object }) == FSceneViewOwner(&Object));
		CHECK(!FSceneViewOwner(FTestObjectPtr{ nullptr }).IsSet());
	}

	TEST_CASE("RenderScene::SceneViewOwner::IsPartOf", "[RenderScene][SceneViewOwner]")
	{
		const TArray<uint32> Ids = { 3, 42 };
		const FTestObject Object{ 42 };
		const FTestObject OtherObject{ 5 };
		CHECK(FSceneViewOwner(&Object).IsPartOf(Ids));
		CHECK(!FSceneViewOwner(&OtherObject).IsPartOf(Ids));

		// An unset owner is never part of a list, even one holding 0
		CHECK(!FSceneViewOwner().IsPartOf({ 0u }));
	}
}

#endif // WITH_LOW_LEVEL_TESTS
