// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The material shader map lookup may drop the boot feature-level override only until an engine starts, which locks it.
// RenderAssetsTests never starts Engine, so nothing else locks it in this process.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "RHIFeatureLevel.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests::RuntimeFeatureLevelOverrideState
{

TEST_CASE("RenderAssets::RuntimeFeatureLevelOverrideState::Locking is one-way", "[RenderAssets][RuntimeFeatureLevelOverride]")
{
	// A process without Engine can still drop the boot override.
	REQUIRE_FALSE(FRuntimeFeatureLevelOverrideState::IsLocked());

	// Catches a lock that never sets, which would let a running engine drop the override it draws with.
	FRuntimeFeatureLevelOverrideState::Lock();
	CHECK(FRuntimeFeatureLevelOverrideState::IsLocked());

	// Catches a lock that toggles instead of latching.
	FRuntimeFeatureLevelOverrideState::Lock();
	CHECK(FRuntimeFeatureLevelOverrideState::IsLocked());
}

} // namespace UE::RenderAssets::Tests::RuntimeFeatureLevelOverrideState

#endif
