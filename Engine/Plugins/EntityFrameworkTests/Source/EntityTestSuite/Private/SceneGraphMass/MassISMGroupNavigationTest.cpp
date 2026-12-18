// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AI/MassEngineNavigationFragments.h"
#include "AI/MassEngineNavigationUtils.h"
#include "AI/Navigation/NavCollisionBase.h"
#include "AI/Navigation/NavigationElement.h"
#include "AI/Navigation/NavigationRelevantData.h"
#include "AI/NavigationSystemBase.h"
#include "AI/NavigationSystemHelpers.h"
#include "Engine/StaticMesh.h"
#include "GameFramework/PlayerState.h"
#include "GameFramework/WorldSettings.h"
#include "Mass/EntityManager.h"
#include "Mass/EntityView.h"
#include "Mass/ObserverProcessor.h"
#include "Mass/TestableEnsures.h"
#include "MassCommonFragments.h"
#include "MassEndOfFrameSubsystem.h"
#include "MassSignalSubsystem.h"
#include "Mesh/MassEngineISMGroupUtils.h"
#include "Mesh/MassEngineMeshFragments.h"
#include "Misc/NotNull.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Physics/MassEnginePhysicsFragments.h"
#include "SceneGraphTestFixtures.h"
#include "StaticMeshEngineData.h"
#if WITH_EDITOR
#include "AssetCompilingManager.h"
#include "EntityTestUtils.h"
#include "StaticMeshCompiler.h"
#endif // WITH_EDITOR

#define TEST_NAME_ROOT "System.Engine.Mass.MassEngine.ISMGroup.Navigation"

// Navigation export of an ISM group entity.
// One element whose bounds cover every live instance and whose geometry is the mesh exported once at the identity.
// Its per-instance transform delegate places that geometry at the live instances inside the area the generator asks about.
// The element is configured through the same seam the navigation processors use, so most scenarios run without a navigation system in the test world.
namespace MassISMGroupNavigationTests
{

using SceneGraphTestFixtures::CubeMeshAssetPath;
using SceneGraphTestFixtures::FSceneGraphGameWorldFixture;
using SceneGraphTestFixtures::WorldTestFlags;
using UE::Mass::Navigation::AddNavigationRelevance;
using UE::Mass::Navigation::ConfigureNavigationElement;
using UE::Mass::Navigation::IsNavigationRelevant;
using UE::MassEngine::Mesh::CreateISMGroupEntity;
using UE::MassEngine::Mesh::DestroyISMGroupEntity;
using UE::MassEngine::Mesh::FMassISMGroupCreationParams;
using UE::MassEngine::Mesh::SetISMGroupTransform;

static const FTransform GroupTransform(FQuat::Identity, FVector(1000.0, 0.0, 0.0));
static const FVector InstanceLocations[] =
	{
		FVector(0.0, 0.0, 0.0),
		FVector(2000.0, 0.0, 0.0),
		FVector(0.0, 3000.0, 0.0),
	};
static constexpr int32 NumInstances = UE_ARRAY_COUNT(InstanceLocations);

/** Records what the element exports, standing in for the navigation generator. */
struct FRecordingGeometryExport : public FNavigableGeometryExport
{
	virtual void ExportChaosTriMesh(const Chaos::FTriangleMeshImplicitObject* const TriMesh, const FTransform& LocalToWorld) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void ExportChaosConvexMesh(const FKConvexElem* const Convex, const FTransform& LocalToWorld) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void ExportChaosHeightField(const Chaos::FHeightField* const Heightfield, const FTransform& LocalToWorld) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void ExportChaosHeightFieldSlice(const FNavHeightfieldSamples& PrefetchedHeightfieldSamples, const int32 NumRows, const int32 NumCols
		, const FTransform& LocalToWorld, const FBox& SliceBox) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void ExportRigidBodySetup(UBodySetup& BodySetup, const FTransform& LocalToWorld) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void ExportCustomMesh(const FVector* VertexBuffer, int32 NumVerts, const int32* IndexBuffer, int32 NumIndices, const FTransform& LocalToWorld) override
	{
		RecordExport(LocalToWorld);
	}
	virtual void AddNavModifiers(const FCompositeNavModifier& Modifiers) override
	{
	}
	virtual void SetNavDataPerInstanceTransformDelegate(const FNavDataPerInstanceTransformDelegate& InDelegate) override
	{
		PerInstanceDelegate = InDelegate;
	}

	void RecordExport(const FTransform& LocalToWorld)
	{
		++NumExports;
		bAllExportsAtIdentity &= LocalToWorld.Equals(FTransform::Identity);
	}

	int32 NumExports = 0;
	bool bAllExportsAtIdentity = true;
	FNavDataPerInstanceTransformDelegate PerInstanceDelegate;
};

static UStaticMesh* LoadCubeMesh(FAutomationTestBase& Test)
{
	UStaticMesh* Mesh = LoadObject<UStaticMesh>(nullptr, CubeMeshAssetPath);
	if (Mesh == nullptr)
	{
		Test.AddError(FString::Printf(TEXT("Failed to load '%s'"), CubeMeshAssetPath));
		return nullptr;
	}
#if WITH_EDITOR
	// The export reads the body setup and navigation collision, which an in-flight compilation would hide.
	FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
#endif // WITH_EDITOR
	return Mesh;
}

static FMassISMGroupCreationParams MakeThreeInstanceParams(const TNotNull<UStaticMesh*> Mesh)
{
	FMassISMGroupCreationParams Params;
	Params.StaticMesh = Mesh;
	Params.GroupTransform = GroupTransform;
	for (const FVector& Location : InstanceLocations)
	{
		Params.InstanceData.Emplace(FTransform(FQuat::Identity, Location).ToMatrixWithScale());
	}
	return Params;
}

/** Collision that blocks pawns, which is what makes a mesh entity count for navigation. */
static FMassPhysicsCollisionSettingsFragment MakeBlockingCollisionSettings()
{
	FMassPhysicsCollisionSettingsFragment CollisionSettings;
	CollisionSettings.CollisionType = ECollisionEnabled::QueryAndPhysics;
	CollisionSettings.CollisionResponse = FCollisionResponseContainer(ECR_Block);
	return CollisionSettings;
}

static FVector InstanceWorldLocation(const int32 InstanceIndex, const FTransform& Transform)
{
	return Transform.TransformPosition(InstanceLocations[InstanceIndex]);
}

static bool BoundsEncloseInstances(const FBox& Bounds, const FTransform& Transform)
{
	for (int32 InstanceIndex = 0; InstanceIndex < NumInstances; ++InstanceIndex)
	{
		if (!Bounds.IsInsideOrOn(InstanceWorldLocation(InstanceIndex, Transform)))
		{
			return false;
		}
	}
	return true;
}

/** The instance world transforms the element reports for AreaBox, through the delegate it handed the geometry export. */
static TArray<FTransform> GatherInstances(const FRecordingGeometryExport& GeometryExport, const FBox& AreaBox)
{
	TArray<FTransform> InstanceTransforms;
	GeometryExport.PerInstanceDelegate.ExecuteIfBound(AreaBox, InstanceTransforms);
	return InstanceTransforms;
}

/** The delegate reports instances in no particular order, so a location is looked up rather than indexed. */
static bool ReportsLocation(TConstArrayView<FTransform> InstanceTransforms, const FVector& Location)
{
	return InstanceTransforms.ContainsByPredicate([&Location](const FTransform& InstanceTransform) { return InstanceTransform.GetLocation().Equals(Location); });
}

/** A bare test world gets no navigation system at creation, and the navigation processors early-out without one. */
static bool AddNavigationSystemIfMissing(UWorld& World)
{
	if (World.GetNavigationSystem() == nullptr)
	{
		FNavigationSystem::AddNavigationSystemToWorld(World, FNavigationSystemRunMode::GameMode, World.GetWorldSettings()->GetNavigationSystemConfig()
			, /*bInitializeForWorld*/true);
	}
	return World.GetNavigationSystem() != nullptr;
}

} // namespace MassISMGroupNavigationTests

//-----------------------------------------------------------------------------
// The element of a group covers every instance, exports the mesh once at the identity, and places it per instance through the delegate.
// The delegate is a snapshot: a move re-registers the element with a new one, and a destroyed group cannot be configured again.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationElementTest, TEST_NAME_ROOT ".ElementExportsEveryLiveInstance", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationElementTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	UTEST_TRUE(TEXT("The group is built"), EntityManager.IsEntityBuilt(Group));

	FNavigationElement ElementWithoutRelevance(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_FALSE(TEXT("A group without the navigation shared fragments cannot be configured"), ConfigureNavigationElement(EntityManager, Group, ElementWithoutRelevance));

	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);
	{
		const FMassEntityView GroupView(EntityManager, Group);
		UTEST_NOT_NULL(TEXT("The group carries the mesh the navigation processors key on"), GroupView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>());
		UTEST_NOT_NULL(TEXT("The group carries the collision settings the navigation processors key on")
			, GroupView.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>());
		const FMassNavigationRelevantParameters* AuthoredParameters = GroupView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("The group carries the authored navigation parameters"), AuthoredParameters);
		UTEST_TRUE(TEXT("The authored parameters are kept as given"), AuthoredParameters->bFillCollisionUnderneathForNavData);
		UTEST_TRUE(TEXT("A populated blocking group is navigation relevant"), IsNavigationRelevant(
			*GroupView.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>()
			, *GroupView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>()
			, GroupView.GetFragmentData<FTransformFragment>()
			, &GroupView.GetFragmentData<FMassRenderISMFragment>()));
	}

	FNavigationElement Element(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_TRUE(TEXT("A group with the navigation shared fragments is configured"), ConfigureNavigationElement(EntityManager, Group, Element));
	UTEST_TRUE(TEXT("The element transform is the group transform"), Element.GetTransform().Equals(GroupTransform));
	UTEST_TRUE(TEXT("The element bounds enclose every instance"), BoundsEncloseInstances(Element.GetBounds(), GroupTransform));

	FRecordingGeometryExport GeometryExport;
	bool bExportDefaultGeometry = true;
	UTEST_TRUE(TEXT("The element exports custom geometry"), Element.CustomGeometryExportDelegate.IsBound());
	UTEST_TRUE(TEXT("The element declares custom geometry, which is what makes the generator run the delegate")
		, Element.GetGeometryExportType() == EHasCustomNavigableGeometry::Yes);
	Element.CustomGeometryExportDelegate.Execute(Element, GeometryExport, bExportDefaultGeometry);
	UTEST_FALSE(TEXT("The group's body setup does not also export once at the group transform"), bExportDefaultGeometry);
	UTEST_TRUE(TEXT("The mesh geometry is exported"), GeometryExport.NumExports > 0);
	UTEST_TRUE(TEXT("The geometry is exported at the identity, to be placed per instance"), GeometryExport.bAllExportsAtIdentity);
	UTEST_TRUE(TEXT("The element hands the generator a per-instance transform delegate"), GeometryExport.PerInstanceDelegate.IsBound());

	const FBox EverywhereBox(FVector(-1.0e6), FVector(1.0e6));
	TArray<FTransform> InstanceTransforms = GatherInstances(GeometryExport, EverywhereBox);
	UTEST_EQUAL(TEXT("Every live instance is reported for an area covering the group"), InstanceTransforms.Num(), NumInstances);
	UTEST_TRUE(TEXT("The instances are reported in world space"), ReportsLocation(InstanceTransforms, InstanceWorldLocation(1, GroupTransform)));

	const FBox AroundSecondInstance = FBox::BuildAABB(InstanceWorldLocation(1, GroupTransform), FVector(200.0));
	UTEST_EQUAL(TEXT("Only the instances touching the area are reported"), GatherInstances(GeometryExport, AroundSecondInstance).Num(), 1);

	// A move re-registers through the processors.
	// The element configured afterwards carries the moved instances and the earlier snapshot stays as it was.
	const FTransform MovedTransform(FQuat::Identity, GroupTransform.GetLocation() + FVector(0.0, 0.0, 10000.0));
	UTEST_TRUE(TEXT("Moving the group succeeds"), SetISMGroupTransform(EntityManager, Group, MovedTransform));
	FNavigationElement MovedElement(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_TRUE(TEXT("The moved group is configured again"), ConfigureNavigationElement(EntityManager, Group, MovedElement));
	UTEST_TRUE(TEXT("The new element bounds enclose the moved instances"), BoundsEncloseInstances(MovedElement.GetBounds(), MovedTransform));
	FRecordingGeometryExport MovedGeometryExport;
	MovedElement.CustomGeometryExportDelegate.Execute(MovedElement, MovedGeometryExport, bExportDefaultGeometry);
	InstanceTransforms = GatherInstances(MovedGeometryExport, EverywhereBox);
	UTEST_EQUAL(TEXT("Every instance is reported by the new element"), InstanceTransforms.Num(), NumInstances);
	UTEST_TRUE(TEXT("The new element reports the moved instances"), ReportsLocation(InstanceTransforms, InstanceWorldLocation(1, MovedTransform)));
	UTEST_TRUE(TEXT("The earlier snapshot still reports the instances where they were"),
		ReportsLocation(GatherInstances(GeometryExport, EverywhereBox), InstanceWorldLocation(1, GroupTransform)));

	DestroyISMGroupEntity(EntityManager, Group);
	FNavigationElement DeadElement(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_FALSE(TEXT("A destroyed group cannot be configured"), ConfigureNavigationElement(EntityManager, Group, DeadElement));
	UTEST_EQUAL(TEXT("The earlier snapshot still answers once the group is gone"), GatherInstances(GeometryExport, EverywhereBox).Num(), NumInstances);
	return true;
}

//-----------------------------------------------------------------------------
// An area query reports exactly the instances whose boxes touch the area, whatever the slot order.
// That includes a wide instance starting far before the area and instances whose boxes only touch its edge.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationAreaQueryTest, TEST_NAME_ROOT ".AreaQueryReportsTouchingInstances", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationAreaQueryTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	// The rotated group checks that the query tests the generator's box in world space, where only touching instances are reported.
	const FTransform RotatedGroupTransform(FRotator(0.0, 45.0, 0.0), GroupTransform.GetLocation());
	for (const FTransform& QueryGroupTransform : {GroupTransform, RotatedGroupTransform})
	{
		constexpr int32 GridSize = 7;
		constexpr int32 NumGridInstances = GridSize * GridSize;
		constexpr double GridSpacing = 300.0;
		// A stride coprime with the cell count visits every cell, out of X order.
		constexpr int32 CellStride = 17;
		const FVector WideInstanceLocation(-1500.0, 0.0, 0.0);
		const FVector WideInstanceScale(20.0, 1.0, 1.0);

		TArray<FMatrix> InstanceMatrices;
		for (int32 Step = 0; Step < NumGridInstances; ++Step)
		{
			const int32 Cell = (Step * CellStride) % NumGridInstances;
			InstanceMatrices.Add(FTransform(FQuat::Identity, FVector((Cell % GridSize) * GridSpacing, (Cell / GridSize) * GridSpacing, 0.0)).ToMatrixWithScale());
		}
		InstanceMatrices.Add(FTransform(FQuat::Identity, WideInstanceLocation, WideInstanceScale).ToMatrixWithScale());

		FMassISMGroupCreationParams Params;
		Params.StaticMesh = Mesh;
		Params.GroupTransform = QueryGroupTransform;
		for (const FMatrix& InstanceMatrix : InstanceMatrices)
		{
			Params.InstanceData.Emplace(InstanceMatrix);
		}
		const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MoveTemp(Params));
		ON_SCOPE_EXIT
		{
			DestroyISMGroupEntity(EntityManager, Group);
		};
		AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), FMassNavigationRelevantParameters());

		FNavigationElement Element(*EntityManager.GetOwner(), Group.AsNumber());
		UTEST_TRUE(TEXT("The group is configured"), ConfigureNavigationElement(EntityManager, Group, Element));
		FRecordingGeometryExport GeometryExport;
		bool bExportDefaultGeometry = true;
		Element.CustomGeometryExportDelegate.Execute(Element, GeometryExport, bExportDefaultGeometry);
		UTEST_TRUE(TEXT("The element hands the generator a per-instance transform delegate"), GeometryExport.PerInstanceDelegate.IsBound());

		// The reference answer tests every instance box, the way an unsorted scan would.
		const UNavCollisionBase* NavCollision = Mesh->GetPartial<FStaticMeshEngineData>().GetNavCollision();
		const FBox NavBounds = NavCollision ? NavCollision->GetBounds() : FBox(ForceInit);
		const FBox InstanceBox = NavBounds.IsValid ? NavBounds : Mesh->GetBounds().GetBox();
		TArray<FBox> InstanceWorldBoxes;
		for (const FMatrix& InstanceMatrix : InstanceMatrices)
		{
			InstanceWorldBoxes.Add(InstanceBox.TransformBy(InstanceMatrix * QueryGroupTransform.ToMatrixWithScale()));
		}
		const FBox& FirstGridBox = InstanceWorldBoxes[0];
		const FBox& WideBox = InstanceWorldBoxes.Last();

		FBox InteriorArea(ForceInit);
		InteriorArea += QueryGroupTransform.TransformPosition(FVector(250.0, 250.0, -100.0));
		InteriorArea += QueryGroupTransform.TransformPosition(FVector(950.0, 650.0, 100.0));
		const FBox EdgeArea(FVector(FirstGridBox.Max.X, -1.0e5, -1.0e5), FVector(FirstGridBox.Max.X + 10.0, 1.0e5, 1.0e5));
		const FBox WideEndArea(FVector(WideBox.Max.X - 10.0, WideBox.Min.Y, WideBox.Min.Z), WideBox.Max);
		const FBox EmptyArea(FVector(1.0e5), FVector(1.0e5 + 10.0));

		for (const FBox& Area : {InteriorArea, EdgeArea, WideEndArea, EmptyArea})
		{
			int32 NumExpected = 0;
			for (const FBox& InstanceWorldBox : InstanceWorldBoxes)
			{
				NumExpected += Area.Intersect(InstanceWorldBox) ? 1 : 0;
			}
			const TArray<FTransform> Reported = GatherInstances(GeometryExport, Area);
			UTEST_EQUAL(*FString::Printf(TEXT("The query over %s reports every touching instance"), *Area.ToString()), Reported.Num(), NumExpected);
			for (const FTransform& InstanceTransform : Reported)
			{
				UTEST_TRUE(*FString::Printf(TEXT("The query over %s reports only touching instances"), *Area.ToString())
					, Area.Intersect(InstanceBox.TransformBy(InstanceTransform.ToMatrixWithScale())));
			}
		}

		UTEST_TRUE(TEXT("An instance whose box only touches the area edge is reported"), GatherInstances(GeometryExport, EdgeArea).Num() > 0);
		UTEST_TRUE(TEXT("A wide instance starting far before the area is reported")
			, ReportsLocation(GatherInstances(GeometryExport, WideEndArea), QueryGroupTransform.TransformPosition(WideInstanceLocation)));
	}
	return true;
}

//-----------------------------------------------------------------------------
// The navigation data export carries the authored primitive modifiers, and a single mesh entity still exports at its own transform.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationParametersTest, TEST_NAME_ROOT ".ParametersReachTheExport", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationParametersTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	NavigationParameters.bRasterizeAsFilledConvexVolume = true;

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);

	FNavigationElement GroupElement(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_TRUE(TEXT("The group element is configured"), ConfigureNavigationElement(EntityManager, Group, GroupElement));
	UTEST_TRUE(TEXT("The group element exports navigation data"), GroupElement.NavigationDataExportDelegate.IsBound());
	{
		FNavigationRelevantData GroupData(MakeShared<const FNavigationElement>(GroupElement));
		GroupElement.NavigationDataExportDelegate.Execute(GroupElement, GroupData);
		UTEST_TRUE(TEXT("The fill-underneath parameter reaches the modifiers"), GroupData.Modifiers.GetFillCollisionUnderneathForNavmesh());
		UTEST_TRUE(TEXT("The filled convex volume parameter reaches the modifiers"), GroupData.Modifiers.GetRasterizeAsFilledConvexVolume());
	}

	// A forced obstacle builds its areas as instanced convexes the generator places per instance.
	// The per-instance mark before the build decides that.
	{
		UTEST_NOT_NULL(TEXT("The cube carries a navigation collision to build the obstacle from"), Mesh->GetPartial<FStaticMeshEngineData>().GetNavCollision());
		FMassNavigationRelevantParameters ObstacleParameters;
		ObstacleParameters.bOverrideNavigationExport = true;
		ObstacleParameters.bForceNavigationObstacle = true;
		const FMassEntityHandle ObstacleGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
		AddNavigationRelevance(EntityManager, ObstacleGroup, Mesh, MakeBlockingCollisionSettings(), ObstacleParameters);

		FNavigationElement ObstacleElement(*EntityManager.GetOwner(), ObstacleGroup.AsNumber());
		UTEST_TRUE(TEXT("The obstacle group element is configured"), ConfigureNavigationElement(EntityManager, ObstacleGroup, ObstacleElement));
		FNavigationRelevantData ObstacleData(MakeShared<const FNavigationElement>(ObstacleElement));
		ObstacleElement.NavigationDataExportDelegate.Execute(ObstacleElement, ObstacleData);
		UTEST_TRUE(TEXT("A forced obstacle group emits area modifiers"), ObstacleData.Modifiers.GetAreas().Num() > 0);
		UTEST_TRUE(TEXT("The obstacle modifiers are marked per instance"), ObstacleData.Modifiers.IsPerInstanceModifier());
		UTEST_TRUE(TEXT("The obstacle data carries the per-instance transform delegate"), ObstacleData.NavDataPerInstanceTransformDelegate.IsBound());
		for (const FAreaNavModifier& Area : ObstacleData.Modifiers.GetAreas())
		{
			UTEST_EQUAL(TEXT("Each obstacle area is an instanced convex the generator places per instance")
				, static_cast<int32>(Area.GetShapeType()), static_cast<int32>(ENavigationShapeType::InstancedConvex));
		}

		FRecordingGeometryExport ObstacleExport;
		bool bExportDefaultGeometry = true;
		ObstacleElement.CustomGeometryExportDelegate.Execute(ObstacleElement, ObstacleExport, bExportDefaultGeometry);
		UTEST_FALSE(TEXT("An obstacle exports no walkable geometry"), bExportDefaultGeometry);
		UTEST_EQUAL(TEXT("An obstacle exports no walkable geometry through the collision either"), ObstacleExport.NumExports, 0);
		DestroyISMGroupEntity(EntityManager, ObstacleGroup);
	}

	// A single mesh entity: the same seam, no group slots, so the mesh exports at the entity transform.
	FTransformFragment SingleTransform;
	SingleTransform.SetTransform(GroupTransform);
	const FMassStaticMeshFragment MeshFragment(Mesh);
	FNavigationElement SingleElement(*EntityManager.GetOwner(), 0);
	ConfigureNavigationElement(EntityManager, MeshFragment, SingleTransform, NavigationParameters, /*GroupInstances*/nullptr, SingleElement);
	UTEST_TRUE(TEXT("A single mesh element is bounded at its transform"), SingleElement.GetBounds().IsInsideOrOn(GroupTransform.GetLocation()));
	UTEST_FALSE(TEXT("A single mesh element is not bounded around every group instance"), BoundsEncloseInstances(SingleElement.GetBounds(), GroupTransform));

	FRecordingGeometryExport SingleExport;
	bool bExportDefaultGeometry = false;
	SingleElement.CustomGeometryExportDelegate.Execute(SingleElement, SingleExport, bExportDefaultGeometry);
	UTEST_TRUE(TEXT("A single mesh element declares custom geometry, as a static mesh component does")
		, SingleElement.GetGeometryExportType() == EHasCustomNavigableGeometry::Yes);
	UTEST_FALSE(TEXT("A single mesh element hands over no per-instance delegate"), SingleExport.PerInstanceDelegate.IsBound());
	// Whether the mesh's navigation collision exports the geometry itself depends on the asset, so each outcome is checked on its own terms.
	if (SingleExport.NumExports > 0)
	{
		UTEST_FALSE(TEXT("A navigation collision export covers the mesh, so the default export is skipped"), bExportDefaultGeometry);
		UTEST_FALSE(TEXT("A single mesh element exports at its transform, never at the identity"), SingleExport.bAllExportsAtIdentity);
	}
	else
	{
		UTEST_TRUE(TEXT("Without a navigation collision export the element's body setup exports at the element transform"), bExportDefaultGeometry);
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// The navigation producer processor picks a group up through the shared fragments AddNavigationRelevance gives it and keeps the authored parameters.
// A group without authored parameters gets the defaults.
// Losing relevance drops the navigation fragment and keeps the parameters for the next evaluation.
// Needs a navigation system in the test world, added here when the world has none.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationProcessorTest, TEST_NAME_ROOT ".ProducerRegistersTheGroup", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationProcessorTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;
	using SceneGraphTestFixtures::CreateProcessorByPath;
	using SceneGraphTestFixtures::RunProcessor;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*Fixture.WorldWrapper.GetTestWorld()));
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);

	// Only the mesh and the collision: the producer supplies the parameters.
	const FMassEntityHandle DefaultGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	EntityManager.AddConstSharedFragmentToEntity(DefaultGroup, EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(Mesh)));
	EntityManager.AddConstSharedFragmentToEntity(DefaultGroup, EntityManager.GetOrCreateConstSharedFragment(MakeBlockingCollisionSettings()));

	UMassProcessor* ProducerProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassNavigationElementProcessor"));
	if (ProducerProcessor == nullptr)
	{
		return false;
	}
	RunProcessor(Fixture, ProducerProcessor);

	const FMassEntityView GroupView(EntityManager, Group);
	UTEST_TRUE(TEXT("The group is evaluated"), GroupView.HasTag<FMassNavigationEvaluatedTag>());
	const FMassNavigationRelevantFragment* NavigationFragment = GroupView.GetFragmentDataPtr<FMassNavigationRelevantFragment>();
	UTEST_NOT_NULL(TEXT("The group is navigation relevant"), NavigationFragment);
	UTEST_TRUE(TEXT("The group's element is registered"), NavigationFragment->IsRegistered());
	const FMassNavigationRelevantParameters* AuthoredParameters = GroupView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
	UTEST_NOT_NULL(TEXT("The group keeps navigation parameters"), AuthoredParameters);
	UTEST_TRUE(TEXT("The authored parameters survive the evaluation instead of the defaults"), AuthoredParameters->bFillCollisionUnderneathForNavData);

	{
		const FMassEntityView DefaultView(EntityManager, DefaultGroup);
		const FMassNavigationRelevantFragment* DefaultNavigationFragment = DefaultView.GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		UTEST_NOT_NULL(TEXT("A group without authored parameters is navigation relevant"), DefaultNavigationFragment);
		UTEST_TRUE(TEXT("A group without authored parameters is registered"), DefaultNavigationFragment->IsRegistered());
		const FMassNavigationRelevantParameters* DefaultParameters = DefaultView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("The producer supplies parameters to a group without any"), DefaultParameters);
		UTEST_FALSE(TEXT("The supplied parameters are the defaults"), DefaultParameters->bFillCollisionUnderneathForNavData);
	}
	DestroyISMGroupEntity(EntityManager, DefaultGroup);

	// Resolved by path because the MassEngine processor classes are not API-exported.
	UClass* RelevanceLostObserverClass = FindObject<UClass>(nullptr, TEXT("/Script/MassEngine.MassNavigationRelevanceLostObserver"));
	UTEST_NOT_NULL(TEXT("The relevance lost observer class exists"), RelevanceLostObserverClass);
	UMassObserverProcessor* RelevanceLostObserver = NewObject<UMassObserverProcessor>(GetTransientPackage(), RelevanceLostObserverClass, NAME_None, RF_Transient);
	// No explicit CallInitialize: AddObserverInstance initializes the processor itself.
	EntityManager.GetObserverManager().AddObserverInstance(RelevanceLostObserver);
	ON_SCOPE_EXIT
	{
		EntityManager.GetObserverManager().RemoveObserverInstance(RelevanceLostObserver);
	};
	// New parameters for a registered group: the swap returns it to evaluation, which registers it again with them.
	FMassNavigationRelevantParameters NewParameters;
	NewParameters.bRasterizeAsFilledConvexVolume = true;
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NewParameters);
	EntityManager.FlushCommands();
	{
		const FMassEntityView SwappedView(EntityManager, Group);
		UTEST_FALSE(TEXT("A group given new parameters is evaluated again"), SwappedView.HasTag<FMassNavigationEvaluatedTag>());
		UTEST_NULL(TEXT("A group given new parameters drops its navigation fragment"), SwappedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>());
		UTEST_TRUE(TEXT("The group carries the new parameters")
			, SwappedView.GetConstSharedFragmentData<FMassNavigationRelevantParameters>().bRasterizeAsFilledConvexVolume);
	}
	RunProcessor(Fixture, ProducerProcessor);
	{
		const FMassEntityView ReevaluatedView(EntityManager, Group);
		const FMassNavigationRelevantFragment* ReregisteredFragment = ReevaluatedView.GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		UTEST_NOT_NULL(TEXT("The re-evaluated group is navigation relevant"), ReregisteredFragment);
		UTEST_TRUE(TEXT("The re-evaluated group's element is registered"), ReregisteredFragment->IsRegistered());
		UTEST_TRUE(TEXT("The re-evaluation keeps the new parameters")
			, ReevaluatedView.GetConstSharedFragmentData<FMassNavigationRelevantParameters>().bRasterizeAsFilledConvexVolume);
	}

	EntityManager.RemoveConstSharedFragmentFromEntity<FMassPhysicsCollisionSettingsFragment>(Group);
	EntityManager.FlushCommands();
	{
		const FMassEntityView LostView(EntityManager, Group);
		UTEST_FALSE(TEXT("A group that lost relevance is no longer evaluated"), LostView.HasTag<FMassNavigationEvaluatedTag>());
		UTEST_NULL(TEXT("A group that lost relevance drops its navigation fragment"), LostView.GetFragmentDataPtr<FMassNavigationRelevantFragment>());
		const FMassNavigationRelevantParameters* KeptParameters = LostView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("A group that lost relevance keeps its navigation parameters"), KeptParameters);
		UTEST_TRUE(TEXT("The kept parameters are the ones given last"), KeptParameters->bRasterizeAsFilledConvexVolume);
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// AddNavigationRelevance on a group whose build is still queued defers to the flush, which gives the built group the three fragments.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationDeferredRelevanceTest, TEST_NAME_ROOT ".RelevanceDefersWhileProcessing", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationDeferredRelevanceTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	// Observations are asserted after the scope closes, so a failure never returns with the processing scope open and the commands unflushed.
	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	FMassEntityHandle Group;
	bool bBuiltWhileProcessing = true;
	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
		Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
		bBuiltWhileProcessing = Group.IsSet() && EntityManager.IsEntityBuilt(Group);
		AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);
	}
	EntityManager.FlushCommands();
	UTEST_TRUE(TEXT("The handle is reserved while processing"), Group.IsSet());
	UTEST_FALSE(TEXT("The build waits for the flush"), bBuiltWhileProcessing);
	UTEST_TRUE(TEXT("The flush builds the group"), EntityManager.IsEntityBuilt(Group));
	{
		const FMassEntityView GroupView(EntityManager, Group);
		UTEST_NOT_NULL(TEXT("The flush adds the mesh"), GroupView.GetConstSharedFragmentDataPtr<FMassStaticMeshFragment>());
		UTEST_NOT_NULL(TEXT("The flush adds the collision settings"), GroupView.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>());
		const FMassNavigationRelevantParameters* AddedParameters = GroupView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("The flush adds the parameters"), AddedParameters);
		UTEST_TRUE(TEXT("The deferred parameters are the ones given"), AddedParameters->bFillCollisionUnderneathForNavData);
	}

	FNavigationElement Element(*EntityManager.GetOwner(), Group.AsNumber());
	UTEST_TRUE(TEXT("The group is configured once the deferred relevance lands"), ConfigureNavigationElement(EntityManager, Group, Element));

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// AddNavigationRelevance deferred while processing, on a group the producer evaluates before the flush.
// The producer queues the defaults for the group, which has no parameters yet, and the flush keeps the authored ones.
// The element is not registered yet when the defaults are replaced, so the same flush registers it with the authored parameters.
// Needs a navigation system in the test world, added here when the world has none.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationQueuedDefaultsTest, TEST_NAME_ROOT ".RelevanceReplacesQueuedDefaults", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationQueuedDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;
	using SceneGraphTestFixtures::CreateProcessorByPath;
	using SceneGraphTestFixtures::RunProcessor;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*Fixture.WorldWrapper.GetTestWorld()));
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;
	UMassProcessor* ProducerProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassNavigationElementProcessor"));
	if (ProducerProcessor == nullptr)
	{
		return false;
	}

	// Only the mesh and the collision, so the producer sees a relevant group without parameters.
	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	EntityManager.AddConstSharedFragmentToEntity(Group, EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(Mesh)));
	EntityManager.AddConstSharedFragmentToEntity(Group, EntityManager.GetOrCreateConstSharedFragment(MakeBlockingCollisionSettings()));

	UClass* RelevanceLostObserverClass = FindObject<UClass>(nullptr, TEXT("/Script/MassEngine.MassNavigationRelevanceLostObserver"));
	UTEST_NOT_NULL(TEXT("The relevance lost observer class exists"), RelevanceLostObserverClass);
	UMassObserverProcessor* RelevanceLostObserver = NewObject<UMassObserverProcessor>(GetTransientPackage(), RelevanceLostObserverClass, NAME_None, RF_Transient);
	EntityManager.GetObserverManager().AddObserverInstance(RelevanceLostObserver);
	ON_SCOPE_EXIT
	{
		EntityManager.GetObserverManager().RemoveObserverInstance(RelevanceLostObserver);
	};

	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
		AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);
	}
	UTEST_NULL(TEXT("The relevance waits for the flush, so the producer sees no parameters")
		, FMassEntityView(EntityManager, Group).GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>());

	// The producer's flush runs its queued defaults, the deferred relevance and the queued registration together.
	RunProcessor(Fixture, ProducerProcessor);
	{
		const FMassEntityView GroupView(EntityManager, Group);
		const FMassNavigationRelevantParameters* GroupParameters = GroupView.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("The group carries navigation parameters"), GroupParameters);
		UTEST_TRUE(TEXT("The authored parameters replace the queued defaults"), GroupParameters->bFillCollisionUnderneathForNavData);
		UTEST_TRUE(TEXT("The group stays evaluated"), GroupView.HasTag<FMassNavigationEvaluatedTag>());
		const FMassNavigationRelevantFragment* NavigationFragment = GroupView.GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		UTEST_NOT_NULL(TEXT("The group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("The group's element is registered in the same flush"), NavigationFragment->IsRegistered());
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// AddNavigationRelevance on an entity that already carries some of the three fragments adds the missing ones and keeps the present values.
// A second call on a complete entity replaces its parameters.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationPartialRelevanceTest, TEST_NAME_ROOT ".RelevanceCompletesAPartialEntity", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationPartialRelevanceTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	UStaticMesh* OtherMesh = LoadObject<UStaticMesh>(nullptr, SceneGraphTestFixtures::SphereMeshAssetPath);
	if (Mesh == nullptr || OtherMesh == nullptr)
	{
		AddError(TEXT("Failed to load the cube and sphere meshes"));
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	FMassElementBitSet Composition;
	Composition.Add<FTransformFragment>();
	Composition.Add<FMassStaticMeshFragment>();
	const FMassArchetypeHandle Archetype = EntityManager.CreateArchetype(Composition, FMassArchetypeCreationParams{"NavigationPartialRelevanceTest"});
	FMassArchetypeSharedFragmentValues SharedValues;
	SharedValues.Add(EntityManager.GetOrCreateConstSharedFragment(FMassStaticMeshFragment(Mesh)));
	SharedValues.Sort();
	const FMassEntityHandle Entity = EntityManager.CreateEntity(Archetype, SharedValues);

	// Asked with another mesh: the mesh fragment the entity carries wins over the argument.
	FMassNavigationRelevantParameters NavigationParameters;
	NavigationParameters.bFillCollisionUnderneathForNavData = true;
	AddNavigationRelevance(EntityManager, Entity, OtherMesh, MakeBlockingCollisionSettings(), NavigationParameters);
	{
		const FMassEntityView View(EntityManager, Entity);
		UTEST_TRUE(TEXT("The present mesh fragment is kept"), View.GetConstSharedFragmentData<FMassStaticMeshFragment>().Mesh == Mesh);
		UTEST_NOT_NULL(TEXT("The missing collision settings are added"), View.GetConstSharedFragmentDataPtr<FMassPhysicsCollisionSettingsFragment>());
		const FMassNavigationRelevantParameters* AddedParameters = View.GetConstSharedFragmentDataPtr<FMassNavigationRelevantParameters>();
		UTEST_NOT_NULL(TEXT("The missing parameters are added"), AddedParameters);
		UTEST_TRUE(TEXT("The parameters are the ones given"), AddedParameters->bFillCollisionUnderneathForNavData);
	}

	FMassNavigationRelevantParameters OtherParameters;
	AddNavigationRelevance(EntityManager, Entity, Mesh, MakeBlockingCollisionSettings(), OtherParameters);
	UTEST_FALSE(TEXT("The parameters given to a complete entity replace its own")
		, FMassEntityView(EntityManager, Entity).GetConstSharedFragmentData<FMassNavigationRelevantParameters>().bFillCollisionUnderneathForNavData);

	EntityManager.DestroyEntity(Entity);
	return true;
}

//-----------------------------------------------------------------------------
// A group move under the dirty throttle thresholds keeps the registered pose until the group settles.
// The settle check then registers the group again at its settled transform.
// A nudge within the jitter floors registers nothing.
// Needs a navigation system in the test world, added here when the world has none.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationSettleTest, TEST_NAME_ROOT ".SettledGroupRegistersItsPose", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationSettleTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;
	using SceneGraphTestFixtures::CreateProcessorByPath;
	using SceneGraphTestFixtures::RunProcessor;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*World));
	UMassSignalSubsystem* SignalSubsystem = UWorld::GetSubsystem<UMassSignalSubsystem>(World);
	UTEST_NOT_NULL(TEXT("The test world has a signal subsystem"), SignalSubsystem);
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	// The world clock stands still here, so a zero settle delay lets the settle check pass as soon as it runs.
	const SceneGraphTestFixtures::FScopedBoolCVar ThrottleOverride(TEXT("mass.navigation.ThrottleDirtyUpdates"), true);
	const FScopedCVar<float> SettleDelayOverride(TEXT("mass.navigation.SettleDelaySeconds"), 0.f);
	// The default thresholds the 5 degree turn and the 0.5 cm nudge below are sized against.
	const FScopedCVar<float> DirtyDistanceOverride(TEXT("mass.navigation.DirtyDistanceThreshold"), 50.f);
	const FScopedCVar<float> DirtyRotationOverride(TEXT("mass.navigation.DirtyRotationThresholdDeg"), 15.f);
	const FScopedCVar<float> JitterDistanceOverride(TEXT("mass.navigation.JitterDistanceThreshold"), 1.f);
	const FScopedCVar<float> JitterRotationOverride(TEXT("mass.navigation.JitterRotationThresholdDeg"), 0.1f);

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), FMassNavigationRelevantParameters());
	UMassProcessor* ProducerProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassNavigationElementProcessor"));
	// Outered to the world, as the processor subscribes to its signals through GetWorld.
	UMassProcessor* DirtyProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassDirtyNavigationRelevantUpdateProcessor"), World);
	if (ProducerProcessor == nullptr || DirtyProcessor == nullptr)
	{
		return false;
	}
	RunProcessor(Fixture, ProducerProcessor);

	auto GetNavigationFragment = [&EntityManager, Group]()
		{
			return FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		};
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The producer registers the group"), NavigationFragment);
		UTEST_TRUE(TEXT("The group's element is registered"), NavigationFragment->IsRegistered());
	}

	// A rotation under the threshold about the pivot, which leaves the pivot in place but carries the far instances.
	const FTransform RotatedTransform(FQuat(FVector::UpVector, FMath::DegreesToRadians(5.0)), GroupTransform.GetLocation());
	UTEST_TRUE(TEXT("Rotating the group succeeds"), SetISMGroupTransform(EntityManager, Group, RotatedTransform));
	RunProcessor(Fixture, DirtyProcessor);
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The rotated group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("The dirty processor sees the rotation and arms a settle check"), NavigationFragment->bSettleCheckScheduled);
		UTEST_TRUE(TEXT("A rotation under the threshold keeps the registered pose"), NavigationFragment->LastDirtiedTransform.Equals(GroupTransform));
	}

	// The dirty processor's internal settle signal, raised here rather than waiting for the one it scheduled.
	SignalSubsystem->SignalEntity(FName(TEXT("NavigationSettleCheck")), Group);
	RunProcessor(Fixture, DirtyProcessor);
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The settled group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("The settled group's element is registered"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The settled group registers at its settled transform"), NavigationFragment->LastDirtiedTransform.Equals(RotatedTransform));
	}

	// Half the jitter distance, as rest jitter would move it.
	FTransform NudgedTransform = RotatedTransform;
	NudgedTransform.AddToTranslation(FVector(0.5, 0., 0.));
	UTEST_TRUE(TEXT("Nudging the group succeeds"), SetISMGroupTransform(EntityManager, Group, NudgedTransform));
	RunProcessor(Fixture, DirtyProcessor);
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The nudged group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("The dirty processor sees the nudge and arms a settle check"), NavigationFragment->bSettleCheckScheduled);
	}
	SignalSubsystem->SignalEntity(FName(TEXT("NavigationSettleCheck")), Group);
	RunProcessor(Fixture, DirtyProcessor);
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The group settled after the nudge keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("A nudge within the jitter floors keeps the registered pose"), NavigationFragment->LastDirtiedTransform.Equals(RotatedTransform));
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// Both navigation processors run in the Apply stage of the Mass end-of-frame pass.
// The passes alone therefore register a group and carry it through the throttle.
// The pass after a fast move releases the element and arms the settle check.
// The signal subsystem delivers that check from a world tick, and the pass of that frame registers the group at its new transform.
// No processor is run by hand: the stage's own instances evaluate the group and receive its signals.
// Needs a navigation system in the test world, added here when the world has none.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationPassTest, TEST_NAME_ROOT ".EndOfFramePassRegistersAndSettlesTheGroup", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationPassTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	// Set ahead of the fixture, as the stage's update processor subscribes to the settle signal when the world builds its stages.
	const SceneGraphTestFixtures::FScopedBoolCVar ThrottleOverride(TEXT("mass.navigation.ThrottleDirtyUpdates"), true);
	// A few world ticks long, and longer than the one tick the move's speed is read over.
	const FScopedCVar<float> SettleDelayOverride(TEXT("mass.navigation.SettleDelaySeconds"), 0.05f);
	// The defaults the move below is sized against.
	const FScopedCVar<float> MovingSpeedOverride(TEXT("mass.navigation.MovingSpeedThreshold"), 7.f);
	const FScopedCVar<float> JitterDistanceOverride(TEXT("mass.navigation.JitterDistanceThreshold"), 1.f);
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*World));
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = UWorld::GetSubsystem<UMassEndOfFrameSubsystem>(World);
	UTEST_NOT_NULL(TEXT("The test world has an end-of-frame subsystem"), EndOfFrameSubsystem);
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), FMassNavigationRelevantParameters());

	auto GetNavigationFragment = [&EntityManager, Group]()
		{
			return FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		};
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The pass evaluates the group"), NavigationFragment);
		UTEST_TRUE(TEXT("The pass registers the group's element"), NavigationFragment->IsRegistered());
	}

	// One tick of world time between the registration and the move, which is what the speed is read over.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	FTransform MovedTransform = GroupTransform;
	MovedTransform.AddToTranslation(FVector(500.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("Moving the group succeeds"), SetISMGroupTransform(EntityManager, Group, MovedTransform));
	UTEST_TRUE(TEXT("The end-of-frame pass runs"), EndOfFrameSubsystem->SendEndOfFrameUpdates());
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The moved group keeps its navigation fragment"), NavigationFragment);
		UTEST_FALSE(TEXT("The pass after a fast move releases the element"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The group is held out for motion"), NavigationFragment->bHeldOutForMotion);
		UTEST_TRUE(TEXT("The pass arms a settle check"), NavigationFragment->bSettleCheckScheduled);
	}

	// Four times the settle delay in world time.
	constexpr int32 MaxSettleTicks = 20;
	for (int32 TickIndex = 0; TickIndex < MaxSettleTicks; ++TickIndex)
	{
		Fixture.TickWorldAndSendEndOfFrameUpdates();
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		if (NavigationFragment == nullptr || NavigationFragment->IsRegistered())
		{
			break;
		}
	}
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The settled group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("A pass registers the settled group"), NavigationFragment->IsRegistered());
		UTEST_FALSE(TEXT("The settled group is no longer held out"), NavigationFragment->bHeldOutForMotion);
		UTEST_TRUE(TEXT("The settled group registers at its moved transform"), NavigationFragment->LastDirtiedTransform.Equals(MovedTransform));
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// The throttle applies in game worlds only.
// An editor world ticks no UMassSignalSubsystem, so a group released there for motion would never get its settle check.
// A fast move in an editor world therefore updates the element in place.
// The frames below are the editor's: a ViewportsOnly tick, then the end-of-frame updates.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationEditorWorldTest, TEST_NAME_ROOT ".EditorWorldKeepsTheMovedGroupRegistered"
	, SceneGraphTestFixtures::EditorWorldTestFlags)
bool FMassISMGroupNavigationEditorWorldTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	// The throttle is enabled, so only the world type keeps it off.
	const SceneGraphTestFixtures::FScopedBoolCVar ThrottleOverride(TEXT("mass.navigation.ThrottleDirtyUpdates"), true);
	// The defaults the move below is sized against.
	const FScopedCVar<float> MovingSpeedOverride(TEXT("mass.navigation.MovingSpeedThreshold"), 7.f);
	const FScopedCVar<float> JitterDistanceOverride(TEXT("mass.navigation.JitterDistanceThreshold"), 1.f);
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this, EWorldType::Editor))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*World));
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = UWorld::GetSubsystem<UMassEndOfFrameSubsystem>(World);
	UTEST_NOT_NULL(TEXT("The test world has an end-of-frame subsystem"), EndOfFrameSubsystem);
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), FMassNavigationRelevantParameters());

	auto GetNavigationFragment = [&EntityManager, Group]()
		{
			return FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		};
	constexpr float EditorFrameSeconds = 0.01f;
	auto RunEditorFrame = [World, EditorFrameSeconds]()
		{
			World->Tick(LEVELTICK_ViewportsOnly, EditorFrameSeconds);
			World->SendAllEndOfFrameUpdates();
		};
	RunEditorFrame();
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The pass evaluates the group"), NavigationFragment);
		UTEST_TRUE(TEXT("The pass registers the group's element"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The element is registered at the group's transform"), NavigationFragment->LastDirtiedTransform.Equals(GroupTransform));
	}

	// One frame of world time between the registration and the move: in a game world the move below reads as fast and releases the element.
	RunEditorFrame();
	FTransform MovedTransform = GroupTransform;
	MovedTransform.AddToTranslation(FVector(500.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("Moving the group succeeds"), SetISMGroupTransform(EntityManager, Group, MovedTransform));
	UTEST_TRUE(TEXT("The end-of-frame pass runs"), EndOfFrameSubsystem->SendEndOfFrameUpdates());
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The moved group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("The pass after a fast move keeps the element registered"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The update processor registers the element at the moved transform"), NavigationFragment->LastDirtiedTransform.Equals(MovedTransform));
		UTEST_FALSE(TEXT("The group is not held out for motion"), NavigationFragment->bHeldOutForMotion);
		UTEST_FALSE(TEXT("The pass arms no settle check"), NavigationFragment->bSettleCheckScheduled);
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

//-----------------------------------------------------------------------------
// A paused game world keeps the throttle and runs the end-of-frame pass, yet its UMassSignalSubsystem does not tick.
// A group released there for motion stays out of the navmesh while the world is paused.
// Its settle check is delivered once the world is unpaused, and a pass then registers the group at its moved transform.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationPausedWorldTest, TEST_NAME_ROOT ".PausedGameWorldSettlesTheGroupOnceUnpaused"
	, MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationPausedWorldTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	// Set ahead of the fixture, as the stage's update processor decides the throttle when the world builds its stages.
	const SceneGraphTestFixtures::FScopedBoolCVar ThrottleOverride(TEXT("mass.navigation.ThrottleDirtyUpdates"), true);
	// A few world ticks long, and longer than the one tick the move's speed is read over.
	const FScopedCVar<float> SettleDelayOverride(TEXT("mass.navigation.SettleDelaySeconds"), 0.05f);
	// The defaults the move below is sized against.
	const FScopedCVar<float> MovingSpeedOverride(TEXT("mass.navigation.MovingSpeedThreshold"), 7.f);
	const FScopedCVar<float> JitterDistanceOverride(TEXT("mass.navigation.JitterDistanceThreshold"), 1.f);
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UTEST_TRUE(TEXT("The test world begins play"), Fixture.WorldWrapper.BeginPlayInTestWorld());
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*World));
	UMassEndOfFrameSubsystem* EndOfFrameSubsystem = UWorld::GetSubsystem<UMassEndOfFrameSubsystem>(World);
	UTEST_NOT_NULL(TEXT("The test world has an end-of-frame subsystem"), EndOfFrameSubsystem);
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	if (Mesh == nullptr)
	{
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	const FMassEntityHandle Group = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, Group, Mesh, MakeBlockingCollisionSettings(), FMassNavigationRelevantParameters());

	auto GetNavigationFragment = [&EntityManager, Group]()
		{
			return FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		};
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The pass evaluates the group"), NavigationFragment);
		UTEST_TRUE(TEXT("The pass registers the group's element"), NavigationFragment->IsRegistered());
	}

	// One tick of world time between the registration and the pause, which is what the speed of the move below is read over.
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	// Paused the way UGameplayStatics::SetGamePaused pauses: a pauser player state on the world settings.
	APlayerState* Pauser = World->SpawnActor<APlayerState>();
	UTEST_NOT_NULL(TEXT("Spawning the pauser player state succeeds"), Pauser);
	World->GetWorldSettings()->SetPauserPlayerState(Pauser);
	UTEST_TRUE(TEXT("The pauser player state pauses the test world"), World->IsPaused());

	FTransform MovedTransform = GroupTransform;
	MovedTransform.AddToTranslation(FVector(500.0, 0.0, 0.0));
	UTEST_TRUE(TEXT("Moving the group succeeds"), SetISMGroupTransform(EntityManager, Group, MovedTransform));
	Fixture.TickWorldAndSendEndOfFrameUpdates();
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The moved group keeps its navigation fragment"), NavigationFragment);
		UTEST_FALSE(TEXT("The pass of a paused world releases the element after a fast move"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The group is held out for motion"), NavigationFragment->bHeldOutForMotion);
		UTEST_TRUE(TEXT("The pass arms a settle check"), NavigationFragment->bSettleCheckScheduled);
	}

	// Four times the settle delay in frames, none of which advances the paused world's time.
	constexpr int32 MaxSettleTicks = 20;
	for (int32 TickIndex = 0; TickIndex < MaxSettleTicks; ++TickIndex)
	{
		Fixture.TickWorldAndSendEndOfFrameUpdates();
	}
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The group keeps its navigation fragment while paused"), NavigationFragment);
		UTEST_FALSE(TEXT("The group stays out of the navmesh while the world is paused"), NavigationFragment->IsRegistered());
		UTEST_TRUE(TEXT("The group stays held out while the world is paused"), NavigationFragment->bHeldOutForMotion);
	}

	World->GetWorldSettings()->SetPauserPlayerState(nullptr);
	UTEST_FALSE(TEXT("Clearing the pauser player state unpauses the test world"), World->IsPaused());
	for (int32 TickIndex = 0; TickIndex < MaxSettleTicks; ++TickIndex)
	{
		Fixture.TickWorldAndSendEndOfFrameUpdates();
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		if (NavigationFragment == nullptr || NavigationFragment->IsRegistered())
		{
			break;
		}
	}
	{
		const FMassNavigationRelevantFragment* NavigationFragment = GetNavigationFragment();
		UTEST_NOT_NULL(TEXT("The settled group keeps its navigation fragment"), NavigationFragment);
		UTEST_TRUE(TEXT("A pass registers the settled group once the world is unpaused"), NavigationFragment->IsRegistered());
		UTEST_FALSE(TEXT("The settled group is no longer held out"), NavigationFragment->bHeldOutForMotion);
		UTEST_TRUE(TEXT("The settled group registers at its moved transform"), NavigationFragment->LastDirtiedTransform.Equals(MovedTransform));
	}

	DestroyISMGroupEntity(EntityManager, Group);
	return true;
}

#if WITH_EDITOR
//-----------------------------------------------------------------------------
// The end of a mesh build registers again the evaluated groups using that mesh, which no fragment change reports.
// One group stands for a registered element released while its mesh compiled, the other for a group evaluated as non-relevant meanwhile.
// The build of another mesh leaves both alone.
// A build ending while Mass processes signals them at the next command flush.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationMeshBuildTest, TEST_NAME_ROOT ".MeshBuildRegistersAgain", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationMeshBuildTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;
	using SceneGraphTestFixtures::CreateProcessorByPath;
	using SceneGraphTestFixtures::RunProcessor;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UWorld* World = Fixture.WorldWrapper.GetTestWorld();
	UTEST_TRUE(TEXT("The test world has a navigation system"), AddNavigationSystemIfMissing(*World));
	UStaticMesh* Mesh = LoadCubeMesh(*this);
	UStaticMesh* OtherMesh = LoadObject<UStaticMesh>(nullptr, SceneGraphTestFixtures::SphereMeshAssetPath);
	if (Mesh == nullptr || OtherMesh == nullptr)
	{
		AddError(TEXT("Failed to load the cube and sphere meshes"));
		return false;
	}
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	const FMassNavigationRelevantParameters NavigationParameters;
	const FMassEntityHandle ReleasedGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, ReleasedGroup, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);
	const FMassEntityHandle SkippedGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	AddNavigationRelevance(EntityManager, SkippedGroup, Mesh, MakeBlockingCollisionSettings(), NavigationParameters);
	// Tagged before the producer runs, as the producer tags a group it finds non-relevant.
	EntityManager.AddTagToEntity(SkippedGroup, FMassNavigationEvaluatedTag::StaticStruct());

	UMassProcessor* ProducerProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassNavigationElementProcessor"));
	// Outered to the world, as the processor subscribes to its signals through GetWorld.
	UMassProcessor* DirtyProcessor = CreateProcessorByPath(*this, Fixture, TEXT("/Script/MassEngine.MassDirtyNavigationRelevantUpdateProcessor"), World);
	if (ProducerProcessor == nullptr || DirtyProcessor == nullptr)
	{
		return false;
	}
	RunProcessor(Fixture, ProducerProcessor);
	UTEST_NULL(TEXT("The producer skips a group already evaluated")
		, FMassEntityView(EntityManager, SkippedGroup).GetFragmentDataPtr<FMassNavigationRelevantFragment>());
	{
		FMassNavigationRelevantFragment* NavigationFragment = FMassEntityView(EntityManager, ReleasedGroup).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
		UTEST_NOT_NULL(TEXT("The producer registers the other group"), NavigationFragment);
		// What a navigation signal handled while the mesh compiles does to a registered element.
		NavigationFragment->Release(World);
	}

	auto HasRegisteredElement = [&EntityManager](const FMassEntityHandle Group)
		{
			const FMassNavigationRelevantFragment* NavigationFragment = FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
			return NavigationFragment != nullptr && NavigationFragment->IsRegistered();
		};
	auto HasReleasedElement = [&EntityManager](const FMassEntityHandle Group)
		{
			const FMassNavigationRelevantFragment* NavigationFragment = FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>();
			return NavigationFragment != nullptr && !NavigationFragment->IsRegistered();
		};
	auto ReleaseElement = [&EntityManager, World](const FMassEntityHandle Group)
		{
			if (FMassNavigationRelevantFragment* NavigationFragment = FMassEntityView(EntityManager, Group).GetFragmentDataPtr<FMassNavigationRelevantFragment>())
			{
				NavigationFragment->Release(World);
			}
		};

	FAssetCompilingManager::Get().OnAssetPostCompileEvent().Broadcast({FAssetCompileData(Mesh)});
	RunProcessor(Fixture, DirtyProcessor);
	UTEST_TRUE(TEXT("The build of its mesh registers the released group again"), HasRegisteredElement(ReleasedGroup));
	UTEST_TRUE(TEXT("The build of its mesh makes the skipped group navigation relevant and registers it"), HasRegisteredElement(SkippedGroup));

	// The binding is proven above, so groups left unregistered by the build of another mesh show the mesh filter.
	ReleaseElement(ReleasedGroup);
	ReleaseElement(SkippedGroup);
	FAssetCompilingManager::Get().OnAssetPostCompileEvent().Broadcast({FAssetCompileData(OtherMesh)});
	RunProcessor(Fixture, DirtyProcessor);
	UTEST_TRUE(TEXT("The build of another mesh leaves the released group unregistered"), HasReleasedElement(ReleasedGroup));
	UTEST_TRUE(TEXT("The build of another mesh leaves the skipped group unregistered"), HasReleasedElement(SkippedGroup));

	// Observations are asserted after the scope closes, so a failure never returns with the processing scope open.
	bool bDeferredWhileProcessing = false;
	{
		const FMassEntityManager::FScopedProcessing ProcessingScope = EntityManager.NewProcessingScope();
		FAssetCompilingManager::Get().OnAssetPostCompileEvent().Broadcast({FAssetCompileData(Mesh)});
		bDeferredWhileProcessing = EntityManager.Defer().HasPendingCommands();
	}
	UTEST_TRUE(TEXT("A build ending while Mass processes defers the signal to the command flush"), bDeferredWhileProcessing);
	EntityManager.FlushCommands();
	RunProcessor(Fixture, DirtyProcessor);
	UTEST_TRUE(TEXT("The deferred signal registers the released group again"), HasRegisteredElement(ReleasedGroup));
	UTEST_TRUE(TEXT("The deferred signal registers the skipped group again"), HasRegisteredElement(SkippedGroup));

	DestroyISMGroupEntity(EntityManager, ReleasedGroup);
	DestroyISMGroupEntity(EntityManager, SkippedGroup);
	return true;
}

//-----------------------------------------------------------------------------
// The export delegates skip a mesh while it compiles, as its build rewrites the navigation collision and body setup in place.
// Elements configured before the build, for a group and for a single mesh, then export no geometry, no area and no per-instance delegate.
// The single mesh does not fall back to its body setup export either.
//-----------------------------------------------------------------------------
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMassISMGroupNavigationCompilingMeshTest, TEST_NAME_ROOT ".CompilingMeshExportsNothing", MassISMGroupNavigationTests::WorldTestFlags)
bool FMassISMGroupNavigationCompilingMeshTest::RunTest(const FString& Parameters)
{
	using namespace MassISMGroupNavigationTests;

	const UE::Mass::Test::FInProgressTestScope TestScope;
	// Catching a build in flight needs asynchronous static mesh compilation, whatever the editor settings say.
	const FEntityTestHelpers::FScopedAsyncStaticMeshCompilation AsyncCompilation;
	if (!AsyncCompilation.IsActive())
	{
		AddInfo(TEXT("Skipped: static mesh compilation cannot run asynchronously here"));
		return true;
	}
	FSceneGraphGameWorldFixture Fixture;
	if (!Fixture.Initialize(*this))
	{
		return false;
	}
	UStaticMesh* EngineCube = LoadCubeMesh(*this);
	if (EngineCube == nullptr)
	{
		return false;
	}
	// A transient copy, so the build leaves the engine cube to the other tests.
	UStaticMesh* Mesh = DuplicateObject<UStaticMesh>(EngineCube, GetTransientPackage()
		, MakeUniqueObjectName(GetTransientPackage(), UStaticMesh::StaticClass(), TEXT("CompilingCube")));
	Mesh->SetFlags(RF_Transient);
	Mesh->Build(/*bInSilent*/true);
	FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
	FMassEntityManager& EntityManager = *Fixture.EntityManager;

	FMassNavigationRelevantParameters ObstacleParameters;
	ObstacleParameters.bOverrideNavigationExport = true;
	ObstacleParameters.bForceNavigationObstacle = true;
	const FMassNavigationRelevantParameters WalkableParameters;
	const FMassEntityHandle WalkableGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	const FMassEntityHandle ObstacleGroup = CreateISMGroupEntity(EntityManager, MakeThreeInstanceParams(Mesh));
	ON_SCOPE_EXIT
	{
		FStaticMeshCompilingManager::Get().FinishCompilation({Mesh});
		DestroyISMGroupEntity(EntityManager, WalkableGroup);
		DestroyISMGroupEntity(EntityManager, ObstacleGroup);
	};
	AddNavigationRelevance(EntityManager, WalkableGroup, Mesh, MakeBlockingCollisionSettings(), WalkableParameters);
	AddNavigationRelevance(EntityManager, ObstacleGroup, Mesh, MakeBlockingCollisionSettings(), ObstacleParameters);

	FNavigationElement WalkableGroupElement(*EntityManager.GetOwner(), WalkableGroup.AsNumber());
	UTEST_TRUE(TEXT("The walkable group element is configured"), ConfigureNavigationElement(EntityManager, WalkableGroup, WalkableGroupElement));
	FNavigationElement ObstacleGroupElement(*EntityManager.GetOwner(), ObstacleGroup.AsNumber());
	UTEST_TRUE(TEXT("The obstacle group element is configured"), ConfigureNavigationElement(EntityManager, ObstacleGroup, ObstacleGroupElement));
	FTransformFragment SingleTransform;
	SingleTransform.SetTransform(GroupTransform);
	const FMassStaticMeshFragment MeshFragment(Mesh);
	FNavigationElement WalkableSingleElement(*EntityManager.GetOwner(), 0);
	ConfigureNavigationElement(EntityManager, MeshFragment, SingleTransform, WalkableParameters, /*GroupInstances*/nullptr, WalkableSingleElement);
	FNavigationElement ObstacleSingleElement(*EntityManager.GetOwner(), 1);
	ConfigureNavigationElement(EntityManager, MeshFragment, SingleTransform, ObstacleParameters, /*GroupInstances*/nullptr, ObstacleSingleElement);

	struct FExportResult
	{
		int32 NumGeometryExports = 0;
		// Starts on, as in the generator, so a delegate that skips must turn it off.
		bool bExportDefaultGeometry = true;
		bool bHasGeometryPerInstanceDelegate = false;
		int32 NumAreas = 0;
		bool bHasAreaPerInstanceDelegate = false;

		bool IsEmpty() const
		{
			return NumGeometryExports == 0 && !bExportDefaultGeometry && !bHasGeometryPerInstanceDelegate && NumAreas == 0 && !bHasAreaPerInstanceDelegate;
		}
	};
	auto RunExportDelegates = [](const FNavigationElement& Element)
		{
			FExportResult Result;
			FRecordingGeometryExport GeometryExport;
			Element.CustomGeometryExportDelegate.Execute(Element, GeometryExport, Result.bExportDefaultGeometry);
			Result.NumGeometryExports = GeometryExport.NumExports;
			Result.bHasGeometryPerInstanceDelegate = GeometryExport.PerInstanceDelegate.IsBound();
			FNavigationRelevantData Data(MakeShared<const FNavigationElement>(Element));
			Element.NavigationDataExportDelegate.Execute(Element, Data);
			Result.NumAreas = Data.Modifiers.GetAreas().Num();
			Result.bHasAreaPerInstanceDelegate = Data.NavDataPerInstanceTransformDelegate.IsBound();
			return Result;
		};

	// What each element exports from a compiled mesh, which the build below takes away.
	{
		const FExportResult WalkableGroupResult = RunExportDelegates(WalkableGroupElement);
		UTEST_TRUE(TEXT("Before the build the walkable group exports the mesh per instance")
			, WalkableGroupResult.NumGeometryExports > 0 && WalkableGroupResult.bHasGeometryPerInstanceDelegate);
		const FExportResult ObstacleGroupResult = RunExportDelegates(ObstacleGroupElement);
		UTEST_TRUE(TEXT("Before the build the obstacle group exports its areas per instance")
			, ObstacleGroupResult.NumAreas > 0 && ObstacleGroupResult.bHasAreaPerInstanceDelegate);
		const FExportResult WalkableSingleResult = RunExportDelegates(WalkableSingleElement);
		UTEST_TRUE(TEXT("Before the build the single mesh exports its geometry or leaves it to its body setup")
			, WalkableSingleResult.NumGeometryExports > 0 || WalkableSingleResult.bExportDefaultGeometry);
		UTEST_TRUE(TEXT("Before the build the obstacle single mesh exports its areas"), RunExportDelegates(ObstacleSingleElement).NumAreas > 0);
	}

	Mesh->Build(/*bInSilent*/true);
	UTEST_TRUE(TEXT("The copy of the cube is compiling"), Mesh->IsCompiling());
	UTEST_TRUE(TEXT("The walkable group exports nothing while its mesh compiles"), RunExportDelegates(WalkableGroupElement).IsEmpty());
	UTEST_TRUE(TEXT("The obstacle group exports nothing while its mesh compiles"), RunExportDelegates(ObstacleGroupElement).IsEmpty());
	UTEST_TRUE(TEXT("The single mesh exports nothing while it compiles"), RunExportDelegates(WalkableSingleElement).IsEmpty());
	UTEST_TRUE(TEXT("The obstacle single mesh exports nothing while it compiles"), RunExportDelegates(ObstacleSingleElement).IsEmpty());
	return true;
}
#endif // WITH_EDITOR

#undef TEST_NAME_ROOT

#endif // WITH_DEV_AUTOMATION_TESTS
