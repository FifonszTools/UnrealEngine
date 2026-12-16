// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "BuoyancyFinComponent.h"

#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Containers/Array.h"
#include "Engine/EngineTypes.h"
#include "KismetProceduralMeshLibrary.h"
#include "Materials/MaterialInterface.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "PhysicsEngine/BodyInstance.h"
#include "Serialization/Archive.h"
#include "Templates/Casts.h"
#include "UObject/UnrealType.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(BuoyancyFinComponent)

namespace BuoyancyFinLocal
{
	// Outline: the tip is this much of the base, and the sides bulge out between base and tip
	constexpr float TipChordFraction = 0.16f;
	constexpr float SideBulge = 0.3f;
	// Section: maximum thickness as a fraction of the local chord
	constexpr float ThicknessRatio = 0.09f;
	// Mesh density: stations down the depth, points along each face of a section
	constexpr int32 NumStations = 14;
	constexpr int32 NumChordPoints = 16;

	// NACA four-digit half thickness for a unit chord at a unit thickness ratio
	float HalfThickness(float ChordFraction)
	{
		const float X = ChordFraction;
		return 5.f * (0.2969f * FMath::Sqrt(X) - 0.1260f * X - 0.3516f * X * X + 0.2843f * X * X * X - 0.1015f * X * X * X * X);
	}

	// How far back the rake has taken the outline at a fraction of the depth, as a fraction of where it takes the tip:
	// little near the base, so a raked fin leaves the board almost vertically and bends late into the tip, as the
	// templates do. Both edges move by it, so the chords and the area are those of the outline at any rake.
	constexpr float RakeCurveExponent = 1.45f;

	float RakeFraction(float DepthFraction)
	{
		return FMath::Pow(DepthFraction, RakeCurveExponent);
	}
}

UBuoyancyFinComponent::UBuoyancyFinComponent(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	// The fin is a picture of the model, not a collider: the force comes from the coupling and the fluid never sees it
	bUseComplexAsSimpleCollision = false;
	SetCollisionEnabled(ECollisionEnabled::NoCollision);
	SetGenerateOverlapEvents(false);
	SetCanEverAffectNavigation(false);
	CastShadow = true;
}

int32 UBuoyancyFinComponent::GetOutboardSign() const
{
	// The side of the board the fin is on: its place in the frame of the body it pushes, the nearest simulating
	// component up its attachment chain (the chain's end without one), through pivots and sockets. The walk is over the
	// relative transforms, so it holds before the components have a place in the world; it does not follow a component
	// set to an absolute location or rotation, and a simulating component welded into its parent's body still ends it.
	FTransform ToBoard = GetRelativeTransform();
	const USceneComponent* Child = this;
	for (const USceneComponent* Parent = GetAttachParent(); Parent != nullptr; Parent = Parent->GetAttachParent())
	{
		ToBoard *= Parent->GetSocketTransform(Child->GetAttachSocketName(), RTS_Component);
		const UPrimitiveComponent* Primitive = Cast<UPrimitiveComponent>(Parent);
		if (Parent->GetAttachParent() == nullptr || (Primitive != nullptr && Primitive->BodyInstance.bSimulatePhysics))
		{
			break;
		}
		ToBoard *= Parent->GetRelativeTransform();
		Child = Parent;
	}
	// within a centimeter of the centerline is a center fin, however it was snapped there
	return ToBoard.GetLocation().Y < -1.0 ? -1 : 1;
}

FQuat UBuoyancyFinComponent::GetFinRotation() const
{
	// cant about the base (the tip, at -Z, swings toward outboard Y), then toe about the vertical
	const FQuat CantRotation(FVector::XAxisVector, GetOutboardSign() * FMath::DegreesToRadians(Cant));
	const FQuat ToeRotation(FVector::ZAxisVector, FMath::DegreesToRadians(Toe));
	return ToeRotation * CantRotation;
}

FVector UBuoyancyFinComponent::GetForcePointLocal() const
{
	// About the quarter chord of the mid-depth section, from a straight rake line and a section a tenth of the base
	// ahead of it. The mesh's rake line curves and its section there is wider, so its own quarter chord lies a fifth of
	// the base further forward on the default fin.
	const float TanRake = FMath::Tan(FMath::DegreesToRadians(Rake));
	return GetFinRotation().RotateVector(FVector(0.1f * Base - 0.45f * Depth * TanRake, 0.f, -0.45f * Depth));
}

float UBuoyancyFinComponent::GetZeroLiftAngle() const
{
	// a flat face inboard lifts toward the curved outboard face at zero angle, so zero lift sits toward the flat face
	return Foil == EBuoyancyFinFoil::FlatFaceInboard ? -GetOutboardSign() * FMath::DegreesToRadians(ZeroLiftAngleDegrees) : 0.f;
}

float UBuoyancyFinComponent::GetArea() const
{
	return PlanformFill * Base * Depth;
}

float UBuoyancyFinComponent::GetAspectRatio() const
{
	const float CurrentArea = GetArea();
	return CurrentArea > UE_SMALL_NUMBER ? Depth * Depth / CurrentArea : 0.f;
}

float UBuoyancyFinComponent::GetLiftSlope() const
{
	// Helmbold's slope for a low aspect ratio wing, with the sweep of the rake, on the effective aspect ratio
	const float EffectiveAspectRatio = GetEffectiveAspectRatio();
	const float TanRake = FMath::Tan(FMath::DegreesToRadians(Rake));
	return 2.f * UE_PI * EffectiveAspectRatio / (2.f + FMath::Sqrt(EffectiveAspectRatio * EffectiveAspectRatio * (1.f + TanRake * TanRake) + 4.f));
}

float UBuoyancyFinComponent::GetPlateNormalForce() const
{
	// A rectangular plate square to the flow carries 1.1 + 0.02 (AR + 1 / AR), about 1.2 at a fin's proportions, on the
	// way to the 2 of a plate without ends
	const float EffectiveAspectRatio = GetEffectiveAspectRatio();
	return EffectiveAspectRatio > UE_SMALL_NUMBER ? FMath::Min(1.1f + 0.02f * (EffectiveAspectRatio + 1.f / EffectiveAspectRatio), 2.f) : 2.f;
}

void UBuoyancyFinComponent::UpdateDerivedValues()
{
	Area = GetArea();
	AspectRatio = GetAspectRatio();
	LiftSlope = GetLiftSlope();
}

float UBuoyancyFinComponent::GetEffectiveAspectRatio() const
{
	// The board is a wall at the fin's root, so the fin lifts like one half of a wing twice as deep
	return 2.f * GetAspectRatio();
}

UBuoyancyFinComponent::FMeshSource UBuoyancyFinComponent::GetMeshSource() const
{
	FMeshSource Source;
	Source.Base = Base;
	Source.Depth = Depth;
	Source.Rake = Rake;
	Source.Cant = Cant;
	Source.Toe = Toe;
	Source.Foil = Foil;
	Source.OutboardSign = GetOutboardSign();
	Source.Material = Material.Get();
	return Source;
}

float UBuoyancyFinComponent::GetInducedDragFactor() const
{
	const float EffectiveAspectRatio = GetEffectiveAspectRatio();
	return EffectiveAspectRatio > UE_SMALL_NUMBER ? 1.f / (UE_PI * EffectiveAspectRatio * OswaldEfficiency) : 0.f;
}

float UBuoyancyFinComponent::HalfChordAt(float DepthFraction) const
{
	using namespace BuoyancyFinLocal;
	const float Taper = FMath::Lerp(1.f, TipChordFraction, FMath::SmoothStep(0.f, 1.f, DepthFraction));
	const float Bulge = SideBulge * FMath::Sin(UE_PI * DepthFraction) * FMath::Sqrt(1.f - DepthFraction);
	return 0.5f * Base * (Taper + Bulge);
}

void UBuoyancyFinComponent::BuildMesh()
{
	using namespace BuoyancyFinLocal;

	const FQuat Rotation = GetFinRotation();
	const int32 Outboard = GetOutboardSign();
	const float TanRake = FMath::Tan(FMath::DegreesToRadians(Rake));
	const bool bFlatInboard = Foil == EBuoyancyFinFoil::FlatFaceInboard;
	const int32 RingSize = 2 * NumChordPoints;

	TArray<FVector> Vertices;
	TArray<FVector2D> UVs;
	TArray<int32> Triangles;
	Vertices.Reserve((NumStations + 2) * RingSize);
	UVs.Reserve((NumStations + 2) * RingSize);

	// A ring per station down the depth: the outboard face from leading to trailing edge, then the inboard face back.
	// The last ring is the tip squashed flat, which closes the end.
	for (int32 Station = 0; Station <= NumStations + 1; ++Station)
	{
		const bool bTipCap = Station == NumStations + 1;
		const float DepthFraction = FMath::Min(float(Station) / NumStations, 1.f);
		const float HalfChord = HalfChordAt(DepthFraction);
		const float LeadingX = HalfChord - RakeFraction(DepthFraction) * Depth * TanRake;
		const float Chord = 2.f * HalfChord;
		const float Z = -DepthFraction * Depth;
		for (int32 Point = 0; Point < RingSize; ++Point)
		{
			const bool bOutboardFace = Point < NumChordPoints;
			const int32 FaceIndex = bOutboardFace ? Point : RingSize - 1 - Point;
			const float ChordFraction = float(FaceIndex) / (NumChordPoints - 1);
			const float Thickness = bTipCap ? 0.f : HalfThickness(ChordFraction) * ThicknessRatio * Chord;
			float Y = 0.f;
			if (bOutboardFace)
			{
				Y = Outboard * (bFlatInboard ? 2.f * Thickness : Thickness);
			}
			else
			{
				Y = -Outboard * (bFlatInboard ? 0.f : Thickness);
			}
			Vertices.Add(Rotation.RotateVector(FVector(LeadingX - ChordFraction * Chord, Y, Z)));
			UVs.Add(FVector2D(ChordFraction, DepthFraction));
		}
	}
	for (int32 Station = 0; Station <= NumStations; ++Station)
	{
		const int32 Ring = Station * RingSize;
		const int32 Next = Ring + RingSize;
		for (int32 Point = 0; Point < RingSize; ++Point)
		{
			const int32 PointNext = (Point + 1) % RingSize;
			Triangles.Append({ Ring + Point, Next + Point, Ring + PointNext });
			Triangles.Append({ Ring + PointNext, Next + Point, Next + PointNext });
		}
	}

	// Front faces are clockwise from outside, which in the engine's left-handed frame is (C - A) x (B - A) pointing out,
	// the normal CalculateTangentsForMesh gives a triangle. Check the first outboard quad and flip everything if the
	// winding came out the other way.
	{
		const FVector& A = Vertices[Triangles[0]];
		const FVector& B = Vertices[Triangles[1]];
		const FVector& C = Vertices[Triangles[2]];
		const FVector FacingNormal = FVector::CrossProduct(C - A, B - A);
		const FVector Outward = Rotation.RotateVector(FVector(0.f, float(Outboard), 0.f));
		if (FVector::DotProduct(FacingNormal, Outward) < 0.0)
		{
			for (int32 Index = 0; Index < Triangles.Num(); Index += 3)
			{
				Swap(Triangles[Index + 1], Triangles[Index + 2]);
			}
		}
	}

	TArray<FVector> Normals;
	TArray<FProcMeshTangent> Tangents;
	UKismetProceduralMeshLibrary::CalculateTangentsForMesh(Vertices, Triangles, UVs, Normals, Tangents);
	CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UVs, TArray<FLinearColor>(), Tangents, false);
	// an unset Material clears the override, so the section goes back to the default surface
	SetMaterial(0, Material);
	BuiltMeshSource = GetMeshSource();
}

void UBuoyancyFinComponent::RebuildFin()
{
	UpdateDerivedValues();
	BuildMesh();
}

void UBuoyancyFinComponent::OnRegister()
{
	Super::OnRegister();
	UpdateDerivedValues();
	// A component registers again whenever it is moved or its actor is reconstructed: the mesh is built again only
	// when what it is built from changed
	if (!(BuiltMeshSource == GetMeshSource()))
	{
		BuildMesh();
	}
}

void UBuoyancyFinComponent::Serialize(FArchive& Ar)
{
	// The mesh is built from the settings when the component registers, so a saved level does not carry it: the
	// section goes out empty and is put back
	FProcMeshSection* Section = Ar.IsSaving() && Ar.IsPersistent() ? GetProcMeshSection(0) : nullptr;
	FProcMeshSection BuiltSection;
	if (Section != nullptr)
	{
		Swap(BuiltSection, *Section);
	}
	Super::Serialize(Ar);
	if (Section != nullptr)
	{
		Swap(BuiltSection, *Section);
	}
}

#if WITH_EDITOR
void UBuoyancyFinComponent::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);
	RebuildFin();
}
#endif
