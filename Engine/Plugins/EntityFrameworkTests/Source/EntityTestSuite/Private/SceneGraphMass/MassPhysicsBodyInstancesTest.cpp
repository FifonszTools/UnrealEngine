// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Chaos/ChaosUserEntity.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "EntityMassHelper.h"
#include "Mass/EntityFragments.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/TestableEnsures.h"
#include "MeshEntityComponent.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/ScopeExit.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "Physics/MassEnginePhysicsUtils.h"
#include "Physics/MassPhysicsBodyInstanceOwnership.h"
#include "Physics/VersePhysicsScene.h"
#include "Physics/VerseRigidBody.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsEngine/BodySetup.h"
#include "PhysicsEngine/PhysicsBodyInstanceOwnerInterface.h"
#include "PhysicsEngine/PhysicsObjectExternalInterface.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "RigidBodyComponent.h"
#include "SceneGraphMassCVarNames.h"
#include "SceneGraphTestFixtures.h"
#include "StaticMeshEngineData.h"
#include "UObject/Package.h"
#include "UObject/ScriptInterface.h"
#include "UObject/WeakInterfacePtr.h"

// BH-RULE: GetRigidBody returns a non-null pointer; cleanup after a failed assertion is best effort.

#define TEST_NAME_ROOT "System.Engine.Mass.MassEngine.Physics"

// The Mass physics body initialization: the shared UE::MassEngine::Physics::InitializeBodyInstances, per-body owners and source
// objects, and the game-thread result delegate. The processors are driven directly, so each test controls when bodies get initialized.
namespace MassPhysicsBodyInstancesTests
{

using SceneGraphTestFixtures::CreateProcessorByPath;
using SceneGraphTestFixtures::CubeMeshAssetPath;
using SceneGraphTestFixtures::FScopedBoolCVar;
using SceneGraphTestFixtures::FSceneGraphGameWorldFixture;
using SceneGraphTestFixtures::FSceneGraphMassTestFixture;
using SceneGraphTestFixtures::RunProcessor;
using SceneGraphTestFixtures::WorldTestFlags;
using UE::MassEngine::Physics::FBodyInstancesInitializationParams;
using UE::MassEngine::Physics::InitializeBodyInstances;
using UE::MassEngine::Physics::TermBodyInstances;
using EResult = EMassPhysicsBodyInstanceInitializationResult;

static const TCHAR* BatcherClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatcher");
static const TCHAR* BatchInitializerClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatchInitializer");

/** A body owner that is not a UObject, standing in for per-batch owners such as packed mesh batches. Only its identity and source object matter to these tests. */
class FTestBodyInstanceOwner final : public IPhysicsBodyInstanceOwner
{
public:
	explicit FTestBodyInstanceOwner(UObject* InSourceObject = nullptr)
		: SourceObject(InSourceObject)
	{
	}

	virtual bool IsStaticPhysics() const override
	{
		return true;
	}

	virtual bool IsMultiBodyOverlap() const override
	{
		return false;
	}

	virtual UObject* GetSourceObject() const override
	{
		return SourceObject;
	}

	virtual UObject* GetSourceObjectOwner() const override
	{
		return nullptr;
	}

	virtual FTransform GetPhysicsOwnerTransform() const override
	{
		return FTransform::Identity;
	}

	virtual FTransform GetPhysicsOwnerSocketTransform(FName InSocketName) const override
	{
		return FTransform::Identity;
	}

	virtual ECollisionChannel GetCollisionObjectType() const override
	{
		return ECC_WorldStatic;
	}

	virtual ECollisionEnabled::Type GetCollisionEnabled() const override
	{
		return ECollisionEnabled::QueryAndPhysics;
	}

	virtual UBodySetup* GetPhysicsBodySetup() const override
	{
		return nullptr;
	}

	virtual ECollisionResponse GetCollisionResponseToChannel(ECollisionChannel Channel) const override
	{
		return ECR_Block;
	}

	virtual const FWalkableSlopeOverride& GetWalkableSlopeOverride() const override
	{
		return WalkableSlopeOverride;
	}

	virtual Chaos::FPhysicsObject* GetPhysicsObjectById(Chaos::FPhysicsObjectId Id) const override
	{
		return nullptr;
	}

	virtual bool IsPhysicsOwnerMovable() const override
	{
		return false;
	}

	virtual bool IsPhysicsOwnerSimulatingPhysics() const override
	{
		return false;
	}

	virtual FVector GetPhysicsOwnerVelocity() const override
	{
		return FVector::ZeroVector;
	}

	virtual UObject* GetPhysicsOwnerAttachmentRoot() const override
	{
		return nullptr;
	}

	virtual bool IsPhysicsObjectWorldGeometry() const override
	{
		return true;
	}

	virtual bool DoesSocketExistOnPhysicsOwner(FName InSocketName) const override
	{
		return false;
	}

	virtual TArray<Chaos::FPhysicsObject*> GetAllPhysicsObjects() const override
	{
		return {};
	}

	virtual FBodyInstance* GetBodyInstance(FName BoneName, bool bGetWelded, int32 Index) const override
	{
		return nullptr;
	}

	virtual UPhysicalMaterial* GetPhysicsMaterialOverride() const override
	{
		return nullptr;
	}

	virtual UMaterialInterface* GetPhysicsMaterialBase() const override
	{
		return nullptr;
	}

	virtual int32 GetNumMaterials() const override
	{
		return 0;
	}

	virtual UMaterialInterface* GetMaterial(int32 Index) const override
	{
		return nullptr;
	}

private:
	UObject* SourceObject = nullptr;
	FWalkableSlopeOverride WalkableSlopeOverride;
};

/** A user defined entity with nothing behind it; only its identity matters to these tests. */
class FTestUserDefinedEntity final : public FChaosUserDefinedEntity
{
public:
	FTestUserDefinedEntity()
		: FChaosUserDefinedEntity(FName("MassPhysicsBodyInstancesTest"))
	{
	}

	virtual TWeakObjectPtr<UObject> GetOwnerObject() override
	{
		return nullptr;
	}
};

/** Records the result that reached the game thread for each body. */
struct FTestResultRecorder
{
	FMassPhysicsBodyInstanceInitializedDelegate MakeDelegate()
	{
		return FMassPhysicsBodyInstanceInitializedDelegate::CreateLambda([this](FBodyInstance& Body, const EResult Result)
			{
				check(IsInGameThread());
				Results.Add(&Body, Result);
				++ReportCounts.FindOrAdd(&Body);
			});
	}

	bool Has(const FBodyInstance& Body, const EResult Result) const
	{
		const EResult* Found = Results.Find(&Body);
		return Found != nullptr && *Found == Result;
	}

	/** False once any body was reported more than once; Results keeps only the last report. */
	bool IsEachBodyReportedOnce() const
	{
		for (const TPair<const FBodyInstance*, int32>& Count : ReportCounts)
		{
			if (Count.Value != 1)
			{
				return false;
			}
		}
		return true;
	}

	TMap<const FBodyInstance*, EResult> Results;
	TMap<const FBodyInstance*, int32> ReportCounts;
};

static UStaticMesh* LoadCubeMesh(FAutomationTestBase& Test)
{
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CubeMeshAssetPath);
	if (Mesh == nullptr || Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup() == nullptr)
	{
		Test.AddError(FString::Printf(TEXT("Failed to load '%s' with a body setup"), CubeMeshAssetPath));
		return nullptr;
	}
	return Mesh;
}

static FPhysScene* GetPhysicsScene(FAutomationTestBase& Test, FSceneGraphGameWorldFixture& Fixture)
{
	FPhysScene* PhysScene = Fixture.WorldWrapper.GetTestWorld()->GetPhysicsScene();
	if (PhysScene == nullptr)
	{
		Test.AddError(TEXT("The test world has no physics scene"));
	}
	return PhysScene;
}

static FTransform MakeInstanceTransform(const int32 Slot)
{
	return FTransform(FQuat::Identity, FVector(200.0 * Slot, 0.0, 0.0));
}

static bool HasPhysicsActor(const FBodyInstance& Body)
{
	return Body.GetPhysicsActor() != nullptr;
}

/**
 * Whether a rigid body can wait for Mass in this process. With async physics state creation on (p.Chaos.EnableAsyncInitBody) the
 * rigid body takes the direct path at once; that path is checked instead and the test has nothing more to do.
 */
static bool CanBodyWaitForMass(FAutomationTestBase& Test, const verse::FVerseRigidBody& RigidBody)
{
	if (!FPhysScene::SupportsAsyncPhysicsStateCreation())
	{
		return true;
	}
	Test.TestFalse(TEXT("With async physics state creation the rigid body does not wait for Mass"), RigidBody.IsPhysicsBodyPendingInMass());
	Test.TestTrue(TEXT("With async physics state creation the direct path creates the body at once"), RigidBody.HasPhysicsBody());
	Test.AddInfo(TEXT("p.Chaos.EnableAsyncInitBody is on: the Mass path is not taken, the direct path was checked instead"));
	return false;
}

static FChaosUserDefinedEntity* GetUserDefinedEntity(const FBodyInstance& Body)
{
	Chaos::FPhysicsObject* PhysicsObject = Body.GetPhysicsActor() != nullptr ? Body.GetPhysicsActor()->GetPhysicsObject() : nullptr;
	return PhysicsObject != nullptr ? FPhysicsObjectExternalInterface::LockRead(PhysicsObject)->GetUserDefinedEntity(PhysicsObject) : nullptr;
}

static UObject* NewLiveObject()
{
	return NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);
}

static UObject* NewDeadObject()
{
	UObject* Object = NewLiveObject();
	Object->MarkAsGarbage();
	return Object;
}

} // namespace MassPhysicsBodyInstancesTests

//-----------------------------------------------------------------------------
// The synchronous path gives live bodies on return, slot-indexed, with null and zero-scale slots skipped, reports each slot and terminates them.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsInitializeBodyInstancesTest, TEST_NAME_ROOT ".InitializeBodyInstances.LiveBodiesOnReturn", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsInitializeBodyInstancesTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	FPhysScene* PhysScene = GetPhysicsScene(*this, Fixture);
	if (Mesh == nullptr || PhysScene == nullptr)
	{
		return false;
	}

	// Slot 1 is empty and slot 3 has zero scale, as an instance hidden by scaling it to zero.
	FBodyInstance Body0;
	FBodyInstance Body2;
	FBodyInstance ZeroScaleBody;
	FBodyInstance* Bodies[] = {&Body0, nullptr, &Body2, &ZeroScaleBody};
	ON_SCOPE_EXIT { TermBodyInstances(Bodies); };
	TArray<FTransform> Transforms = {MakeInstanceTransform(0), MakeInstanceTransform(1), MakeInstanceTransform(2), MakeInstanceTransform(3)};
	Transforms[3].SetScale3D(FVector::ZeroVector);
	TArray<EResult> Results;
	Results.Init(EResult::Created, 4);

	AddExpectedMessage(TEXT("Scale3D is (nearly) zero"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, /*IsRegex*/false);
	const int32 NumInitialized = InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = Bodies
		, .Transforms = Transforms
		, .OutResults = Results
		, .bAssignInstanceBodyIndex = true});

	UTEST_EQUAL(TEXT("Two bodies got a physics actor"), NumInitialized, 2);
	UTEST_TRUE(TEXT("Slot 0 is live on return"), HasPhysicsActor(Body0));
	UTEST_TRUE(TEXT("Slot 2 is live on return"), HasPhysicsActor(Body2));
	UTEST_FALSE(TEXT("The zero scale slot has no physics actor"), HasPhysicsActor(ZeroScaleBody));
	UTEST_EQUAL(TEXT("Slot 0 maps back to its instance"), Body0.InstanceBodyIndex, 0);
	UTEST_EQUAL(TEXT("Slot 2 maps back to its instance"), Body2.InstanceBodyIndex, 2);
	UTEST_TRUE(TEXT("Slot 0 reads as created"), Results[0] == EResult::Created);
	UTEST_TRUE(TEXT("The empty slot reads as skipped"), Results[1] == EResult::Skipped);
	UTEST_TRUE(TEXT("Slot 2 reads as created"), Results[2] == EResult::Created);
	UTEST_TRUE(TEXT("The zero scale slot reads as an invalid transform"), Results[3] == EResult::InvalidTransform);

	TermBodyInstances(Bodies);
	UTEST_FALSE(TEXT("Slot 0 is terminated"), Body0.IsValidBodyInstance());
	UTEST_FALSE(TEXT("Slot 2 is terminated"), Body2.IsValidBodyInstance());
	return true;
}

//-----------------------------------------------------------------------------
// Raw owners and source objects reach their own bodies when they differ per body, and a body whose liveness object is gone is not initialized.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsRawOwnersTest, TEST_NAME_ROOT ".InitializeBodyInstances.RawOwnersPerBody", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsRawOwnersTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	FPhysScene* PhysScene = GetPhysicsScene(*this, Fixture);
	if (Mesh == nullptr || PhysScene == nullptr)
	{
		return false;
	}

	UObject* SourceA = NewLiveObject();
	UObject* OwnerSourceB = NewLiveObject();
	FTestBodyInstanceOwner OwnerA;
	FTestBodyInstanceOwner OwnerB(OwnerSourceB);
	UObject* LiveObject = NewLiveObject();
	UObject* DeadObject = NewDeadObject();

	// Interleaved owners: grouping per owner must not reorder which owner a body gets. A's bodies name a source object, B's take their owner's.
	FBodyInstance BodyA0;
	FBodyInstance BodyB0;
	FBodyInstance BodyA1;
	FBodyInstance DeadBody;
	FBodyInstance* Bodies[] = {&BodyA0, &BodyB0, &BodyA1, &DeadBody};
	ON_SCOPE_EXIT { TermBodyInstances(Bodies); };
	const FTransform Transforms[] = {MakeInstanceTransform(0), MakeInstanceTransform(1), MakeInstanceTransform(2), MakeInstanceTransform(3)};
	const FMassPhysicsBodyInstanceOwnership Ownerships[] =
		{
			{.Owner = &OwnerA, .SourceObject = SourceA, .LivenessObject = LiveObject},
			{.Owner = &OwnerB, .LivenessObject = LiveObject},
			{.Owner = &OwnerA, .SourceObject = SourceA, .LivenessObject = LiveObject},
			{.Owner = &OwnerB, .LivenessObject = DeadObject},
		};

	const int32 NumInitialized = InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = Bodies
		, .Transforms = Transforms
		, .Ownerships = Ownerships});

	UTEST_EQUAL(TEXT("The three live bodies got a physics actor"), NumInitialized, 3);
	UTEST_TRUE(TEXT("Body A0 is owned by A"), BodyA0.BodyInstanceOwner == &OwnerA);
	UTEST_TRUE(TEXT("Body B0 is owned by B"), BodyB0.BodyInstanceOwner == &OwnerB);
	UTEST_TRUE(TEXT("Body A1 is owned by A"), BodyA1.BodyInstanceOwner == &OwnerA);
	UTEST_TRUE(TEXT("Body A0 names its own source object"), BodyA0.SourceObject.Get() == SourceA);
	UTEST_TRUE(TEXT("Body A1 names its own source object"), BodyA1.SourceObject.Get() == SourceA);
	UTEST_TRUE(TEXT("Body B0 takes its owner's source object"), BodyB0.SourceObject.Get() == OwnerSourceB);
	UTEST_FALSE(TEXT("The body whose liveness object is gone is not initialized"), HasPhysicsActor(DeadBody));

	TermBodyInstances(Bodies);
	return true;
}

//-----------------------------------------------------------------------------
// A user defined entity reaches only the bodies the call initialized, shared or per body: a body skipped for a stale owner keeps the one it has.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsUserDefinedEntitiesTest, TEST_NAME_ROOT ".InitializeBodyInstances.SkippedBodiesKeepTheirUserDefinedEntity", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsUserDefinedEntitiesTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	FPhysScene* PhysScene = GetPhysicsScene(*this, Fixture);
	if (Mesh == nullptr || PhysScene == nullptr)
	{
		return false;
	}

	FTestUserDefinedEntity EntityA;
	FTestUserDefinedEntity EntityB;
	FTestUserDefinedEntity EntityC;
	FTestUserDefinedEntity EntityD;
	FBodyInstance Body0;
	FBodyInstance Body1;
	FBodyInstance* Bodies[] = {&Body0, &Body1};
	ON_SCOPE_EXIT { TermBodyInstances(Bodies); };
	FBodyInstance* FirstBodies[] = {&Body0};
	const FTransform FirstTransforms[] = {MakeInstanceTransform(0)};
	FChaosUserDefinedEntity* FirstEntities[] = {&EntityA};
	InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = FirstBodies
		, .Transforms = FirstTransforms
		, .UserDefinedEntities = FirstEntities});
	UTEST_TRUE(TEXT("Body 0 is live with its user defined entity"), HasPhysicsActor(Body0) && GetUserDefinedEntity(Body0) == &EntityA);

	// Body 0 is skipped for a stale owner; the one shared entity is null, which once cleared the entity of every body in the list.
	const FTransform Transforms[] = {MakeInstanceTransform(0), MakeInstanceTransform(1)};
	const FMassPhysicsBodyInstanceOwnership Ownerships[] = {{.LivenessObject = NewDeadObject()}, {.LivenessObject = NewLiveObject()}};
	FChaosUserDefinedEntity* NoEntity[] = {nullptr};
	const int32 NumInitialized = InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = Bodies
		, .Transforms = Transforms
		, .Ownerships = Ownerships
		, .UserDefinedEntities = NoEntity});

	UTEST_EQUAL(TEXT("Only body 1 got a physics actor"), NumInitialized, 1);
	UTEST_TRUE(TEXT("Body 1 is live without a user defined entity"), HasPhysicsActor(Body1) && GetUserDefinedEntity(Body1) == nullptr);
	UTEST_TRUE(TEXT("The skipped body keeps its user defined entity"), HasPhysicsActor(Body0) && GetUserDefinedEntity(Body0) == &EntityA);

	// One shared entity reaches the body the call initialized, body 1 again, and leaves the skipped body alone.
	FChaosUserDefinedEntity* SharedEntity[] = {&EntityB};
	UTEST_EQUAL(TEXT("Only body 1 is initialized again with the shared entity"), InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = Bodies
		, .Transforms = Transforms
		, .Ownerships = Ownerships
		, .UserDefinedEntities = SharedEntity}), 1);
	UTEST_TRUE(TEXT("Body 1 has the shared entity"), HasPhysicsActor(Body1) && GetUserDefinedEntity(Body1) == &EntityB);
	UTEST_TRUE(TEXT("The skipped body keeps its own entity after the shared one"), HasPhysicsActor(Body0) && GetUserDefinedEntity(Body0) == &EntityA);

	// Per-body entities: body 1 gets its own slot's entity, the skipped body's slot is applied nowhere.
	FChaosUserDefinedEntity* PerBodyEntities[] = {&EntityD, &EntityC};
	UTEST_EQUAL(TEXT("Only body 1 is initialized again with its own entity"), InitializeBodyInstances(*PhysScene, Mesh->GetPartial<FStaticMeshEngineData>().GetBodySetup(), FBodyInstancesInitializationParams{
		.Bodies = Bodies
		, .Transforms = Transforms
		, .Ownerships = Ownerships
		, .UserDefinedEntities = PerBodyEntities}), 1);
	UTEST_TRUE(TEXT("Body 1 has its own slot's entity"), HasPhysicsActor(Body1) && GetUserDefinedEntity(Body1) == &EntityC);
	UTEST_TRUE(TEXT("The skipped body keeps its own entity after the per-body ones"), HasPhysicsActor(Body0) && GetUserDefinedEntity(Body0) == &EntityA);

	TermBodyInstances(Bodies);
	UTEST_FALSE(TEXT("Body 0 is terminated"), Body0.IsValidBodyInstance());
	UTEST_FALSE(TEXT("Body 1 is terminated"), Body1.IsValidBodyInstance());
	return true;
}

//-----------------------------------------------------------------------------
// The batch initializer gives raw owners to their bodies, reports each body once on the game thread, skips stale owners, and terminates
// a body it created for a delegate that expired meanwhile.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsRequestReportTest, TEST_NAME_ROOT ".BatchInitializer.ReportsEachBodyAndSkipsStaleOwners", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsRequestReportTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Mesh == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	FTestBodyInstanceOwner Owner;
	FTestResultRecorder Recorder;
	UObject* LiveObject = NewLiveObject();
	UObject* DeadObject = NewDeadObject();

	// Slot 2 has a stale owner, slot 3 a zero scale, and slot 4 a delegate bound to an object that is gone: its body is created, then terminated.
	FMassPhysicsBodyInstancesInitializationRequestFragment Request;
	Request.StaticMesh = Mesh;
	for (int32 Slot = 0; Slot < 5; ++Slot)
	{
		Request.InstanceBodies.Add(MakeShared<FBodyInstance>());
		Request.Transforms.Add(MakeInstanceTransform(Slot));
		Request.BodyInstanceOwnerships.Add({.Owner = &Owner, .LivenessObject = Slot == 2 ? DeadObject : LiveObject, .OnInitialized = Recorder.MakeDelegate()});
	}
	Request.Transforms[3].SetScale3D(FVector::ZeroVector);
	bool bExpiredDelegateRan = false;
	Request.BodyInstanceOwnerships[4].OnInitialized = FMassPhysicsBodyInstanceInitializedDelegate::CreateWeakLambda(NewDeadObject(), [&bExpiredDelegateRan](FBodyInstance&, const EResult) { bExpiredDelegateRan = true; });
	const TArray<TSharedPtr<FBodyInstance>> Bodies = Request.InstanceBodies;
	ON_SCOPE_EXIT { TermBodyInstances(TArray<FBodyInstance*>({Bodies[0].Get(), Bodies[1].Get()})); };

	AddExpectedMessage(TEXT("Scale3D is (nearly) zero"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1, /*IsRegex*/false);
	const FMassEntityHandle RequestEntity = Fixture.EntityManager->CreateEntity({FInstancedStruct::Make(MoveTemp(Request))});
	RunProcessor(Fixture, BatchInitializer);

	UTEST_FALSE(TEXT("The request entity is destroyed once processed"), Fixture.EntityManager->IsEntityValid(RequestEntity));
	UTEST_TRUE(TEXT("Body 0 is owned by the raw owner"), HasPhysicsActor(*Bodies[0]) && Bodies[0]->BodyInstanceOwner == &Owner);
	UTEST_TRUE(TEXT("Body 1 is owned by the raw owner"), HasPhysicsActor(*Bodies[1]) && Bodies[1]->BodyInstanceOwner == &Owner);
	UTEST_FALSE(TEXT("The body with a stale owner is not initialized"), HasPhysicsActor(*Bodies[2]));
	UTEST_FALSE(TEXT("The zero scale body is not initialized"), HasPhysicsActor(*Bodies[3]));
	UTEST_EQUAL(TEXT("Every body but the stale one and the expired one is reported once"), Recorder.Results.Num(), 3);
	UTEST_TRUE(TEXT("No body is reported twice"), Recorder.IsEachBodyReportedOnce());
	UTEST_TRUE(TEXT("Body 0 is reported as created"), Recorder.Has(*Bodies[0], EResult::Created));
	UTEST_TRUE(TEXT("Body 1 is reported as created"), Recorder.Has(*Bodies[1], EResult::Created));
	UTEST_FALSE(TEXT("The stale owner hears nothing"), Recorder.Results.Contains(Bodies[2].Get()));
	UTEST_TRUE(TEXT("The zero scale body is reported as an invalid transform"), Recorder.Has(*Bodies[3], EResult::InvalidTransform));
	UTEST_FALSE(TEXT("The body whose delegate expired is terminated, not left to its shared pointer"), HasPhysicsActor(*Bodies[4]));
	UTEST_FALSE(TEXT("The expired delegate hears nothing"), bExpiredDelegateRan);
	return true;
}

//-----------------------------------------------------------------------------
// A request whose own owner is garbage, before GC collects it, fails only the bodies that have no owner of their own.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsRequestWithGarbageOwnerTest, TEST_NAME_ROOT ".BatchInitializer.GarbageRequestOwnerFailsOnlyTheBodiesWithoutTheirOwn", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsRequestWithGarbageOwnerTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Mesh == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	FTestBodyInstanceOwner Owner;
	FTestResultRecorder Recorder;
	UObject* LiveObject = NewLiveObject();

	// Slot 0 names its own owner; slot 1 falls back to the request's, a component marked as garbage, which Get() gives as null already.
	UStaticMeshComponent* GarbageOwner = NewObject<UStaticMeshComponent>(GetTransientPackage(), NAME_None, RF_Transient);
	FMassPhysicsBodyInstancesInitializationRequestFragment Request;
	Request.StaticMesh = Mesh;
	Request.BodyInstanceOwner = TScriptInterface<IPhysicsBodyInstanceOwner>(GarbageOwner);
	GarbageOwner->MarkAsGarbage();
	for (int32 Slot = 0; Slot < 2; ++Slot)
	{
		Request.InstanceBodies.Add(MakeShared<FBodyInstance>());
		Request.Transforms.Add(MakeInstanceTransform(Slot));
		Request.BodyInstanceOwnerships.Add({.Owner = Slot == 0 ? &Owner : nullptr, .LivenessObject = LiveObject, .OnInitialized = Recorder.MakeDelegate()});
	}
	const TArray<TSharedPtr<FBodyInstance>> Bodies = Request.InstanceBodies;
	ON_SCOPE_EXIT { TermBodyInstances(TArray<FBodyInstance*>({Bodies[0].Get(), Bodies[1].Get()})); };
	UTEST_TRUE(TEXT("The request's owner reads as stale"), Request.BodyInstanceOwner.IsStale(/*bEvenIfPendingKill*/true));
	UTEST_NULL(TEXT("The request's owner resolves to null"), Request.BodyInstanceOwner.Get());

	const FMassEntityHandle RequestEntity = Fixture.EntityManager->CreateEntity({FInstancedStruct::Make(MoveTemp(Request))});
	RunProcessor(Fixture, BatchInitializer);

	UTEST_FALSE(TEXT("The request entity is destroyed once processed"), Fixture.EntityManager->IsEntityValid(RequestEntity));
	UTEST_TRUE(TEXT("The body with its own owner is created and owned by it"), HasPhysicsActor(*Bodies[0]) && Bodies[0]->BodyInstanceOwner == &Owner);
	UTEST_FALSE(TEXT("The body without an owner of its own is not created"), HasPhysicsActor(*Bodies[1]));
	UTEST_TRUE(TEXT("The body with its own owner is reported as created"), Recorder.Has(*Bodies[0], EResult::Created));
	UTEST_TRUE(TEXT("The body without an owner of its own is reported as not created"), Recorder.Has(*Bodies[1], EResult::NotCreated));
	UTEST_EQUAL(TEXT("Each body is reported once"), Recorder.Results.Num(), 2);
	UTEST_TRUE(TEXT("No body is reported twice"), Recorder.IsEachBodyReportedOnce());
	return true;
}

//-----------------------------------------------------------------------------
// A request whose mesh is gone reports every live owner, so no body waits forever.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsRequestWithoutMeshTest, TEST_NAME_ROOT ".BatchInitializer.ReportsNoBodySetupWhenTheMeshIsGone", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsRequestWithoutMeshTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (BatchInitializer == nullptr)
	{
		return false;
	}

	FTestResultRecorder Recorder;
	UObject* LiveObject = NewLiveObject();
	UStaticMesh* GoneMesh = NewObject<UStaticMesh>(GetTransientPackage(), NAME_None, RF_Transient);

	FMassPhysicsBodyInstancesInitializationRequestFragment Request;
	Request.StaticMesh = GoneMesh;
	for (int32 Slot = 0; Slot < 2; ++Slot)
	{
		Request.InstanceBodies.Add(MakeShared<FBodyInstance>());
		Request.Transforms.Add(MakeInstanceTransform(Slot));
		Request.BodyInstanceOwnerships.Add({.LivenessObject = LiveObject, .OnInitialized = Recorder.MakeDelegate()});
	}
	const TArray<TSharedPtr<FBodyInstance>> Bodies = Request.InstanceBodies;
	GoneMesh->MarkAsGarbage();

	const FMassEntityHandle RequestEntity = Fixture.EntityManager->CreateEntity({FInstancedStruct::Make(MoveTemp(Request))});
	RunProcessor(Fixture, BatchInitializer);

	UTEST_FALSE(TEXT("The request entity is destroyed once processed"), Fixture.EntityManager->IsEntityValid(RequestEntity));
	UTEST_FALSE(TEXT("Body 0 has no physics actor"), HasPhysicsActor(*Bodies[0]));
	UTEST_FALSE(TEXT("Body 1 has no physics actor"), HasPhysicsActor(*Bodies[1]));
	UTEST_TRUE(TEXT("Body 0 is reported without a body setup"), Recorder.Has(*Bodies[0], EResult::NoBodySetup));
	UTEST_TRUE(TEXT("Body 1 is reported without a body setup"), Recorder.Has(*Bodies[1], EResult::NoBodySetup));
	return true;
}

//-----------------------------------------------------------------------------
// The batcher carries each entity's raw owner, source object and delegate to its body, so per-entity owners survive batching.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsBatcherOwnershipTest, TEST_NAME_ROOT ".Batcher.PerEntityOwnerAndSourceObjectReachTheBody", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsBatcherOwnershipTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	UMassProcessor* Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Mesh == nullptr || Batcher == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	FMassStaticMeshFragment StaticMeshFragment(Mesh);
	FMassPhysicsCollisionSettingsFragment CollisionSettings;
	CollisionSettings.CollisionType = ECollisionEnabled::QueryAndPhysics;
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(Fixture.EntityManager->GetOrCreateConstSharedFragment(StaticMeshFragment));
	SharedValues.Add(Fixture.EntityManager->GetOrCreateConstSharedFragment(CollisionSettings));
	SharedValues.Sort();

	// The composition declares the const shared fragments: an archetype derived from fragment values alone would leave them out.
	FMassElementBitSet Composition;
	Composition.Add<FTransformFragment>();
	Composition.Add<FMassPhysicsBodyInstanceFragment>();
	Composition.Add<FMassStaticMeshFragment>();
	Composition.Add<FMassPhysicsCollisionSettingsFragment>();
	const FMassArchetypeHandle Archetype = Fixture.EntityManager->CreateArchetype(Composition, FMassArchetypeCreationParams{"MassPhysicsBatcherOwnershipTest"});

	FTestBodyInstanceOwner OwnerA;
	FTestBodyInstanceOwner OwnerB;
	UObject* SourceA = NewLiveObject();
	UObject* SourceB = NewLiveObject();
	FTestResultRecorder Recorder;
	UObject* LivenessObject = NewLiveObject();

	auto CreateBodyEntity = [&Fixture, &SharedValues, &Archetype, &Recorder, LivenessObject](const int32 Slot, IPhysicsBodyInstanceOwner& Owner, UObject* SourceObject)
		{
			FTransformFragment TransformFragment;
			TransformFragment.SetTransform(MakeInstanceTransform(Slot));
			FMassPhysicsBodyInstanceFragment BodyFragment(MakeShared<FBodyInstance>());
			BodyFragment.BodyInstanceOwnerObject = LivenessObject;
			BodyFragment.BodyInstanceOwner = &Owner;
			BodyFragment.SourceObject = SourceObject;
			BodyFragment.OnInitialized = Recorder.MakeDelegate();
			const TSharedPtr<FBodyInstance> Body = BodyFragment.BodyInstance;
			const FMassEntityHandle Entity = Fixture.EntityManager->CreateEntity(Archetype, SharedValues);
			Fixture.EntityManager->SetEntityFragmentValues(Entity, {FInstancedStruct::Make(TransformFragment), FInstancedStruct::Make(MoveTemp(BodyFragment))});
			return Body;
		};
	const TSharedPtr<FBodyInstance> BodyA = CreateBodyEntity(0, OwnerA, SourceA);
	const TSharedPtr<FBodyInstance> BodyB = CreateBodyEntity(1, OwnerB, SourceB);
	ON_SCOPE_EXIT { TermBodyInstances(TArray<FBodyInstance*>({BodyA.Get(), BodyB.Get()})); };

	RunProcessor(Fixture, Batcher);
	RunProcessor(Fixture, BatchInitializer);

	UTEST_TRUE(TEXT("Entity A's body is live and owned by A"), HasPhysicsActor(*BodyA) && BodyA->BodyInstanceOwner == &OwnerA);
	UTEST_TRUE(TEXT("Entity B's body is live and owned by B"), HasPhysicsActor(*BodyB) && BodyB->BodyInstanceOwner == &OwnerB);
	UTEST_TRUE(TEXT("Entity A's body names A's source object"), BodyA->SourceObject.Get() == SourceA);
	UTEST_TRUE(TEXT("Entity B's body names B's source object"), BodyB->SourceObject.Get() == SourceB);
	UTEST_TRUE(TEXT("Entity A's body is reported as created"), Recorder.Has(*BodyA, EResult::Created));
	UTEST_TRUE(TEXT("Entity B's body is reported as created"), Recorder.Has(*BodyB, EResult::Created));
	UTEST_EQUAL(TEXT("Each body is reported once"), Recorder.Results.Num(), 2);
	UTEST_TRUE(TEXT("No body is reported twice"), Recorder.IsEachBodyReportedOnce());
	return true;
}

//-----------------------------------------------------------------------------
// An owner-managed body on an entity without a static mesh fragment is reported without a body setup and never batched again.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsBatcherWithoutMeshTest, TEST_NAME_ROOT ".Batcher.OwnerManagedBodyWithoutMeshIsReported", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsBatcherWithoutMeshTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UMassProcessor* Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	if (Batcher == nullptr)
	{
		return false;
	}

	FTestResultRecorder Recorder;
	FTransformFragment TransformFragment;
	TransformFragment.SetTransform(MakeInstanceTransform(0));
	FMassPhysicsBodyInstanceFragment BodyFragment(MakeShared<FBodyInstance>());
	BodyFragment.BodyInstanceOwnerObject = NewLiveObject();
	BodyFragment.OnInitialized = Recorder.MakeDelegate();
	const TSharedPtr<FBodyInstance> Body = BodyFragment.BodyInstance;
	const FMassEntityHandle Entity = Fixture.EntityManager->CreateEntity({FInstancedStruct::Make(TransformFragment), FInstancedStruct::Make(MoveTemp(BodyFragment))});
	Fixture.EntityManager->AddTagToEntity(Entity, FMassPhysicsBodyInstanceOwnerManagedTag::StaticStruct());

	RunProcessor(Fixture, Batcher);

	UTEST_FALSE(TEXT("The body has no physics actor"), HasPhysicsActor(*Body));
	UTEST_TRUE(TEXT("The body is reported without a body setup"), Recorder.Has(*Body, EResult::NoBodySetup));
	UTEST_TRUE(TEXT("The entity reads as initialized, so the batcher visits it no more"), FMassEntityView(*Fixture.EntityManager, Entity).HasTag<FMassPhysicsBodyInstanceInitializedTag>());
	return true;
}

//-----------------------------------------------------------------------------
// With body initialization in Mass, an entity rigid body gets its owner, its source object and its Verse physics proxy, as it does without Mass.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsVerseRigidBodyTest, TEST_NAME_ROOT ".VerseRigidBody.OwnerSourceObjectAndProxyRegistration", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsVerseRigidBodyTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	const FScopedBoolCVar EnableMassBodyInitialization{UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true};
	FSceneGraphMassTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UMassProcessor* Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Batcher == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (MeshComponent == nullptr)
	{
		return false;
	}
	UTEST_TRUE(TEXT("The mesh child joins the scene"), Fixture.RootEntity->AddEntitiesNative({Child}));


	verse::rigid_body& RigidBodyComponent = *MeshComponent->GetRigidBody();
	verse::FVerseRigidBody* RigidBody = RigidBodyComponent.GetVerseRigidBody();
	verse::FVersePhysicsScene* VersePhysicsScene = RigidBodyComponent.GetPhysicsScene();
	UTEST_NOT_NULL(TEXT("The mesh component has a rigid body"), RigidBody);
	UTEST_NOT_NULL(TEXT("The rigid body is in a Verse physics scene"), VersePhysicsScene);
	if (!CanBodyWaitForMass(*this, *RigidBody))
	{
		UTEST_TRUE(TEXT("The mesh child leaves the scene"), Child->RemoveFromParentNative());
		return true;
	}
	UTEST_TRUE(TEXT("The body waits for Mass"), RigidBody->IsPhysicsBodyPendingInMass() && !HasPhysicsActor(RigidBody->GetBodyInstance()));

	RunProcessor(Fixture, Batcher);
	RunProcessor(Fixture, BatchInitializer);

	const FBodyInstance& Body = RigidBody->GetBodyInstance();
	UTEST_TRUE(TEXT("Mass initialized the body"), HasPhysicsActor(Body));
	UTEST_FALSE(TEXT("The body waits for Mass no more"), RigidBody->IsPhysicsBodyPendingInMass());
	UTEST_TRUE(TEXT("The body is owned by the rigid body component"), Body.BodyInstanceOwner == static_cast<IPhysicsBodyInstanceOwner*>(&RigidBodyComponent));
	UTEST_TRUE(TEXT("The body names the mesh component as its source object"), Body.SourceObject.Get() == MeshComponent);
	UTEST_TRUE(TEXT("The body's proxy is registered with the Verse physics scene"), VersePhysicsScene->IsValidProxy(Body.GetPhysicsActor()));

	UTEST_TRUE(TEXT("The mesh child leaves the scene"), Child->RemoveFromParentNative());
	return true;
}

//-----------------------------------------------------------------------------
// A rigid body that leaves and re-enters the scene while its request is in flight: the request's report terminates the body it
// made for the old instance, and the new request gives the rigid body its one body.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassPhysicsVerseRigidBodyReenterTest, TEST_NAME_ROOT ".VerseRigidBody.ReenteringTheSceneBeforeTheReportGivesOneBody", MassPhysicsBodyInstancesTests::WorldTestFlags)
bool FMassPhysicsVerseRigidBodyReenterTest::RunTest(const FString& Parameters)
{
	using namespace MassPhysicsBodyInstancesTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	const FScopedBoolCVar EnableMassBodyInitialization{UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true};
	FSceneGraphMassTestFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UMassProcessor* Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	UMassProcessor* BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Batcher == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	verse::entity* Child = nullptr;
	verse::mesh_component* MeshComponent = Fixture.CreateDetachedMeshChild(*this, Child);
	if (MeshComponent == nullptr)
	{
		return false;
	}
	UTEST_TRUE(TEXT("The mesh child joins the scene"), Fixture.RootEntity->AddEntitiesNative({Child}));


	verse::rigid_body& RigidBodyComponent = *MeshComponent->GetRigidBody();
	verse::FVerseRigidBody* RigidBody = RigidBodyComponent.GetVerseRigidBody();
	verse::FVersePhysicsScene* VersePhysicsScene = RigidBodyComponent.GetPhysicsScene();
	UTEST_NOT_NULL(TEXT("The mesh component has a rigid body"), RigidBody);
	UTEST_NOT_NULL(TEXT("The rigid body is in a Verse physics scene"), VersePhysicsScene);
	if (!CanBodyWaitForMass(*this, *RigidBody))
	{
		UTEST_TRUE(TEXT("The mesh child leaves the scene"), Child->RemoveFromParentNative());
		return true;
	}
	UTEST_TRUE(TEXT("The body waits for Mass"), RigidBody->IsPhysicsBodyPendingInMass());

	// Removed before the counters go out of scope: the fixture's teardown raises events after an early return.
	int32 NumCreated = 0;
	int32 NumNotCreated = 0;
	const TWeakPtr<verse::FVerseRigidBody> WeakRigidBody = RigidBody->AsWeak();
	const FDelegateHandle EventHandle = RigidBody->AddOnBodyEventCallback(FOnVerseRigidBodyEvent::FDelegate::CreateLambda([&NumCreated, &NumNotCreated](verse::FVerseRigidBody&, const EVerseRigidBodyEvent Event, Chaos::FPhysicsObject*)
		{
			NumCreated += Event == EVerseRigidBodyEvent::BodyInstanceCreated ? 1 : 0;
			NumNotCreated += Event == EVerseRigidBodyEvent::BodyInstanceNotCreated ? 1 : 0;
		}));
	ON_SCOPE_EXIT
	{
		if (const TSharedPtr<verse::FVerseRigidBody> PinnedRigidBody = WeakRigidBody.Pin())
		{
			PinnedRigidBody->RemoveOnBodyEventCallback(EventHandle);
		}
	};

	// The request holds the first instance when the body leaves and re-enters the scene.
	RunProcessor(Fixture, Batcher);
	// The entity's fragment shares the first instance; kept alive here to see the report terminate the body it makes for it.
	const FMassPhysicsBodyInstanceFragment* BodyFragment = UE::SceneGraphAPI::Mass::GetEntityView(Child).GetFragmentDataPtr<FMassPhysicsBodyInstanceFragment>();
	UTEST_NOT_NULL(TEXT("The entity carries the body fragment"), BodyFragment);
	const TSharedPtr<FBodyInstance> FirstInstance = BodyFragment->BodyInstance;
	UTEST_TRUE(TEXT("The fragment shares the rigid body's first instance"), FirstInstance.Get() == &RigidBody->GetBodyInstance());
	MeshComponent->Disable();
	UTEST_FALSE(TEXT("Disabling the component takes the rigid body out of the scene"), RigidBody->IsInScene());
	UTEST_TRUE(TEXT("Leaving the scene while waiting raises no event"), NumCreated == 0 && NumNotCreated == 0);
	MeshComponent->Enable();
	UTEST_TRUE(TEXT("Enabling the component puts the rigid body back, waiting for Mass"), RigidBody->IsInScene() && RigidBody->IsPhysicsBodyPendingInMass());
	UTEST_TRUE(TEXT("The rigid body left its first instance to the request in flight"), &RigidBody->GetBodyInstance() != FirstInstance.Get());

	RunProcessor(Fixture, BatchInitializer);
	UTEST_FALSE(TEXT("The first request gives the rigid body no body"), HasPhysicsActor(RigidBody->GetBodyInstance()));
	UTEST_FALSE(TEXT("The report terminates the body it made for the first instance"), HasPhysicsActor(*FirstInstance));
	UTEST_TRUE(TEXT("The rigid body still waits for its new request"), RigidBody->IsPhysicsBodyPendingInMass());
	UTEST_EQUAL(TEXT("The first request raises no BodyInstanceCreated"), NumCreated, 0);

	RunProcessor(Fixture, Batcher);
	RunProcessor(Fixture, BatchInitializer);
	const FBodyInstance& Body = RigidBody->GetBodyInstance();
	UTEST_TRUE(TEXT("The new request gives the rigid body its body"), HasPhysicsActor(Body));
	UTEST_TRUE(TEXT("The fresh instance keeps the mass flag, which is not reflected"), Body.bComputeMassFromAllShapes);
	UTEST_FALSE(TEXT("The body waits for Mass no more"), RigidBody->IsPhysicsBodyPendingInMass());
	UTEST_EQUAL(TEXT("The body is created once"), NumCreated, 1);
	UTEST_EQUAL(TEXT("No body raised BodyInstanceNotCreated"), NumNotCreated, 0);
	UTEST_TRUE(TEXT("The body's proxy is registered with the Verse physics scene"), VersePhysicsScene->IsValidProxy(Body.GetPhysicsActor()));

	UTEST_TRUE(TEXT("The mesh child leaves the scene"), Child->RemoveFromParentNative());
	return true;
}

#undef TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
