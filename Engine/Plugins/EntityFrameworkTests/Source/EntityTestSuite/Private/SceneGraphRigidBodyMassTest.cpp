// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AutoRTFM.h"
#include "Entity.h"
#include "MeshEntityComponent.h"
#include "Physics/Experimental/PhysScene_Chaos.h"
#include "Physics/VerseRigidBody.h"
#include "RigidBodyComponent.h"
#include "SceneGraphMass/SceneGraphTestFixtures.h"
#include "SceneGraphMassCVarNames.h"
#include <limits>

#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Physics.RigidBodyMass"

/**
 * Coverage of the Verse rigid_body Mass setter: the mass override stored on the body instance has to reach the physics particle,
 * for a body already in the physics scene, for a body deferred to Mass initialization, and for a body that leaves the physics scene
 * and comes back, as a disabled and re-enabled (pooled) mesh does.
 */
namespace SceneGraphRigidBodyMassTests
{

using namespace SceneGraphTestFixtures;

/** Set through the Verse setter; far enough from the cube's shape-derived mass that a stale read-back cannot pass. */
constexpr double TestMassInKg = 301.0;

/** Second distinct mass used when verifying subsequent live updates after Mass-deferred creation. */
constexpr double SecondTestMassInKg = 452.0;

/** Minimum mass enforced by BodyUtils::ApplyMassPropertiesModifiers (1 g). */
constexpr double MinMassInKg = 0.001;

/** Absolute tolerance in kilograms for reading back the mass the physics particle computed. */
constexpr double MassToleranceInKg = 0.01;

/** Tolerance for vector read-back comparisons. */
constexpr double VectorToleranceInUnits = 0.01;

static const TCHAR* BatcherClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatcher");
static const TCHAR* BatchInitializerClassPath = TEXT("/Script/MassEngine.MassPhysicsBodyInstancesBatchInitializer");

/** A dynamic mesh entity in the scene, with the Verse-facing rigid_body that Mass is set through. */
struct FMassTestBody
{
	explicit FMassTestBody(const bool bEnableMassBodyInitialization = false)
		: MassBodyInitialization(UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, bEnableMassBodyInitialization)
	{
	}

	/** Pins Mass body-instance initialization on or off for the lifetime of the test regardless of editor defaults. */
	FScopedBoolCVar MassBodyInitialization;

	/** The mesh entity under the fixture's root; removed from the scene at the end of each test. */
	verse::entity* Entity = nullptr;

	/** The entity's mesh; disabling and re-enabling it takes the rigid body out of the physics scene and back. */
	verse::mesh_component* MeshComponent = nullptr;

	/** The mesh's Verse rigid_body; every property read and write in the tests goes through it. */
	verse::rigid_body* RigidBody = nullptr;
};

/**
 * Creates the fixture world and a dynamic cube mesh entity under the root simulation entity. Returns false, after reporting, on failure.
 * Uses an editor world: a game test world gets a base UGameInstance, which game projects whose GameInstance subsystems require their own
 * GameInstance class reject with a fatal cast.
 */
bool SpawnDynamicMeshBody(FAutomationTestBase& Test, FSceneGraphGameWorldFixture& Fixture, FMassTestBody& OutBody)
{
	if (!Fixture.Initialize(Test, EWorldType::Editor))
	{
		return false;
	}

	verse::mesh_component* const MeshComponent = Fixture.CreateDetachedMeshChild(Test, OutBody.Entity);
	if (!Test.TestNotNull(TEXT("The mesh entity is created"), MeshComponent))
	{
		return false;
	}

	const bool bWasAdded = Fixture.RootEntity->AddEntitiesNative({ OutBody.Entity });
	if (!Test.TestTrue(TEXT("Adding the mesh entity to the scene succeeds"), bWasAdded))
	{
		return false;
	}

	verse::FVerseRigidBody* const VerseRigidBody = MeshComponent->GetVerseRigidBody();
	if (!Test.TestNotNull(TEXT("The mesh component has a rigid body"), VerseRigidBody)
		|| !Test.TestTrue(TEXT("The rigid body is in the physics scene"), VerseRigidBody->IsInScene()))
	{
		return false;
	}

	VerseRigidBody->SetIsDynamic(true);
	OutBody.MeshComponent = MeshComponent;
	OutBody.RigidBody = MeshComponent->GetRigidBody().Get();
	return true;
}

double GetMassInKg(const FMassTestBody& Body)
{
	return Body.RigidBody->GetMassInKg(Eaccessor{});
}

void SetMassInKg(const FMassTestBody& Body, const double MassInKg)
{
	Body.RigidBody->SetMassInKg(Eaccessor{}, MassInKg);
}

FVector GetInertia(const FMassTestBody& Body)
{
	FVVector3 Value{};
	Body.RigidBody->GetInertia(Eaccessor{}, Value);
	return VerseSpatialMath::ToFVector(Value);
}

void SetInertia(const FMassTestBody& Body, const FVector Inertia)
{
	Body.RigidBody->SetInertia(Eaccessor{}, VerseSpatialMath::FromFVector(Inertia));
}

FVector GetLocalMassTranslation(const FMassTestBody& Body)
{
	FVVector3 Value{};
	Body.RigidBody->GetLocalMassTranslation(Eaccessor{}, Value);
	return VerseSpatialMath::ToFVector(Value);
}

void SetLocalMassTranslation(const FMassTestBody& Body, const FVector Translation)
{
	Body.RigidBody->SetLocalMassTranslation(Eaccessor{}, VerseSpatialMath::FromFVector(Translation));
}

FVector GetGlobalMassTranslation(const FMassTestBody& Body)
{
	FVVector3 Value{};
	Body.RigidBody->GetGlobalMassTranslation(Eaccessor{}, Value);
	return VerseSpatialMath::ToFVector(Value);
}

void SetGlobalMassTranslation(const FMassTestBody& Body, const FVector Translation)
{
	Body.RigidBody->SetGlobalMassTranslation(Eaccessor{}, VerseSpatialMath::FromFVector(Translation));
}

/** Checks the vector read back from the body equals the vector that was set. */
bool TestVectorReadBack(FAutomationTestBase& Test, const TCHAR* Description, const FVector ReadBack, const FVector Expected,
	const double Tolerance = VectorToleranceInUnits)
{
	return Test.TestTrue(FString::Printf(TEXT("%s (read back %s, expected %s)"), Description, *ReadBack.ToString(), *Expected.ToString()),
		ReadBack.Equals(Expected, Tolerance));
}

/**
 * Takes the body out of the physics scene and back in by disabling and re-enabling the mesh, the way a pooled mesh is reused.
 * Removing the entity from its parent would not do: that uninitializes the mesh_component, which then builds a new rigid body on re-add.
 */
bool ReAddToScene(FAutomationTestBase& Test, const FMassTestBody& Body, const TFunctionRef<void()> WhileOutOfScene)
{
	Body.MeshComponent->Disable();
	const bool bIsStillInScene = Body.RigidBody->IsInScene();
	if (!Test.TestFalse(TEXT("The disabled mesh's rigid body leaves the physics scene"), bIsStillInScene))
	{
		return false;
	}

	WhileOutOfScene();

	Body.MeshComponent->Enable();
	const bool bIsInScene = Body.RigidBody->IsInScene();
	return Test.TestTrue(TEXT("The re-enabled mesh's rigid body is back in the physics scene"), bIsInScene);
}

/** Logs the before, set and read-back masses under CaseDescription, then checks the read-back mass equals ExpectedMassInKg. */
bool TestMassEquals(FAutomationTestBase& Test, const TCHAR* CaseDescription, const FMassTestBody& Body, const double MassBeforeInKg,
	const double ExpectedMassInKg, const double ToleranceInKg = MassToleranceInKg)
{
	const double MassInKg = GetMassInKg(Body);
	Test.AddInfo(FString::Printf(TEXT("%s: Mass before %.4f kg, expected %.4f kg, read back %.4f kg"), CaseDescription, MassBeforeInKg,
		ExpectedMassInKg, MassInKg));
	const bool bMatchesExpected = FMath::IsNearlyEqual(MassInKg, ExpectedMassInKg, ToleranceInKg);
	return Test.TestTrue(FString::Printf(TEXT("%s (read back %.4f kg, expected %.4f kg)"), CaseDescription, MassInKg, ExpectedMassInKg),
		bMatchesExpected);
}

/** Convenience wrapper checking the read-back mass equals TestMassInKg. */
bool TestMassIsTestMass(FAutomationTestBase& Test, const TCHAR* CaseDescription, const FMassTestBody& Body, const double MassBeforeInKg)
{
	return TestMassEquals(Test, CaseDescription, Body, MassBeforeInKg, TestMassInKg);
}

/** Removes the mesh entity from the fixture's scene, reporting a failed removal. */
void RemoveFromScene(FAutomationTestBase& Test, const FMassTestBody& Body)
{
	const bool bWasRemoved = Body.Entity->RemoveFromParentNative();
	Test.TestTrue(TEXT("Removing the mesh entity from the scene succeeds"), bWasRemoved);
}

} // namespace SceneGraphRigidBodyMassTests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassLiveBodyTest, UE_TEST_NAME_ROOT ".AppliesToLiveBody",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassLiveBodyTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double MassBeforeInKg = GetMassInKg(Body);
	const FVector InertiaBefore = GetInertia(Body);
	const bool bIsShapeMassTestMass = FMath::IsNearlyEqual(MassBeforeInKg, TestMassInKg, MassToleranceInKg);
	TestFalse(TEXT("The shape-derived mass differs from the test mass"), bIsShapeMassTestMass);

	SetMassInKg(Body, TestMassInKg);
	TestMassIsTestMass(*this, TEXT("Mass applies to the body in the scene"), Body, MassBeforeInKg);

	const FVector ExpectedScaledInertia = InertiaBefore * (TestMassInKg / MassBeforeInKg);
	const double RelativeTolerance = FMath::Max(VectorToleranceInUnits, ExpectedScaledInertia.GetAbsMax() * 1e-4);
	TestVectorReadBack(*this, TEXT("Live shape-derived inertia scales proportionally with mass"), GetInertia(Body), ExpectedScaledInertia,
		RelativeTolerance);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassSceneReAddTest, UE_TEST_NAME_ROOT ".SurvivesSceneReAdd",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassSceneReAddTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double MassBeforeInKg = GetMassInKg(Body);
	SetMassInKg(Body, TestMassInKg);
	const FVector LiveInertiaAfterMassSet = GetInertia(Body);
	if (!ReAddToScene(*this, Body, []() -> void {}))
	{
		return false;
	}

	TestMassIsTestMass(*this, TEXT("Mass still applies after the mesh is re-enabled"), Body, MassBeforeInKg);
	const double RelativeTolerance = FMath::Max(VectorToleranceInUnits, LiveInertiaAfterMassSet.GetAbsMax() * 1e-4);
	TestVectorReadBack(*this, TEXT("Recycled body inertia matches live scaled inertia"), GetInertia(Body), LiveInertiaAfterMassSet,
		RelativeTolerance);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassOutOfSceneTest, UE_TEST_NAME_ROOT ".SetOutOfSceneAppliesOnReAdd",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassOutOfSceneTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double MassBeforeInKg = GetMassInKg(Body);
	const auto SetTestMass = [&Body]() -> void
	{
		SetMassInKg(Body, TestMassInKg);
	};
	if (!ReAddToScene(*this, Body, SetTestMass))
	{
		return false;
	}

	TestMassIsTestMass(*this, TEXT("Mass set while the mesh is disabled applies when it is re-enabled"), Body, MassBeforeInKg);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassValidationTest, UE_TEST_NAME_ROOT ".RejectsInvalidAndClampsSmallMass",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassValidationTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double OriginalMassInKg = GetMassInKg(Body);
	const double InvalidMasses[] =
	{
		0.0,
		-10.0,
		std::numeric_limits<double>::quiet_NaN(),
		std::numeric_limits<double>::infinity(),
		1e300
	};
	for (const double InvalidMass : InvalidMasses)
	{
		SetMassInKg(Body, InvalidMass);
		TestMassEquals(*this, TEXT("Invalid mass leaves live body mass unchanged"), Body, OriginalMassInKg, OriginalMassInKg);
	}

	if (!ReAddToScene(*this, Body, []() -> void {}))
	{
		return false;
	}
	TestMassEquals(*this, TEXT("Invalid mass did not poison BodyInstance override across re-enable"), Body, OriginalMassInKg, OriginalMassInKg);

	constexpr double TinyPositiveMassInKg = 0.0001;
	constexpr double SmallMassToleranceInKg = 0.0001;
	SetMassInKg(Body, TinyPositiveMassInKg);
	TestMassEquals(*this, TEXT("Small positive mass clamps to 1 g on live body"), Body, OriginalMassInKg, MinMassInKg, SmallMassToleranceInKg);

	if (!ReAddToScene(*this, Body, []() -> void {}))
	{
		return false;
	}
	TestMassEquals(*this, TEXT("Clamped 1 g mass matches after re-enable"), Body, OriginalMassInKg, MinMassInKg, SmallMassToleranceInKg);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassDeferredInitTest, UE_TEST_NAME_ROOT ".AppliesWithMassDeferredBodyInit",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassDeferredInitTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	const FScopedBoolCVar EnableMassBodyInitialization{ UE::SceneGraphConfig::MassBodyInstancesInitializationEnabledCVarName, true };
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}

	UMassProcessor* const Batcher = CreateProcessorByPath(*this, Fixture, BatcherClassPath);
	UMassProcessor* const BatchInitializer = CreateProcessorByPath(*this, Fixture, BatchInitializerClassPath, Fixture.WorldWrapper.GetTestWorld());
	if (Batcher == nullptr || BatchInitializer == nullptr)
	{
		return false;
	}

	verse::entity* Entity = nullptr;
	verse::mesh_component* const MeshComponent = Fixture.CreateDetachedMeshChild(*this, Entity);
	if (!TestNotNull(TEXT("The mesh entity is created"), MeshComponent))
	{
		return false;
	}

	if (!TestTrue(TEXT("Adding the mesh entity to the scene succeeds"), Fixture.RootEntity->AddEntitiesNative({ Entity })))
	{
		return false;
	}

	verse::FVerseRigidBody* const VerseRigidBody = MeshComponent->GetVerseRigidBody();
	if (!TestNotNull(TEXT("The mesh component has a rigid body"), VerseRigidBody))
	{
		return false;
	}

	if (FPhysScene::SupportsAsyncPhysicsStateCreation())
	{
		AddInfo(TEXT("p.Chaos.EnableAsyncInitBody is on: the Mass-deferred path is not taken; skipping Mass-deferred assertion."));
		const bool bWasRemoved = Entity->RemoveFromParentNative();
		TestTrue(TEXT("Removing the mesh entity from the scene succeeds"), bWasRemoved);
		return true;
	}

	if (!TestTrue(TEXT("The rigid body is pending Mass initialization"), VerseRigidBody->IsPhysicsBodyPendingInMass()))
	{
		Entity->RemoveFromParentNative();
		return false;
	}

	FMassTestBody Body(/*bEnableMassBodyInitialization*/ true);
	Body.Entity = Entity;
	Body.MeshComponent = MeshComponent;
	Body.RigidBody = MeshComponent->GetRigidBody().Get();

	VerseRigidBody->SetIsDynamic(true);
	SetMassInKg(Body, TestMassInKg);

	RunProcessor(Fixture, Batcher);
	RunProcessor(Fixture, BatchInitializer);

	if (!TestFalse(TEXT("Mass completed physics body initialization"), VerseRigidBody->IsPhysicsBodyPendingInMass()))
	{
		RemoveFromScene(*this, Body);
		return false;
	}

	TestMassIsTestMass(*this, TEXT("Mass set while pending Mass initialization applies once body is created"), Body, 0.0);

	SetMassInKg(Body, SecondTestMassInKg);
	TestMassEquals(*this, TEXT("Mass updated after Mass initialization applies immediately to the live body"), Body, TestMassInKg,
		SecondTestMassInKg);

	RemoveFromScene(*this, Body);
	return true;
}

#undef UE_TEST_NAME_ROOT
#define UE_TEST_NAME_ROOT "System.Engine.SceneGraph.Physics.RigidBodySetters"

/**
 * Coverage of the Verse rigid_body setters that write directly to the physics particle (inertia, local/global COM translation,
 * and transactional mass updates), verifying each setter shows in the value read back from the body.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyInertiaSetterTest, UE_TEST_NAME_ROOT ".Inertia", SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyInertiaSetterTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const FVector TestInertia(123.0, 456.0, 789.0);
	SetInertia(Body, TestInertia);
	TestVectorReadBack(*this, TEXT("Inertia applies to the body"), GetInertia(Body), TestInertia);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyLocalMassTranslationSetterTest, UE_TEST_NAME_ROOT ".LocalMassTranslation",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyLocalMassTranslationSetterTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const FVector TestTranslation(7.0, -11.0, 13.0);
	SetLocalMassTranslation(Body, TestTranslation);
	TestVectorReadBack(*this, TEXT("Local mass translation applies to the body"), GetLocalMassTranslation(Body), TestTranslation);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyGlobalMassTranslationSetterTest, UE_TEST_NAME_ROOT ".GlobalMassTranslation",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyGlobalMassTranslationSetterTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const FVector TestTranslation(250.0, -150.0, 400.0);
	SetGlobalMassTranslation(Body, TestTranslation);
	TestVectorReadBack(*this, TEXT("Global mass translation applies to the body"), GetGlobalMassTranslation(Body), TestTranslation);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyAutoRTFMTransactionTest, UE_TEST_NAME_ROOT ".AutoRTFMTransaction",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyAutoRTFMTransactionTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double MassBeforeInKg = GetMassInKg(Body);
	const FVector InertiaBefore = GetInertia(Body);
	const FVector TestInertia(123.0, 456.0, 789.0);

	// Verify SetMassInKg and SetInertia roll back cleanly on abort and apply on commit inside AutoRTFM transactions.
	const bool bAutoRTFMRuntimeEnabled = AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled();
	if (!bAutoRTFMRuntimeEnabled)
	{
		AddInfo(TEXT("AutoRTFM runtime is disabled in this build configuration; skipping transactional abort and active-transaction assertions."));
	}
	else
	{
		constexpr double AbortedMassInKg = 777.0;
		const AutoRTFM::ETransactionResult AbortResult = AutoRTFM::Transact([&Body]() -> void
		{
			SetMassInKg(Body, AbortedMassInKg);
			AutoRTFM::AbortTransaction();
		});
		TestEqual(TEXT("Aborted transaction returns AbortedByRequest"), AbortResult, AutoRTFM::ETransactionResult::AbortedByRequest);
		TestMassEquals(*this, TEXT("Aborted mass write rolls back on the live Chaos particle"), Body, MassBeforeInKg, MassBeforeInKg);
		const double InertiaTolerance = FMath::Max(VectorToleranceInUnits, InertiaBefore.GetAbsMax() * 1e-4);
		TestVectorReadBack(*this, TEXT("Aborted mass write rolls back live scaled inertia"), GetInertia(Body), InertiaBefore, InertiaTolerance);

		if (!ReAddToScene(*this, Body, []() -> void {}))
		{
			return false;
		}
		TestMassEquals(*this, TEXT("Aborted mass write rolls back FBodyInstance mass override across re-enable"), Body, MassBeforeInKg,
			MassBeforeInKg);
	}

	double InTransactionMassInKg = 0.0;
	FVector InTransactionInertia = FVector::ZeroVector;
	bool bRanInsideTransaction = false;
	const AutoRTFM::ETransactionResult CommitResult = AutoRTFM::Transact([&Body, &TestInertia, &InTransactionMassInKg, &InTransactionInertia, &bRanInsideTransaction]() -> void
	{
		bRanInsideTransaction = AutoRTFM::IsTransactional();
		SetMassInKg(Body, TestMassInKg);
		SetInertia(Body, TestInertia);
		InTransactionMassInKg = GetMassInKg(Body);
		InTransactionInertia = GetInertia(Body);
	});
	TestEqual(TEXT("Committed transaction returns Committed"), CommitResult, AutoRTFM::ETransactionResult::Committed);
	if (bAutoRTFMRuntimeEnabled)
	{
		TestTrue(TEXT("Callback executed inside an active AutoRTFM transaction"), bRanInsideTransaction);
	}
	TestEqual(TEXT("In-transaction mass read-back reflects the write immediately"), InTransactionMassInKg, TestMassInKg, MassToleranceInKg);
	TestVectorReadBack(*this, TEXT("In-transaction inertia read-back reflects the write immediately"), InTransactionInertia, TestInertia);
	TestMassIsTestMass(*this, TEXT("Committed mass write applies to the body"), Body, MassBeforeInKg);
	TestVectorReadBack(*this, TEXT("Committed inertia write applies to the body"), GetInertia(Body), TestInertia);

	RemoveFromScene(*this, Body);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FSceneGraphRigidBodyMassPreservesCustomPropertiesTest, UE_TEST_NAME_ROOT ".MassPreservesInertiaAndLocalMassTranslation",
	SceneGraphTestFixtures::EditorWorldTestFlags)
bool FSceneGraphRigidBodyMassPreservesCustomPropertiesTest::RunTest(const FString& Parameters)
{
	using namespace SceneGraphRigidBodyMassTests;

	FSceneGraphGameWorldFixture Fixture;
	FMassTestBody Body;
	if (!SpawnDynamicMeshBody(*this, Fixture, Body))
	{
		return false;
	}

	const double MassBeforeInKg = GetMassInKg(Body);
	const FVector TestInertia(123.0, 456.0, 789.0);
	const FVector TestLocalMassTranslation(7.0, -11.0, 13.0);

	SetInertia(Body, TestInertia);
	SetLocalMassTranslation(Body, TestLocalMassTranslation);
	SetMassInKg(Body, TestMassInKg);

	TestMassIsTestMass(*this, TEXT("Mass update applies to the body"), Body, MassBeforeInKg);
	TestVectorReadBack(*this, TEXT("Mass update preserves explicit inertia"), GetInertia(Body), TestInertia);
	TestVectorReadBack(*this, TEXT("Mass update preserves explicit local mass translation"), GetLocalMassTranslation(Body), TestLocalMassTranslation);

	RemoveFromScene(*this, Body);
	return true;
}

#undef UE_TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
