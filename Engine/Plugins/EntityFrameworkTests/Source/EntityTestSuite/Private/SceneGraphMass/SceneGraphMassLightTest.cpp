// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AutoRTFM.h"
#include "CapsuleLightEntityComponent.h"
#include "Components/LightComponent.h"
#include "Components/PointLightComponent.h"
#include "DirectionalLightEntityComponent.h"
#include "Engine/TextureLightProfile.h"
#include "Engine/World.h"
#include "Entity.h"
#include "EntityMassHelper.h"
#include "EntityTestUtils.h"
#include "Light/MassEngineLightFragments.h"
#include "LightEntityComponent.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/TestableEnsures.h"
#include "MassEngineRenderPoseFragments.h"
#include "MassEngineTypes.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Mesh/MassRenderTransformFragments.h"
#include "MeshEntityComponent.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "Net/ReplicatedMovementHandler.h"
#include "Origin.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "SphereLightEntityComponent.h"
#include "TransformEntityComponent.h"

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Mass.Lights"

/**
 * Entity-level coverage of the Mass light presentation.
 * A local light entering the scene carries MassEngine's light fragments and keeps them in step with its Verse setters.
 * Directional lights and the disabled console variable stay on the proxy-actor path.
 * An editor world takes the Mass path when UE::SceneGraphLights::UsesEditorLightIcon is true, and falls back to the proxy actor otherwise.
 */
namespace SceneGraphMassLightTests
{

using namespace SceneGraphTestFixtures;

/** Expects the actor path for one light class under one console value: no light fragment, a proxy light component. */
template <typename TLightComponent>
bool ExpectActorPath(FAutomationTestBase& Test, const bool bMassLightsEnabled)
{
	FScopedBoolCVar MassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, bMassLightsEnabled};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(Test))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	TLightComponent* Light = Fixture.CreateDetachedChildWith<TLightComponent>(Test, Child);
	if (!Light)
	{
		return false;
	}

	if (!Test.TestTrue(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child })))
	{
		return false;
	}
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	if (!Test.TestTrue(TEXT("The entity has a Mass representation"), View.IsValid()))
	{
		return false;
	}

	Test.TestNull(TEXT("No light fragment is contributed"), View.GetFragmentDataPtr<FMassLightFragment>());
	Test.TestNotNull(TEXT("The proxy light component exists"), Light->GetProxyLightComponent());

	// Removed while the world still has its context, so the proxy actor is not left to the world wrapper's teardown.
	return Test.TestTrue(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
}

/**
 * Counts the light signals raised for one Mass entity while in scope.
 * The created tag only shows a rebuild where the process can render, so the setter tests also check the signal a setter raises.
 */
struct FScopedLightSignalCounter
{
	FScopedLightSignalCounter(UMassSignalSubsystem& InSignalSubsystem, const FMassEntityHandle InEntity)
		: SignalSubsystem(InSignalSubsystem)
		, InvalidatedHandle(Subscribe(UE::Mass::Signals::LightRenderStateInvalidated, InEntity, NumInvalidated))
		, DynamicPropertyChangedHandle(Subscribe(UE::Mass::Signals::LightDynamicPropertyChanged, InEntity, NumDynamicPropertyChanged))
	{
	}

	~FScopedLightSignalCounter()
	{
		SignalSubsystem.GetSignalDelegateByName(UE::Mass::Signals::LightRenderStateInvalidated).Remove(InvalidatedHandle);
		SignalSubsystem.GetSignalDelegateByName(UE::Mass::Signals::LightDynamicPropertyChanged).Remove(DynamicPropertyChangedHandle);
	}

	UE_NONCOPYABLE(FScopedLightSignalCounter);

	int32 NumInvalidated = 0;
	int32 NumDynamicPropertyChanged = 0;

private:
	FDelegateHandle Subscribe(const FName SignalName, const FMassEntityHandle Entity, int32& OutCount)
	{
		return SignalSubsystem.GetSignalDelegateByName(SignalName).AddLambda(
			[Entity, &OutCount](FName, const TConstArrayView<FMassEntityHandle> Entities)
			{
				OutCount += Entities.Contains(Entity) ? 1 : 0;
			});
	}

	UMassSignalSubsystem& SignalSubsystem;
	FDelegateHandle InvalidatedHandle;
	FDelegateHandle DynamicPropertyChangedHandle;
};

/** The intensity in the entity's live radiance fragment, negative when the entity carries none. */
static float GetLiveIntensity(const TNotNull<const verse::entity*> Entity)
{
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
	const FMassLightRadianceFragment* RadianceFragment = View.IsValid() ? View.GetFragmentDataPtr<FMassLightRadianceFragment>() : nullptr;
	return RadianceFragment != nullptr ? RadianceFragment->Intensity : -1.0f;
}

// A smoothing offset: a world translation, and a rotation about the drawn pose.
static const FVector RenderOffsetTranslation(0.0, 0.0, 120.0);
static const FQuat RenderOffsetRotation(FVector::ForwardVector, UE_PI / 8.0);

// Far from the fixture's simulated pose and rotated, so a light that followed a mesh override cannot pass by coincidence.
static const FTransform MeshOverrideTransform{FQuat(FVector::UpVector, UE_HALF_PI), FVector(5000.0, -3000.0, 750.0)};

/**
 * Has the handler draw Transform at the smoothing offset over SimulatedTransform.
 * A handler that fades a correction out of view draws a transform away from where it is simulated the same way.
 */
static void DrawAtRenderOffset(FEntityTestHelpers::FScopedRenderOffsetHandler& Handler, const verse::transform_component* Transform, const FTransform& SimulatedTransform)
{
	Handler.Drawn = Transform;
	// The handler draws the pose it is given, moved by its offset: the whole offset pose goes in the pose.
	Handler.Simulated = FTransform((RenderOffsetRotation * SimulatedTransform.GetRotation()).GetNormalized(), SimulatedTransform.GetLocation() + RenderOffsetTranslation);
	Handler.Offset = FVector::ZeroVector;
}

/**
 * Presents the transforms listed in Drawn at RenderOffsetTranslation over where they are simulated, and counts the times it is asked.
 * It reads the transform it is asked about to answer, as a handler that composes an offset over the simulated pose does.
 */
class FCountingRenderOffsetHandler final : public IReplicatedMovementHandler
{
public:
	explicit FCountingRenderOffsetHandler(UWorld& InWorld)
		: World(InWorld)
	{
		World.SetReplicatedMovementHandler(this);
	}

	virtual ~FCountingRenderOffsetHandler() override
	{
		World.ClearReplicatedMovementHandler(this);
	}

	virtual bool GetRenderTransform(const UObject* Replicated, FTransform& OutWorld) const override
	{
		++NumAsks;
		const verse::transform_component* Transform = Cast<verse::transform_component>(Replicated);
		if (Transform == nullptr || !Drawn.Contains(Transform))
		{
			return false;
		}
		OutWorld = Transform->GetGlobalFTransformUntracked();
		OutWorld.AddToTranslation(RenderOffsetTranslation);
		return true;
	}

	TArray<const verse::transform_component*> Drawn;
	mutable int32 NumAsks = 0;

private:
	UWorld& World;
};

/** The entity's render offset, or null when it carries none. */
static const FMassRenderOffsetFragment* FindRenderOffset(TNotNull<const verse::entity*> Entity)
{
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
	return View.IsValid() ? View.GetFragmentDataPtr<FMassRenderOffsetFragment>() : nullptr;
}

/** The render transform override a mesh on the entity published, or null when there is none. */
static const FMassMeshRenderTransformOverrideFragment* FindMeshOverride(TNotNull<const verse::entity*> Entity)
{
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Entity);
	return View.IsValid() ? View.GetFragmentDataPtr<FMassMeshRenderTransformOverrideFragment>() : nullptr;
}

/** Whether Fragment carries the smoothing offset. */
static bool IsSmoothingOffset(const FMassRenderOffsetFragment* Fragment)
{
	return Fragment && Fragment->Translation.Equals(RenderOffsetTranslation) && Fragment->Rotation.Equals(RenderOffsetRotation);
}

/** Whether Fragment carries the mesh override. */
static bool IsMeshOverride(const FMassMeshRenderTransformOverrideFragment* Fragment)
{
	return Fragment && Fragment->Transform.Equals(MeshOverrideTransform);
}

} // namespace SceneGraphMassLightTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightEntityCarriesFragmentsTest, UE_TEST_NAME_ROOT ".EntityCarriesLightFragments", SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightEntityCarriesFragmentsTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetIntensity(Eaccessor{}, 777.0);
	Light->SetAttenuationRadius(Eaccessor{}, TOptional<double>(1234.0));

	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());

		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		const FMassLightRadianceFragment* RadianceFragment = View.GetFragmentDataPtr<FMassLightRadianceFragment>();
		const FMassLightInfluenceFragment* InfluenceFragment = View.GetFragmentDataPtr<FMassLightInfluenceFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment"), LightFragment);
		UTEST_NOT_NULL(TEXT("Radiance fragment"), RadianceFragment);
		UTEST_NOT_NULL(TEXT("Influence fragment"), InfluenceFragment);

		TestTrue(TEXT("A sphere light presents as a point light"), LightFragment->LightType == EMassLightType::Point);
		TestTrue(TEXT("An enabled light affects the world"), LightFragment->bAffectsWorld != 0);
		TestEqual(TEXT("Intensity reached the radiance fragment"), RadianceFragment->Intensity, 777.0f);
		TestEqual(TEXT("Attenuation radius reached the influence fragment"), InfluenceFragment->AttenuationRadius, 1234.0f);
		TestNull(TEXT("The Mass path spawns no proxy light component"), Light->GetProxyLightComponent());
	}

	// Outside a Mass processing window the setters write the live fragments synchronously.
	// The view is fetched again because a write may move the entity.
	Light->Disable();
	Light->SetIntensity(Eaccessor{}, 42.0);
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity is still live after the writes"), View.IsValid());
		TestFalse(TEXT("Disable clears bAffectsWorld"), View.GetFragmentDataPtr<FMassLightFragment>()->bAffectsWorld != 0);
		TestEqual(TEXT("A later intensity write lands"), View.GetFragmentDataPtr<FMassLightRadianceFragment>()->Intensity, 42.0f);
	}

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	TestFalse(TEXT("The Mass entity goes away with the scene removal"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightPendingWriteWinsTest, UE_TEST_NAME_ROOT ".PendingWriteKeepsLatestValue", SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightPendingWriteWinsTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	// The pending path only exists while creation is batched, so the default is pinned rather than assumed.
	FScopedBoolCVar BatchCreation{TEXT("SceneGraph.Mass.BatchEntityCreation"), true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetIntensity(Eaccessor{}, 777.0);

	// A Verse OnAddedToScene handler setting a value runs inside the creation batch,
	// after the light already published its fragments into the pending composition.
	{
		UE::SceneGraphAPI::Mass::FScopedEntityCreationBatch CreationBatch;
		UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
		UTEST_FALSE(TEXT("Inside the batch the Mass entity is still pending"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
		Light->SetIntensity(Eaccessor{}, 42.0);
	}

	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The batch built the Mass entity"), View.IsValid());
	const FMassLightRadianceFragment* RadianceFragment = View.GetFragmentDataPtr<FMassLightRadianceFragment>();
	UTEST_NOT_NULL(TEXT("Radiance fragment"), RadianceFragment);
	TestEqual(TEXT("The write made while pending is the one that landed"), RadianceFragment->Intensity, 42.0f);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRadianceUpdatesInPlaceTest, UE_TEST_NAME_ROOT ".RadianceChangeUpdatesProxyInPlace"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRadianceUpdatesInPlaceTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world begins play"), Fixture.WorldWrapper.BeginPlayInTestWorld());

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetIntensity(Eaccessor{}, 777.0);
	Light->SetAttenuationRadius(Eaccessor{}, TOptional<double>(1234.0));
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	// The created tag is the observable where the process can render: a rebuild drops it for one tick, an in-place update never touches it.
	const auto TickAndHasProxyTag = [&Fixture, Child](const int32 TickCount)
	{
		for (int32 Index = 0; Index < TickCount; ++Index)
		{
			Fixture.TickWorldAndSendEndOfFrameUpdates();
		}
		return UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>();
	};
	// Two frames cover the entity's deferred creation and the pass that adds the render-state fragment, the proxy and the tag.
	UTEST_TRUE(TEXT("The light carries the created tag"), TickAndHasProxyTag(2));

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());

	Light->SetIntensity(Eaccessor{}, 42.0);
	TestTrue(TEXT("An intensity change keeps the created tag"), TickAndHasProxyTag(1));
	TestEqual(TEXT("An intensity change raises the dynamic property signal"), Signals.NumDynamicPropertyChanged, 1);
	TestEqual(TEXT("An intensity change does not invalidate the render state"), Signals.NumInvalidated, 0);

	// A process that cannot render creates no render state and keeps the light's gate closed.
	// A rebuild there has nothing to destroy or create, so it is dropped and reads like the in-place case above.
	const bool bCanRender = FApp::CanEverRender();

	Light->SetSourceRadius(Eaccessor{}, 25.0);
	TestTrue(TEXT("A source radius change rebuilds the proxy where the process can render"), TickAndHasProxyTag(1) == !bCanRender);
	TestEqual(TEXT("A source radius change invalidates the render state"), Signals.NumInvalidated, 1);
	TestTrue(TEXT("The light carries the created tag after the following tick"), TickAndHasProxyTag(1));

	Light->SetSpecularScale(Eaccessor{}, 0.5);
	TestTrue(TEXT("A specular scale change is radiance-only but the proxy only takes it at construction, so it rebuilds where the process can render")
		, TickAndHasProxyTag(1) == !bCanRender);
	TestEqual(TEXT("A specular scale change raises the dynamic property signal"), Signals.NumDynamicPropertyChanged, 2);
	TestTrue(TEXT("The light carries the created tag after the following tick"), TickAndHasProxyTag(1));

	Light->Disable();
	TestTrue(TEXT("Disabling the light rebuilds where the process can render"), TickAndHasProxyTag(1) == !bCanRender);
	TestEqual(TEXT("Disabling the light invalidates the render state"), Signals.NumInvalidated, 2);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightAssetsChangeSwapsSharedFragmentTest, UE_TEST_NAME_ROOT ".AssetsChangeSwapsSharedFragment"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightAssetsChangeSwapsSharedFragmentTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world begins play"), Fixture.WorldWrapper.BeginPlayInTestWorld());

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	const auto TickAndHasProxyTag = [&Fixture, Child](const int32 TickCount)
	{
		for (int32 Index = 0; Index < TickCount; ++Index)
		{
			Fixture.TickWorldAndSendEndOfFrameUpdates();
		}
		return UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>();
	};
	UTEST_TRUE(TEXT("The light carries the created tag"), TickAndHasProxyTag(2));

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());

	const FMassLightAssetsFragment* AssetsBefore = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetConstSharedFragmentDataPtr<FMassLightAssetsFragment>();
	UTEST_NOT_NULL(TEXT("The entity carries the const shared assets fragment"), AssetsBefore);
	TestNull(TEXT("No IES profile before the setter"), AssetsBefore->IESTexture.Get());

	// A transient profile resolves by path like a loaded asset, which is all the Verse texture wrapper needs.
	UTextureLightProfile* Profile = NewObject<UTextureLightProfile>(GetTransientPackage(), NAME_None, RF_Transient);
	Light->SetIESProfileTextureFromProfileTexture(Profile);
	// A process that cannot render holds no render state behind a closed gate, so there the rebuild is dropped and the tag stays.
	TestTrue(TEXT("An asset change rebuilds the proxy where the process can render"), TickAndHasProxyTag(1) == !FApp::CanEverRender());
	TestEqual(TEXT("An asset change invalidates the render state"), Signals.NumInvalidated, 1);
	const FMassLightAssetsFragment* AssetsAfter = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetConstSharedFragmentDataPtr<FMassLightAssetsFragment>();
	UTEST_NOT_NULL(TEXT("The entity still carries an assets fragment"), AssetsAfter);
	TestEqual(TEXT("The shared fragment was swapped for one holding the profile"), AssetsAfter->IESTexture.Get(), Profile);
	TestTrue(TEXT("The light carries the created tag after the following tick"), TickAndHasProxyTag(1));

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightComponentRemovalStripsFragmentsTest, UE_TEST_NAME_ROOT ".ComponentRemovalStripsFragments"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightComponentRemovalStripsFragmentsTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world begins play"), Fixture.WorldWrapper.BeginPlayInTestWorld());

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light carries the created tag"), UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>());

	// The entity stays in the scene: this is the path where the component's own removal must strip what it published.
	UTEST_TRUE(TEXT("Removing the light component succeeds"), Child->RemoveComponent(Light));
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The entity keeps its Mass representation"), View.IsValid());
	TestNull(TEXT("The light fragment is gone"), View.GetFragmentDataPtr<FMassLightFragment>());
	TestNull(TEXT("The radiance fragment is gone"), View.GetFragmentDataPtr<FMassLightRadianceFragment>());
	TestNull(TEXT("The influence fragment is gone"), View.GetFragmentDataPtr<FMassLightInfluenceFragment>());
	TestNull(TEXT("The const shared assets fragment is gone"), View.GetConstSharedFragmentDataPtr<FMassLightAssetsFragment>());
	// The destroy observers strip the render state and defer the created tag removal to the next flush.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	TestFalse(TEXT("The created tag is gone with the render state"), UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>());

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// While the world's movement handler draws a light's entity away from where it is simulated, the transform publication stages its render offset.
// No mesh is on the entity, and the render signal is raised on the head of the chain the light follows, as a correction of a parent raises it.
// The render signal that ends the offset removes it.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetFollowsHeadOfChainTest, UE_TEST_NAME_ROOT ".RenderOffsetFollowsHeadOfChain"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetFollowsHeadOfChainTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Middle = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Head || !Middle || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the head of the chain succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head }));
	UTEST_TRUE(TEXT("Adding the middle of the chain under its head succeeds"), Head->AddEntitiesNative({ Middle }));
	UTEST_TRUE(TEXT("Adding the light child under the middle of the chain succeeds"), Middle->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head of the chain has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);

	// The nodes registered at scene entry are placed in the graph by the first Execute: a signal raised before it waits a frame.
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// Rotated about an axis the offset does not turn about, so an offset rotation taken on the wrong side of the simulated one shows.
	const FQuat HeadRotation(FVector::RightVector, UE_PI / 5.0);
	HeadTransform->SetLocalFTransform(FTransform(HeadRotation, FVector(50.0, 0.0, 0.0)));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light child follows the rotation of the head of the chain"), ChildTransform->GetGlobalFTransform().GetRotation().Equals(HeadRotation));
	UTEST_NULL(TEXT("A move of what the light follows stages no render offset"), FindRenderOffset(Child));

	// The light's render state redraws on the Mass signal, not on the fragment write.
	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	const FMassEntityHandle LightEntity = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity();
	int32 NumRenderTransformChanged = 0;
	const FDelegateHandle RenderTransformChangedHandle = SignalSubsystem->GetSignalDelegateByName(UE::Mass::Signals::RenderTransformChanged).AddLambda(
		[LightEntity, &NumRenderTransformChanged](FName, const TConstArrayView<FMassEntityHandle> Entities)
		{
			NumRenderTransformChanged += Entities.Contains(LightEntity) ? 1 : 0;
		});
	ON_SCOPE_EXIT
	{
		SignalSubsystem->GetSignalDelegateByName(UE::Mass::Signals::RenderTransformChanged).Remove(RenderTransformChangedHandle);
	};

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	DrawAtRenderOffset(Handler, ChildTransform, ChildTransform->GetGlobalFTransform());
	HeadTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light's entity takes its offset on the render signal of the head of its chain"), IsSmoothingOffset(FindRenderOffset(Child)));
	TestEqual(TEXT("Staging the offset tells the light's render state to redraw"), NumRenderTransformChanged, 1);

	// An offset that did not change is not published again.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	TestEqual(TEXT("A frame that leaves the offset as it was raises no signal"), NumRenderTransformChanged, 1);

	// The handler draws the entity elsewhere and nothing is signaled: an entity that carries an offset is asked again, and its fragment is rewritten.
	const FVector OffsetChange(0.0, 0.0, 25.0);
	Handler.Offset = OffsetChange;
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	const FMassRenderOffsetFragment* ChangedOffset = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The light's entity still carries its offset"), ChangedOffset);
	UTEST_TRUE(TEXT("A change of the offset reaches the fragment with no render signal raised"), ChangedOffset->Translation.Equals(RenderOffsetTranslation + OffsetChange));
	TestEqual(TEXT("A change of the offset tells the light's render state to redraw"), NumRenderTransformChanged, 2);

	// The handler stops presenting the entity away and nothing is signaled: the next publication still takes the offset back.
	Handler.Drawn = nullptr;
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The end of the offset takes the fragment back with no render signal raised"), FindRenderOffset(Child));
	TestEqual(TEXT("Taking the offset back tells the light's render state to redraw"), NumRenderTransformChanged, 3);

	UTEST_TRUE(TEXT("Removing the chain from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A light whose entity moves in the frame a correction of what it follows starts takes its render offset in that frame.
// Its transform sync sees a move and no render signal, so the move itself asks for the offset while the world has one in flight.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetFollowsMovingChildTest, UE_TEST_NAME_ROOT ".RenderOffsetFollowsMovingChild"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetFollowsMovingChildTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Head || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the head succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head }));
	UTEST_TRUE(TEXT("Adding the light child under the head succeeds"), Head->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// The head is corrected and moved in one frame, so the child's sync runs once and finds a move.
	const FTransform MovedHead(FVector(80.0, 0.0, 0.0));
	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	DrawAtRenderOffset(Handler, ChildTransform, MovedHead);
	HeadTransform->SignalRenderTransformChanged();
	HeadTransform->SetLocalFTransform(MovedHead);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The child follows the move of its head"), ChildTransform->GetGlobalFTransform().Equals(MovedHead));
	UTEST_TRUE(TEXT("The moved child takes its offset in the frame the correction starts"), IsSmoothingOffset(FindRenderOffset(Child)));

	UTEST_TRUE(TEXT("Removing the chain from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// An entity that enters the scene while the movement handler draws it away from where it is simulated is built with its render offset.
// It does not wait for the next render signal of its transform, so the light's render state is created where the entity is drawn.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetSceneEntryTest, UE_TEST_NAME_ROOT ".SceneEntryStagesRenderOffset"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetSceneEntryTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	verse::transform_component* TransformComponent = Child->GetOrCreateComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The light child has a transform"), TransformComponent);

	// The handler answers with a fixed drawn pose, so the offset is read against where the entity is simulated once it is in the scene.
	const FTransform DrawnTransform(FQuat(FVector::UpVector, UE_PI / 6.0), FVector(700.0, -400.0, 250.0));
	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn = TransformComponent;
	Handler.Simulated = DrawnTransform;

	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	const FTransform SimulatedTransform = TransformComponent->GetGlobalFTransform();
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The entity is built with its render offset, with no render signal raised"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset translation is how far the entity is drawn from where it is simulated")
		, OffsetFragment->Translation.Equals(DrawnTransform.GetLocation() - SimulatedTransform.GetLocation()));
	UTEST_TRUE(TEXT("The offset rotation turns the simulated rotation into the drawn one")
		, (OffsetFragment->Rotation * SimulatedTransform.GetRotation()).Equals(DrawnTransform.GetRotation()));

	// The entity leaves the scene and comes back once the handler presents it where it is simulated: the offset it was built with is gone.
	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	Handler.Drawn = nullptr;
	UTEST_TRUE(TEXT("Adding the light entity back to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The re-added entity has a Mass entity"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
	UTEST_NULL(TEXT("The re-added entity is built with no render offset"), FindRenderOffset(Child));

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

#if WITH_AUTOMATION_WORKER
//-----------------------------------------------------------------------------
// A transform that changes between the initialization of its entity and the scene entry is not published: its component is not in the scene.
// A handler that reevaluates the transform of an entity entering the scene does so in that window too.
// Both entities are still built where they stand, with the render offset measured from there.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetSceneEntryReevaluationTest, UE_TEST_NAME_ROOT ".SceneEntryReevaluationKeepsSimulatedPose"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetSceneEntryReevaluationTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Parent = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Parent || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light child under its parent outside the scene succeeds"), Parent->AddEntitiesNative({ Child }));
	verse::transform_component* ParentTransform = Parent->GetOrCreateComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetOrCreateComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The parent has a transform"), ParentTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);

	// Initialized outside the scene, the way a simulation entity is before it is added to it.
	// The child's pending Mass transform is taken here.
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	FEntityAutomationAccess::NotifyInitialize(Parent, World);

	// The parent moves before the scene entry, which leaves the child's transform to reevaluate at its next read.
	const FVector ParentLocation(300.0, -200.0, 50.0);
	ParentTransform->SetLocalFTransform(FTransform(ParentLocation));

	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(ChildTransform);
	FEntityAutomationAccess::NotifyAddedToScene(Parent, World);
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());

	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The child has a Mass entity"), View.IsValid());
	const FMassEntityView ParentView = UE::SceneGraphAPI::Mass::GetEntityView(Parent);
	UTEST_TRUE(TEXT("The parent has a Mass entity"), ParentView.IsValid());
	UTEST_TRUE(TEXT("The parent is built where it moved to"), ParentView.GetFragmentData<FTransformFragment>().GetTransform().GetLocation().Equals(ParentLocation));
	const FTransform SimulatedTransform = ChildTransform->GetGlobalFTransformDirect();
	UTEST_TRUE(TEXT("The child follows its parent"), SimulatedTransform.GetLocation().Equals(ParentLocation));
	UTEST_TRUE(TEXT("The entity is built at the reevaluated pose"), View.GetFragmentData<FTransformFragment>().GetTransform().Equals(SimulatedTransform));
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The entity is built with its render offset"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is measured from the reevaluated pose"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	FEntityAutomationAccess::NotifyRemovingFromScene(Parent, World);
	FEntityAutomationAccess::NotifyUninitialize(Parent, World);
	return true;
}
#endif // WITH_AUTOMATION_WORKER

//-----------------------------------------------------------------------------
// Evaluating a render offset reads the transform, which reevaluates it when its origin moved and nothing read it since.
// The pose that read finds is published in the same end-of-frame pass as the offset measured from it.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetReevaluatedPoseTest, UE_TEST_NAME_ROOT ".RenderOffsetPublishesReevaluatedPose"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetReevaluatedPoseTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Head || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the head and the light child succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head, Child }));
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(ChildTransform);
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The light's entity carries its offset"), FindRenderOffset(Child));

	// The child takes the head as its origin and the head moves in the same frame.
	// The node that follows the new origin is placed in the graph by the next Execute, so the move does not reach the child before the frame ends.
	// Its transform is first read by the evaluation of its offset.
	verse::entity_origin* Origin = NewObject<verse::entity_origin>(Child);
	Origin->SetEntityNative(Head);
	ChildTransform->SetOrigin(TInterfaceInstance<verse::origin>(Origin));
	const FVector MovedHeadLocation(80.0, 0.0, 0.0);
	HeadTransform->SetLocalFTransform(FTransform(MovedHeadLocation));
	Fixture.WorldWrapper.GetTestWorld()->SendAllEndOfFrameUpdates();

	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The child has a Mass entity"), View.IsValid());
	UTEST_TRUE(TEXT("The child follows the move of its head"), ChildTransform->GetGlobalFTransformDirect().GetLocation().Equals(MovedHeadLocation));
	UTEST_TRUE(TEXT("The pose the offset was measured from is published in the same pass")
		, View.GetFragmentData<FTransformFragment>().GetTransform().GetLocation().Equals(MovedHeadLocation));
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The light's entity still carries its offset"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is measured from the reevaluated pose"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Removing the head from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// An entity that moves to another world leaves its render offset entries in the queue of the world it left.
// Tearing that world down releases its queue, which leaves alone the flags the entity holds in its new world.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetWorldLeftTeardownTest, UE_TEST_NAME_ROOT ".RenderOffsetSurvivesTeardownOfWorldLeft"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetWorldLeftTeardownTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	TUniquePtr<FSceneGraphGameWorldFixture> WorldLeft = MakeUnique<FSceneGraphGameWorldFixture>();
	if (!Fixture.Initialize(*this) || !WorldLeft->Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light child to the first world succeeds"), WorldLeft->RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* ChildTransform = Child->GetOrCreateComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	{
		// Queued in the first world and not flushed: the entry outlives the move.
		FEntityTestHelpers::FScopedRenderOffsetHandler WorldLeftHandler(*WorldLeft->WorldWrapper.GetTestWorld());
		ChildTransform->SignalRenderTransformChanged();
		UTEST_TRUE(TEXT("Removing the light child from the first world succeeds"), Child->RemoveFromParentNative());
	}

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	UTEST_TRUE(TEXT("Adding the light child to the second world succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("Nothing presents the light away yet"), FindRenderOffset(Child));

	DrawAtRenderOffset(Handler, ChildTransform, ChildTransform->GetGlobalFTransform());
	ChildTransform->SignalRenderTransformChanged();
	WorldLeft.Reset();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light takes its offset though the world it left released its queue in between"), IsSmoothingOffset(FindRenderOffset(Child)));

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// An entity removed from the scene while it is presented away and added back is built with its offset.
// Nothing queued it, so only the fragment its Mass entity carries has it asked again, which is what takes the offset back.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetSceneReAddTest, UE_TEST_NAME_ROOT ".RenderOffsetSurvivesSceneReAdd"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetSceneReAddTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	DrawAtRenderOffset(Handler, ChildTransform, ChildTransform->GetGlobalFTransform());
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light's entity takes its offset"), IsSmoothingOffset(FindRenderOffset(Child)));

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Adding the light child back to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The entity is built again with its offset"), IsSmoothingOffset(FindRenderOffset(Child)));
	// Lands what the scene entry queued, so the frame after it has nothing but the fragment to go by.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("A frame that leaves the offset as it was keeps it"), IsSmoothingOffset(FindRenderOffset(Child)));

	Handler.Drawn = nullptr;
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The end of the offset takes the fragment back with nothing queued for the entity"), FindRenderOffset(Child));

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A world whose handler presents every entity where it is simulated asks it about nothing, however its entities move.
// The entities have a transform and nothing that draws them, since a component that draws one asks the handler on its own.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetIdleWorldTest, UE_TEST_NAME_ROOT ".WorldWithoutRenderOffsetAsksNothing"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetIdleWorldTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	verse::entity* Alone = Fixture.CreateDetachedChild(*this);
	if (!Head || !Child || !Alone)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the head and the entity that follows nothing succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head, Alone }));
	UTEST_TRUE(TEXT("Adding the child under the head succeeds"), Head->AddEntitiesNative({ Child }));
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	verse::transform_component* AloneTransform = Alone->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The child has a transform"), ChildTransform);
	UTEST_NOT_NULL(TEXT("The entity that follows nothing has a transform"), AloneTransform);
	UTEST_TRUE(TEXT("The child has a Mass entity"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// Installed once the entities are built: a build asks the handler once.
	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	constexpr int32 NumFrames = 3;
	for (int32 Frame = 1; Frame <= NumFrames; ++Frame)
	{
		HeadTransform->SetLocalFTransform(FTransform(FVector(10.0 * Frame, 0.0, 0.0)));
		AloneTransform->SetLocalFTransform(FTransform(FVector(0.0, 10.0 * Frame, 0.0)));
		Fixture.TickWorldAndSendEndOfFrameUpdates();
	}
	UTEST_TRUE(TEXT("The child follows the moves of its head"), ChildTransform->GetGlobalFTransform().GetLocation().Equals(FVector(10.0 * NumFrames, 0.0, 0.0)));
	TestEqual(TEXT("Entities that move while none is presented away cost no handler call"), Handler.NumAsks, 0);

	UTEST_TRUE(TEXT("Removing the head from the scene succeeds"), Head->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Removing the entity that follows nothing from the scene succeeds"), Alone->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A world that loses its movement handler presents every entity where it is simulated.
// Nothing signals the entities that carried a render offset, so the publication asks about them and takes their offset back.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetHandlerRemovedTest, UE_TEST_NAME_ROOT ".HandlerRemovalTakesRenderOffsetBack"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetHandlerRemovedTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	const FMassEntityHandle LightEntity = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity();
	int32 NumRenderTransformChanged = 0;
	const FDelegateHandle RenderTransformChangedHandle = SignalSubsystem->GetSignalDelegateByName(UE::Mass::Signals::RenderTransformChanged).AddLambda(
		[LightEntity, &NumRenderTransformChanged](FName, const TConstArrayView<FMassEntityHandle> Entities)
		{
			NumRenderTransformChanged += Entities.Contains(LightEntity) ? 1 : 0;
		});
	ON_SCOPE_EXIT
	{
		SignalSubsystem->GetSignalDelegateByName(UE::Mass::Signals::RenderTransformChanged).Remove(RenderTransformChangedHandle);
	};

	{
		FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
		DrawAtRenderOffset(Handler, ChildTransform, ChildTransform->GetGlobalFTransform());
		ChildTransform->SignalRenderTransformChanged();
		Fixture.TickWorldAndSendEndOfFrameUpdates();
		UTEST_TRUE(TEXT("The light's entity takes its offset"), IsSmoothingOffset(FindRenderOffset(Child)));
		TestEqual(TEXT("Staging the offset tells the light's render state to redraw"), NumRenderTransformChanged, 1);
	}

	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The offset is taken back once the world has no handler"), FindRenderOffset(Child));
	TestEqual(TEXT("Taking the offset back tells the light's render state to redraw"), NumRenderTransformChanged, 2);

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A Mass entity destroyed while a render offset evaluation is queued for it leaves that entry behind, and the entity built in its place starts clean.
// The render signal raised once the new one stands queues it again, and the entry left behind is not taken for it.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetMassRebuildTest, UE_TEST_NAME_ROOT ".RenderOffsetFollowsMassEntityRebuild"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetMassRebuildTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	if (!Child)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	const FMassEntityHandle FirstEntity = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity();

	// Queued for the first Mass entity, which is destroyed before a publication runs.
	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	ChildTransform->SignalRenderTransformChanged();
	UE::SceneGraphAPI::Mass::DestroyMassEntity(Child);
	UE::SceneGraphAPI::Mass::EnsureMassEntityCreated(Child);
	const FMassEntityView RebuiltView = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("A new Mass entity is built from the surviving state"), RebuiltView.IsValid());
	UTEST_TRUE(TEXT("The new Mass entity is not the destroyed one"), RebuiltView.GetEntity() != FirstEntity);
	UTEST_NULL(TEXT("Nothing presents the entity away yet"), FindRenderOffset(Child));

	Handler.Drawn.Add(ChildTransform);
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The rebuilt entity takes its offset on the render signal raised after the rebuild"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is the one the handler presents"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	UTEST_TRUE(TEXT("Removing the child from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// An entity that follows another through an origin is presented away with it, as a child is with its parent.
// The origin is set before the correction starts.
// The entity takes its offset on the render signal of its origin, whether or not the origin also moves.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetFollowsOriginTest, UE_TEST_NAME_ROOT ".RenderOffsetFollowsOrigin"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetFollowsOriginTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Head || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the head and the light child succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head, Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);

	verse::entity_origin* Origin = NewObject<verse::entity_origin>(Child);
	Origin->SetEntityNative(Head);
	ChildTransform->SetOrigin(TInterfaceInstance<verse::origin>(Origin));
	// The node that follows the origin is placed in the graph by the next Execute.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// The origin is corrected and does not move.
	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(ChildTransform);
	HeadTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The light's entity takes its offset on the render signal of its origin"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is the one the handler presents"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	Handler.Drawn.Reset();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The end of the offset takes the fragment back"), FindRenderOffset(Child));

	// The origin is corrected and moved in one frame, so the reevaluation of the light's transform finds a move.
	const FVector LocationBeforeMove = ChildTransform->GetGlobalFTransform().GetLocation();
	const FVector HeadMove(80.0, 0.0, 0.0);
	Handler.Drawn.Add(ChildTransform);
	HeadTransform->SignalRenderTransformChanged();
	HeadTransform->SetLocalFTransform(FTransform(HeadMove));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light follows the move of its origin"), ChildTransform->GetGlobalFTransform().GetLocation().Equals(LocationBeforeMove + HeadMove));
	OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The moved light takes its offset in the frame the correction of its origin starts"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is measured from the moved pose"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	UTEST_TRUE(TEXT("Removing the light child from the scene succeeds"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Removing the head from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// What an entity follows is the nearest transform up its parents: a parent with no transform of its own is passed over.
// A light under such a parent takes its offset in the frame the head of the chain is corrected and moved.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetAcrossBareParentTest, UE_TEST_NAME_ROOT ".RenderOffsetFollowsHeadAcrossParentWithoutTransform"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetAcrossBareParentTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Middle = Fixture.RootEntity->CreateEntityNative<verse::entity>();
	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Head || !Middle || !Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Detaching the middle of the chain succeeds"), Middle->RemoveFromParentNative());
	UTEST_NULL(TEXT("The middle of the chain has no transform"), Middle->GetComponentByType<verse::transform_component>());
	UTEST_TRUE(TEXT("Adding the head of the chain succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head }));
	UTEST_TRUE(TEXT("Adding the middle of the chain under its head succeeds"), Head->AddEntitiesNative({ Middle }));
	UTEST_TRUE(TEXT("Adding the light child under the middle of the chain succeeds"), Middle->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	UTEST_NULL(TEXT("The middle of the chain still has no transform"), Middle->GetComponentByType<verse::transform_component>());
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head of the chain has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The light child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	const FVector HeadMove(80.0, 0.0, 0.0);
	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(ChildTransform);
	HeadTransform->SignalRenderTransformChanged();
	HeadTransform->SetLocalFTransform(FTransform(HeadMove));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The light follows the move of the head of its chain"), ChildTransform->GetGlobalFTransform().GetLocation().Equals(HeadMove));
	const FMassRenderOffsetFragment* OffsetFragment = FindRenderOffset(Child);
	UTEST_NOT_NULL(TEXT("The moved light takes its offset in the frame the correction of the head starts"), OffsetFragment);
	UTEST_TRUE(TEXT("The offset is measured from the moved pose"), OffsetFragment->Translation.Equals(RenderOffsetTranslation));

	UTEST_TRUE(TEXT("Removing the chain from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// An entity that carries a render offset is asked about once on every pass, whether or not its transform raised the render signal.
// The render signal that ends the offset does not have it asked about a second time.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetSignaledCarrierTest, UE_TEST_NAME_ROOT ".SignaledCarrierIsAskedOnce"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetSignaledCarrierTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	// A transform and nothing that draws it: a component that draws the entity asks the handler on its own.
	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	if (!Child)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(ChildTransform);
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The entity takes its offset"), FindRenderOffset(Child));

	Handler.NumAsks = 0;
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The entity still carries its offset"), FindRenderOffset(Child));
	TestEqual(TEXT("A render signal on an entity that carries its offset has it asked about once"), Handler.NumAsks, 1);

	Handler.NumAsks = 0;
	Handler.Drawn.Reset();
	ChildTransform->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The end of the offset takes the fragment back"), FindRenderOffset(Child));
	TestEqual(TEXT("The render signal that ends the offset has the entity asked about once"), Handler.NumAsks, 1);

	UTEST_TRUE(TEXT("Removing the child from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A transform that moves looks for the render offset of its parent or origin only while some world has one queued or carried.
// That has to be known in the frame the offset appears, wherever it came from.
// It may come from an entity built with it, one that has carried it for frames, or a render signal.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetWorkSeenTest, UE_TEST_NAME_ROOT ".MovedDependentSeesRenderOffsetWork"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetWorkSeenTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Head = Fixture.CreateDetachedChild(*this);
	verse::entity* Child = Fixture.CreateDetachedChild(*this);
	if (!Head || !Child)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	verse::transform_component* HeadTransform = Head->GetComponentByType<verse::transform_component>();
	verse::transform_component* ChildTransform = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The head has a transform"), HeadTransform);
	UTEST_NOT_NULL(TEXT("The child has a transform"), ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// The head enters the scene presented away, so it is built with its offset: nothing is queued, and no publication has run since.
	// The child takes it as its origin in that frame, which moves the child.
	FCountingRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	Handler.Drawn.Add(HeadTransform);
	UTEST_TRUE(TEXT("Adding the head to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Head }));
	UTEST_NOT_NULL(TEXT("The head is built with its offset"), FindRenderOffset(Head));
	HeadTransform->SetLocalFTransform(FTransform(FVector(300.0, 0.0, 0.0)));
	Handler.Drawn.Add(ChildTransform);
	verse::entity_origin* Origin = NewObject<verse::entity_origin>(Child);
	Origin->SetEntityNative(Head);
	ChildTransform->SetOrigin(TInterfaceInstance<verse::origin>(Origin));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The child takes its offset in the frame it follows an origin built with one"), FindRenderOffset(Child));

	// The head has carried its offset for frames and nothing is queued: a move of the head still has the child asked about.
	Handler.Drawn.Remove(ChildTransform);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The child is presented where it is simulated again"), FindRenderOffset(Child));
	UTEST_NOT_NULL(TEXT("The head still carries its offset"), FindRenderOffset(Head));
	Handler.Drawn.Add(ChildTransform);
	HeadTransform->SetLocalFTransform(FTransform(FVector(350.0, 0.0, 0.0)));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The child takes its offset on a move of an origin that carries one"), FindRenderOffset(Child));

	// Every offset ends, frames pass with none, then the head is corrected and moved in one frame.
	Handler.Drawn.Reset();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The head is presented where it is simulated again"), FindRenderOffset(Head));
	UTEST_NULL(TEXT("The child is presented where it is simulated again"), FindRenderOffset(Child));
	Handler.Drawn.Add(ChildTransform);
	HeadTransform->SignalRenderTransformChanged();
	HeadTransform->SetLocalFTransform(FTransform(FVector(400.0, 0.0, 0.0)));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NOT_NULL(TEXT("The child takes its offset in the frame a correction of its origin starts again"), FindRenderOffset(Child));

	UTEST_TRUE(TEXT("Removing the child from the scene succeeds"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Removing the head from the scene succeeds"), Head->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A mesh's render transform override and the entity's render offset are two fragments.
// While the handler draws the entity away, a light beside an overridden mesh follows the offset and the mesh keeps its override.
// Removing the light takes neither with it.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetBesideMeshOverrideTest, UE_TEST_NAME_ROOT ".RenderOffsetBesideMeshOverride"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetBesideMeshOverrideTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphMassTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	verse::sphere_light_component* Light = Child->GetOrCreateComponentByType<verse::sphere_light_component>();
	UTEST_NOT_NULL(TEXT("The mesh child takes a light"), Light);
	UTEST_TRUE(TEXT("Adding the mesh and light child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	verse::transform_component* TransformComponent = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The child has a transform"), TransformComponent);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	MeshComponent->SetRenderTransformOverride(MeshOverrideTransform);
	UTEST_TRUE(TEXT("The mesh publishes its override"), IsMeshOverride(FindMeshOverride(Child)));
	UTEST_NULL(TEXT("A mesh override stages no render offset"), FindRenderOffset(Child));

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	DrawAtRenderOffset(Handler, TransformComponent, TransformComponent->GetGlobalFTransform());
	TransformComponent->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The entity takes its offset beside the mesh's override"), IsSmoothingOffset(FindRenderOffset(Child)));
	UTEST_TRUE(TEXT("The offset leaves the mesh's override as it was"), IsMeshOverride(FindMeshOverride(Child)));

	// The entity stays in the scene: the light owns neither fragment.
	UTEST_TRUE(TEXT("Removing the light component succeeds"), Child->RemoveComponent(Light));
	UTEST_TRUE(TEXT("The mesh's override outlives the light"), IsMeshOverride(FindMeshOverride(Child)));
	UTEST_TRUE(TEXT("The entity's offset outlives the light"), IsSmoothingOffset(FindRenderOffset(Child)));

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A mesh outside the world publishes no render transform override, and the entity still takes its render offset.
// The mesh publishes its override as it enters the world and takes it back once it is cleared, with the offset untouched by either.
// The render signal that ends the offset takes the offset back.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightRenderOffsetBesideMeshOutsideWorldTest, UE_TEST_NAME_ROOT ".RenderOffsetBesideMeshOutsideWorld"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightRenderOffsetBesideMeshOutsideWorldTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;
	using namespace SceneGraphMassLightTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FScopedBoolCVar EnableMassRendering{UE::SceneGraphConfig::MassRenderingEnabledCVarName, true};
	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphMassTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (!MeshComponent)
	{
		return false;
	}
	verse::sphere_light_component* Light = Child->GetOrCreateComponentByType<verse::sphere_light_component>();
	UTEST_NOT_NULL(TEXT("The mesh child takes a light"), Light);
	UTEST_TRUE(TEXT("Adding the mesh and light child to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The light presents through Mass"), Light->PresentsThroughMass());
	verse::transform_component* TransformComponent = Child->GetComponentByType<verse::transform_component>();
	UTEST_NOT_NULL(TEXT("The child has a transform"), TransformComponent);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	// A disabled mesh stays in the scene but leaves the world, and its presentation fragments leave with it.
	MeshComponent->Disable();
	MeshComponent->SetRenderTransformOverride(MeshOverrideTransform);
	UTEST_NULL(TEXT("A mesh outside the world publishes no override"), FindMeshOverride(Child));

	FEntityTestHelpers::FScopedRenderOffsetHandler Handler(*Fixture.WorldWrapper.GetTestWorld());
	DrawAtRenderOffset(Handler, TransformComponent, TransformComponent->GetGlobalFTransform());
	TransformComponent->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The entity takes its offset beside a mesh outside the world"), IsSmoothingOffset(FindRenderOffset(Child)));
	UTEST_NULL(TEXT("The offset publishes no override for the mesh"), FindMeshOverride(Child));

	MeshComponent->Enable();
	UTEST_TRUE(TEXT("The mesh publishes its override as it enters the world"), IsMeshOverride(FindMeshOverride(Child)));
	TransformComponent->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The entity keeps its offset beside the published override"), IsSmoothingOffset(FindRenderOffset(Child)));

	MeshComponent->ClearRenderTransformOverride();
	UTEST_NULL(TEXT("Clearing the override takes the mesh's fragment back"), FindMeshOverride(Child));
	UTEST_TRUE(TEXT("Clearing the override leaves the entity's offset"), IsSmoothingOffset(FindRenderOffset(Child)));

	Handler.Drawn = nullptr;
	TransformComponent->SignalRenderTransformChanged();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_NULL(TEXT("The render signal that ends the offset takes the offset back"), FindRenderOffset(Child));

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

#if WITH_EDITOR
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightEditorWorldPresentationTest, UE_TEST_NAME_ROOT ".EditorWorldPresentation"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassLightEditorWorldPresentationTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}

	const bool bUsesEditorLightIcon = UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere);
	const int32 ActorCountBeforeScene = Fixture.CountActors();
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));

	if (!bUsesEditorLightIcon)
	{
		// Without the editor's ITF light icon, an editor-world light keeps its proxy actor so it stays selectable.
		TestFalse(TEXT("Without the editor light icon an editor-world light does not present through Mass"), Light->PresentsThroughMass());
		TestNotNull(TEXT("Without the editor light icon an editor-world light spawns a proxy light component"), Light->GetProxyLightComponent());
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());
		TestNull(TEXT("No light fragment is contributed on the actor fallback path"), View.GetFragmentDataPtr<FMassLightFragment>());
		UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());

		// A game world has no editor icon and still presents local lights through Mass.
		FSceneGraphGameWorldFixture GameFixture;
		if (!GameFixture.Initialize(*this, EWorldType::Game))
		{
			return false;
		}
		verse::entity* GameChild = nullptr;
		verse::sphere_light_component* GameLight = GameFixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, GameChild);
		if (!GameLight)
		{
			return false;
		}
		UTEST_TRUE(TEXT("Adding the game-world light entity to the scene succeeds"), GameFixture.RootEntity->AddEntitiesNative({ GameChild }));
		TestTrue(TEXT("A game-world light still presents through Mass when the editor light icon is off"), GameLight->PresentsThroughMass());
		TestNull(TEXT("A game-world light spawns no proxy light component"), GameLight->GetProxyLightComponent());
		{
			const FMassEntityView GameView = UE::SceneGraphAPI::Mass::GetEntityView(GameChild);
			UTEST_TRUE(TEXT("The game-world light entity has a Mass representation"), GameView.IsValid());
			UTEST_NOT_NULL(TEXT("A game-world light contributes its light fragment"), GameView.GetFragmentDataPtr<FMassLightFragment>());
		}
		UTEST_TRUE(TEXT("Removing the game-world entity from the scene succeeds"), GameChild->RemoveFromParentNative());
		return true;
	}

	TestTrue(TEXT("With the editor light icon an editor-world light presents through Mass"), Light->PresentsThroughMass());
	TestEqual(TEXT("The Mass path spawns no actor in an editor world"), Fixture.CountActors(), ActorCountBeforeScene);
	TestNull(TEXT("The Mass path spawns no proxy light component"), Light->GetProxyLightComponent());

	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());
		UTEST_NOT_NULL(TEXT("Light fragment"), View.GetFragmentDataPtr<FMassLightFragment>());

		const FMassTypeElementFragment* TypeElementFragment = View.GetFragmentDataPtr<FMassTypeElementFragment>();
		UTEST_NOT_NULL(TEXT("Typed element fragment"), TypeElementFragment);
		TestTrue(TEXT("The typed element handle is set"), TypeElementFragment->TypeElementHandle.IsSet());

		// The mesh's fragment is the mesh publisher's alone; a light never authors it.
		TestNull(TEXT("No mesh visualization fragment"), View.GetConstSharedFragmentDataPtr<FMassEditorVisualizationFragment>());
	}

	// Selection on the Mass path is tracked by the editor's visualizer, so calling the setter leaves Mass fragments unchanged.
	Light->SetRenderAsSelected(true);
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity keeps its Mass representation when selected"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment remains present when selected"), LightFragment);
		TestTrue(TEXT("Selecting the light leaves bAffectsWorld unchanged"), LightFragment->bAffectsWorld);
		TestNull(TEXT("Selecting a light still authors no mesh visualization fragment")
			, View.GetConstSharedFragmentDataPtr<FMassEditorVisualizationFragment>());
	}
	Light->SetRenderAsSelected(false);
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity keeps its Mass representation when deselected"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment remains present when deselected"), LightFragment);
		TestTrue(TEXT("Deselecting the light leaves bAffectsWorld unchanged"), LightFragment->bAffectsWorld);
		TestNull(TEXT("Deselecting a light still authors no mesh visualization fragment")
			, View.GetConstSharedFragmentDataPtr<FMassEditorVisualizationFragment>());
	}

	// Hiding in the editor stops the light itself, matching hiding the proxy actor on the actor path.
	Light->SetHiddenInEditor(true);
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation after hiding"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment after hiding"), LightFragment);
		TestFalse(TEXT("A hidden light no longer affects the world"), LightFragment->bAffectsWorld);
	}

	Light->SetHiddenInEditor(false);
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation after unhiding"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment after unhiding"), LightFragment);
		TestTrue(TEXT("An unhidden light affects the world again"), LightFragment->bAffectsWorld);
	}

	// The editor transform path removes and re-adds the entity on every drag step without re-pushing hidden state,
	// so the hidden state must come back with the entity.
	Light->SetHiddenInEditor(true);
	UTEST_TRUE(TEXT("Removing the hidden entity from the scene succeeds"), Child->RemoveFromParentNative());
	UTEST_TRUE(TEXT("Re-adding the entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity has a Mass representation after the re-add"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment after the re-add"), LightFragment);
		TestFalse(TEXT("The re-added light is still published as hidden"), LightFragment->bAffectsWorld);
	}

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightEditorWorldLateLightPublishesTypedElementTest, UE_TEST_NAME_ROOT ".EditorWorldLateLightPublishesTypedElement"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassLightEditorWorldLateLightPublishesTypedElementTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	if (!UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere))
	{
		AddInfo(TEXT("Editor light icon is off, so editor-world lights use the proxy actor path: skipped"));
		return true;
	}

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}

	// The level editor's add-component flow: the entity is already in the scene, so its Mass entity is built before the light contributes.
	// A transform component rather than the fixture's hand-staged transform fragment: the light creates one on initialization,
	// and two stagings of the same fragment type are an ownership conflict.
	verse::entity* Child = nullptr;
	if (!Fixture.CreateDetachedChildWith<verse::transform_component>(*this, Child))
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the transform-only entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The transform-only entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());
	TestNull(TEXT("A transform-only entity has no typed element fragment"), UE::SceneGraphAPI::Mass::GetEntityView(Child).GetFragmentDataPtr<FMassTypeElementFragment>());

	verse::sphere_light_component* Light = Child->GetOrCreateComponentByType<verse::sphere_light_component>();
	UTEST_NOT_NULL(TEXT("The light component"), Light);
	Fixture.TickWorldAndSendEndOfFrameUpdates();

	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The entity keeps its Mass representation"), View.IsValid());
	UTEST_NOT_NULL(TEXT("Light fragment"), View.GetFragmentDataPtr<FMassLightFragment>());

	// A staged initialization fragment would never reach a built entity; the publish must write the live entity.
	const FMassTypeElementFragment* TypeElementFragment = View.GetFragmentDataPtr<FMassTypeElementFragment>();
	UTEST_NOT_NULL(TEXT("Typed element fragment on the live entity"), TypeElementFragment);
	TestTrue(TEXT("The typed element handle is set"), TypeElementFragment->TypeElementHandle.IsSet());

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightEditorWorldCleanupReleasesRenderStateTest, UE_TEST_NAME_ROOT ".EditorWorldCleanupReleasesRenderState"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphMassLightEditorWorldCleanupReleasesRenderStateTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	if (!UE::SceneGraphLights::UsesEditorLightIcon(ESceneGraphLightType::Sphere))
	{
		AddInfo(TEXT("Editor light icon is off, so editor-world lights use the proxy actor path: skipped"));
		return true;
	}

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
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

	// Driven through the executor rather than world ticks, as the mesh tests do.
	// The setup pass builds the light render state, the create pass adds the proxy to the scene.
	UMassProcessor* SetupProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassSetupRenderStateProcessor"));
	UMassProcessor* CreateProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassCreateRenderStateProcessor"));
	UTEST_NOT_NULL(TEXT("Setup pass processor"), SetupProcessor);
	UTEST_NOT_NULL(TEXT("Create pass processor"), CreateProcessor);
	RunProcessor(Fixture, SetupProcessor);
	RunProcessor(Fixture, CreateProcessor);
	UTEST_TRUE(TEXT("The light's create pass ran"), UE::SceneGraphAPI::Mass::GetEntityView(Child).HasTag<FMassLightSceneProxyCreatedTag>());

	// The entity stays in the scene, as a level change leaves it:
	// the world cleanup sweep must release the proxy before the scene is deleted.
	// NullRHI never creates a proxy.
	UTEST_TRUE(TEXT("Destroying the world succeeds"), Fixture.WorldWrapper.DestroyTestWorld(false));
	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightDirectionalKeepsActorTest, UE_TEST_NAME_ROOT ".DirectionalKeepsActor", SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightDirectionalKeepsActorTest::RunTest(const FString& Parameters)
{
	return SceneGraphMassLightTests::ExpectActorPath<verse::directional_light_component>(*this, /*bMassLightsEnabled*/ true);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightDisabledCVarKeepsActorTest, UE_TEST_NAME_ROOT ".DisabledCVarKeepsActor", SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightDisabledCVarKeepsActorTest::RunTest(const FString& Parameters)
{
	return SceneGraphMassLightTests::ExpectActorPath<verse::sphere_light_component>(*this, /*bMassLightsEnabled*/ false);
}

#if WITH_EDITOR
// Color temperature and the capsule falloff are authored through editor-only setters.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightActorPathTemperatureAndFalloffTest, UE_TEST_NAME_ROOT ".ActorPathCarriesTemperatureAndCapsuleFalloff"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightActorPathTemperatureAndFalloffTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar DisableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, false};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::capsule_light_component* Light = Fixture.CreateDetachedChildWith<verse::capsule_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetUseTemperature(true);
	Light->SetTemperature(3200.0);
	Light->SetUseInverseSquaredFalloff(false);
	Light->SetLightFalloffExponent(4.0);

	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	const UPointLightComponent* ProxyLight = Cast<UPointLightComponent>(Light->GetProxyLightComponent());
	UTEST_NOT_NULL(TEXT("A capsule light spawns a point light proxy"), ProxyLight);

	TestTrue(TEXT("UseTemperature staged before scene entry reaches the spawned proxy"), ProxyLight->bUseTemperature != 0);
	TestEqual(TEXT("Temperature staged before scene entry reaches the spawned proxy"), ProxyLight->Temperature, 3200.0f);
	TestFalse(TEXT("UseInverseSquaredFalloff staged before scene entry reaches the spawned proxy"), ProxyLight->bUseInverseSquaredFalloff != 0);
	TestEqual(TEXT("LightFalloffExponent staged before scene entry reaches the spawned proxy"), ProxyLight->LightFalloffExponent, 4.0f);

	Light->SetUseTemperature(false);
	Light->SetTemperature(9000.0);
	Light->SetUseInverseSquaredFalloff(true);
	Light->SetLightFalloffExponent(2.0);

	TestFalse(TEXT("A later UseTemperature write reaches the live proxy"), ProxyLight->bUseTemperature != 0);
	TestEqual(TEXT("A later Temperature write reaches the live proxy"), ProxyLight->Temperature, 9000.0f);
	TestTrue(TEXT("A later UseInverseSquaredFalloff write reaches the live proxy"), ProxyLight->bUseInverseSquaredFalloff != 0);
	TestEqual(TEXT("A later LightFalloffExponent write reaches the live proxy"), ProxyLight->LightFalloffExponent, 2.0f);

	// Removed while the world still has its context, so the proxy actor is not left to the world wrapper's teardown.
	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightTemperatureAndFalloffSettersTest, UE_TEST_NAME_ROOT ".TemperatureAndCapsuleFalloffSettersReachLiveFragments"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightTemperatureAndFalloffSettersTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world begins play"), Fixture.WorldWrapper.BeginPlayInTestWorld());

	verse::entity* Child = nullptr;
	verse::capsule_light_component* Light = Fixture.CreateDetachedChildWith<verse::capsule_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	// Two frames cover the entity's deferred creation and the pass that adds the render state.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	UTEST_TRUE(TEXT("The entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());

	// The view is fetched again after the writes because a write may move the entity.
	Light->SetUseTemperature(true);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Light->SetTemperature(3200.0);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity is still live after the temperature writes"), View.IsValid());
		const FMassLightRadianceFragment* RadianceFragment = View.GetFragmentDataPtr<FMassLightRadianceFragment>();
		UTEST_NOT_NULL(TEXT("Radiance fragment"), RadianceFragment);
		TestTrue(TEXT("UseTemperature reaches the live radiance fragment"), RadianceFragment->bUseTemperature != 0);
		TestEqual(TEXT("Temperature reaches the live radiance fragment"), RadianceFragment->Temperature, 3200.0f);
	}
	TestEqual(TEXT("Each temperature write raises the dynamic property signal"), Signals.NumDynamicPropertyChanged, 2);
	TestEqual(TEXT("A temperature write does not invalidate the render state"), Signals.NumInvalidated, 0);

	Light->SetUseInverseSquaredFalloff(false);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	Light->SetLightFalloffExponent(4.0);
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	{
		const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
		UTEST_TRUE(TEXT("The entity is still live after the falloff writes"), View.IsValid());
		const FMassLightFragment* LightFragment = View.GetFragmentDataPtr<FMassLightFragment>();
		UTEST_NOT_NULL(TEXT("Light fragment"), LightFragment);
		TestFalse(TEXT("UseInverseSquaredFalloff reaches the live light fragment"), LightFragment->bUseInverseSquaredFalloff != 0);
		TestEqual(TEXT("LightFalloffExponent reaches the live light fragment"), LightFragment->LightFalloffExponent, 4.0f);
	}
	TestEqual(TEXT("Each falloff write invalidates the render state"), Signals.NumInvalidated, 2);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}
#endif // WITH_EDITOR

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightSameValueWriteTest, UE_TEST_NAME_ROOT ".SameValueWriteRaisesNothing", SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightSameValueWriteTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetIntensity(Eaccessor{}, 777.0);
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());
	ON_SCOPE_EXIT
	{
		Fixture.EntityManager->FlushCommands();
	};

	// The Verse values below differ as doubles and are the same float, so each setter republishes fragments identical to the ones Mass holds.
	Light->SetIntensity(Eaccessor{}, 777.0 + 1.0e-9);
	TestEqual(TEXT("A same-value write outside Mass processing raises no dynamic property signal"), Signals.NumDynamicPropertyChanged, 0);
	TestEqual(TEXT("A same-value write outside Mass processing does not invalidate the render state"), Signals.NumInvalidated, 0);

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = Fixture.EntityManager->NewProcessingScope();
		Light->SetIntensity(Eaccessor{}, 777.0 + 2.0e-9);
	}
	Fixture.EntityManager->FlushCommands();
	TestEqual(TEXT("A same-value write made while Mass is processing raises no dynamic property signal at the flush"), Signals.NumDynamicPropertyChanged, 0);
	TestEqual(TEXT("A same-value write made while Mass is processing does not invalidate the render state at the flush"), Signals.NumInvalidated, 0);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightChangeDuringProcessingTest, UE_TEST_NAME_ROOT ".ChangeDuringProcessingLandsAtFlush"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightChangeDuringProcessingTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	Light->SetIntensity(Eaccessor{}, 777.0);
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());
	ON_SCOPE_EXIT
	{
		Fixture.EntityManager->FlushCommands();
	};

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = Fixture.EntityManager->NewProcessingScope();
		Light->SetIntensity(Eaccessor{}, 42.0);
		TestEqual(TEXT("The write waits for the flush"), SceneGraphMassLightTests::GetLiveIntensity(Child), 777.0f);
		TestEqual(TEXT("Nothing is raised before the flush"), Signals.NumDynamicPropertyChanged + Signals.NumInvalidated, 0);
	}
	Fixture.EntityManager->FlushCommands();
	TestEqual(TEXT("The write lands at the flush"), SceneGraphMassLightTests::GetLiveIntensity(Child), 42.0f);
	TestEqual(TEXT("The radiance change raises the dynamic property signal once"), Signals.NumDynamicPropertyChanged, 1);
	TestEqual(TEXT("The fragments the write left as they were do not invalidate the render state"), Signals.NumInvalidated, 0);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

// A setter republishes the fragment its authored value feeds and leaves the others as Mass holds them.
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightSetterKeepsOtherFragmentsTest, UE_TEST_NAME_ROOT ".SetterLeavesOtherFragmentsAsMassHoldsThem"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightSetterKeepsOtherFragmentsTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	const float AuthoredIntensity = 777.0f;
	const float MassSideIntensity = 2.0f * AuthoredIntensity;
	Light->SetIntensity(Eaccessor{}, AuthoredIntensity);
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	const FMassEntityView View = UE::SceneGraphAPI::Mass::GetEntityView(Child);
	UTEST_TRUE(TEXT("The entity has a Mass representation"), View.IsValid());

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, View.GetEntity());
	ON_SCOPE_EXIT
	{
		Fixture.EntityManager->FlushCommands();
	};

	// A write on the Mass side, as a dimming processor would make.
	View.GetFragmentData<FMassLightRadianceFragment>().Intensity = MassSideIntensity;

	Light->SetCastShadows(Eaccessor{}, !Light->GetCastShadows(Eaccessor{}));
	TestEqual(TEXT("A setter of the cold fragment leaves the radiance written on the Mass side"), SceneGraphMassLightTests::GetLiveIntensity(Child), MassSideIntensity);
	TestEqual(TEXT("A setter of the cold fragment raises no dynamic property signal"), Signals.NumDynamicPropertyChanged, 0);
	TestEqual(TEXT("A setter of the cold fragment invalidates the render state once"), Signals.NumInvalidated, 1);

	Light->SetIntensity(Eaccessor{}, AuthoredIntensity);
	TestEqual(TEXT("A radiance setter writes the authored value back"), SceneGraphMassLightTests::GetLiveIntensity(Child), AuthoredIntensity);
	TestEqual(TEXT("A radiance setter raises the dynamic property signal once"), Signals.NumDynamicPropertyChanged, 1);
	TestEqual(TEXT("A radiance setter does not invalidate the render state"), Signals.NumInvalidated, 1);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}

#if UE_AUTORTFM_ENABLED
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphMassLightAbortedWriteDuringProcessingTest, UE_TEST_NAME_ROOT ".AbortedWriteDuringProcessingLeavesNothing"
	, SceneGraphTestFixtures::WorldTestFlags)
bool FSceneGraphMassLightAbortedWriteDuringProcessingTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphTestFixtures;

	bool bIsTransactional = false;
	AutoRTFM::Transact([&bIsTransactional]()
	{
		bIsTransactional = AutoRTFM::IsTransactional();
	});
	if (!bIsTransactional)
	{
		AddInfo(TEXT("The AutoRTFM runtime is off, so there is no transaction to roll back"));
		return true;
	}

	FScopedBoolCVar EnableMassLights{UE::SceneGraphConfig::MassLightsRenderingEnabledCVarName, true};
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::sphere_light_component* Light = Fixture.CreateDetachedChildWith<verse::sphere_light_component>(*this, Child);
	if (!Light)
	{
		return false;
	}
	const float InitialIntensity = 777.0f;
	const float WrittenIntensity = 42.0f;
	Light->SetIntensity(Eaccessor{}, InitialIntensity);
	UTEST_TRUE(TEXT("Adding the light entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Child }));
	UTEST_TRUE(TEXT("The entity has a Mass representation"), UE::SceneGraphAPI::Mass::GetEntityView(Child).IsValid());

	UMassSignalSubsystem* SignalSubsystem = Fixture.WorldWrapper.GetTestWorld()->GetSubsystem<UMassSignalSubsystem>();
	UTEST_NOT_NULL(TEXT("The test world has a Mass signal subsystem"), SignalSubsystem);
	SceneGraphMassLightTests::FScopedLightSignalCounter Signals(*SignalSubsystem, UE::SceneGraphAPI::Mass::GetEntityView(Child).GetEntity());
	ON_SCOPE_EXIT
	{
		Fixture.EntityManager->FlushCommands();
	};

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = Fixture.EntityManager->NewProcessingScope();
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([Light, WrittenIntensity]()
		{
			Light->SetIntensity(Eaccessor{}, WrittenIntensity);
			AutoRTFM::AbortTransaction();
		});
		TestTrue(TEXT("The transaction aborts"), Result == AutoRTFM::ETransactionResult::AbortedByRequest);
	}
	Fixture.EntityManager->FlushCommands();
	TestEqual(TEXT("The rolled back write does not land at the flush"), SceneGraphMassLightTests::GetLiveIntensity(Child), InitialIntensity);
	TestEqual(TEXT("The rolled back write raises nothing at the flush"), Signals.NumDynamicPropertyChanged + Signals.NumInvalidated, 0);

	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = Fixture.EntityManager->NewProcessingScope();
		Light->SetIntensity(Eaccessor{}, WrittenIntensity);
	}
	Fixture.EntityManager->FlushCommands();
	TestEqual(TEXT("The same write outside a transaction lands at the flush"), SceneGraphMassLightTests::GetLiveIntensity(Child), WrittenIntensity);
	TestEqual(TEXT("The same write outside a transaction raises one signal"), Signals.NumDynamicPropertyChanged + Signals.NumInvalidated, 1);

	UTEST_TRUE(TEXT("Removing the entity from the scene succeeds"), Child->RemoveFromParentNative());
	return true;
}
#endif // UE_AUTORTFM_ENABLED

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
