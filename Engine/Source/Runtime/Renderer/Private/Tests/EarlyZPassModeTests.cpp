// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ComponentRecreateRenderStateContext.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "HAL/Event.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"
#include "PrimitiveSceneInfo.h"
#include "RenderGraphBuilder.h"
#include "RenderingThread.h"
#include "RenderUtils.h"
#include "ScenePrivate.h"
#include "StateStream/StateStreamGameInterface.h"
#include "StaticMeshes/StaticMeshSceneExtension.h"
#include "Tests/AutomationCommon.h"
#include "UObject/StrongObjectPtr.h"

#if WITH_DEV_AUTOMATION_TESTS && !UE_BUILD_SHIPPING

namespace UE::MeshPassSettingsTests
{
	/** Returns whether two arrays of unique elements hold the same elements, in any order. */
	template<typename ElementType>
	bool HaveSameElements(const TArray<ElementType>& A, const TArray<ElementType>& B)
	{
		if (A.Num() != B.Num())
		{
			return false;
		}
		for (const ElementType& Element : A)
		{
			if (!B.Contains(Element))
			{
				return false;
			}
		}
		return true;
	}

	/** The parts of a primitive's cached mesh draw commands that the mesh pass settings change. */
	struct FCachedCommands
	{
		bool bHasPrimitive = false;
		int32 NumDepthPass = 0;
		int32 NumVelocity = 0;
		TArray<const FRHIDepthStencilState*> BasePassDepthStencilStates;
		/** The base pass sort key depends on the early Z mode. */
		TArray<uint64> BasePassSortKeys;

		bool operator==(const FCachedCommands& Other) const
		{
			return bHasPrimitive == Other.bHasPrimitive
				&& NumDepthPass == Other.NumDepthPass
				&& NumVelocity == Other.NumVelocity
				&& HaveSameElements(BasePassDepthStencilStates, Other.BasePassDepthStencilStates)
				&& HaveSameElements(BasePassSortKeys, Other.BasePassSortKeys);
		}

		FString ToString() const
		{
			FString SortKeys;
			for (uint64 SortKey : BasePassSortKeys)
			{
				SortKeys += FString::Printf(TEXT(" %llx"), SortKey);
			}
			return FString::Printf(TEXT("primitive %d, depth pass %d, velocity %d, base pass depth stencil states %d, base pass sort keys%s"),
				bHasPrimitive, NumDepthPass, NumVelocity, BasePassDepthStencilStates.Num(), *SortKeys);
		}
	};

	/** Processes pending scene updates, then reads the primitive's cached mesh draw commands. */
	FCachedCommands UpdateSceneAndReadCachedCommands(FScene* Scene, FPrimitiveComponentId ComponentId)
	{
		FCachedCommands Result;
		UE::RenderCommandPipe::FSyncScope SyncScope;
		ENQUEUE_SCENE_UPDATE(MeshPassSettingsReadCachedCommands, Scene)(
			[Scene, ComponentId, &Result](FRHICommandListImmediate& RHICmdList)
		{
			// The reads below are unsynchronized root accesses, so the update's tasks must be waited (scope closed) first.
			{
				FRDGBuilder GraphBuilder(RHICmdList);
				SceneData::FSyncScope SceneDataSyncScope(SceneData::FDependencyManager::GetGlobal());
				Scene->UpdateAllPrimitiveSceneInfos(GraphBuilder, EUpdateAllPrimitiveSceneInfosAsyncOps::None);
				GraphBuilder.Execute();
			}

			const FPrimitiveSceneInfo* SceneInfo = Scene->GetPrimitiveSceneInfo(ComponentId);
			if (!SceneInfo)
			{
				return;
			}
			Result.bHasPrimitive = true;

			const FStaticMeshSceneExtension& StaticMeshExtension = Scene->GetExtension<FStaticMeshSceneExtension>();
			const auto CommandInfos = StaticMeshExtension.GetStaticMeshCommandInfos().GetReadView();
			const FGraphicsMinimalPipelineStateSet LocalPipelineStates;
			for (const FCachedMeshDrawCommandInfo& CommandInfo : CommandInfos[SceneInfo->GetSceneDataId()].CommandInfos)
			{
				if (CommandInfo.MeshPass == EMeshPass::DepthPass)
				{
					++Result.NumDepthPass;
				}
				else if (CommandInfo.MeshPass == EMeshPass::Velocity)
				{
					++Result.NumVelocity;
				}
				else if (CommandInfo.MeshPass == EMeshPass::BasePass)
				{
					Result.BasePassSortKeys.AddUnique(CommandInfo.SortKey.PackedData);
					if (CommandInfo.StateBucketId != INDEX_NONE)
					{
						const FMeshDrawCommand& MeshDrawCommand = StaticMeshExtension.GetStateBuckets(EMeshPass::BasePass).GetByElementId(CommandInfo.StateBucketId).Key;
						Result.BasePassDepthStencilStates.AddUnique(MeshDrawCommand.CachedPipelineId.GetPipelineState(LocalPipelineStates).DepthStencilState);
					}
				}
			}
		});
		FlushRenderingCommands();
		return Result;
	}

	/** Returns whether the scene's render thread mesh pass settings match the current console variables. */
	bool AreMeshPassSettingsCurrent(const FScene* Scene)
	{
		bool bCurrent = false;
		ENQUEUE_RENDER_COMMAND(MeshPassSettingsReadSettings)(
			[Scene, &bCurrent](FRHICommandListBase&)
		{
			bCurrent = Scene->GetMeshPassSettings() == FMeshPassSettings::Compute(Scene->GetShaderPlatform(), Scene->GetFeatureLevel());
		});
		FlushRenderingCommands();
		return bCurrent;
	}

	/** Counts global render state recreates while alive. */
	struct FRecreateCounter
	{
		FRecreateCounter()
		{
			Handle = FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextCreated().AddLambda([this]()
			{
				++Count;
			});
		}

		~FRecreateCounter()
		{
			FGlobalComponentRecreateRenderStateContext::OnGlobalComponentRecreateRenderStateContextCreated().Remove(Handle);
		}

		UE_NONCOPYABLE(FRecreateCounter);

		FDelegateHandle Handle;
		int32 Count = 0;
	};

	/** Overrides a console variable and runs the console variable sinks, as a frame does. Restores the variable when destroyed. */
	struct FScopedSettingCVar
	{
		explicit FScopedSettingCVar(IConsoleVariable* InCVar)
			: CVar(InCVar)
			, OriginalValue(InCVar->GetInt())
			, OriginalSetBy(EConsoleVariableFlags(InCVar->GetFlags() & ECVF_SetByMask))
			// Only the interactive console outranks SetByTemp, so a value set from there is overwritten and restored at console priority.
			, bOverrideConsole(OriginalSetBy > ECVF_SetByTemp)
		{
		}

		~FScopedSettingCVar()
		{
			Restore();
		}

		UE_NONCOPYABLE(FScopedSettingCVar);

		/** Without the sinks, the scene doesn't see the change. */
		void Set(int32 Value, bool bRunSinks = true)
		{
			bChanged = true;
			bRanSinks |= bRunSinks;
			if (bOverrideConsole)
			{
				CVar->Set(Value, OriginalSetBy);
			}
			else
			{
				CVar->Set(Value, ECVF_SetByTemp, TEXT("MeshPassSettingsTest"));
			}
			if (bRunSinks)
			{
				IConsoleManager::Get().CallAllConsoleVariableSinks();
			}
		}

		// Tagged SetByTemp writes are unset, restoring both the value and its set-by priority.
		void Restore()
		{
			if (!bChanged)
			{
				return;
			}
			bChanged = false;
			if (bOverrideConsole)
			{
				CVar->Set(OriginalValue, OriginalSetBy);
			}
			else
			{
				CVar->Unset(ECVF_SetByTemp, TEXT("MeshPassSettingsTest"));
			}
			if (bRanSinks)
			{
				bRanSinks = false;
				IConsoleManager::Get().CallAllConsoleVariableSinks();
			}
		}

		IConsoleVariable* CVar = nullptr;
		int32 OriginalValue = 0;
		EConsoleVariableFlags OriginalSetBy = ECVF_SetByConstructor;
		bool bOverrideConsole = false;
		bool bChanged = false;
		bool bRanSinks = false;
	};

	/** A setting that changes the scene's mesh pass settings on this platform, and what it changes. */
	struct FSettingChange
	{
		IConsoleVariable* CVar = nullptr;
		int32 ChangedValue = 0;
		EComponentMobility::Type Mobility = EComponentMobility::Static;
		/** Part of the cube's cached commands that changes; null when only the settings change. */
		const TCHAR* ChangedPart = nullptr;
	};

	FMeshPassSettings ComputeSettings(const FScene* Scene)
	{
		return FMeshPassSettings::Compute(Scene->GetShaderPlatform(), Scene->GetFeatureLevel());
	}

	/** Returns the first value of the console variable, other than its current one, for which the settings differ (bDiffer) or not from the current ones. */
	TOptional<int32> FindValue(const FScene* Scene, IConsoleVariable* CVar, TConstArrayView<int32> CandidateValues, bool bDiffer)
	{
		const FMeshPassSettings OriginalSettings = ComputeSettings(Scene);
		FScopedSettingCVar ScopedCVar(CVar);
		for (int32 CandidateValue : CandidateValues)
		{
			if (CandidateValue == ScopedCVar.OriginalValue)
			{
				continue;
			}
			ScopedCVar.Set(CandidateValue, false);
			const bool bSettingsDiffer = ComputeSettings(Scene) != OriginalSettings;
			if (bSettingsDiffer == bDiffer)
			{
				return CandidateValue;
			}
		}
		return {};
	}

	TOptional<FSettingChange> FindSettingChange(const FScene* Scene)
	{
		FSettingChange Change;
		const TCHAR* CVarName = nullptr;
		TArray<int32> CandidateValues;
		if (Scene->GetShadingPath() == EShadingPath::Mobile)
		{
			// Mobile caches velocity commands only for temporal anti-aliasing, and only for movable primitives.
			CVarName = TEXT("r.Mobile.AntiAliasing");
			CandidateValues = { 0, 1, 2, 3 };
			Change.Mobility = EComponentMobility::Movable;
			Change.ChangedPart = TEXT("velocity");
		}
		else if (ShouldForceFullDepthPass(Scene->GetShaderPlatform()))
		{
			CVarName = TEXT("r.BasePassWriteDepthEvenWithFullPrepass");
			CandidateValues = { 0, 1 };
			Change.ChangedPart = TEXT("base pass depth stencil state");
		}
		else
		{
			// Without a forced full prepass an opaque cube is cached for the depth pass under every mode, so only the settings change.
			CVarName = TEXT("r.EarlyZPass");
			CandidateValues = { 0, 1, 2, 3 };
		}

		Change.CVar = IConsoleManager::Get().FindConsoleVariable(CVarName);
		if (!Change.CVar)
		{
			return {};
		}
		const TOptional<int32> Value = FindValue(Scene, Change.CVar, CandidateValues, true);
		if (!Value.IsSet())
		{
			return {};
		}
		Change.ChangedValue = Value.GetValue();
		return Change;
	}

	/** A cube registered in a world for the duration of a test. */
	struct FScopedCube
	{
		FScopedCube(UWorld* World, EComponentMobility::Type Mobility)
		{
			UStaticMesh* Cube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
			if (!Cube)
			{
				return;
			}
			Component.Reset(NewObject<UStaticMeshComponent>(World, NAME_None, RF_Transient));
			Component->SetMobility(Mobility);
			Component->SetCollisionEnabled(ECollisionEnabled::NoCollision);
			Component->SetCanEverAffectNavigation(false);
			Component->bDisallowNanite = true;
			Component->SetStaticMesh(Cube);
			Component->RegisterComponentWithWorld(World);
		}

		~FScopedCube()
		{
			if (Component)
			{
				Component->DestroyComponent();
				FlushRenderingCommands();
			}
		}

		UE_NONCOPYABLE(FScopedCube);

		bool IsValid() const
		{
			return Component && Component->IsRenderStateCreated();
		}

		FCachedCommands Read(FScene* Scene) const
		{
			return UpdateSceneAndReadCachedCommands(Scene, Component->GetPrimitiveSceneId());
		}

		/** Destroys the render state and caches it again, under the scene's current settings. */
		FCachedCommands RecreateAndRead(FScene* Scene) const
		{
			Component->RecreateRenderState_Concurrent();
			return Read(Scene);
		}

		TStrongObjectPtr<UStaticMeshComponent> Component;
	};

	FScene* GetTestScene(FAutomationTestBase& Test)
	{
		UWorld* World = AutomationCommon::GetAnyGameWorld();
		FScene* Scene = World && World->Scene ? World->Scene->GetRenderScene() : nullptr;
		if (!Scene)
		{
			Test.AddError(TEXT("Needs a game world with a scene, run with -game"));
		}
		return Scene;
	}

	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EngineFilter | EAutomationTestFlags::ClientContext | EAutomationTestFlags::NonNullRHI;
}

/**
 * Changing a setting that the mesh pass settings derive from applies the new settings to the scene and rebuilds every cached mesh draw
 * command with them before the next frame. Restoring the setting rebuilds the original commands.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshPassSettingsChangeRebuildsCachedCommandsTest, "System.Renderer.MeshPassSettings.ChangeRebuildsCachedCommands", UE::MeshPassSettingsTests::TestFlags)
bool FMeshPassSettingsChangeRebuildsCachedCommandsTest::RunTest(const FString& Parameters)
{
	using namespace UE::MeshPassSettingsTests;

	FScene* Scene = GetTestScene(*this);
	if (!Scene)
	{
		return false;
	}

	const TOptional<FSettingChange> Change = FindSettingChange(Scene);
	if (!Change.IsSet())
	{
		AddInfo(TEXT("No setting changes the mesh pass settings on this platform, nothing to test"));
		return true;
	}

	FScopedCube Cube(Scene->GetWorld(), Change->Mobility);
	if (!TestTrue(TEXT("Cube has render state"), Cube.IsValid()))
	{
		return false;
	}
	const FCachedCommands Original = Cube.Read(Scene);
	TestTrue(TEXT("The cube is in the scene"), Original.bHasPrimitive);

	FScopedSettingCVar ScopedCVar(Change->CVar);
	{
		FRecreateCounter Recreates;
		ScopedCVar.Set(Change->ChangedValue);
		TestEqual(TEXT("A change recreates render states once"), Recreates.Count, 1);
	}
	TestFalse(TEXT("The scene has applied the change"), Scene->HaveMeshPassSettingsChanged());
	TestTrue(TEXT("The render thread settings follow"), AreMeshPassSettingsCurrent(Scene));

	const FCachedCommands Changed = Cube.Read(Scene);
	TestTrue(TEXT("The cube is still in the scene after the recreate"), Changed.bHasPrimitive);
	const FCachedCommands Fresh = Cube.RecreateAndRead(Scene);
	TestTrue(*FString::Printf(TEXT("The rebuilt commands match a primitive cached with the new settings (%s / %s)"), *Changed.ToString(), *Fresh.ToString()), Changed == Fresh);
	if (Change->ChangedPart)
	{
		TestFalse(*FString::Printf(TEXT("The cached commands are rebuilt with the change, %s differs (%s / %s)"), Change->ChangedPart, *Original.ToString(), *Changed.ToString()), Changed == Original);
	}

	ScopedCVar.Restore();
	TestTrue(TEXT("The render thread settings are restored"), AreMeshPassSettingsCurrent(Scene));
	const FCachedCommands Restored = Cube.Read(Scene);
	TestTrue(*FString::Printf(TEXT("Restoring the setting rebuilds the original commands (%s / %s)"), *Original.ToString(), *Restored.ToString()), Restored == Original);
	return true;
}

/** A setting change that leaves the mesh pass settings as they are does not recreate render states. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshPassSettingsUnchangedDoesNotRecreateTest, "System.Renderer.MeshPassSettings.UnchangedSettingsDoNotRecreate", UE::MeshPassSettingsTests::TestFlags)
bool FMeshPassSettingsUnchangedDoesNotRecreateTest::RunTest(const FString& Parameters)
{
	using namespace UE::MeshPassSettingsTests;

	FScene* Scene = GetTestScene(*this);
	if (!Scene)
	{
		return false;
	}

	{
		FRecreateCounter Recreates;
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		TestEqual(TEXT("Running the sinks without a change does not recreate render states"), Recreates.Count, 0);
	}

	const TCHAR* CVarNames[] = { TEXT("r.EarlyZPass"), TEXT("r.BasePassWriteDepthEvenWithFullPrepass"), TEXT("r.Mobile.AntiAliasing"), TEXT("r.AntiAliasingMethod") };
	const int32 CandidateValues[] = { 0, 1, 2, 3, 4 };
	for (const TCHAR* CVarName : CVarNames)
	{
		IConsoleVariable* CVar = IConsoleManager::Get().FindConsoleVariable(CVarName);
		const TOptional<int32> Value = CVar ? FindValue(Scene, CVar, CandidateValues, false) : TOptional<int32>();
		if (Value.IsSet())
		{
			FScopedSettingCVar ScopedCVar(CVar);
			FRecreateCounter Recreates;
			ScopedCVar.Set(Value.GetValue());
			TestEqual(*FString::Printf(TEXT("%s %d leaves the settings unchanged and does not recreate render states"), CVarName, Value.GetValue()), Recreates.Count, 0);
			return true;
		}
	}

	AddInfo(TEXT("Every setting change changes the mesh pass settings on this platform, only the unchanged sink run is tested"));
	return true;
}

/** Changing a setting and changing it back in the next sink run applies both changes. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshPassSettingsChangeBackTest, "System.Renderer.MeshPassSettings.ChangeBackApplies", UE::MeshPassSettingsTests::TestFlags)
bool FMeshPassSettingsChangeBackTest::RunTest(const FString& Parameters)
{
	using namespace UE::MeshPassSettingsTests;

	FScene* Scene = GetTestScene(*this);
	if (!Scene)
	{
		return false;
	}

	const TOptional<FSettingChange> Change = FindSettingChange(Scene);
	if (!Change.IsSet())
	{
		AddInfo(TEXT("No setting changes the mesh pass settings on this platform, nothing to test"));
		return true;
	}

	FScopedSettingCVar ScopedCVar(Change->CVar);
	FRecreateCounter Recreates;
	ScopedCVar.Set(Change->ChangedValue);
	TestTrue(TEXT("The change applies"), AreMeshPassSettingsCurrent(Scene));
	ScopedCVar.Restore();
	TestTrue(TEXT("The change back applies"), AreMeshPassSettingsCurrent(Scene));
	TestEqual(TEXT("Both changes recreate render states"), Recreates.Count, 2);
	return true;
}

/**
 * Renderers read the mesh pass settings on the render thread for their whole frame, so applying new settings must not change them under a
 * render command that is already running; they land in order, after that command.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMeshPassSettingsApplyIsOrderedTest, "System.Renderer.MeshPassSettings.ApplyIsOrderedWithRenderCommands", UE::MeshPassSettingsTests::TestFlags)
bool FMeshPassSettingsApplyIsOrderedTest::RunTest(const FString& Parameters)
{
	using namespace UE::MeshPassSettingsTests;

	FScene* Scene = GetTestScene(*this);
	if (!Scene)
	{
		return false;
	}

	if (!GIsThreadedRendering)
	{
		AddInfo(TEXT("Skipped: needs a rendering thread to hold a render command open"));
		return true;
	}

	const TOptional<FSettingChange> Change = FindSettingChange(Scene);
	if (!Change.IsSet())
	{
		AddInfo(TEXT("No setting changes the mesh pass settings on this platform, nothing to test"));
		return true;
	}

	// The console variable sinks run every frame, so the scene is current with the settings when the test starts.
	const FMeshPassSettings Before = ComputeSettings(Scene);

	// The sinks are not run: a render state recreate flushes rendering commands, which can't happen while a command is held open.
	FScopedSettingCVar ScopedCVar(Change->CVar);
	ScopedCVar.Set(Change->ChangedValue, false);
	const FMeshPassSettings Expected = ComputeSettings(Scene);

	FEventRef CommandStarted;
	FEventRef ApplyDone;
	FMeshPassSettings InCommandBefore;
	FMeshPassSettings InCommandAfter;
	bool bApplyObserved = false;
	const FScene* ScenePtr = Scene;
	FEvent* CommandStartedPtr = CommandStarted.Get();
	FEvent* ApplyDonePtr = ApplyDone.Get();
	ENQUEUE_RENDER_COMMAND(MeshPassSettingsHoldCommand)(
		[ScenePtr, CommandStartedPtr, ApplyDonePtr, &InCommandBefore, &InCommandAfter, &bApplyObserved](FRHICommandListBase&)
	{
		InCommandBefore = ScenePtr->GetMeshPassSettings();
		CommandStartedPtr->Trigger();
		bApplyObserved = ApplyDonePtr->Wait(FTimespan::FromSeconds(30));
		InCommandAfter = ScenePtr->GetMeshPassSettings();
	});

	const bool bCommandStarted = CommandStarted->Wait(FTimespan::FromSeconds(30));
	Scene->ApplyMeshPassSettings();
	ApplyDone->Trigger();
	const bool bAppliedAfter = AreMeshPassSettingsCurrent(Scene);

	ScopedCVar.Restore();
	Scene->ApplyMeshPassSettings();
	FlushRenderingCommands();

	TestTrue(TEXT("The render command started"), bCommandStarted);
	TestTrue(TEXT("The render command stayed open across the apply"), bApplyObserved);
	TestFalse(TEXT("The change changes the settings"), Expected == Before);
	TestTrue(TEXT("The settings are unchanged while a render command runs"), InCommandBefore == InCommandAfter);
	TestTrue(TEXT("The running render command sees the old settings"), InCommandBefore == Before);
	TestTrue(TEXT("The apply lands after the running render command"), bAppliedAfter);
	TestTrue(TEXT("The settings are restored"), AreMeshPassSettingsCurrent(Scene));
	return true;
}

#endif
