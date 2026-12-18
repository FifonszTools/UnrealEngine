// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Elements/Framework/TypedElementRegistry.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "Light/MassEngineLightFragments.h"
#include "LightEntityComponent.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassPrimitiveRenderStateHelper.h"
#include "Mesh/MassRenderStateHelper.h"
#include "MeshEntityComponent.h"
#include "MeshEntityComponentImpl.h"
#include "Misc/App.h"
#include "Misc/NotNull.h"
#include "Physics/VerseRigidBody.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphMassWorldSupport.h"
#include "SceneGraphTestFixtures.h"
#include "SphereLightEntityComponent.h"
#include "Tests/AutomationCommon.h"
#include "TransformEntityComponent.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/WeakObjectPtrTemplates.h"

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Mass.PreviewWorld"

/**
 * An editor preview world (an asset editor viewport, a thumbnail scene) hosts the Mass core by world type.
 * Meshes there take the Mass presentation, and lights do too when UE::SceneGraphLights::UsesEditorLightIcon is true.
 * One send of the world's end-of-frame updates builds their render state.
 * That send is all a thumbnail draw gives its world, which never ticks.
 * The processing pipeline stays out of it: the presentation runs from the end-of-frame pass alone.
 */
namespace SceneGraphMassTests::PreviewWorld
{

/** The presentation path's subsystem classes declared in private headers, which resolve by path. */
static const TCHAR* const PrivateSubsystemClassPaths[] =
{
	TEXT("/Script/MassEngine.MassRenderStateTeardownSubsystem"),
	TEXT("/Script/Entity.SceneGraphMassSubsystem"),
};

/** The phase pipeline owner, which a preview world does without. */
static const TCHAR* const SimulationSubsystemClassPath = TEXT("/Script/MassSimulation.MassSimulationSubsystem");

static bool HasEverySubsystemOfThePresentationPath(FAutomationTestBase& Test, const TNotNull<UWorld*> World)
{
	bool bHasAll = Test.TestTrue(TEXT("The preview world has a Mass signal subsystem"), World->HasSubsystem<UMassSignalSubsystem>());
	bHasAll &= Test.TestTrue(TEXT("The preview world has a Mass end-of-frame subsystem"), World->HasSubsystem<UMassEndOfFrameSubsystem>());
	for (const TCHAR* ClassPath : PrivateSubsystemClassPaths)
	{
		UClass* SubsystemClass = FindObject<UClass>(nullptr, ClassPath);
		if (!SubsystemClass)
		{
			Test.AddError(FString::Printf(TEXT("Subsystem class %s was not found"), ClassPath));
			bHasAll = false;
			continue;
		}
		if (World->GetSubsystemBase(SubsystemClass) == nullptr)
		{
			Test.AddError(FString::Printf(TEXT("The preview world has no %s"), ClassPath));
			bHasAll = false;
		}
	}
	return bHasAll;
}

/**
 * Collects garbage, then has the registry destroy the typed elements the collected entities gave up.
 * That destruction is where the registry warns about an element something still references.
 * The registry runs it at the end of the engine frame, which a test only reaches after it tore its world down and flushed every holder away.
 */
static void CollectGarbageAndDestroyReleasedElements()
{
	CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
	if (UTypedElementRegistry* Registry = UTypedElementRegistry::GetInstance())
	{
		Registry->ProcessDeferredElementsToDestroy();
	}
}

/** Reports a class path that no longer resolves, so a renamed class cannot pass as an absent subsystem. */
static bool HasSimulationSubsystem(FAutomationTestBase& Test, const TNotNull<UWorld*> World)
{
	UClass* SubsystemClass = FindObject<UClass>(nullptr, SimulationSubsystemClassPath);
	if (!SubsystemClass)
	{
		Test.AddError(FString::Printf(TEXT("Subsystem class %s was not found"), SimulationSubsystemClassPath));
		return false;
	}
	return World->GetSubsystemBase(SubsystemClass) != nullptr;
}

/** Counts warnings even where the project suppresses them (bSuppressLogWarnings), for the test that asserts on the warning total. */
class FWarningCountingTestBase : public FAutomationTestBase
{
public:
	using FAutomationTestBase::FAutomationTestBase;

	virtual bool SuppressLogWarnings() override
	{
		return false;
	}

protected:
	/**
	 * Tears an editor preview world down with Mass-presented entities still in its scene, then collects its entities.
	 * A light is added alongside the mesh when UsesEditorLightIcon is true; without it the light falls back to ALightProxyActor,
	 * whose teardown under FTestWorldWrapper logs "World has no context" because the fixture destroys the world context before the world.
	 * An asset editor that closes, or a thumbnail scene that is evicted, leaves its world that way.
	 * A process that cannot render builds no render state on the send, so both variants run the same teardown there.
	 * @param bSendEndOfFrameUpdatesFirst whether the world was drawn, which is what builds the render state the teardown then has to release
	 * @return whether the world was set up and nothing logged a warning from there on
	 */
	bool TearsDownWorldWithLiveEntitiesWithoutWarning(const bool bSendEndOfFrameUpdatesFirst)
	{
		using namespace SceneGraphTestFixtures;

		// Entities earlier tests left behind are collected first, so their warnings stay out of this test's count.
		CollectGarbageAndDestroyReleasedElements();
		const int32 WarningsBeforeWorld = ExecutionInfo.GetWarningTotal();

		FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
		FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
		{
			FSceneGraphGameWorldFixture Fixture;
			if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
			{
				return false;
			}

			verse::entity* MeshChild = nullptr;
			if (!Fixture.CreateDetachedMeshChild(*this, MeshChild))
			{
				return false;
			}
			UTEST_TRUE(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ MeshChild }));
			UTEST_TRUE(TEXT("The mesh entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(MeshChild).IsValid());

			if (UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere))
			{
				verse::entity* LightChild = nullptr;
				if (!Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, LightChild))
				{
					return false;
				}
				UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ LightChild }));
				UTEST_TRUE(TEXT("The light entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(LightChild).IsValid());
			}

			if (bSendEndOfFrameUpdatesFirst)
			{
				Fixture.WorldWrapper.GetTestWorld()->SendAllEndOfFrameUpdates();
			}
			// Live entities stay in the scene, and the fixture destroys the world as it goes out of scope.
		}

		CollectGarbageAndDestroyReleasedElements();
		return TestEqual(TEXT("Tearing the world down and collecting its entities logs no warning"), ExecutionInfo.GetWarningTotal(), WarningsBeforeWorld);
	}
};

} // namespace SceneGraphMassTests::PreviewWorld

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldPresentsMeshThroughMassTest, UE_TEST_NAME_ROOT ".EditorPreviewWorldPresentsMeshThroughMass"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldPresentsMeshThroughMassTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassTests::PreviewWorld;

	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	bool bSuccess = TestTrue(TEXT("The preview world hosts Mass entities"), UE::SceneGraphMass::DoesWorldHostMassEntities(World));
	bSuccess &= TestTrue(TEXT("The preview world has every subsystem of the presentation path"), HasEverySubsystemOfThePresentationPath(*this, World));
	bSuccess &= TestFalse(TEXT("The preview world has no Mass simulation subsystem"), HasSimulationSubsystem(*this, World));

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	bSuccess &= TestTrue(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	// The static implementation derives from FMeshEntityComponentImpl, the Mass one does not.
	bSuccess &= TestNull(TEXT("The mesh takes the Mass implementation"), MeshComponent->GetImplementationAs<FMeshEntityComponentImpl>());
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	if (!TestTrue(TEXT("The entity has a Mass representation"), View.IsValid()))
	{
		return false;
	}
	bSuccess &= TestNotNull(TEXT("The static mesh fragment is contributed"), View.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>());
	// The static implementation shares a static mesh fragment too, so this one is what tells the Mass implementation published.
	bSuccess &= TestNotNull(TEXT("The visualization mesh fragment is contributed"), View.GetConstSharedFragmentDataPtr<FMassVisualizationMeshFragment>());

	bSuccess &= TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return bSuccess;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldLightPresentationTest, UE_TEST_NAME_ROOT ".EditorPreviewWorldLightPresentation"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldLightPresentationTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());
	if (UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere))
	{
		UTEST_NULL(TEXT("The light has no proxy actor component"), Light->GetProxyLightComponent());
		UTEST_NOT_NULL(TEXT("The light fragment is contributed"), View.GetFragmentDataPtr<FMassLightFragment>());
	}
	else
	{
		UTEST_NOT_NULL(TEXT("Without the editor light icon the preview light uses a proxy actor component"), Light->GetProxyLightComponent());
		UTEST_NULL(TEXT("Without the editor light icon no light fragment is contributed"), View.GetFragmentDataPtr<FMassLightFragment>());
	}

	return TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldEndOfFrameSendPublishesMovedTransformTest, UE_TEST_NAME_ROOT ".EndOfFrameSendPublishesMovedTransform"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldEndOfFrameSendPublishesMovedTransformTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FScopedBoolCVar DeferTransformPublication{TEXT("SceneGraph.Mass.DeferTransformPublication"), true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	World->SendAllEndOfFrameUpdates();
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());
	const FTransformFragment* TransformFragment = View.GetFragmentDataPtr<FTransformFragment>();
	UTEST_NOT_NULL(TEXT("The Mass entity carries a transform fragment"), TransformFragment);

	verse::transform_component* TransformComponent = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The mesh child has a transform component"), TransformComponent);
	const FTransform MovedTransform(FVector(100.0, 200.0, 300.0));
	TransformComponent->SetGlobalFTransform(MovedTransform);
	UTEST_FALSE(TEXT("The move is not yet published before the send"), TransformFragment->GetTransform().GetLocation().Equals(MovedTransform.GetLocation()));

	// The world never ticks, so the publication a tick runs before physics never comes: the end-of-frame pass is what publishes the move.
	World->SendAllEndOfFrameUpdates();
	TransformFragment = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetFragmentDataPtr<FTransformFragment>();
	UTEST_NOT_NULL(TEXT("The Mass entity still carries a transform fragment"), TransformFragment);
	UTEST_TRUE(TEXT("One send of the end-of-frame updates published the move"), TransformFragment->GetTransform().GetLocation().Equals(MovedTransform.GetLocation()));

	return TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

// A process that cannot render creates no render state and still sets the created tag, so the render state itself is only checked where it can.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldEndOfFrameSendCreatesMeshProxyTest, UE_TEST_NAME_ROOT ".EndOfFrameSendCreatesMeshProxy"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldEndOfFrameSendCreatesMeshProxyTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	// The test reads the proxy tag on the mesh's own entity, and AutoISM would give the proxy to a group entity instead.
	FScopedBoolCVar DisableAutoISM{UE::SceneGraphConfig::MassAutoISMRenderingEnabledCVarName, false};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	// What a draw of the preview world does, with no world tick.
	// The Setup stage adds the render-state fragments and the Apply stage creates the render state.
	Fixture.WorldWrapper.GetTestWorld()->SendAllEndOfFrameUpdates();
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("One send of the end-of-frame updates tagged the mesh's render state as created"), View.HasTag<FMassSceneProxyCreatedTag>());
	if (FApp::CanEverRender())
	{
		const FMassPrimitiveRenderStateFragment* RenderStateFragment = View.GetFragmentDataPtr<FMassPrimitiveRenderStateFragment>();
		UTEST_TRUE(TEXT("The send created the mesh's render state"), RenderStateFragment != nullptr && RenderStateFragment->HasRenderStateHelper()
			&& RenderStateFragment->GetRenderStateHelper<FMassPrimitiveRenderStateHelper>().IsRenderStateCreated());
	}

	return TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldEndOfFrameSendCreatesLightProxyTest, UE_TEST_NAME_ROOT ".EndOfFrameSendCreatesLightProxy"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldEndOfFrameSendCreatesLightProxyTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	if (!UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere))
	{
		AddInfo(TEXT("Editor light icon is off, so preview-world lights use the proxy actor path: skipped"));
		return true;
	}

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	Fixture.WorldWrapper.GetTestWorld()->SendAllEndOfFrameUpdates();
	UTEST_TRUE(TEXT("One send of the end-of-frame updates tagged the light's render state as created")
		, UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>());

	return TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassEditorPreviewWorldBodyInitializesWithoutMassTest, UE_TEST_NAME_ROOT ".EditorPreviewWorldBodyInitializesWithoutMass"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassEditorPreviewWorldBodyInitializesWithoutMassTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	// The console variable is deliberately on: what keeps the direct initialization is the world hosting no Mass simulation.
	FScopedBoolCVar EnableBodyInitializationInMass{UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true};
	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The preview world hosts Mass entities"), UE::SceneGraphMass::DoesWorldHostMassEntities(World));
	UTEST_FALSE(TEXT("The preview world hosts no Mass simulation"), UE::SceneGraphMass::DoesWorldHostMassSimulation(World));

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	const verse::FVerseRigidBody* RigidBody = MeshComponent->GetVerseRigidBody();
	UTEST_NOT_NULL(TEXT("The mesh has a rigid body"), RigidBody);
	UTEST_TRUE(TEXT("The body is initialized directly, with no Mass processor to complete it"), RigidBody->HasPhysicsBody());

	return TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FSceneGraphMassPreviewWorldTeardownAfterSendWithLiveEntitiesTest
	, SceneGraphMassTests::PreviewWorld::FWarningCountingTestBase, UE_TEST_NAME_ROOT ".TeardownAfterSendWithLiveEntities"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassPreviewWorldTeardownAfterSendWithLiveEntitiesTest::RunTest(const FString& Parameters)
{
	constexpr bool bSendEndOfFrameUpdatesFirst = true;
	return TearsDownWorldWithLiveEntitiesWithoutWarning(bSendEndOfFrameUpdatesFirst);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FSceneGraphMassPreviewWorldTeardownWithoutSendWithLiveEntitiesTest
	, SceneGraphMassTests::PreviewWorld::FWarningCountingTestBase, UE_TEST_NAME_ROOT ".TeardownWithoutSendWithLiveEntities"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassPreviewWorldTeardownWithoutSendWithLiveEntitiesTest::RunTest(const FString& Parameters)
{
	constexpr bool bSendEndOfFrameUpdatesFirst = false;
	return TearsDownWorldWithLiveEntitiesWithoutWarning(bSendEndOfFrameUpdatesFirst);
}

IMPLEMENT_CUSTOM_SIMPLE_AUTOMATION_TEST(FSceneGraphMassPreviewWorldRemovedEntityLeavesNoElementReferenceTest
	, SceneGraphMassTests::PreviewWorld::FWarningCountingTestBase, UE_TEST_NAME_ROOT ".RemovedEntityLeavesNoElementReference"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassPreviewWorldRemovedEntityLeavesNoElementReferenceTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	// Entities earlier tests left behind are collected first, so their warnings stay out of this test's count.
	SceneGraphMassTests::PreviewWorld::CollectGarbageAndDestroyReleasedElements();

	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::EditorPreview))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	Fixture.WorldWrapper.GetTestWorld()->SendAllEndOfFrameUpdates();
	const FMassEntityHandle MassEntity = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity();
	UTEST_TRUE(TEXT("The entity has a Mass representation"), Fixture.EntityManager->IsEntityActive(MassEntity));
	const FMassTypeElementFragment* ElementFragment = Fixture.EntityManager->GetFragmentDataPtr<FMassTypeElementFragment>(MassEntity);
	UTEST_TRUE(TEXT("The Mass entity holds the entity's typed element"), ElementFragment != nullptr && ElementFragment->TypeElementHandle.IsSet());

	// A preview world that is not drawn again, such as an evicted thumbnail scene, flushes nothing until it is torn down.
	// An entity removed from it is collected with the destruction of its Mass entity still queued.
	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	const TWeakObjectPtr<verse::entity> WeakChild(Child);
	const int32 WarningsBeforeCollection = ExecutionInfo.GetWarningTotal();
	SceneGraphMassTests::PreviewWorld::CollectGarbageAndDestroyReleasedElements();
	UTEST_FALSE(TEXT("The removed entity is collected, which is when it destroys its typed element"), WeakChild.IsValid());
	UTEST_TRUE(TEXT("The destruction of the Mass entity is still queued after the collection"), Fixture.EntityManager->IsEntityActive(MassEntity));
	return TestEqual(TEXT("Collecting the removed entity logs no warning"), ExecutionInfo.GetWarningTotal(), WarningsBeforeCollection);
}

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
