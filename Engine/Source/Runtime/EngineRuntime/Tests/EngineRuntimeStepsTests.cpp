// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// EngineRuntime's registered steps against stand-ins for the launch's rows under the shared ids. The first row requests
// exit, so the plan resolves and nothing of it runs: these tests read where EngineRuntime's steps landed, not what they do.

#if WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION

#include "Algo/Count.h"
#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "MainLoop.h"
#include "MainLoopStepIds.h"
#include "Misc/StringBuilder.h"

#include "TestHarness.h"

namespace UE::EngineRuntime::Tests
{

using namespace UE::MainLoop;

static void Stub(FContext&)
{
}

static void StopBeforeRendering(FContext& Context)
{
	Context.RequestExit(TEXT("Only the plan"), 0);
}

inline constexpr FStepId Early("EngineRuntimeTests.Early");
inline constexpr FStepId Stop("EngineRuntimeTests.Stop");
inline constexpr FStepId HMDDevicePreInit("EngineRuntimeTests.HMDDevicePreInit");
inline constexpr FStepId ShaderCompilingManager("EngineRuntimeTests.ShaderCompilingManager");
inline constexpr FStepId BeginGlobalShaders("EngineRuntimeTests.BeginGlobalShaders");
inline constexpr FStepId GlobalShadersLoaded("EngineRuntimeTests.GlobalShadersLoaded");
inline constexpr FStepId MoviePlayer("EngineRuntimeTests.MoviePlayer");
// EngineRuntime's own id for the hand-off after the RHI starts, which no other module names.
inline constexpr FStepId RHIInitialized("EngineRuntime.RHIInitialized");

// The rows of the launch's rendering table that EngineRuntime's steps order against, top to bottom as the launch has them.
static const FStep GLaunchLikeSteps[] =
{
	{ .Id = Stop, .Function = StopBeforeRendering },
	{ .Id = HMDDevicePreInit, .Function = Stub },
	{ .Id = Steps::DynamicRHI, .Function = Stub },
	{ .Id = Steps::PipelineStateCache, .Function = Stub },
	{ .Id = Steps::RenderUtils, .Function = Stub },
	{ .Id = Steps::ShaderCodeLibrary, .Function = Stub },
	{ .Id = ShaderCompilingManager, .Function = Stub },
	{ .Id = Steps::ShaderTypes, .Function = Stub },
	// A host without Engine has it, and its global shader step requires it.
	{ .Id = Steps::UniformBufferStructs, .Function = Stub },
	{ .Id = BeginGlobalShaders, .Function = Stub, .Before = { Steps::GlobalShaders } },
	{ .Id = GlobalShadersLoaded, .Function = Stub, .Requires = { Steps::GlobalShaders } },
	{ .Id = MoviePlayer, .Function = Stub },
};

// The ids of the init plan, in order.
static TArray<FString> GetInitPlan(const FLoop& Loop)
{
	TStringBuilder<4096> Plan;
	Loop.DumpPlan(Plan);
	TArray<FString> Lines;
	FString(Plan.ToView()).ParseIntoArrayLines(Lines);
	TArray<FString> Ids;
	bool bInit = false;
	for (FStringView Line : Lines)
	{
		if (!Line.StartsWith(TEXT(' ')))
		{
			bInit = Line == TEXTVIEW("Init");
			continue;
		}
		if (bInit)
		{
			// "  NN Id  ..."
			FStringView Rest = Line.TrimStart();
			Rest = Rest.RightChop(Rest.Find(TEXTVIEW(" ")) + 1).TrimStart();
			Ids.Emplace(Rest.Left(Rest.Find(TEXTVIEW(" "))));
		}
	}
	return Ids;
}

static int32 Count(const TArray<FString>& Plan, FStepId Id)
{
	return Algo::Count(Plan, FString(Id.Name));
}

static int32 Position(const TArray<FString>& Plan, FStepId Id)
{
	return Plan.IndexOfByKey(FString(Id.Name));
}

// Catches: the global shader map loading twice, not at all, or before what it needs, and the hand-off to scalability
// moving away from right after the RHI starts
TEST_CASE("EngineRuntime::Steps::They join the launch's rows once, in their place", "[EngineRuntime][Steps]")
{
	FContext Context;
	FLoop Loop(Context);
	// As the launch does: registered steps first, then the steps before the RHI, then the rendering table.
	Loop.AddRegistered();
	Loop.Add({ .Id = Early, .Function = Stub });
	Loop.Require({ Early });
	REQUIRE(Loop.Init());
	CHECK(Count(GetInitPlan(Loop), Steps::GlobalShaders) == 0);

	Loop.Add(GLaunchLikeSteps);
	for (const FStep& Step : GLaunchLikeSteps)
	{
		Loop.Require({ Step.Id });
	}
	CHECK_FALSE(Loop.Init());
	CHECK(Context.GetExitCode() == 0);

	const TArray<FString> Plan = GetInitPlan(Loop);
	INFO(FString::Join(Plan, TEXT(" ")));
	REQUIRE(Count(Plan, Steps::GlobalShaders) == 1);
	const int32 GlobalShaders = Position(Plan, Steps::GlobalShaders);
	CHECK(Position(Plan, Steps::ShaderTypes) < GlobalShaders);
	CHECK(Position(Plan, Steps::ShaderCodeLibrary) < GlobalShaders);
	CHECK(Position(Plan, Steps::RenderUtils) < GlobalShaders);
	CHECK(Position(Plan, Steps::UniformBufferStructs) < GlobalShaders);
	CHECK(Position(Plan, BeginGlobalShaders) == GlobalShaders - 1);
	CHECK(Position(Plan, GlobalShadersLoaded) == GlobalShaders + 1);
	// Nothing the launch has above it moves down, and nothing below moves up.
	CHECK(Position(Plan, HMDDevicePreInit) < Position(Plan, Steps::DynamicRHI));
	CHECK(Position(Plan, MoviePlayer) == GlobalShaders + 2);

#if WITH_EDITOR
	REQUIRE(Count(Plan, RHIInitialized) == 1);
	CHECK(Position(Plan, RHIInitialized) == Position(Plan, Steps::DynamicRHI) + 1);
	CHECK(Position(Plan, Steps::PipelineStateCache) == Position(Plan, RHIInitialized) + 1);
#endif
}

// Catches: the global shader map load joining a loop that starts no RHI, such as a cook that adds the shader steps
TEST_CASE("EngineRuntime::Steps::They stay out of a loop without what they require", "[EngineRuntime][Steps]")
{
	FContext Context;
	FLoop Loop(Context);
	Loop.AddRegistered();
	// The shader code library needs an RHI that this loop never adds.
	Loop.Add({ .Id = Steps::ShaderTypes, .Function = Stub });
	Loop.Add({ .Id = Steps::UniformBufferStructs, .Function = Stub });
	Loop.Add({ .Id = Steps::RenderUtils, .Function = Stub });
	Loop.Add({ .Id = Steps::ShaderCodeLibrary, .Function = Stub, .Requires = { Steps::DynamicRHI } });
	Loop.Require({ Steps::ShaderTypes });
	CHECK(Loop.Init());
	CHECK(Context.GetExitCode() == 0);

	const TArray<FString> Plan = GetInitPlan(Loop);
	INFO(FString::Join(Plan, TEXT(" ")));
	CHECK(Count(Plan, Steps::GlobalShaders) == 0);
	CHECK(Count(Plan, RHIInitialized) == 0);

	TStringBuilder<4096> Dump;
	Loop.DumpPlan(Dump);
	CHECK(Dump.ToView().Contains(TEXTVIEW("Waiting")));
}

} // namespace UE::EngineRuntime::Tests

#endif // WITH_LOW_LEVEL_TESTS && UE_LLT_WITH_OWN_TEST_INITIALIZATION
