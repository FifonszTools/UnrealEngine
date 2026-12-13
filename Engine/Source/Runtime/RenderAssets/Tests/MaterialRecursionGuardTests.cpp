// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "CoreMinimal.h"
#include "MaterialRecursionGuard.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests
{

namespace
{
	// The guard only compares addresses, so any distinct objects do.
	const int32 GItems[3] = {};
	const int32* ItemA = &GItems[0];
	const int32* ItemB = &GItems[1];
	const int32* ItemC = &GItems[2];
}

TEST_CASE("RenderAssets::MaterialRecursionGuard::A new guard holds no item", "[RenderAssets][MaterialRecursionGuard]")
{
	TMaterialRecursionGuard<int32> Guard;
	CHECK(!Guard.Contains(ItemA));
	// Nothing is set, so the empty value is what a guard "contains"
	CHECK(Guard.Contains(nullptr));
}

TEST_CASE("RenderAssets::MaterialRecursionGuard::A guard finds the item set on it", "[RenderAssets][MaterialRecursionGuard]")
{
	TMaterialRecursionGuard<int32> Guard;
	Guard.Set(ItemA);
	CHECK(Guard.Contains(ItemA));
	CHECK(!Guard.Contains(ItemB));
	CHECK(!Guard.Contains(nullptr));
}

TEST_CASE("RenderAssets::MaterialRecursionGuard::A guard finds the items of every guard it was made from", "[RenderAssets][MaterialRecursionGuard]")
{
	TMaterialRecursionGuard<int32> Root;
	Root.Set(ItemA);
	TMaterialRecursionGuard<int32> Child(Root);
	Child.Set(ItemB);
	TMaterialRecursionGuard<int32> Grandchild(Child);

	// The recursion walks down from a material to its parents, and stops when it meets one it has already seen
	CHECK(Grandchild.Contains(ItemA));
	CHECK(Grandchild.Contains(ItemB));
	CHECK(!Grandchild.Contains(ItemC));
	Grandchild.Set(ItemC);
	CHECK(Grandchild.Contains(ItemC));
}

TEST_CASE("RenderAssets::MaterialRecursionGuard::A guard does not show its items to the guards it was made from", "[RenderAssets][MaterialRecursionGuard]")
{
	TMaterialRecursionGuard<int32> Root;
	Root.Set(ItemA);
	TMaterialRecursionGuard<int32> Child(Root);
	Child.Set(ItemB);

	CHECK(Root.Contains(ItemA));
	CHECK(!Root.Contains(ItemB));
}

} // namespace UE::RenderAssets::Tests

#endif // WITH_LOW_LEVEL_TESTS
