// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// The deferred render proxy work drains once at the start of every frame in any host that takes the registered MainLoop steps,
// whichever of OnBeginFrame (a loop) and the core ticker (a commandlet) the host runs: a missing drain leaves work queued for
// a frame, a double drain runs it between the two.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Containers/Ticker.h"
#include "MainLoop.h"
#include "Materials/MaterialRenderProxyDependencies.h"
#include "Misc/CoreDelegates.h"
#include "TestHarness.h"

namespace UE::RenderAssets::Tests::MaterialRenderProxyDrain
{

// A host: a MainLoop context and loop that took the registered steps, and the frames it runs.
class FHost
{
public:
	FHost()
	{
		Loop.AddRegistered();
		REQUIRE(Loop.Init());
	}

	// A frame of a loop host: frame start broadcasts OnBeginFrame, then the core ticker runs.
	uint64 RunLoopFrame()
	{
		const uint64 Before = UE::MaterialInstance::GetDeferredRenderProxyDrainCount();
		FCoreDelegates::OnBeginFrame.Broadcast();
		FTSTicker::GetCoreTicker().Tick(0.f);
		return UE::MaterialInstance::GetDeferredRenderProxyDrainCount() - Before;
	}

	// A frame of a commandlet: only the core ticker runs.
	uint64 RunCommandletFrame()
	{
		const uint64 Before = UE::MaterialInstance::GetDeferredRenderProxyDrainCount();
		FTSTicker::GetCoreTicker().Tick(0.f);
		return UE::MaterialInstance::GetDeferredRenderProxyDrainCount() - Before;
	}

private:
	UE::MainLoop::FContext Context;
	// Last, because its destructor runs exit steps.
	UE::MainLoop::FLoop Loop{ Context };
};

TEST_CASE("RenderAssets::MaterialRenderProxyDrain::A loop host drains once per frame", "[RenderAssets][MaterialInstance]")
{
	FHost Host;
	for (int32 Frame = 0; Frame < 3; ++Frame)
	{
		CHECK(Host.RunLoopFrame() == 1);
	}
}

TEST_CASE("RenderAssets::MaterialRenderProxyDrain::A second loop taking the steps does not drain twice", "[RenderAssets][MaterialInstance]")
{
	FHost First;
	FHost Second;
	CHECK(Second.RunLoopFrame() == 1);
	CHECK(First.RunLoopFrame() == 1);
}

TEST_CASE("RenderAssets::MaterialRenderProxyDrain::A commandlet drains once per ticker frame", "[RenderAssets][MaterialInstance]")
{
	FHost Host;
	CHECK(Host.RunCommandletFrame() == 1);
	CHECK(Host.RunCommandletFrame() == 1);
}

TEST_CASE("RenderAssets::MaterialRenderProxyDrain::Frames of both kinds in a row drain once each", "[RenderAssets][MaterialInstance]")
{
	FHost Host;
	CHECK(Host.RunLoopFrame() == 1);
	CHECK(Host.RunCommandletFrame() == 1);
	CHECK(Host.RunLoopFrame() == 1);
	CHECK(Host.RunLoopFrame() == 1);
	CHECK(Host.RunCommandletFrame() == 1);
}

} // namespace UE::RenderAssets::Tests::MaterialRenderProxyDrain

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
