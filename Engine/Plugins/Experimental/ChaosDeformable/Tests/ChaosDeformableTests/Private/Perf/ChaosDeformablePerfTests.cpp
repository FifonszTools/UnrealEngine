// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Common/ChaosDeformableTestHelpers.h"
#include "Common/ChaosDeformableSolverTestFixture.h"
#include "Chaos/Deformable/GaussSeidelMainConstraint.h"
#include "Chaos/PBDSphericalConstraint.h"
#include "Chaos/PBDSpringConstraints.h"
#include "Chaos/PBDTriangleMeshCollisions.h"
#include "Chaos/Plane.h"
#include "Chaos/TriangleMesh.h"
#include "ChaosUnifiedDeformableSolver/ChaosDeformableCrossAssetDynamicWeakConstraintCreator.h"
#include <string>

namespace ChaosDeformableTests::Perf
{
	using namespace Chaos;
	using namespace Chaos::Softs;

	constexpr FSolverReal PerfDt = (FSolverReal)(1. / 30.);
	constexpr int32 PerfNumIterations = 10;
	constexpr int32 PerfFPS = 30;

	// Every ISPC switch the deformable cloth and flesh paths can reach
	const TCHAR* const PerfISPCCVarNames[] =
	{
		TEXT("p.Chaos.Deformable.Evolution.ISPC"),
		TEXT("p.Chaos.SkinPhysicsMesh.ISPC"),
		TEXT("p.Chaos.PreSimulationTransforms.ISPC"),
		TEXT("p.Chaos.PreSubstepInterpolation.ISPC"),
		TEXT("p.Chaos.PostIterationUpdates.ISPC"),
		TEXT("p.Chaos.CalculateBounds.ISPC"),
		TEXT("p.Chaos.DampVelocity.ISPC"),
		TEXT("p.Chaos.Spring.ISPC"),
		TEXT("p.Chaos.XPBDSpring.ISPC"),
		TEXT("p.Chaos.XPBDStretchBias.ISPC"),
		TEXT("p.Chaos.AxialSpring.ISPC"),
		TEXT("p.Chaos.Bending.ISPC"),
		TEXT("p.Chaos.XPBDBending.ISPC"),
		TEXT("p.Chaos.LongRange.ISPC"),
		TEXT("p.Chaos.Spherical.ISPC"),
		TEXT("p.Chaos.VelocityField.ISPC"),
		TEXT("p.Chaos.SoftBodyCollision.ISPC"),
		TEXT("p.Chaos.TriangleMesh.ISPC"),
		TEXT("p.Chaos.KinematicTriangleMeshCollisions.ISPC"),
		TEXT("p.Chaos.PerParticleCollision.ISPC"),
	};

	/** Turns all deformable ISPC switches on or off for the scope, so each benchmark runs once per mode. */
	class FPerfISPCScope
	{
	public:
		explicit FPerfISPCScope(bool bUseISPC)
		{
			for (const TCHAR* const Name : PerfISPCCVarNames)
			{
				CVars.Add(MakeUnique<FScopedCVar>(Name, bUseISPC ? TEXT("1") : TEXT("0")));
			}
		}

	private:
		TArray<TUniquePtr<FScopedCVar>> CVars;
	};

	std::string PerfName(const char* Name, bool bUseISPC, int32 Size = INDEX_NONE)
	{
		std::string Result = Name;
		if (Size != INDEX_NONE)
		{
			Result += " " + std::to_string(Size);
		}
		Result += bUseISPC ? " ISPC" : " NoISPC";
		return Result;
	}

	// N^3 cells, 6 tets per cell along the main diagonal so neighboring cells share face diagonals
	int32 InitSubdividedCubeSoftBody(
		TArray<TVec4<int32>>& OutTetMesh,
		FDeformableEvolution& Evolution,
		int32 GroupId,
		int32 NumCellsPerSide,
		FSolverReal CellSize,
		const FSolverVec3& Offset)
	{
		const int32 NumPerSide = NumCellsPerSide + 1;
		const int32 NumParticles = NumPerSide * NumPerSide * NumPerSide;
		const int32 SoftBodyId = Evolution.AddSoftBody(GroupId, NumParticles, /*bEnable =*/ true);
		FSolverParticlesRange Particles = Evolution.GetSoftBodyParticlesRange(SoftBodyId);

		auto PointIndex = [NumPerSide](int32 X, int32 Y, int32 Z)
		{
			return (Z * NumPerSide + Y) * NumPerSide + X;
		};

		for (int32 Z = 0; Z < NumPerSide; ++Z)
		{
			for (int32 Y = 0; Y < NumPerSide; ++Y)
			{
				for (int32 X = 0; X < NumPerSide; ++X)
				{
					const int32 Index = PointIndex(X, Y, Z);
					Particles.SetX(Index, Offset + CellSize * FSolverVec3((FSolverReal)X, (FSolverReal)Y, (FSolverReal)Z));
					SetParticleMass(Particles, Index, (FSolverReal)1.);
				}
			}
		}
		ResetStartPose(Particles);

		static const int32 AxisPermutations[6][2] = { { 0, 1 }, { 0, 2 }, { 1, 0 }, { 1, 2 }, { 2, 0 }, { 2, 1 } };
		OutTetMesh.Reset(NumCellsPerSide * NumCellsPerSide * NumCellsPerSide * 6);
		for (int32 Z = 0; Z < NumCellsPerSide; ++Z)
		{
			for (int32 Y = 0; Y < NumCellsPerSide; ++Y)
			{
				for (int32 X = 0; X < NumCellsPerSide; ++X)
				{
					for (const int32 (&Permutation)[2] : AxisPermutations)
					{
						int32 Corner1[3] = { X, Y, Z };
						Corner1[Permutation[0]] += 1;
						int32 Corner2[3] = { Corner1[0], Corner1[1], Corner1[2] };
						Corner2[Permutation[1]] += 1;

						TVec4<int32> Tet(
							PointIndex(X, Y, Z),
							PointIndex(Corner1[0], Corner1[1], Corner1[2]),
							PointIndex(Corner2[0], Corner2[1], Corner2[2]),
							PointIndex(X + 1, Y + 1, Z + 1));

						// Corotated rest shape needs a positive volume
						const FSolverVec3 E1 = Particles.GetX(Tet[1]) - Particles.GetX(Tet[0]);
						const FSolverVec3 E2 = Particles.GetX(Tet[2]) - Particles.GetX(Tet[0]);
						const FSolverVec3 E3 = Particles.GetX(Tet[3]) - Particles.GetX(Tet[0]);
						if (FSolverVec3::DotProduct(FSolverVec3::CrossProduct(E1, E2), E3) < (FSolverReal)0.)
						{
							Swap(Tet[1], Tet[2]);
						}
						OutTetMesh.Add(Tet);
					}
				}
			}
		}
		return SoftBodyId;
	}

	// Square grid on the XY plane, point (X, Y) has index Y * NumPerSide + X
	int32 InitGridClothSoftBody(
		FTriangleMesh& OutTriMesh,
		FDeformableEvolution& Evolution,
		int32 GroupId,
		int32 NumPerSide,
		FSolverReal Spacing,
		const FSolverVec3& Offset)
	{
		const int32 SoftBodyId = Evolution.AddSoftBody(GroupId, NumPerSide * NumPerSide, /*bEnable =*/ true);
		FSolverParticlesRange Particles = Evolution.GetSoftBodyParticlesRange(SoftBodyId);
		for (int32 Y = 0; Y < NumPerSide; ++Y)
		{
			for (int32 X = 0; X < NumPerSide; ++X)
			{
				const int32 Index = Y * NumPerSide + X;
				Particles.SetX(Index, Offset + Spacing * FSolverVec3((FSolverReal)X, (FSolverReal)Y, (FSolverReal)0.));
				SetParticleMass(Particles, Index, (FSolverReal)1.);
			}
		}
		ResetStartPose(Particles);

		TArray<TVec3<int32>> Elements;
		Elements.Reserve((NumPerSide - 1) * (NumPerSide - 1) * 2);
		for (int32 Y = 0; Y < NumPerSide - 1; ++Y)
		{
			for (int32 X = 0; X < NumPerSide - 1; ++X)
			{
				const int32 Index0 = Y * NumPerSide + X;
				Elements.Emplace(Index0, Index0 + 1, Index0 + NumPerSide + 1);
				Elements.Emplace(Index0, Index0 + NumPerSide + 1, Index0 + NumPerSide);
			}
		}
		OutTriMesh.Init(MoveTemp(Elements));
		OutTriMesh.GetPointToTriangleMap();
		return SoftBodyId;
	}

	void SetAllKinematic(FDeformableEvolution& Evolution, int32 SoftBodyId)
	{
		FSolverParticlesRange Particles = Evolution.GetSoftBodyParticlesRange(SoftBodyId);
		for (int32 ParticleIdx = 0; ParticleIdx < Particles.Size(); ++ParticleIdx)
		{
			SetParticleKinematic(Particles, ParticleIdx);
		}
	}

	// Cloth LOD with the first row pinned through a MaxDistance weight map, so the step reaches a hanging steady state
	FFakeMeshLOD MakePinnedGridLOD(int32 NumPerSide)
	{
		FFakeMeshLOD LOD = MakeGridLOD(NumPerSide, NumPerSide, /*Spacing =*/ 1.f);
		TArray<float> MaxDistanceMap;
		MaxDistanceMap.Init(1.f, LOD.Positions.Num());
		for (int32 X = 0; X < NumPerSide; ++X)
		{
			MaxDistanceMap[X] = 0.f;
		}
		LOD.AddWeightMap(FName("MaxDistanceMap"), MoveTemp(MaxDistanceMap));
		return LOD;
	}

	TSharedPtr<FManagedArrayCollection> MakePinnedClothPropertyCollection()
	{
		TSharedPtr<FManagedArrayCollection> Collection = MakeClothPropertyCollection();
		SetWeightedProperty(Collection, FPBDSphericalConstraint::MaxDistanceName, FVector2f(0.f, SolverTestUnlimitedMaxDistance), TEXT("MaxDistanceMap"));
		SetWeightedProperty(Collection, FPBDEdgeSpringConstraints::EdgeSpringStiffnessName, FVector2f(1.f));
		SetWeightedProperty(Collection, FPBDBendingSpringConstraints::BendingSpringStiffnessName, FVector2f(1.f));
		return Collection;
	}

	TSharedPtr<FManagedArrayCollection> MakeAssetCollisionCollection(FSolverReal SearchRadius, FSolverReal RepulsionRadius)
	{
		TSharedPtr<FManagedArrayCollection> Collection = MakeShared<FManagedArrayCollection>();
		FCollectionPropertyMutableFacade Properties(Collection);
		Properties.DefineSchema();
		Properties.AddValue(FCrossAssetDynamicSpringConstraintCreator::UseAssetCollisionsName, true);
		Properties.AddWeightedFloatValue(FCrossAssetDynamicSpringConstraintCreator::AssetCollisionStiffnessName, FVector2f(10000.f));
		Properties.AddWeightedFloatValue(FCrossAssetDynamicSpringConstraintCreator::AssetCollisionSearchRadiusName, FVector2f(SearchRadius));
		Properties.AddWeightedFloatValue(FCrossAssetDynamicSpringConstraintCreator::AssetCollisionRepulsionRadiusName, FVector2f(RepulsionRadius));
		return Collection;
	}

	// Same wiring as DeformableOffsetGeometricContact, registers point-triangle detection on the evolution
	void SetupAssetCollisionDetection(
		FDeformableEvolution& Evolution,
		const TSharedPtr<FManagedArrayCollection>& DeformableCollection,
		const TArray<const FTriangleMesh*>& TriMeshes,
		const TArray<int32>& NumParticlesPerBody,
		const TSharedRef<FDeformableCrossAssetConstraints>& CrossAssetConstraints,
		FCrossAssetDynamicSpringConstraintCreator& DynamicCreator)
	{
		FCollectionPropertyMutableFacade DeformableProperties(DeformableCollection);
		const TArray<TMap<FGuid, TArray<int32>>> PerAssetGuidMaps = { TMap<FGuid, TArray<int32>>() };
		TMap<int32, TSharedPtr<FDeformableSoftBodyConstraints>> ConstraintsMap;
		const TArray<TArray<TSharedRef<const FManagedArrayCollection>>> PerAssetDeformableCollections = { { DeformableCollection.ToSharedRef() } };
		CrossAssetConstraints->Initialize(&Evolution, PerAssetDeformableCollections, DeformableProperties, PerAssetGuidMaps, ConstraintsMap);
		DynamicCreator.Initialize(&Evolution, DeformableCollection.ToSharedRef(), TriMeshes, NumParticlesPerBody, CrossAssetConstraints);
	}

	struct FGSTwoCubeScene
	{
		TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
		FCollectionPropertyMutableFacade PropertyCollection{ Collection };
		TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);
		int32 BodyA = INDEX_NONE;
		int32 BodyB = INDEX_NONE;
		FGSFleshSetup SetupA;
		FGSFleshSetup SetupB;
	};

	// Cube A has its top layer pinned, cube B sits next to it along +X; both GS corotated under gravity
	void InitGSTwoCubeScene(FGSTwoCubeScene& Scene, int32 NumCellsPerSide)
	{
		const FSolverReal CellSize = (FSolverReal)1.;
		const FSolverReal CubeSize = CellSize * (FSolverReal)NumCellsPerSide;
		const int32 NumPerSide = NumCellsPerSide + 1;

		TArray<TVec4<int32>> TetMeshA;
		Scene.BodyA = InitSubdividedCubeSoftBody(TetMeshA, *Scene.Evolution, DefaultGroupId, NumCellsPerSide, CellSize, DefaultHeightOffset);
		AddExternalForceConstraint(*Scene.Evolution, Scene.PropertyCollection, Scene.BodyA);
		FSolverParticlesRange ParticlesA = Scene.Evolution->GetSoftBodyParticlesRange(Scene.BodyA);
		const int32 TopLayerStart = NumCellsPerSide * NumPerSide * NumPerSide;
		for (int32 Index = TopLayerStart; Index < ParticlesA.Size(); ++Index)
		{
			SetParticleKinematic(ParticlesA, Index);
		}

		TArray<TVec4<int32>> TetMeshB;
		const FSolverVec3 OffsetB = DefaultHeightOffset + FSolverVec3(CubeSize + CellSize, 0, 0);
		Scene.BodyB = InitSubdividedCubeSoftBody(TetMeshB, *Scene.Evolution, DefaultGroupId, NumCellsPerSide, CellSize, OffsetB);
		AddExternalForceConstraint(*Scene.Evolution, Scene.PropertyCollection, Scene.BodyB);

		Scene.SetupA = AddGSCorotatedConstraint(*Scene.Evolution, Scene.BodyA, TetMeshA, DefaultStiffness);
		Scene.SetupB = AddGSCorotatedConstraint(*Scene.Evolution, Scene.BodyB, TetMeshB, DefaultStiffness);
		Scene.SetupA.GSMainConstraint->AddExternalAcceleration(DefaultGravityVec);
		Scene.SetupB.GSMainConstraint->AddExternalAcceleration(DefaultGravityVec);
	}

	// One isotropic spring per vertex pair between A's +X face and B's -X face
	void AddGSFaceToFaceSprings(FGSTwoCubeScene& Scene, int32 NumCellsPerSide)
	{
		const int32 NumPerSide = NumCellsPerSide + 1;
		TArray<TArray<int32>> SourceIndices;
		TArray<TArray<FSolverReal>> SourceWeights;
		TArray<FSolverReal> Stiffness;
		TArray<TArray<int32>> TargetIndices;
		TArray<TArray<FSolverReal>> TargetWeights;
		for (int32 Z = 0; Z < NumPerSide; ++Z)
		{
			for (int32 Y = 0; Y < NumPerSide; ++Y)
			{
				const int32 RowStart = (Z * NumPerSide + Y) * NumPerSide;
				SourceIndices.Add({ RowStart + NumCellsPerSide });
				SourceWeights.Add({ (FSolverReal)1. });
				Stiffness.Add(DefaultStiffness);
				TargetIndices.Add({ RowStart });
				TargetWeights.Add({ (FSolverReal)1. });
			}
		}
		AddGSCrossAssetSpring(*Scene.Evolution, Scene.BodyA, Scene.BodyB,
			SourceIndices, SourceWeights, Stiffness, TargetIndices, TargetWeights,
			Scene.SetupA.GSMainConstraint, Scene.SetupB.GSMainConstraint,
			/*bIsAnisotropic =*/ false, /*bIsZeroRestLength =*/ false);
	}

	struct FCollisionScene
	{
		TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
		FCollectionPropertyMutableFacade PropertyCollection{ Collection };
		TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);
		FTriangleMesh StaticTriMesh;
		FTriangleMesh DynamicTriMesh;
		TSharedPtr<FManagedArrayCollection> AssetCollisionCollection;
		TSharedRef<FDeformableCrossAssetConstraints> CrossAssetConstraints = MakeShared<FDeformableCrossAssetConstraints>();
		FCrossAssetDynamicSpringConstraintCreator DynamicCreator;
		int32 StaticBody = INDEX_NONE;
		int32 DynamicBody = INDEX_NONE;
	};

	// Kinematic grid with a dynamic grid falling onto it from inside the search radius
	void InitCollisionScene(FCollisionScene& Scene, int32 NumPerSide, bool bEnableCollisions)
	{
		const FSolverReal SearchRadius = (FSolverReal)5.;
		const FSolverReal RepulsionRadius = (FSolverReal)1.;
		const int32 StaticBody = InitGridClothSoftBody(Scene.StaticTriMesh, *Scene.Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset);
		SetAllKinematic(*Scene.Evolution, StaticBody);
		Scene.StaticBody = StaticBody;

		const int32 DynamicBody = InitGridClothSoftBody(Scene.DynamicTriMesh, *Scene.Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset + FSolverVec3((FSolverReal)0.5, (FSolverReal)0.5, (FSolverReal)2.));
		AddExternalForceConstraint(*Scene.Evolution, Scene.PropertyCollection, DynamicBody);
		AddEdgeLengthConstraint(*Scene.Evolution, DynamicBody, Scene.DynamicTriMesh, (FSolverReal)1.);
		Scene.DynamicBody = DynamicBody;

		if (bEnableCollisions)
		{
			Scene.AssetCollisionCollection = MakeAssetCollisionCollection(SearchRadius, RepulsionRadius);
			SetupAssetCollisionDetection(*Scene.Evolution, Scene.AssetCollisionCollection,
				{ &Scene.StaticTriMesh, &Scene.DynamicTriMesh },
				{ Scene.Evolution->GetSoftBodyParticleNum(StaticBody), Scene.Evolution->GetSoftBodyParticleNum(DynamicBody) },
				Scene.CrossAssetConstraints, Scene.DynamicCreator);
		}
	}

	const auto NoKinematicParticles = [](int32) { return false; };

	int32 InitMeshSoftBody(FDeformableEvolution& Evolution, int32 GroupId, const TArray<FSolverVec3>& Positions)
	{
		const int32 SoftBodyId = Evolution.AddSoftBody(GroupId, Positions.Num(), /*bEnable =*/ true);
		FSolverParticlesRange Particles = Evolution.GetSoftBodyParticlesRange(SoftBodyId);
		for (int32 ParticleIdx = 0; ParticleIdx < Positions.Num(); ++ParticleIdx)
		{
			Particles.SetX(ParticleIdx, Positions[ParticleIdx]);
			SetParticleMass(Particles, ParticleIdx, (FSolverReal)1.);
		}
		ResetStartPose(Particles);
		return SoftBodyId;
	}

	// NumX x NumY cells of two triangles each on the XY plane, with their own vertices
	void AppendGridTriangles(const FSolverVec3& Origin, FSolverReal Spacing, int32 NumX, int32 NumY, TArray<FSolverVec3>& InOutPositions, TArray<TVec3<int32>>& InOutElements)
	{
		const int32 Offset = InOutPositions.Num();
		for (int32 Y = 0; Y <= NumY; ++Y)
		{
			for (int32 X = 0; X <= NumX; ++X)
			{
				InOutPositions.Add(Origin + Spacing * FSolverVec3((FSolverReal)X, (FSolverReal)Y, (FSolverReal)0.));
			}
		}
		for (int32 Y = 0; Y < NumY; ++Y)
		{
			for (int32 X = 0; X < NumX; ++X)
			{
				const int32 Index0 = Offset + Y * (NumX + 1) + X;
				InOutElements.Emplace(Index0, Index0 + 1, Index0 + NumX + 2);
				InOutElements.Emplace(Index0, Index0 + NumX + 2, Index0 + NumX + 1);
			}
		}
	}

	// Input positions of the first asset collision detection, and the conservative bounds and contact flags it produced
	struct FFirstDetectionCapture
	{
		TArray<TArray<FSolverVec3>> Positions;
		TArray<TArray<FSolverReal>> Bounds;
		TArray<TArray<bool>> Contacts;
		FSolverReal BoundRatio = (FSolverReal)0.;
	};

	// Call after setting up the asset collision detection, so the capture runs after it
	void CaptureFirstDetection(FDeformableEvolution& Evolution, FFirstDetectionCapture& Capture)
	{
		Evolution.AddOffsetGeometricContactCollisionDetectionInit(
			[&Capture](const TArray<FSolverParticlesRange>& SoftBodyParticles, const TArray<FSolverAABB3>& /*SoftBodyBounds*/,
				TArray<TArrayView<FSolverReal>>& ParticleConservativeBounds, TArray<TArrayView<bool>>& IsParticleInContact, float ParticleConservativeBoundRatio)
			{
				if (!Capture.Positions.IsEmpty())
				{
					return true;
				}
				Capture.BoundRatio = ParticleConservativeBoundRatio;
				for (int32 SoftBodyId = 0; SoftBodyId < SoftBodyParticles.Num(); ++SoftBodyId)
				{
					TArray<FSolverVec3>& BodyPositions = Capture.Positions.AddDefaulted_GetRef();
					for (int32 ParticleIdx = 0; ParticleIdx < SoftBodyParticles[SoftBodyId].Size(); ++ParticleIdx)
					{
						BodyPositions.Add(SoftBodyParticles[SoftBodyId].GetP(ParticleIdx));
					}
					Capture.Bounds.Emplace(ParticleConservativeBounds[SoftBodyId]);
					Capture.Contacts.Emplace(IsParticleInContact[SoftBodyId]);
				}
				return true;
			});
	}

	struct FBruteForceComparison
	{
		int32 NumContacts = 0;
		int32 NumMismatches = 0;
		int32 FirstMismatchBody = INDEX_NONE;
		int32 FirstMismatchParticle = INDEX_NONE;
	};

	// Two bodies: every particle queries every triangle of the other body; the closest within the search radius bounds the particle and the triangle's vertices
	FBruteForceComparison CompareWithBruteForce(const FFirstDetectionCapture& Capture, const TArray<const FTriangleMesh*>& TriMeshes, FSolverReal SearchRadius)
	{
		check(Capture.Positions.Num() == 2 && TriMeshes.Num() == 2);
		TArray<TArray<FSolverReal>> ExpectedBounds;
		for (const TArray<FSolverVec3>& BodyPositions : Capture.Positions)
		{
			ExpectedBounds.Emplace_GetRef().Init(TNumericLimits<FSolverReal>::Max(), BodyPositions.Num());
		}
		for (int32 QueryBody = 0; QueryBody < 2; ++QueryBody)
		{
			const int32 MeshBody = 1 - QueryBody;
			const TArray<TVec3<int32>>& Elements = TriMeshes[MeshBody]->GetElements();
			const TArray<FSolverVec3>& MeshPositions = Capture.Positions[MeshBody];
			for (int32 ParticleIdx = 0; ParticleIdx < Capture.Positions[QueryBody].Num(); ++ParticleIdx)
			{
				const FSolverVec3& Point = Capture.Positions[QueryBody][ParticleIdx];
				FSolverReal MinDistanceSquared = SearchRadius * SearchRadius;
				int32 ClosestTriangle = INDEX_NONE;
				for (int32 TriangleIdx = 0; TriangleIdx < Elements.Num(); ++TriangleIdx)
				{
					const TVec3<int32>& Element = Elements[TriangleIdx];
					FSolverVec3 Bary;
					const FSolverVec3 ClosestPoint = FindClosestPointAndBaryOnTriangle(MeshPositions[Element[0]], MeshPositions[Element[1]], MeshPositions[Element[2]], Point, Bary);
					const FSolverReal DistanceSquared = (Point - ClosestPoint).SizeSquared();
					if (DistanceSquared < MinDistanceSquared)  // Ties keep the lowest triangle index
					{
						MinDistanceSquared = DistanceSquared;
						ClosestTriangle = TriangleIdx;
					}
				}
				if (ClosestTriangle != INDEX_NONE)
				{
					const FSolverReal Distance = FMath::Sqrt(MinDistanceSquared);
					ExpectedBounds[QueryBody][ParticleIdx] = FMath::Min(ExpectedBounds[QueryBody][ParticleIdx], Distance);
					for (int32 LocalIdx = 0; LocalIdx < 3; ++LocalIdx)
					{
						FSolverReal& VertexBound = ExpectedBounds[MeshBody][Elements[ClosestTriangle][LocalIdx]];
						VertexBound = FMath::Min(VertexBound, Distance);
					}
				}
			}
		}

		FBruteForceComparison Comparison;
		for (int32 SoftBodyId = 0; SoftBodyId < 2; ++SoftBodyId)
		{
			check(Capture.Bounds[SoftBodyId].Num() == ExpectedBounds[SoftBodyId].Num());
			for (int32 ParticleIdx = 0; ParticleIdx < ExpectedBounds[SoftBodyId].Num(); ++ParticleIdx)
			{
				FSolverReal ExpectedBound = ExpectedBounds[SoftBodyId][ParticleIdx];
				const bool bExpectedContact = ExpectedBound < SearchRadius;
				if (bExpectedContact)
				{
					ExpectedBound *= Capture.BoundRatio;
					++Comparison.NumContacts;
				}
				if (Capture.Bounds[SoftBodyId][ParticleIdx] != ExpectedBound || Capture.Contacts[SoftBodyId][ParticleIdx] != bExpectedContact)
				{
					if (Comparison.NumMismatches++ == 0)
					{
						Comparison.FirstMismatchBody = SoftBodyId;
						Comparison.FirstMismatchParticle = ParticleIdx;
					}
				}
			}
		}
		return Comparison;
	}
}

// Test: XPBD corotated tetrahedral constraint Apply cost
// Setup: Subdivided cube with 4^3, 8^3 and 16^3 cells (6 tets per cell), constraint built and initialized outside the timed lambda
// Verify: Timing only, one parallel Apply per measured call
TEST_CASE("DeformablePerfCorotatedXPBDApply", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const int32 NumCellsPerSide = GENERATE(4, 8, 16);
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);

	TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
	FCollectionPropertyMutableFacade PropertyCollection(Collection);
	TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);

	TArray<TVec4<int32>> TetMesh;
	const int32 SoftBodyId = InitSubdividedCubeSoftBody(TetMesh, *Evolution, DefaultGroupId, NumCellsPerSide, (FSolverReal)1., FSolverVec3(0));
	FSolverParticlesRange Particles = Evolution->GetSoftBodyParticlesRange(SoftBodyId);

	TArray<FSolverReal> TetStiffness;
	TetStiffness.Init(DefaultStiffness, TetMesh.Num());
	TArray<FSolverReal> TetNu;
	TetNu.Init(DefaultPoissonRatio, TetMesh.Num());
	TArray<FSolverReal> AlphaJ;
	AlphaJ.Init(DefaultAlphaJ, TetMesh.Num());
	const FXPBDCorotatedTetrahedralConstraints Constraint(Particles, TetMesh, TetStiffness, TetNu, MoveTemp(AlphaJ), FDeformableXPBDCorotatedParams());
	Constraint.Init();

	// Displace the top so the solve does real work
	for (int32 Index = 0; Index < Particles.Size(); ++Index)
	{
		Particles.PAndInvM(Index).P = Particles.GetX(Index) * FSolverVec3((FSolverReal)1., (FSolverReal)1., (FSolverReal)1.2);
	}

	INFO("Cells per side = " << NumCellsPerSide << ", particles = " << Particles.Size() << ", tets = " << TetMesh.Num());
	BENCHMARK_ADVANCED(PerfName("CorotatedXPBDApply", bUseISPC, NumCellsPerSide))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Constraint, &Particles]()
			{
				Constraint.Apply(Particles, PerfDt);
			});
	};
}

// Test: Gauss-Seidel cross-asset spring cost inside a full evolution step
// Setup: Two 8^3-cell GS corotated cubes side by side, cube A top pinned; one spring per vertex pair across the facing faces
// Verify: Timing only, NoSprings is the baseline to subtract from WithSprings
TEST_CASE("DeformablePerfGSCrossAssetSprings", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	constexpr int32 NumCellsPerSide = 8;
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);

	FGSTwoCubeScene Baseline;
	InitGSTwoCubeScene(Baseline, NumCellsPerSide);

	FGSTwoCubeScene Springs;
	InitGSTwoCubeScene(Springs, NumCellsPerSide);
	AddGSFaceToFaceSprings(Springs, NumCellsPerSide);

	BENCHMARK_ADVANCED(PerfName("NoSprings", bUseISPC))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Baseline]()
			{
				AdvanceTime(*Baseline.Evolution, Baseline.PropertyCollection, /*NumFrames =*/ 1, PerfNumIterations, PerfFPS);
			});
	};

	BENCHMARK_ADVANCED(PerfName("WithSprings", bUseISPC))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Springs]()
			{
				AdvanceTime(*Springs.Evolution, Springs.PropertyCollection, /*NumFrames =*/ 1, PerfNumIterations, PerfFPS);
			});
	};
}

// Test: Point-triangle offset geometric contact detection cost inside a full evolution step
// Setup: Kinematic grid plus a dynamic grid 2 units above it (search radius 5), ~1k and ~10k particles in total
// Verify: Timing only, NoCollisions is the baseline to subtract from WithCollisions
TEST_CASE("DeformablePerfPointTriangleCollisionDetection", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	// Two grids of NumPerSide^2 particles: 2 * 22^2 = 968, 2 * 71^2 = 10082
	const int32 NumPerSide = GENERATE(22, 71);
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);
	INFO("Total particles = " << 2 * NumPerSide * NumPerSide);

	FCollisionScene Baseline;
	InitCollisionScene(Baseline, NumPerSide, /*bEnableCollisions =*/ false);

	FCollisionScene Collisions;
	InitCollisionScene(Collisions, NumPerSide, /*bEnableCollisions =*/ true);

	BENCHMARK_ADVANCED(PerfName("NoCollisions", bUseISPC, 2 * NumPerSide * NumPerSide))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Baseline]()
			{
				AdvanceTime(*Baseline.Evolution, Baseline.PropertyCollection, /*NumFrames =*/ 1, PerfNumIterations, PerfFPS);
			});
	};

	BENCHMARK_ADVANCED(PerfName("WithCollisions", bUseISPC, 2 * NumPerSide * NumPerSide))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Collisions]()
			{
				AdvanceTime(*Collisions.Evolution, Collisions.PropertyCollection, /*NumFrames =*/ 1, PerfNumIterations, PerfFPS);
			});
	};
}

// Test: Parallel point-triangle detection gives the same simulation as the serial detection
// Setup: Perf collision scene (~10k particles, enough for several parallel batches), dynamic grid falls onto the kinematic grid for 4 frames, once per mode
// Verify: Grid is held above the kinematic grid (contacts were found) and every particle position is bitwise identical between modes
TEST_CASE("DeformableOffsetGeometricContactParallelDetection", "[ChaosDeformable][Evolution][OffsetGeometricContact]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	constexpr int32 NumPerSide = 71;
	constexpr int32 NumFrames = 4;

	auto Simulate = [](bool bParallelDetection, FCollisionScene& Scene)
	{
		const FScopedCVar ParallelDetection(TEXT("p.Chaos.Deformable.OGC.ParallelDetection"), bParallelDetection ? TEXT("1") : TEXT("0"));
		REQUIRE(ParallelDetection.IsValid());
		InitCollisionScene(Scene, NumPerSide, /*bEnableCollisions =*/ true);
		AdvanceTime(*Scene.Evolution, Scene.PropertyCollection, NumFrames, PerfNumIterations, PerfFPS);
	};

	FCollisionScene Serial;
	Simulate(/*bParallelDetection =*/ false, Serial);
	FCollisionScene Parallel;
	Simulate(/*bParallelDetection =*/ true, Parallel);

	const FSolverReal StaticZ = Serial.Evolution->GetSoftBodyParticlesRange(Serial.StaticBody).GetX(0).Z;
	const FSolverParticlesRange SerialParticles = Serial.Evolution->GetSoftBodyParticlesRange(Serial.DynamicBody);
	const FSolverParticlesRange ParallelParticles = Parallel.Evolution->GetSoftBodyParticlesRange(Parallel.DynamicBody);
	REQUIRE(SerialParticles.Size() == ParallelParticles.Size());

	FSolverReal MinZ = TNumericLimits<FSolverReal>::Max();
	int32 NumMismatches = 0;
	for (int32 ParticleIdx = 0; ParticleIdx < SerialParticles.Size(); ++ParticleIdx)
	{
		MinZ = FMath::Min(MinZ, SerialParticles.GetX(ParticleIdx).Z);
		if (SerialParticles.GetX(ParticleIdx) != ParallelParticles.GetX(ParticleIdx))
		{
			++NumMismatches;
		}
	}
	INFO("Static Z = " << StaticZ << ", dynamic min Z = " << MinZ);
	CHECK(MinZ > StaticZ);
	CHECK(NumMismatches == 0);
}

// Test: Offset geometric contact redetection inside the iteration loop, after a body moved within the step
// Setup: Kinematic 50x50 plate (1 cm spacing) sliding 20 cm in X during the initial guess under a free 10x10 sheet 2 cm above it, no gravity,
//        redetection requested during the initial guess as when more particles than the update threshold were clamped,
//        search and repulsion radii of the ClothTest slide collision test deformable asset
// Verify: The redetection flags every sheet particle in contact, which needs the triangle hash built from the slid positions rather than from the step start
TEST_CASE("DeformableOffsetGeometricContactRedetectionAfterMove", "[ChaosDeformable][Evolution][OffsetGeometricContact]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const FScopedCVar OffsetContact(TEXT("p.Chaos.Deformable.UseOffsetGeometricContact"), TEXT("1"));
	const FScopedCVar EdgeEdge(TEXT("p.Chaos.Deformable.UseOffsetGeometricContactEdgeEdge"), TEXT("0"));
	REQUIRE(OffsetContact.IsValid());

	constexpr int32 PlateNumPerSide = 50;
	constexpr int32 SheetNumPerSide = 10;
	const FSolverVec3 PlateSlide((FSolverReal)20., (FSolverReal)0., (FSolverReal)0.);

	TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
	FCollectionPropertyMutableFacade PropertyCollection(Collection);
	TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);
	FTriangleMesh PlateTriMesh;
	const int32 PlateBody = InitGridClothSoftBody(PlateTriMesh, *Evolution, DefaultGroupId, PlateNumPerSide, (FSolverReal)1., DefaultHeightOffset);
	SetAllKinematic(*Evolution, PlateBody);
	// Over the plate both before and after the slide
	FTriangleMesh SheetTriMesh;
	const int32 SheetBody = InitGridClothSoftBody(SheetTriMesh, *Evolution, DefaultGroupId, SheetNumPerSide, (FSolverReal)1., DefaultHeightOffset + FSolverVec3((FSolverReal)25.5, (FSolverReal)20.5, (FSolverReal)2.));

	Evolution->SetKinematicUpdateFunction(
		[&Evo = *Evolution, PlateBody, PlateSlide](int32 SoftBodyId, const FSolverReal /*Dt*/, const FSolverReal /*LocalTime*/)
		{
			if (SoftBodyId != PlateBody)
			{
				return;
			}
			FSolverParticlesRange Particles = Evo.GetSoftBodyParticlesRange(SoftBodyId);
			for (int32 ParticleIdx = 0; ParticleIdx < Particles.Size(); ++ParticleIdx)
			{
				Particles.PAndInvM(ParticleIdx).P = Particles.GetX(ParticleIdx) + PlateSlide;
			}
			Evo.RequireCollisionDetection();
		});

	// The sheet collides as points only, so its contacts come from its own queries into the plate's hash and not from the plate querying the sheet
	FTriangleMesh SheetPointsMesh;
	SheetPointsMesh.Init(TArray<TVec3<int32>>());
	const TSharedPtr<FManagedArrayCollection> AssetCollisionCollection = MakeAssetCollisionCollection(/*SearchRadius =*/ (FSolverReal)5., /*RepulsionRadius =*/ (FSolverReal)3.);
	const TSharedRef<FDeformableCrossAssetConstraints> CrossAssetConstraints = MakeShared<FDeformableCrossAssetConstraints>();
	FCrossAssetDynamicSpringConstraintCreator DynamicCreator;
	SetupAssetCollisionDetection(*Evolution, AssetCollisionCollection, { &PlateTriMesh, &SheetPointsMesh },
		{ Evolution->GetSoftBodyParticleNum(PlateBody), Evolution->GetSoftBodyParticleNum(SheetBody) }, CrossAssetConstraints, DynamicCreator);

	// Runs after the asset collision detection, which fills the contact flags
	struct FDetection
	{
		bool bPlateSlid;
		int32 NumSheetContacts;
	};
	TArray<FDetection> Detections;
	Evolution->AddOffsetGeometricContactCollisionDetectionInit(
		[&Detections, PlateBody, SheetBody](const TArray<FSolverParticlesRange>& SoftBodyParticles, const TArray<FSolverAABB3>& /*SoftBodyBounds*/,
			TArray<TArrayView<FSolverReal>>& /*ParticleConservativeBounds*/, TArray<TArrayView<bool>>& IsParticleInContact, float /*ParticleConservativeBoundRatio*/)
		{
			int32 NumSheetContacts = 0;
			for (const bool bIsInContact : IsParticleInContact[SheetBody])
			{
				NumSheetContacts += bIsInContact ? 1 : 0;
			}
			const FSolverParticlesRange& PlateParticles = SoftBodyParticles[PlateBody];
			Detections.Add({ PlateParticles.GetP(0) != PlateParticles.GetX(0), NumSheetContacts });
			return true;
		});

	AdvanceTime(*Evolution, PropertyCollection, /*NumFrames =*/ 1, DefaultNumIterations, DefaultFPS);

	const int32 NumSheetParticles = SheetNumPerSide * SheetNumPerSide;
	REQUIRE(Detections.Num() >= 2);
	INFO("Step start detection: " << Detections[0].NumSheetContacts << " sheet contacts, redetection: " << Detections[1].NumSheetContacts << " of " << NumSheetParticles);
	CHECK(!Detections[0].bPlateSlid);
	CHECK(Detections[0].NumSheetContacts == NumSheetParticles);
	CHECK(Detections[1].bPlateSlid);
	CHECK(Detections[1].NumSheetContacts == NumSheetParticles);
}

// Test: Offset geometric contact point-triangle detection against a brute force closest triangle search
// Setup: Flat 30x30 grid and a tilted, curved 30x30 grid shifted by a fraction of the 1 cm spacing and 1.3 cm above it, so the distances span the
//        repulsion and search radii and rarely tie, search and repulsion radii of the ClothTest slide collision test deformable asset
// Verify: After the first detection, every particle's conservative bound and contact flag match the ones derived from testing all triangles of the other grid
TEST_CASE("DeformableOffsetGeometricContactMatchesBruteForce", "[ChaosDeformable][Evolution][OffsetGeometricContact]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const FScopedCVar OffsetContact(TEXT("p.Chaos.Deformable.UseOffsetGeometricContact"), TEXT("1"));
	const FScopedCVar EdgeEdge(TEXT("p.Chaos.Deformable.UseOffsetGeometricContactEdgeEdge"), TEXT("0"));
	REQUIRE(OffsetContact.IsValid());

	constexpr int32 NumPerSide = 30;
	const FSolverReal SearchRadius = (FSolverReal)5.;

	TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
	FCollectionPropertyMutableFacade PropertyCollection(Collection);
	TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);
	FTriangleMesh FlatTriMesh;
	const int32 FlatBody = InitGridClothSoftBody(FlatTriMesh, *Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset);
	FTriangleMesh CurvedTriMesh;
	const int32 CurvedBody = InitGridClothSoftBody(CurvedTriMesh, *Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset + FSolverVec3((FSolverReal)0.37, (FSolverReal)0.21, (FSolverReal)1.3));
	{
		FSolverParticlesRange Particles = Evolution->GetSoftBodyParticlesRange(CurvedBody);
		for (int32 ParticleIdx = 0; ParticleIdx < Particles.Size(); ++ParticleIdx)
		{
			const FSolverVec3& Position = Particles.GetX(ParticleIdx);
			const FSolverReal LocalX = Position.X - DefaultHeightOffset.X;
			const FSolverReal LocalY = Position.Y - DefaultHeightOffset.Y;
			Particles.SetX(ParticleIdx, Position + FSolverVec3((FSolverReal)0., (FSolverReal)0., (FSolverReal)0.12 * LocalX + (FSolverReal)0.4 * FMath::Sin((FSolverReal)0.3 * LocalY)));
		}
		ResetStartPose(Particles);
	}

	const TSharedPtr<FManagedArrayCollection> AssetCollisionCollection = MakeAssetCollisionCollection(SearchRadius, /*RepulsionRadius =*/ (FSolverReal)3.);
	const TSharedRef<FDeformableCrossAssetConstraints> CrossAssetConstraints = MakeShared<FDeformableCrossAssetConstraints>();
	FCrossAssetDynamicSpringConstraintCreator DynamicCreator;
	const TArray<const FTriangleMesh*> TriMeshes = { &FlatTriMesh, &CurvedTriMesh };
	SetupAssetCollisionDetection(*Evolution, AssetCollisionCollection, TriMeshes,
		{ Evolution->GetSoftBodyParticleNum(FlatBody), Evolution->GetSoftBodyParticleNum(CurvedBody) }, CrossAssetConstraints, DynamicCreator);

	FFirstDetectionCapture Capture;
	CaptureFirstDetection(*Evolution, Capture);

	AdvanceTime(*Evolution, PropertyCollection, /*NumFrames =*/ 1, /*NumIterations =*/ 1, DefaultFPS);
	REQUIRE(Capture.Positions.Num() == 2);

	const FBruteForceComparison Comparison = CompareWithBruteForce(Capture, TriMeshes, SearchRadius);
	INFO(Comparison.NumContacts << " contacts of " << 2 * NumPerSide * NumPerSide << " particles, first mismatch: body " << Comparison.FirstMismatchBody << " particle " << Comparison.FirstMismatchParticle);
	CHECK(Comparison.NumContacts > NumPerSide * NumPerSide);
	CHECK(Comparison.NumContacts < 2 * NumPerSide * NumPerSide);
	CHECK(Comparison.NumMismatches == 0);
}

// Test: Offset geometric contact point-triangle detection against a brute force closest triangle search, with triangles stored in several spatial hash LODs
// Setup: Flat mesh of 1 cm, 10 cm and 20 cm cells side by side (85 x 40 cm), so triangles longer than the 6 cm first query box land in coarser hash LODs,
//        under a tilted, curved grid of 2.6 cm cells 1.3 cm above it reaching past the mesh, search and repulsion radii of the ClothTest slide collision test deformable asset
// Verify: After the first detection, every particle's conservative bound and contact flag match the ones derived from testing all triangles of the other mesh
TEST_CASE("DeformableOffsetGeometricContactMixedTriangleSizesMatchesBruteForce", "[ChaosDeformable][Evolution][OffsetGeometricContact]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const FScopedCVar OffsetContact(TEXT("p.Chaos.Deformable.UseOffsetGeometricContact"), TEXT("1"));
	const FScopedCVar EdgeEdge(TEXT("p.Chaos.Deformable.UseOffsetGeometricContactEdgeEdge"), TEXT("0"));
	REQUIRE(OffsetContact.IsValid());

	const FSolverReal SearchRadius = (FSolverReal)5.;

	TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
	FCollectionPropertyMutableFacade PropertyCollection(Collection);
	TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);

	TArray<FSolverVec3> MixedPositions;
	TArray<TVec3<int32>> MixedElements;
	AppendGridTriangles(DefaultHeightOffset, /*Spacing =*/ (FSolverReal)1., /*NumX =*/ 25, /*NumY =*/ 40, MixedPositions, MixedElements);
	AppendGridTriangles(DefaultHeightOffset + FSolverVec3((FSolverReal)25., (FSolverReal)0., (FSolverReal)0.), /*Spacing =*/ (FSolverReal)10., /*NumX =*/ 2, /*NumY =*/ 4, MixedPositions, MixedElements);
	AppendGridTriangles(DefaultHeightOffset + FSolverVec3((FSolverReal)45., (FSolverReal)0., (FSolverReal)0.), /*Spacing =*/ (FSolverReal)20., /*NumX =*/ 2, /*NumY =*/ 2, MixedPositions, MixedElements);
	const int32 MixedBody = InitMeshSoftBody(*Evolution, DefaultGroupId, MixedPositions);
	FTriangleMesh MixedTriMesh;
	MixedTriMesh.Init(MoveTemp(MixedElements));

	// Covers the mixed mesh and reaches past the search radius beyond its far edges, so some particles have no contact
	constexpr int32 CurvedNumX = 36;
	constexpr int32 CurvedNumY = 18;
	TArray<FSolverVec3> CurvedPositions;
	TArray<TVec3<int32>> CurvedElements;
	AppendGridTriangles(DefaultHeightOffset + FSolverVec3((FSolverReal)0.37, (FSolverReal)0.21, (FSolverReal)1.3), /*Spacing =*/ (FSolverReal)2.6, CurvedNumX, CurvedNumY, CurvedPositions, CurvedElements);
	for (FSolverVec3& Position : CurvedPositions)
	{
		const FSolverReal LocalX = Position.X - DefaultHeightOffset.X;
		const FSolverReal LocalY = Position.Y - DefaultHeightOffset.Y;
		Position.Z += (FSolverReal)0.03 * LocalX + (FSolverReal)0.4 * FMath::Sin((FSolverReal)0.3 * LocalY);
	}
	const int32 CurvedBody = InitMeshSoftBody(*Evolution, DefaultGroupId, CurvedPositions);
	FTriangleMesh CurvedTriMesh;
	CurvedTriMesh.Init(MoveTemp(CurvedElements));

	const TSharedPtr<FManagedArrayCollection> AssetCollisionCollection = MakeAssetCollisionCollection(SearchRadius, /*RepulsionRadius =*/ (FSolverReal)3.);
	const TSharedRef<FDeformableCrossAssetConstraints> CrossAssetConstraints = MakeShared<FDeformableCrossAssetConstraints>();
	FCrossAssetDynamicSpringConstraintCreator DynamicCreator;
	const TArray<const FTriangleMesh*> TriMeshes = { &MixedTriMesh, &CurvedTriMesh };
	SetupAssetCollisionDetection(*Evolution, AssetCollisionCollection, TriMeshes,
		{ Evolution->GetSoftBodyParticleNum(MixedBody), Evolution->GetSoftBodyParticleNum(CurvedBody) }, CrossAssetConstraints, DynamicCreator);
	FFirstDetectionCapture Capture;
	CaptureFirstDetection(*Evolution, Capture);

	AdvanceTime(*Evolution, PropertyCollection, /*NumFrames =*/ 1, /*NumIterations =*/ 1, DefaultFPS);
	REQUIRE(Capture.Positions.Num() == 2);

	const int32 NumParticles = MixedPositions.Num() + CurvedPositions.Num();
	const FBruteForceComparison Comparison = CompareWithBruteForce(Capture, TriMeshes, SearchRadius);
	INFO(Comparison.NumContacts << " contacts of " << NumParticles << " particles, first mismatch: body " << Comparison.FirstMismatchBody << " particle " << Comparison.FirstMismatchParticle);
	CHECK(Comparison.NumContacts > NumParticles / 2);
	CHECK(Comparison.NumContacts < NumParticles);
	CHECK(Comparison.NumMismatches == 0);
}

// Test: A Gauss-Seidel repulsion constraint refilled with new contacts matches one built from those contacts
// Setup: 10x10 triangle grid and 10x10 particle grid 1.5 cm above it with positions moved off the rest pose, stiffness, repulsion radius and mass weighting
//        of the ClothTest slide collision test deformable asset; constraint A built from 80 contacts then refilled with 50 contacts on partly other particles
//        and triangles, constraint B built from the 50 contacts
// Verify: Bitwise equal constraint data, static constraint and incident element arrays, per constraint residuals and per particle Hessians of both bodies
TEST_CASE("DeformableGSRepulsionSetContactsMatchesConstruction", "[ChaosDeformable][CrossAsset][GaussSeidel][unit]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	constexpr int32 NumPerSide = 10;
	const FSolverReal Stiffness = (FSolverReal)10000.;
	const FSolverReal RepulsionRadius = (FSolverReal)3.;
	const FSolverReal Dt = (FSolverReal)1. / (FSolverReal)(DefaultFPS * 5);

	TSharedPtr<FManagedArrayCollection> Collection = CreateZeroDampingCollection();
	FCollectionPropertyMutableFacade PropertyCollection(Collection);
	TUniquePtr<FDeformableEvolution> Evolution = InitDeformableEvolution(PropertyCollection);
	FTriangleMesh TriangleTriMesh;
	const int32 TriangleBody = InitGridClothSoftBody(TriangleTriMesh, *Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset);
	FTriangleMesh ParticleTriMesh;
	const int32 ParticleBody = InitGridClothSoftBody(ParticleTriMesh, *Evolution, DefaultGroupId, NumPerSide, (FSolverReal)1., DefaultHeightOffset + FSolverVec3((FSolverReal)0.3, (FSolverReal)0.4, (FSolverReal)1.5));
	FSolverParticlesRange TriangleParticles = Evolution->GetSoftBodyParticlesRange(TriangleBody);
	FSolverParticlesRange Particles = Evolution->GetSoftBodyParticlesRange(ParticleBody);
	// The nodal weights read X and the residuals read P
	for (int32 ParticleIdx = 0; ParticleIdx < Particles.Size(); ++ParticleIdx)
	{
		Particles.PAndInvM(ParticleIdx).P = Particles.GetX(ParticleIdx) + FSolverVec3((FSolverReal)0.01 * (FSolverReal)(ParticleIdx % 7), (FSolverReal)0., (FSolverReal)-0.4);
		TriangleParticles.PAndInvM(ParticleIdx).P = TriangleParticles.GetX(ParticleIdx) + FSolverVec3((FSolverReal)0., (FSolverReal)0.02 * (FSolverReal)(ParticleIdx % 5), (FSolverReal)0.1);
	}

	// Each particle repelled by one of the two triangles of the grid cell below it, weighted like the asset collision contacts
	auto MakeContacts = [&TriangleTriMesh, &TriangleParticles, &Particles, Stiffness](int32 FirstParticle, int32 NumContacts, int32 CellTriangle)
	{
		const TArray<TVec3<int32>>& Elements = TriangleTriMesh.GetElements();
		TArray<FPointTriangleRepulsionContact> Contacts;
		for (int32 ParticleIdx = FirstParticle; ParticleIdx < FirstParticle + NumContacts; ++ParticleIdx)
		{
			const int32 CellX = FMath::Min(ParticleIdx % NumPerSide, NumPerSide - 2);
			const int32 CellY = FMath::Min(ParticleIdx / NumPerSide, NumPerSide - 2);
			const TVec3<int32>& Element = Elements[2 * (CellY * (NumPerSide - 1) + CellX) + CellTriangle];
			FSolverVec3 Bary;
			(void)FindClosestPointAndBaryOnTriangle(TriangleParticles.GetX(Element[0]), TriangleParticles.GetX(Element[1]), TriangleParticles.GetX(Element[2]), Particles.GetX(ParticleIdx), Bary);
			FSolverReal SpringStiffness = (FSolverReal)0.;
			for (int32 LocalIdx = 0; LocalIdx < 3; ++LocalIdx)
			{
				SpringStiffness += Bary[LocalIdx] * Stiffness * TriangleParticles.M(Element[LocalIdx]);
			}
			SpringStiffness += Stiffness * Particles.M(ParticleIdx);
			Contacts.Add({ Element, Bary, ParticleIdx, SpringStiffness });
		}
		return Contacts;
	};
	const TArray<FPointTriangleRepulsionContact> FirstContacts = MakeContacts(/*FirstParticle =*/ 0, /*NumContacts =*/ 80, /*CellTriangle =*/ 0);
	const TArray<FPointTriangleRepulsionContact> SecondContacts = MakeContacts(/*FirstParticle =*/ 45, /*NumContacts =*/ 50, /*CellTriangle =*/ 1);

	FGaussSeidelRepulsionSpringConstraints Refilled(TriangleParticles, Particles, FirstContacts, RepulsionRadius);
	Refilled.SetContacts(TriangleParticles, Particles, SecondContacts, RepulsionRadius);
	const FGaussSeidelRepulsionSpringConstraints Constructed(TriangleParticles, Particles, SecondContacts, RepulsionRadius);

	auto BitwiseEqual = [](const auto& A, const auto& B) { return FMemory::Memcmp(&A, &B, sizeof(A)) == 0; };
	auto BitwiseEqualArrays = [](const TArray<FSolverReal>& A, const TArray<FSolverReal>& B)
	{
		return A.Num() == B.Num() && (A.IsEmpty() || FMemory::Memcmp(A.GetData(), B.GetData(), A.Num() * sizeof(FSolverReal)) == 0);
	};

	const FGaussSeidelSpringConstraintData& RefilledData = Refilled.GetConstraintsData();
	const FGaussSeidelSpringConstraintData& ConstructedData = Constructed.GetConstraintsData();
	REQUIRE(RefilledData.Size() == SecondContacts.Num());
	REQUIRE(ConstructedData.Size() == SecondContacts.Num());
	CHECK(Refilled.GetInitialWCSize() == Constructed.GetInitialWCSize());
	int32 NumDataMismatches = 0;
	for (int32 ConstraintIdx = 0; ConstraintIdx < ConstructedData.Size(); ++ConstraintIdx)
	{
		const FGaussSeidelSpringConstraintSingleDataRef RefilledSingle = RefilledData.GetSingleConstraintDataRef(ConstraintIdx);
		const FGaussSeidelSpringConstraintSingleDataRef ConstructedSingle = ConstructedData.GetSingleConstraintDataRef(ConstraintIdx);
		const bool bEqual = RefilledSingle.SingleIndices == ConstructedSingle.SingleIndices
			&& RefilledSingle.SingleSecondIndices == ConstructedSingle.SingleSecondIndices
			&& BitwiseEqualArrays(RefilledSingle.SingleWeights, ConstructedSingle.SingleWeights)
			&& BitwiseEqualArrays(RefilledSingle.SingleSecondWeights, ConstructedSingle.SingleSecondWeights)
			&& BitwiseEqual(RefilledSingle.SingleStiffness, ConstructedSingle.SingleStiffness)
			&& RefilledSingle.bIsAnisotropic == ConstructedSingle.bIsAnisotropic
			&& BitwiseEqual(RefilledSingle.SingleNormal, ConstructedSingle.SingleNormal)
			&& RefilledSingle.bIsZeroRestLength == ConstructedSingle.bIsZeroRestLength
			&& BitwiseEqual(RefilledSingle.RestLength, ConstructedSingle.RestLength);
		NumDataMismatches += bEqual ? 0 : 1;
	}
	CHECK(NumDataMismatches == 0);

	const TArray<TArray<int32>>* RefilledIncident = nullptr;
	const TArray<TArray<int32>>* RefilledIncidentLocal = nullptr;
	const TArray<TArray<int32>>* ConstructedIncident = nullptr;
	const TArray<TArray<int32>>* ConstructedIncidentLocal = nullptr;
	CHECK(Refilled.GetSourceStaticConstraintArrays(RefilledIncident, RefilledIncidentLocal) == Constructed.GetSourceStaticConstraintArrays(ConstructedIncident, ConstructedIncidentLocal));
	CHECK(*RefilledIncident == *ConstructedIncident);
	CHECK(*RefilledIncidentLocal == *ConstructedIncidentLocal);
	CHECK(Refilled.GetTargetStaticConstraintArrays(RefilledIncident, RefilledIncidentLocal) == Constructed.GetTargetStaticConstraintArrays(ConstructedIncident, ConstructedIncidentLocal));
	CHECK(*RefilledIncident == *ConstructedIncident);
	CHECK(*RefilledIncidentLocal == *ConstructedIncidentLocal);

	int32 NumResidualMismatches = 0;
	for (int32 ConstraintIdx = 0; ConstraintIdx < ConstructedData.Size(); ++ConstraintIdx)
	{
		for (int32 LocalIdx = 0; LocalIdx < 3; ++LocalIdx)
		{
			TVec3<FSolverReal> RefilledResidual((FSolverReal)0.);
			TVec3<FSolverReal> ConstructedResidual((FSolverReal)0.);
			Refilled.AddSourceWCResidual(TriangleParticles, Particles, ConstraintIdx, LocalIdx, Dt, RefilledResidual);
			Constructed.AddSourceWCResidual(TriangleParticles, Particles, ConstraintIdx, LocalIdx, Dt, ConstructedResidual);
			NumResidualMismatches += BitwiseEqual(RefilledResidual, ConstructedResidual) ? 0 : 1;
		}
		TVec3<FSolverReal> RefilledResidual((FSolverReal)0.);
		TVec3<FSolverReal> ConstructedResidual((FSolverReal)0.);
		Refilled.AddTargetWCResidual(TriangleParticles, Particles, ConstraintIdx, /*LocalIndex =*/ 0, Dt, RefilledResidual);
		Constructed.AddTargetWCResidual(TriangleParticles, Particles, ConstraintIdx, /*LocalIndex =*/ 0, Dt, ConstructedResidual);
		NumResidualMismatches += BitwiseEqual(RefilledResidual, ConstructedResidual) ? 0 : 1;
	}
	CHECK(NumResidualMismatches == 0);

	// Includes the particles only the first contacts touched, whose Hessian contribution must be gone
	int32 NumHessianMismatches = 0;
	int32 NumNonZeroHessians = 0;
	for (int32 ParticleIdx = 0; ParticleIdx < NumPerSide * NumPerSide; ++ParticleIdx)
	{
		Chaos::PMatrix<FSolverReal, 3, 3> RefilledHessian((FSolverReal)0., (FSolverReal)0., (FSolverReal)0.);
		Chaos::PMatrix<FSolverReal, 3, 3> ConstructedHessian((FSolverReal)0., (FSolverReal)0., (FSolverReal)0.);
		Refilled.AddSourceWCHessian(ParticleIdx, Dt, RefilledHessian);
		Constructed.AddSourceWCHessian(ParticleIdx, Dt, ConstructedHessian);
		NumHessianMismatches += BitwiseEqual(RefilledHessian, ConstructedHessian) ? 0 : 1;
		NumNonZeroHessians += ConstructedHessian.GetAt(0, 0) != (FSolverReal)0. ? 1 : 0;

		RefilledHessian = Chaos::PMatrix<FSolverReal, 3, 3>((FSolverReal)0., (FSolverReal)0., (FSolverReal)0.);
		ConstructedHessian = Chaos::PMatrix<FSolverReal, 3, 3>((FSolverReal)0., (FSolverReal)0., (FSolverReal)0.);
		Refilled.AddTargetWCHessian(ParticleIdx, Dt, RefilledHessian);
		Constructed.AddTargetWCHessian(ParticleIdx, Dt, ConstructedHessian);
		NumHessianMismatches += BitwiseEqual(RefilledHessian, ConstructedHessian) ? 0 : 1;
		NumNonZeroHessians += ConstructedHessian.GetAt(0, 0) != (FSolverReal)0. ? 1 : 0;
	}
	INFO(NumNonZeroHessians << " particles with a Hessian contribution");
	CHECK(NumNonZeroHessians > 0);
	CHECK(NumHessianMismatches == 0);
}

// Test: FUnifiedDeformableSolver cloth frame cost
// Setup: Fake grid mesh cloth of 32x32 and 128x128 points, first row pinned, edge and bending springs, 10 iterations
// Verify: Timing only, one Simulate per measured call
TEST_CASE("DeformablePerfSolverClothStep", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const int32 NumPerSide = GENERATE(32, 128);
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);
	INFO("Grid = " << NumPerSide << "x" << NumPerSide);

	FDeformableSolverTestScene Scene({ MakeSolverPropertyCollection(PerfNumIterations) });
	Scene.AddCloth(MakePinnedGridLOD(NumPerSide), MakePinnedClothPropertyCollection());
	// Settle the first frame setup out of the timing
	Scene.Simulate(1);

	BENCHMARK_ADVANCED(PerfName("ClothStep", bUseISPC, NumPerSide))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Scene]()
			{
				Scene.Simulate(1);
			});
	};
}

// Test: FUnifiedDeformableSolver frame cost with asset collisions, Gauss-Seidel and XPBD
// Setup: Kinematic plate grid (22 or 71 per side, 1 cm spacing) and a free sheet grid 2 cm above it, either the plate's size or a third of it
//        over its center, asset collision and solver config values of the ClothTest slide collision test deformable asset
// Verify: Timing only, one Simulate per measured call
TEST_CASE("DeformablePerfAssetCollisionSolverStep", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	const int32 NumPerSide = GENERATE(22, 71);
	const bool bGaussSeidel = GENERATE(true, false);
	// A sheet a third of the plate's size over its center, like a garment covering part of a body
	const bool bPartialOverlap = GENERATE(false, true);
	const int32 SheetNumPerSide = bPartialOverlap ? NumPerSide / 3 : NumPerSide;
	const float SheetOffset = 0.5f + (float)((NumPerSide - SheetNumPerSide) / 2);
	const FPerfISPCScope ISPCScope(/*bUseISPC =*/ true);
	const FScopedCVar OffsetContact(TEXT("p.Chaos.Deformable.UseOffsetGeometricContact"), TEXT("1"));
	const FScopedCVar EdgeEdge(TEXT("p.Chaos.Deformable.UseOffsetGeometricContactEdgeEdge"), TEXT("0"));
	REQUIRE(OffsetContact.IsValid());

	const TSharedPtr<FManagedArrayCollection> SolverCollection = MakeSolverPropertyCollection(/*NumIterations =*/ 5, /*NumSubsteps =*/ 5);
	SetProperty(SolverCollection, FName("MaxNumIterations"), 10);
	SetProperty(SolverCollection, Chaos::Softs::FGaussSeidelMainConstraints::UseGaussSeidelConstraintsName, bGaussSeidel);
	SetProperty(SolverCollection, FName("AccelerateSolverUsingSOR"), true);
	SetProperty(SolverCollection, FName("OmegaSOR"), 1.6f);
	SetProperty(SolverCollection, FCrossAssetDynamicSpringConstraintCreator::UseAssetCollisionsName, true);
	SetProperty(SolverCollection, FCrossAssetDynamicSpringConstraintCreator::AssetCollisionStiffnessName, 10000.f);
	SetProperty(SolverCollection, FCrossAssetDynamicSpringConstraintCreator::AssetCollisionSearchRadiusName, 5.f);
	SetProperty(SolverCollection, FCrossAssetDynamicSpringConstraintCreator::AssetCollisionRepulsionRadiusName, 3.f);

	FDeformableSolverTestScene Scene({ SolverCollection });
	Scene.GetSolver().SetLODInvariantCollection(SolverCollection);
	const TSharedPtr<FManagedArrayCollection> PlateProperties = MakeClothPropertyCollection();
	SetWeightedProperty(PlateProperties, FPBDSphericalConstraint::MaxDistanceName, FVector2f(0.f));
	Scene.AddCloth(MakeGridLOD(NumPerSide, NumPerSide), PlateProperties);
	Scene.AddCloth(MakeGridLOD(SheetNumPerSide, SheetNumPerSide, 1.f, FVector3f(SheetOffset, SheetOffset, 2.f)), MakeClothPropertyCollection());
	TArray<FDeformableCrossAssetSource> NoSources;
	Scene.GetSolver().InitializeCrossAssetConstraints(SolverCollection, MoveTemp(NoSources));
	// Settle the first frame setup and the landing out of the timing
	Scene.Update(0.f);
	Scene.Simulate(10);

	const char* const Name = bGaussSeidel
		? (bPartialOverlap ? "AssetCollisionStep GS Partial" : "AssetCollisionStep GS")
		: (bPartialOverlap ? "AssetCollisionStep XPBD Partial" : "AssetCollisionStep XPBD");
	BENCHMARK_ADVANCED(PerfName(Name, /*bUseISPC =*/ true, NumPerSide * NumPerSide + SheetNumPerSide * SheetNumPerSide))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Scene]()
			{
				Scene.Simulate(1);
			});
	};
}

// Test: SetParticleMassFromTotalMass cost
// Setup: 100x100 grid particle range (10k particles, ~20k triangles) added to a solver
// Verify: Timing only, one full mass computation per measured call
TEST_CASE("DeformablePerfParticleMassFromTotalMass", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	constexpr int32 NumPerSide = 100;
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);

	FDeformableSolverTestScene Scene;
	FUnifiedDeformableSolver& Solver = Scene.GetSolver();
	const int32 RangeId = Solver.AddParticles(NumPerSide * NumPerSide, /*GroupId =*/ 0, EDeformableType::None);
	REQUIRE(RangeId != INDEX_NONE);

	TArrayView<FSolverVec3> Xs = Solver.GetParticleXsView(RangeId);
	TArray<TVec3<int32>> Elements;
	for (int32 Y = 0; Y < NumPerSide; ++Y)
	{
		for (int32 X = 0; X < NumPerSide; ++X)
		{
			const int32 Index = Y * NumPerSide + X;
			Xs[Index] = FSolverVec3((FSolverReal)X, (FSolverReal)Y, (FSolverReal)0.);
			if (X < NumPerSide - 1 && Y < NumPerSide - 1)
			{
				Elements.Emplace(Index, Index + 1, Index + NumPerSide + 1);
				Elements.Emplace(Index, Index + NumPerSide + 1, Index + NumPerSide);
			}
		}
	}
	FTriangleMesh Mesh;
	Mesh.Init(MoveTemp(Elements));

	BENCHMARK_ADVANCED(PerfName("SetParticleMassFromTotalMass", bUseISPC))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Solver, &Mesh, RangeId]()
			{
				Solver.SetParticleMassFromTotalMass(RangeId, 1.f, 0.f, Mesh, NoKinematicParticles);
			});
	};
}

// Test: Solver cost of a cloth LOD switch
// Setup: 32x32 fake grid cloth with two identical LODs and identity transition skin data
// Verify: Timing only, SwitchEveryFrame toggles the mesh LOD before each Simulate, SameLOD is the baseline
TEST_CASE("DeformablePerfLODSwitch", "[ChaosDeformable][Perf][!benchmark]")
{
	using namespace ChaosDeformableTests;
	using namespace ChaosDeformableTests::Perf;

	constexpr int32 NumPerSide = 32;
	const bool bUseISPC = GENERATE(true, false);
	const FPerfISPCScope ISPCScope(bUseISPC);

	auto MakeTwoLODs = []()
	{
		TArray<FFakeMeshLOD> LODs;
		for (int32 LODIndex = 0; LODIndex < 2; ++LODIndex)
		{
			FFakeMeshLOD& LOD = LODs.Add_GetRef(MakePinnedGridLOD(NumPerSide));
			LOD.TransitionUpSkinData = MakeIdentityTransitionSkinData(LOD.Positions.Num());
			LOD.TransitionDownSkinData = MakeIdentityTransitionSkinData(LOD.Positions.Num());
		}
		return LODs;
	};

	FDeformableSolverTestScene Scene({ MakeSolverPropertyCollection(PerfNumIterations) });
	const FDeformableSimulationCloth* const Cloth = Scene.AddCloth(MakeTwoLODs(), { MakePinnedClothPropertyCollection(), MakePinnedClothPropertyCollection() });
	REQUIRE(Cloth);
	FFakeSimulationMesh& Mesh = Scene.GetMesh(Cloth);
	Scene.Simulate(1);

	BENCHMARK_ADVANCED(PerfName("SameLOD", bUseISPC))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Scene]()
			{
				Scene.Simulate(1);
			});
	};

	int32 CurrentLODIndex = Mesh.GetLODIndex();
	BENCHMARK_ADVANCED(PerfName("SwitchEveryFrame", bUseISPC))(Catch::Benchmark::Chronometer Meter)
	{
		Meter.measure([&Scene, &Mesh, &CurrentLODIndex]()
			{
				CurrentLODIndex = 1 - CurrentLODIndex;
				Mesh.SetLODIndex(CurrentLODIndex);
				Scene.Simulate(1);
			});
	};
}
