// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "ComponentRecreateRenderStateContext.h"
#include "ComponentReregisterContext.h"
#include "Components/SceneComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "HAL/IConsoleManager.h"
#include "Light/MassEngineLightFragments.h"
#include "LightEntityComponent.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/Executor.h"
#include "Mass/ProcessingContext.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassPrimitiveRenderStateHelper.h"
#include "Mesh/MassRenderStateHelper.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "RenderingThread.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "SceneInterface.h"
#include "SphereLightEntityComponent.h"
#include "StaticMeshCompiler.h"

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Mass.Editor"

/**
 * UWorld::RecreateScene deletes the FScene the Mass proxies live in.
 * The reregister context around it unregisters every component first, but a Mass proxy is not a component.
 * Without the pre-recreate sweep the deleted scene fails its no-primitives check, and the later refresh reaches it through a stale scene-info pointer.
 * Under a rendering RHI either is fatal on the render thread within the flush that follows the recreate.
 * The sweep is observed through the created tags inside the reregister context, before its own refresh runs, so the test fails without the hook under any RHI.
 * PurgeScene installs a placeholder scene that drops every proxy, so the create pass must skip it until RestoreScene, which PurgedSceneDefersRenderState covers.
 * NullRHI never creates a proxy, so there the tests only observe the created tags.
 */
namespace SceneGraphMassSceneRecreateTests
{
	using namespace SceneGraphTestFixtures;

	/**
	 * The render-state passes, driven through the executor rather than world ticks: the test world does not tick.
	 * The dirty pass is optional, and created up front so it is subscribed before anything signals the entities.
	 */
	struct FRenderStatePasses
	{
		UMassProcessor* SetupProcessor = nullptr;
		UMassProcessor* DirtyUpdateProcessor = nullptr;
		UMassProcessor* CreateProcessor = nullptr;

		/** Reports and returns false when a processor cannot be created. */
		bool Initialize(FAutomationTestBase& Test, FSceneGraphGameWorldFixture& Fixture, const bool bWithDirtyPass)
		{
			SetupProcessor = CreateProcessorByPath(Test, Fixture, TEXT("/Script/MassEngine.MassSetupRenderStateProcessor"));
			if (bWithDirtyPass)
			{
				// Outered to the test world, unlike CreateProcessorByPath, so its subscription targets the world's signal subsystem.
				if (UClass* DirtyUpdateClass = FindObject<UClass>(nullptr, TEXT("/Script/MassEngine.MassRenderStateDirtyUpdateProcessor")))
				{
					DirtyUpdateProcessor = NewObject<UMassProcessor>(Fixture.WorldWrapper.GetTestWorld(), DirtyUpdateClass, NAME_None, RF_Transient);
					DirtyUpdateProcessor->CallInitialize(Fixture.WorldWrapper.GetTestWorld(), Fixture.EntityManager->AsShared());
				}
				else
				{
					Test.AddError(TEXT("Processor class /Script/MassEngine.MassRenderStateDirtyUpdateProcessor was not found"));
				}
			}
			CreateProcessor = CreateProcessorByPath(Test, Fixture, TEXT("/Script/MassEngine.MassCreateRenderStateProcessor"));
			return SetupProcessor != nullptr && CreateProcessor != nullptr && (!bWithDirtyPass || DirtyUpdateProcessor != nullptr);
		}

		/** The production order of the Apply stage: setup, then the dirty pass, then the create pass. */
		void Run(FSceneGraphGameWorldFixture& Fixture) const
		{
			RunProcessor(Fixture, SetupProcessor);
			if (DirtyUpdateProcessor != nullptr)
			{
				RunProcessor(Fixture, DirtyUpdateProcessor);
			}
			RunProcessor(Fixture, CreateProcessor);
		}
	};

	/** Scene-graph entities exercising the mesh and, when Mass presents lights in this editor world, light render-state bindings. */
	struct FScenario
	{
		/** Pinned so the mesh takes the per-entity primitive path, whose create pass leaves a tag the test can observe. */
		FScopedBoolCVar MassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
		FScopedBoolCVar AutoISM{UE::SceneGraphConfig::MassAutoISMRenderingEnabledCVarName, false};
		FScopedBoolCVar MassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
		FSceneGraphGameWorldFixture Fixture;
		FRenderStatePasses Passes;
		verse::entity* MeshEntity = nullptr;
		verse::entity* LightEntity = nullptr;

		/** Editor world with the mesh, the light when Mass presents it, and both passes ready to run, returning false on failure. */
		bool Initialize(FAutomationTestBase& Test)
		{
			if (!Fixture.Initialize(Test, EWorldType::Editor))
			{
				return false;
			}

			if (!Fixture.CreateDetachedMeshChild(Test, MeshEntity))
			{
				return false;
			}
			TArray<TNotNull<verse::entity*>, TInlineAllocator<2>> EntitiesToAdd = { MeshEntity };
			// Add a light only when Mass presents it, since HasCreatedTags and SweepClearedTags assert on FMassLightSceneProxyCreatedTag.
			if (LightPresentsThroughMass())
			{
				if (!Fixture.CreateDetachedChildWith<verse::sphere_light_component>(Test, LightEntity))
				{
					return false;
				}
				EntitiesToAdd.Add(LightEntity);
			}
			else
			{
				Test.AddInfo(TEXT("Editor light icon is off: sphere light uses proxy actor and is omitted from Mass render-state checks"));
			}
			if (!Fixture.RootEntity->AddEntitiesNative(EntitiesToAdd))
			{
				Test.AddError(TEXT("Adding the entities to the scene failed"));
				return false;
			}

			if (!Passes.Initialize(Test, Fixture, /*bWithDirtyPass*/false))
			{
				return false;
			}

			// Said out loud so a green NullRHI run is not read as proof that the proxies left the scene.
			if (!FApp::CanEverRender())
			{
				Test.AddInfo(TEXT("No rendering RHI: no proxy is ever created, so only the created tags are observed and the scene checks cannot fire"));
			}
			return true;
		}

		UWorld* GetWorld() const
		{
			return Fixture.WorldWrapper.GetTestWorld();
		}

		void RunCreatePasses()
		{
			Passes.Run(Fixture);
		}

		/** Whether the light presents through Mass in this editor world. */
		static bool LightPresentsThroughMass()
		{
			return UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere);
		}

		/** Whether every kind's create pass has tagged its entity, which is all NullRHI lets the test observe. */
		bool HasCreatedTags() const
		{
			const FMassEntityView MeshView = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
			if (!MeshView.IsValid() || !MeshView.HasTag<FMassSceneProxyCreatedTag>())
			{
				return false;
			}
			if (LightEntity == nullptr)
			{
				return true;
			}
			const FMassEntityView LightView = UE::SceneGraphAPI::Mass::GetEntityView(LightEntity);
			return LightView.IsValid() && LightView.HasTag<FMassLightSceneProxyCreatedTag>();
		}

		/** Whether the active entities are live in Mass with no kind's created tag, the state a skipped create pass leaves them in. */
		bool HasNoCreatedTags() const
		{
			const FMassEntityView MeshView = UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity);
			if (!MeshView.IsValid() || MeshView.HasTag<FMassSceneProxyCreatedTag>())
			{
				return false;
			}
			if (LightEntity == nullptr)
			{
				return true;
			}
			const FMassEntityView LightView = UE::SceneGraphAPI::Mass::GetEntityView(LightEntity);
			return LightView.IsValid() && !LightView.HasTag<FMassLightSceneProxyCreatedTag>();
		}

		/** The Mass entities behind the active scene-graph entities at the time of the call. */
		struct FMassHandles
		{
			FMassEntityHandle Mesh;
			FMassEntityHandle Light;
		};

		/**
		 * The reregister context around a scene recreation takes the scene-graph entities out of the scene, which consumes their scene-graph state at once
		 * but only defers the destruction of their Mass entities.
		 * Inside the context GetEntityView is therefore unset while the Mass entities still carry the proxies, so the sweep is observed through these handles.
		 */
		FMassHandles CaptureMassHandles() const
		{
			const FMassEntityHandle LightHandle = LightEntity != nullptr
				? UE::SceneGraphAPI::Mass::GetEntityView(LightEntity).GetEntity()
				: FMassEntityHandle();
			return { UE::SceneGraphAPI::Mass::GetEntityView(MeshEntity).GetEntity(), LightHandle };
		}

		/**
		 * Whether the pre-recreate sweep cleared the tags it can clear on the captured Mass entities.
		 * The light kind clears its tag whether or not a proxy existed.
		 * The primitive kinds clear theirs when a proxy was destroyed or when the create pass gated the primitive out,
		 * which is every primitive under NullRHI, so the check holds under any RHI.
		 */
		bool SweepClearedTags(const FMassHandles& Handles) const
		{
			const FMassEntityView MeshView = FMassEntityView::TryMakeView(*Fixture.EntityManager, Handles.Mesh);
			if (!MeshView.IsSet() || MeshView.HasTag<FMassSceneProxyCreatedTag>())
			{
				return false;
			}
			if (LightEntity == nullptr)
			{
				return true;
			}
			const FMassEntityView LightView = FMassEntityView::TryMakeView(*Fixture.EntityManager, Handles.Light);
			return LightView.IsSet() && !LightView.HasTag<FMassLightSceneProxyCreatedTag>();
		}
	};
} // namespace SceneGraphMassSceneRecreateTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassSceneRecreateRebuildsRenderStateTest, UE_TEST_NAME_ROOT ".RecreateSceneRebuildsRenderState"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassSceneRecreateRebuildsRenderStateTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphMassSceneRecreateTests;

	FScenario Scenario;
	if (!Scenario.Initialize(*this))
	{
		return false;
	}

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran before the recreate"), Scenario.HasCreatedTags());
	const FScenario::FMassHandles Handles = Scenario.CaptureMassHandles();

	// The production sequence: every RecreateScene caller wraps it in the reregister context, whose destruction runs the refresh sweep.
	// A bare RecreateScene would also trip FScene::Release's once-per-process ensure on the still-registered components of the test world.
	{
		FGlobalComponentReregisterContext ReregisterContext;
		Scenario.GetWorld()->RecreateScene();
		// Checked before the context's exit sweep runs, so only the entry sweep or the pre-recreate sweep can have cleared the tags.
		UTEST_TRUE(TEXT("The pre-recreate sweep cleared the created tags while the old scene was still there"), Scenario.SweepClearedTags(Handles));
	}
	// The old scene is deleted on the render thread, so its no-primitives check fires there rather than on return.
	FlushRenderingCommands();

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran again into the new scene"), Scenario.HasCreatedTags());

	UTEST_TRUE(TEXT("Destroying the world succeeds"), Scenario.Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassPurgedSceneDefersRenderStateTest, UE_TEST_NAME_ROOT ".PurgedSceneDefersRenderState"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassPurgedSceneDefersRenderStateTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphMassSceneRecreateTests;

	// PurgeScene is a no-op unless the CVar is on, and only an editor-type world accepts it.
	FScopedIntCVar PurgeEditorScene{TEXT("r.PurgeEditorSceneDuringPIE"), 1};
	FScenario Scenario;
	if (!Scenario.Initialize(*this))
	{
		return false;
	}

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran before the purge"), Scenario.HasCreatedTags());

	UWorld* World = Scenario.GetWorld();
	World->PurgeScene();
	// A failed check below must not leave the world purged.
	ON_SCOPE_EXIT
	{
		if (World->bPurgedScene)
		{
			World->RestoreScene();
			FlushRenderingCommands();
		}
	};
	FlushRenderingCommands();
	UTEST_TRUE(TEXT("The world records the purge"), World->bPurgedScene);
	UTEST_NOT_NULL(TEXT("A purged world keeps a placeholder scene"), World->Scene);
	UTEST_NULL(TEXT("The placeholder has no render scene"), World->Scene->GetRenderScene());

	// A placeholder scene drops every proxy it is handed, so the create pass must leave the entities alone until the scene is restored.
	// The reregister context inside PurgeScene re-adds the scene-graph entities, so these are fresh Mass entities with no created tag yet.
	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("The create pass skips a purged scene"), Scenario.HasNoCreatedTags());

	World->RestoreScene();
	FlushRenderingCommands();
	UTEST_FALSE(TEXT("The world records the restore"), World->bPurgedScene);

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran into the restored scene"), Scenario.HasCreatedTags());

	UTEST_TRUE(TEXT("Destroying the world succeeds"), Scenario.Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

/**
 * A global component sweep destroys every component's render state in its constructor and recreates it in its destructor.
 * Mass proxies are not components, so a hook takes them down, and it must run when the sweep starts rather than when it ends.
 * The constructor's scene update runs with the components gone, so a change they were hiding re-caches every remaining primitive.
 * The material editor's Apply deletes the material render proxy the Mass mesh batches still point at before it opens such a sweep.
 * Observed inside the context, before its destructor runs, so only a hook on the context's creation can have cleared the tags.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassGlobalRecreateTearsDownOnEntryTest, UE_TEST_NAME_ROOT ".GlobalRecreateContextTearsDownRenderStateOnEntry"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassGlobalRecreateTearsDownOnEntryTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphMassSceneRecreateTests;

	// The context is a no-op without a rendering RHI, so there is nothing to observe.
	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("No rendering RHI: FGlobalComponentRecreateRenderStateContext does nothing, so the test is skipped"));
		return true;
	}

	FScenario Scenario;
	if (!Scenario.Initialize(*this))
	{
		return false;
	}

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran before the sweep"), Scenario.HasCreatedTags());
	const FScenario::FMassHandles Handles = Scenario.CaptureMassHandles();

	{
		FGlobalComponentRecreateRenderStateContext RecreateContext;
		UTEST_TRUE(TEXT("Entering the recreate context took the Mass render state down with the components"), Scenario.SweepClearedTags(Handles));
	}
	FlushRenderingCommands();

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran again after the sweep"), Scenario.HasCreatedTags());

	UTEST_TRUE(TEXT("Destroying the world succeeds"), Scenario.Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

/**
 * Same contract for the reregister sweep, which unregisters every component in its constructor.
 * Its constructor runs under any RHI, and the light kind clears its tag whether or not a proxy existed.
 * This one is therefore observable under NullRHI as well.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassGlobalReregisterTearsDownOnEntryTest, UE_TEST_NAME_ROOT ".GlobalReregisterContextTearsDownRenderStateOnEntry"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassGlobalReregisterTearsDownOnEntryTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphMassSceneRecreateTests;

	FScenario Scenario;
	if (!Scenario.Initialize(*this))
	{
		return false;
	}

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran before the sweep"), Scenario.HasCreatedTags());
	const FScenario::FMassHandles Handles = Scenario.CaptureMassHandles();

	{
		FGlobalComponentReregisterContext ReregisterContext;
		UTEST_TRUE(TEXT("Entering the reregister context took the Mass render state down with the components"), Scenario.SweepClearedTags(Handles));
	}
	FlushRenderingCommands();

	Scenario.RunCreatePasses();
	UTEST_TRUE(TEXT("Every kind's create pass ran again after the sweep"), Scenario.HasCreatedTags());

	UTEST_TRUE(TEXT("Destroying the world succeeds"), Scenario.Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

/**
 * A primitive the create gate refuses is tagged without a proxy, while the gate reads state that changes behind it, r.DetailMode for one.
 * A global sweep must therefore return it to the create pass like a primitive with a proxy.
 * Hidden here, which the gate refuses under any RHI, on an ISM group, which no component sweep recreates.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassGlobalReregisterReevaluatesGatedOutTest, UE_TEST_NAME_ROOT ".GlobalReregisterContextReevaluatesGatedOutPrimitive"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassGlobalReregisterReevaluatesGatedOutTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassSceneRecreateTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}
	// With the dirty pass, so the sweep's RenderStateDirty signal takes the production route to the create pass.
	FRenderStatePasses Passes;
	if (!Passes.Initialize(*this, Fixture, /*bWithDirtyPass*/true))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CubeMeshAssetPath);
	UTEST_NOT_NULL(TEXT("The cube mesh loads"), Mesh);

	UE::MassEngine::Mesh::FMassISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.SetInstanceTransforms({FTransform::Identity});
	const FMassEntityHandle Group = UE::MassEngine::Mesh::CreateISMGroupEntity(*Fixture.EntityManager, MoveTemp(Params));
	UTEST_TRUE(TEXT("The group is built"), Fixture.EntityManager->IsEntityBuilt(Group));
	FMassRenderPrimitiveFragment* RenderPrimitiveFragment = Fixture.EntityManager->GetFragmentDataPtr<FMassRenderPrimitiveFragment>(Group);
	UTEST_NOT_NULL(TEXT("The group carries a render primitive fragment"), RenderPrimitiveFragment);
	RenderPrimitiveFragment->bIsVisible = false;

	auto HasCreatedTag = [&Fixture, Group]()
	{
		return FMassEntityView(*Fixture.EntityManager, Group).HasTag<FMassSceneProxyCreatedTag>();
	};

	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The create pass tags the hidden group without a proxy"), HasCreatedTag());

	{
		FGlobalComponentReregisterContext ReregisterContext;
		UTEST_FALSE(TEXT("Entering the reregister context returned the gated-out group to the create pass"), HasCreatedTag());
	}
	FlushRenderingCommands();

	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The dirty and create passes tag the still hidden group again"), HasCreatedTag());

	// The second refusal must end the rebuild-pending state the first sweep left,
	// or the next sweep, r.DetailMode raised again for one, finds the primitive dirty and does nothing.
	// Only a refusal sets the gated-out state again, so this also shows the second create pass ran the gate.
	{
		FGlobalComponentReregisterContext ReregisterContext;
		UTEST_FALSE(TEXT("A second sweep returns the group refused again to the create pass"), HasCreatedTag());
	}
	FlushRenderingCommands();

	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The passes tag the group after the second sweep"), HasCreatedTag());

	UE::MassEngine::Mesh::DestroyISMGroupEntity(*Fixture.EntityManager, Group);
	UTEST_TRUE(TEXT("Destroying the world succeeds"), Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

/**
 * The r.DetailMode case of the test above, through the sweep the engine runs when r.DetailMode changes.
 * The scalability console variable sink caches the detail mode the gate reads and opens a global recreate context when it changes.
 * No shipping producer authors a detail mode on a Mass primitive, so the gate refusing on the detail mode and its re-evaluation when r.DetailMode changes are only covered here.
 * The gate refuses every primitive under NullRHI before it reads the detail mode, so the test needs a rendering RHI.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassDetailModeChangeReevaluatesGatedOutTest, UE_TEST_NAME_ROOT ".DetailModeChangeReevaluatesGatedOutGroup"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassDetailModeChangeReevaluatesGatedOutTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassSceneRecreateTests;

	if (!FApp::CanEverRender())
	{
		AddInfo(TEXT("No rendering RHI: the create gate refuses every primitive before it reads r.DetailMode, so the test is skipped"));
		return true;
	}

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}
	// With the dirty pass, so the sweep's RenderStateDirty signal takes the production route to the create pass.
	FRenderStatePasses Passes;
	if (!Passes.Initialize(*this, Fixture, /*bWithDirtyPass*/true))
	{
		return false;
	}

	// The sinks are what the engine frame runs after a console variable changes.
	// The flush is the test's own, so the render commands the recreate enqueued have run before the checks.
	auto RunConsoleVariableSinks = []()
	{
		IConsoleManager::Get().CallAllConsoleVariableSinks();
		FlushRenderingCommands();
	};
	// Declared before the override so it runs after the restore, which leaves the cached detail mode in step with r.DetailMode for the next test.
	ON_SCOPE_EXIT
	{
		RunConsoleVariableSinks();
	};
	FScopedIntCVar WorldDetailMode{TEXT("r.DetailMode"), static_cast<int32>(DM_Low)};
	UTEST_NOT_NULL(TEXT("r.DetailMode exists"), WorldDetailMode.Variable);
	RunConsoleVariableSinks();
	auto SetWorldDetailMode = [&WorldDetailMode, &RunConsoleVariableSinks](const EDetailMode DetailMode)
	{
		WorldDetailMode.Variable->Set(static_cast<int32>(DetailMode), ECVF_SetByCode);
		RunConsoleVariableSinks();
	};

	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CubeMeshAssetPath);
	UTEST_NOT_NULL(TEXT("The cube mesh loads"), Mesh);
	// The create pass builds no render state for a mesh that is still compiling.
	FStaticMeshCompilingManager::Get().FinishAllCompilation();

	UE::MassEngine::Mesh::FMassISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.SetInstanceTransforms({FTransform::Identity});
	Params.DetailMode = DM_High;
	const FMassEntityHandle Group = UE::MassEngine::Mesh::CreateISMGroupEntity(*Fixture.EntityManager, MoveTemp(Params));
	UTEST_TRUE(TEXT("The group is built"), Fixture.EntityManager->IsEntityBuilt(Group));

	auto HasCreatedTag = [&Fixture, Group]()
	{
		return FMassEntityView(*Fixture.EntityManager, Group).HasTag<FMassSceneProxyCreatedTag>();
	};
	auto IsRenderStateCreated = [&Fixture, Group]()
	{
		const FMassEntityView GroupView(*Fixture.EntityManager, Group);
		const FMassPrimitiveRenderStateFragment& RenderStateFragment = GroupView.GetFragmentData<FMassPrimitiveRenderStateFragment>();
		return RenderStateFragment.GetRenderStateHelper<FMassPrimitiveRenderStateHelper>().IsRenderStateCreated();
	};

	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The create pass tags the group above the world detail mode"), HasCreatedTag());
	UTEST_FALSE(TEXT("The create pass refuses the group above the world detail mode"), IsRenderStateCreated());

	SetWorldDetailMode(DM_High);
	UTEST_FALSE(TEXT("Raising r.DetailMode returns the refused group to the create pass"), HasCreatedTag());
	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The passes tag the group once r.DetailMode reaches its detail mode"), HasCreatedTag());
	UTEST_TRUE(TEXT("The group gets its render state once r.DetailMode reaches its detail mode"), IsRenderStateCreated());

	SetWorldDetailMode(DM_Low);
	UTEST_FALSE(TEXT("Lowering r.DetailMode releases the render state of the group"), IsRenderStateCreated());
	UTEST_FALSE(TEXT("Lowering r.DetailMode returns the group to the create pass"), HasCreatedTag());
	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("The passes tag the group again after r.DetailMode is lowered"), HasCreatedTag());
	UTEST_FALSE(TEXT("The create pass refuses the group again below its detail mode"), IsRenderStateCreated());

	// The refusal that follows a release must end the rebuild-pending state, or raising r.DetailMode again finds the group dirty and does nothing.
	SetWorldDetailMode(DM_High);
	Passes.Run(Fixture);
	UTEST_TRUE(TEXT("Raising r.DetailMode again gives the group its render state back"), IsRenderStateCreated());

	UE::MassEngine::Mesh::DestroyISMGroupEntity(*Fixture.EntityManager, Group);
	UTEST_TRUE(TEXT("Destroying the world succeeds"), Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

namespace SceneGraphMassSceneRecreateTests
{
	/**
	 * A kind without a renderer, held by a primitive render-state fragment so the passes drive it under any RHI.
	 * Its gate is open, a create holds render state, and a RenderStateDirty change always asks for a rebuild.
	 */
	struct FFakeRebuildingRenderStateHelper final : public FMassRenderStateHelper
	{
		using Super = FMassRenderStateHelper;

		FFakeRebuildingRenderStateHelper(const FMassEntityHandle InEntityHandle, const TNotNull<FMassEntityManager*> InEntityManager)
			: Super(InEntityHandle, InEntityManager)
		{
		}

		//~ Begin FMassRenderStateHelper interface
		virtual bool ShouldCreateRenderState() const override
		{
			return true;
		}

		virtual bool IsRenderStateCreated() const override
		{
			return bLive;
		}

		virtual EMassRenderStateChange GetHandledChanges() const override
		{
			return EMassRenderStateChange::RenderStateDirty;
		}

		virtual TNotNull<const UScriptStruct*> GetSceneProxyCreatedTagType() const override
		{
			return FMassSceneProxyCreatedTag::StaticStruct();
		}
		//~ End FMassRenderStateHelper interface

		bool bLive = false;
		int32 NumCreateCalls = 0;

	protected:
		//~ Begin FMassRenderStateHelper interface
		virtual EMassRenderStateCreateResult CreateRenderStateAfterGate(FMassCreateRenderStateContext& Context) override
		{
			++NumCreateCalls;
			bLive = true;
			return EMassRenderStateCreateResult::Done;
		}

		virtual EMassRenderStateApplyResult ApplyChangesInPlace(const EMassRenderStateChange Changes, FMassUpdateRenderStateContext& Context) override
		{
			return EMassRenderStateApplyResult::RebuildProxy;
		}

		virtual void ReleaseRenderState(FMassDestroyRenderStateContext* Context) override
		{
			bLive = false;
		}
		//~ End FMassRenderStateHelper interface
	};
}

/**
 * An invalidation releases the render state and clears the created tag before the dirty pass sees its RenderStateDirty signal.
 * The dirty pass then asks for the rebuild of an entity that carries no tag, in the stage whose create pass rebuilds and tags it.
 * Both passes defer into one flush, where a tag removal lands after the tag addition and would leave the rebuilt entity untagged.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassRebuildOfUntaggedEntityTest, UE_TEST_NAME_ROOT ".RebuildOfAnUntaggedEntityEndsTheStageTagged"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassRebuildOfUntaggedEntityTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassSceneRecreateTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}
	FRenderStatePasses Passes;
	if (!Passes.Initialize(*this, Fixture, /*bWithDirtyPass*/true))
	{
		return false;
	}
	UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(Fixture.WorldWrapper.GetTestWorld());
	UTEST_NOT_NULL(TEXT("The test world has a signal subsystem"), SignalSubsystem);

	FMassEntityManager& EntityManager = *Fixture.EntityManager;
	const UScriptStruct* Composition[] =
		{
			FTransformFragment::StaticStruct(),
			FMassPrimitiveRenderStateFragment::StaticStruct(),
		};
	const FMassEntityHandle Entity = EntityManager.CreateEntity(EntityManager.CreateArchetype(Composition));
	FFakeRebuildingRenderStateHelper* Helper = EntityManager.GetFragmentDataChecked<FMassPrimitiveRenderStateFragment>(Entity)
		.CreateRenderStateHelper<FFakeRebuildingRenderStateHelper>(Entity, &EntityManager);

	// The dirty and create passes as one Apply stage runs them: their deferred commands land in one flush, after both.
	auto RunApplyStage = [&Fixture, &Passes]()
	{
		UE::Mass::FProcessingContext ProcessingContext(*Fixture.EntityManager, /*InDeltaSeconds*/0.f, /*bInFlushCommandBuffer*/true);
		UMassProcessor* Processors[] = {Passes.DirtyUpdateProcessor, Passes.CreateProcessor};
		UE::Mass::Executor::RunProcessorsView(Processors, ProcessingContext);
	};
	auto HasCreatedTag = [&EntityManager, Entity]()
	{
		return FMassEntityView(EntityManager, Entity).HasTag<FMassSceneProxyCreatedTag>();
	};

	RunApplyStage();
	UTEST_TRUE(TEXT("The create pass creates the render state"), Helper->bLive);
	UTEST_TRUE(TEXT("The create pass tags the entity"), HasCreatedTag());

	// What an invalidation leaves behind: nothing held, no created tag, and the signal the primitive kinds raise for the next dirty pass.
	Helper->InvalidateRenderState(/*Context*/nullptr);
	UTEST_FALSE(TEXT("The invalidation clears the created tag"), HasCreatedTag());
	SignalSubsystem->SignalEntity(UE::Mass::Signals::RenderStateDirty, Entity);

	RunApplyStage();
	UTEST_EQUAL(TEXT("The stage that consumes the signal rebuilds the render state"), Helper->NumCreateCalls, 2);
	UTEST_TRUE(TEXT("The rebuilt entity ends the stage with its created tag"), HasCreatedTag());

	// A rebuild of an entity that carries the tag still clears it: the create pass of the same stage does not visit a tagged entity.
	SignalSubsystem->SignalEntity(UE::Mass::Signals::RenderStateDirty, Entity);
	RunApplyStage();
	UTEST_FALSE(TEXT("A rebuild request releases the render state of a tagged entity"), Helper->bLive);
	UTEST_FALSE(TEXT("A rebuild request clears the created tag of a tagged entity"), HasCreatedTag());

	RunApplyStage();
	UTEST_TRUE(TEXT("The next stage rebuilds the render state"), Helper->bLive);
	UTEST_TRUE(TEXT("The next stage tags the entity"), HasCreatedTag());

	EntityManager.DestroyEntity(Entity);
	UTEST_TRUE(TEXT("Destroying the world succeeds"), Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
