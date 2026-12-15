// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "FlipSurfPoolActor.h"

#include "Containers/UnrealString.h"
#include "Engine/World.h"
#include "Logging/LogMacros.h"
#include "Math/NumericLimits.h"
#include "Math/Rotator.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "NiagaraComponent.h"
#include "NiagaraSystem.h"
#include "NiagaraTypes.h"
#include "NiagaraUserRedirectionParameterStore.h"
#include "Templates/TypeHash.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#include "CoreGlobals.h"
#include "Editor.h"
#include "Internationalization/Internationalization.h"
#include "Landscape.h"
#include "LandscapeDataAccess.h"
#include "LandscapeEdit.h"
#include "LandscapeEditLayer.h"
#include "LandscapeInfo.h"
#include "Math/Box2D.h"
#include "ScopedTransaction.h"
#include "TimerManager.h"
#endif // WITH_EDITOR

#include UE_INLINE_GENERATED_CPP_BY_NAME(FlipSurfPoolActor)

DEFINE_LOG_CATEGORY_STATIC(LogFlipSurfPool, Log, All);

namespace FlipSurfPoolLocal
{
	// User parameters of a system with a pusher
	static const FName NAME_PusherSize("User.Pusher Size");
	static const FName NAME_PusherStart("User.Pusher Start");
	static const FName NAME_PusherVelocity("User.Pusher Velocity");
	static const FName NAME_PusherDrag("User.Pusher Drag");

	// User parameter of a belt system: the speed its two end walls move the water with
	static const FName NAME_BeltSpeed("User.Belt Speed");

	// Where the pusher starts, in the wave machine map's proportions: its center this share of its radius outside the
	// wall and this share of its radius under the water, and, where the reef is on one side, this share of the pool's
	// width off the centerline toward it
	constexpr double PusherStartOutside = 0.6;
	constexpr double PusherCenterUnderWater = 0.092;
	constexpr double PusherOffCenter = 0.075;

	constexpr int32 ReefEdgeSamples = 48;

	// How far under the top of the fluid's solid border a standing wave's flat bed lies, in cells
	constexpr double StreamBedUnderBorder = 0.1;

	// Two segments of the reef edge are as near as each other within this, cm
	constexpr double EdgeCornerTolerance = 1.e-6;

#if WITH_EDITOR
	// The landscape rebuilds its collision, which is what the fluid reads, on its own tick after an edit
	constexpr float RestartDelaySeconds = 0.5f;

	// Around the box the written bottom eases from the rim into the heights the landscape already has, so a sculpted
	// landscape keeps everything past that margin. Its width is derived, not a setting: this many landscape samples,
	// so a coarse landscape still resolves the blend, and never less than this many cm, so a fine one gets a bank and
	// not a step
	constexpr double BlendMarginSamples = 4.0;
	constexpr double MinBlendMargin = 100.0;
#endif // WITH_EDITOR

	// SetVariable* adds a parameter the system doesn't expose as a dead override and the system keeps its default, so
	// check first and collect the misses. The type has to match: SetVariableVec3 would also set a position of that
	// name, and a position is a place in the world, which the pusher's start, given in the pool's frame, is not.
	bool HasUserParameter(const FNiagaraUserRedirectionParameterStore& ExposedParameters, const FNiagaraTypeDefinition& Type, const FName& Name, TArray<FName, TInlineAllocator<4>>& OutMissing)
	{
		if (ExposedParameters.IndexOf(FNiagaraVariableBase(Type, Name)) == INDEX_NONE)
		{
			OutMissing.Add(Name);
			return false;
		}
		return true;
	}
}

AFlipSurfPool::AFlipSurfPool(const FObjectInitializer& ObjectInitializer)
	: Super(ObjectInitializer)
{
	if (UFlipFluidComponent* Fluid = GetFlipFluidComponent())
	{
		Fluid->WorldGridExtents = FVector(PoolLength, PoolWidth, DomainHeight);
		Fluid->SetWorldGridExtentsOwnedByActor(true);
		Fluid->NumCellsMaxAxis = 320;
		Fluid->WaterHeight = 146.f;
		Fluid->ParticlesPerCell = 4;
		Fluid->PressureIterations = 60;
		Fluid->BodyPasses = 4;
		// The landscape is the floor
		Fluid->bPoolFloor = false;
		Fluid->bPoolWallsVisible = false;
	}
}

void AFlipSurfPool::OnConstruction(const FTransform& Transform)
{
	Super::OnConstruction(Transform);
	UpdatePool();
#if WITH_EDITOR
	WriteBottom(false);
#endif // WITH_EDITOR
}

void AFlipSurfPool::BeginPlay()
{
	Super::BeginPlay();
	UpdatePool();
}

void AFlipSurfPool::RebuildBottom()
{
#if WITH_EDITOR
	WriteBottom(true);
#endif // WITH_EDITOR
}

float AFlipSurfPool::GetBottomHeight(FVector2D LocalPosition) const
{
	TArray<FVector2D> Edge;
	BuildReefEdge(Edge);
	return float(EvaluateBottom(Edge, LocalPosition.X + 0.5 * PoolLength, GetAcrossSign() * LocalPosition.Y + 0.5 * PoolWidth));
}

double AFlipSurfPool::GetBasinHeight() const
{
	const UFlipFluidComponent* Fluid = GetFlipFluidComponent();
	if (Fluid == nullptr)
	{
		return 0.0;
	}
	if (PoolType == EFlipSurfPoolType::StandingWave)
	{
		// The fluid brakes a stream in every cell a solid cuts: half a cell up, the whole flat bed is such cells and
		// the stream stands still on it within a few frames. So a standing wave's flat bed is the fluid's own border,
		// which the stream slips along, and the landscape lies just under it; only the bump rises through
		return Fluid->GetPoolBorder() - FlipSurfPoolLocal::StreamBedUnderBorder * Fluid->GetCellSize();
	}
	return Fluid->GetPoolBorder() + 0.5 * Fluid->GetCellSize();
}

double AFlipSurfPool::GetAcrossSign() const
{
	return Break == EFlipSurfPoolBreak::Right ? -1.0 : 1.0;
}

double AFlipSurfPool::GetReefStart() const
{
	switch (Break)
	{
	case EFlipSurfPoolBreak::AFrame:
		return AFrameReefStart;
	case EFlipSurfPoolBreak::Closeout:
		return CloseoutReefStart;
	default:
		return ReefStart;
	}
}

void AFlipSurfPool::UpdatePool()
{
	using namespace FlipSurfPoolLocal;

	UFlipFluidComponent* Fluid = GetFlipFluidComponent();
	if (Fluid == nullptr)
	{
		return;
	}

	const FVector Extents(PoolLength, PoolWidth, DomainHeight);
	bool bRestart = !Fluid->WorldGridExtents.Equals(Extents, 0.01);
	Fluid->WorldGridExtents = Extents;
	WaterDepth = float(Fluid->WaterHeight - GetBasinHeight());

	if (UNiagaraComponent* Niagara = GetNiagaraComponent())
	{
		// A static pool has no wave: its pusher has no size and stays where it starts, outside the wall
		const bool bWave = PoolType == EFlipSurfPoolType::Surf;
		const float Radius = bWave ? PusherRadius : 0.f;
		const float Speed = bWave ? WaveSpeed : 0.f;
		const float Drag = Speed / FMath::Max(WaveTravel, 1.f);
		// An A-frame's and a closeout's reefs are the same on both sides of the centerline
		const bool bReefOnOneSide = Break == EFlipSurfPoolBreak::Left || Break == EFlipSurfPoolBreak::Right;
		// In the pool's frame, which is the system's, so it is set only where the system exposes Pusher Start as a
		// vector: a position parameter would take it for a place in the world
		const FVector Start(
			-0.5 * PoolLength - PusherStartOutside * PusherRadius,
			bReefOnOneSide ? GetAcrossSign() * PusherOffCenter * PoolWidth : 0.0,
			Fluid->WaterHeight - PusherCenterUnderWater * PusherRadius);

		// The pusher reads these when it spawns, so a change only shows in a new wave
		uint32 Signature = HashCombine(GetTypeHash(Start), GetTypeHash(Radius));
		Signature = HashCombine(Signature, HashCombine(GetTypeHash(Speed), GetTypeHash(Drag)));
		// A standing wave's water starts with the stream's speed, so a new speed is a new start as well
		const bool bStream = PoolType == EFlipSurfPoolType::StandingWave;
		if (bStream)
		{
			Signature = HashCombine(Signature, GetTypeHash(StreamSpeed));
		}
		bRestart |= Signature != PusherSignature;
		PusherSignature = Signature;

			// The push below puts the Fluid System on the component when it runs another, so that is the one to ask. The
			// values set here carry over to it where both systems expose a parameter with one type.
		const UNiagaraSystem* System = Fluid->FluidSystem != nullptr ? Fluid->FluidSystem.Get() : Niagara->GetAsset();
		if (System != nullptr)
		{
			const FNiagaraUserRedirectionParameterStore& Exposed = System->GetExposedParameters();
			TArray<FName, TInlineAllocator<4>> MissingParameters;
			if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetFloatDef(), NAME_PusherSize, MissingParameters))
			{
				Niagara->SetVariableFloat(NAME_PusherSize, 2.f * Radius);
			}
			if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetVec3Def(), NAME_PusherStart, MissingParameters))
			{
				Niagara->SetVariableVec3(NAME_PusherStart, Start);
			}
			if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetVec3Def(), NAME_PusherVelocity, MissingParameters))
			{
				Niagara->SetVariableVec3(NAME_PusherVelocity, FVector(Speed, 0.0, 0.0));
			}
			if (HasUserParameter(Exposed, FNiagaraTypeDefinition::GetFloatDef(), NAME_PusherDrag, MissingParameters))
			{
				Niagara->SetVariableFloat(NAME_PusherDrag, Drag);
			}

			// Only a standing wave touches the belt: a treadmill run as a static pool keeps the speed it was given
			TArray<FName, TInlineAllocator<4>> MissingStreamParameters;
			if (bStream && HasUserParameter(Exposed, FNiagaraTypeDefinition::GetFloatDef(), NAME_BeltSpeed, MissingStreamParameters))
			{
				Niagara->SetVariableFloat(NAME_BeltSpeed, StreamSpeed);
			}

			// A static pool asks nothing of the pusher and a standing wave asks only for the belt, so a system without
			// the others is no fault there
			if (bStream)
			{
				MissingParameters = MoveTemp(MissingStreamParameters);
			}
			if ((bWave || bStream) && !MissingParameters.IsEmpty() && WarnedSystem != System)
			{
				WarnedSystem = System;
				const FString Missing = FString::JoinBy(MissingParameters, TEXT(", "), [](const FName& Name) { return Name.ToString(); });
				UE_LOGF(LogFlipSurfPool, Warning, "%ls: %ls does not expose %ls (Pusher Start and Pusher Velocity as vectors, the others as floats), so those wave settings have no effect", *GetPathName(), *System->GetPathName(), *Missing);
			}
		}
	}

	Fluid->PushSettings(bRestart);
}

void AFlipSurfPool::BuildReefEdge(TArray<FVector2D>& OutEdge) const
{
	using namespace FlipSurfPoolLocal;

	OutEdge.Reset();
	if (PoolType != EFlipSurfPoolType::Surf)
	{
		return;
	}
	const double Start = GetReefStart();
	if (Break == EFlipSurfPoolBreak::Closeout)
	{
		// Square to the wave, from well past one wall to well past the other
		OutEdge.Emplace(Start, 2.0 * PoolWidth);
		OutEdge.Emplace(Start, -double(PoolWidth));
		return;
	}

	// The edge leaves the reef-side wall, or the centerline for an A-frame, and sweeps across to the channel
	const bool bPeak = Break == EFlipSurfPoolBreak::AFrame;
	const double StartAcross = bPeak ? 0.5 * PoolWidth : double(PoolWidth);
	const double Span = FMath::Max(StartAcross - ChannelWidth, 1.0);
	const double StartSlope = FMath::Tan(FMath::DegreesToRadians(double(PeelAngle)));
	const double EndSlope = FMath::Tan(FMath::DegreesToRadians(double(PeelAngleEnd)));

	OutEdge.Reserve(ReefEdgeSamples + 2);
	for (int32 SampleIndex = 0; SampleIndex <= ReefEdgeSamples; ++SampleIndex)
	{
		const double Across = double(SampleIndex) / ReefEdgeSamples;
		// The edge's slope against the crest goes from the first angle's to the last as the cube of the way across, so
		// the edge holds the first angle for most of its length and turns along the channel late, as the map's does
		const double Along = StartSlope * Across + 0.25 * (EndSlope - StartSlope) * FMath::Pow(Across, 4.0);
		OutEdge.Emplace(Start + Span * Along, StartAcross - Span * Across);
	}

	// On along the channel, to well past the far wall
	const FVector2D End = OutEdge.Last();
	OutEdge.Emplace(FMath::Max(End.X, double(PoolLength)) + PoolLength, End.Y);

	if (bPeak)
	{
		// The other side of the peak: the same edge mirrored in the centerline and run the other way, from past the far
		// wall in to the peak, so the deep water stays on the right
		TArray<FVector2D> Mirrored;
		Mirrored.Reserve(2 * OutEdge.Num() - 1);
		for (int32 PointIndex = OutEdge.Num() - 1; PointIndex > 0; --PointIndex)
		{
			Mirrored.Emplace(OutEdge[PointIndex].X, PoolWidth - OutEdge[PointIndex].Y);
		}
		Mirrored.Append(OutEdge);
		OutEdge = MoveTemp(Mirrored);
	}
}

double AFlipSurfPool::EvaluateBump(double X) const
{
	// Half a cosine up to the crest and half a cosine back down
	const double Run = X < BumpCrest ? BumpFaceLength : BumpBackLength;
	const double FromCrest = FMath::Clamp(FMath::Abs(X - BumpCrest) / FMath::Max(Run, 1.0), 0.0, 1.0);
	return 0.5 * BumpHeight * (1.0 + FMath::Cos(UE_DOUBLE_PI * FromCrest));
}

double AFlipSurfPool::EvaluateBottom(const TArray<FVector2D>& Edge, double X, double Y) const
{
	using namespace FlipSurfPoolLocal;

	const UFlipFluidComponent* Fluid = GetFlipFluidComponent();
	const double WaterLine = Fluid != nullptr ? Fluid->WaterHeight : 0.0;
	if (X < 0.0 || X > PoolLength || Y < 0.0 || Y > PoolWidth)
	{
		// Land around the box
		return WaterLine + LandHeight;
	}

	const double BasinTop = GetBasinHeight();
	if (PoolType == EFlipSurfPoolType::StandingWave)
	{
		// A flat bed with the bump across it from wall to wall
		return BasinTop + EvaluateBump(X);
	}
	if (PoolType != EFlipSurfPoolType::Surf)
	{
		// A tank: flat from wall to wall
		return BasinTop;
	}

	// Distance to the reef edge and to the line of its nearest segment, the line's positive on the edge's right
	double Nearest = TNumericLimits<double>::Max();
	double NearestLine = 0.0;
	const FVector2D Point(X, Y);
	for (int32 PointIndex = 0; PointIndex + 1 < Edge.Num(); ++PointIndex)
	{
		const FVector2D Step = Edge[PointIndex + 1] - Edge[PointIndex];
		const FVector2D Offset = Point - Edge[PointIndex];
		const double StepSquared = FMath::Max(Step.SizeSquared(), UE_DOUBLE_SMALL_NUMBER);
		const double Along = FMath::Clamp(FVector2D::DotProduct(Offset, Step) / StepSquared, 0.0, 1.0);
		const double Distance = (Offset - Step * Along).Size();
		const double Line = FVector2D::CrossProduct(Offset, Step) / FMath::Sqrt(StepSquared);
		// Where a corner of the edge is the nearest point of both its segments, the one whose line is farther from the
		// point has the side right: a sharp A-frame peak would otherwise throw a wedge of reef out in front of itself
		const bool bNearer = Distance < Nearest - EdgeCornerTolerance;
		const bool bSameCorner = Distance <= Nearest + EdgeCornerTolerance && FMath::Abs(Line) > FMath::Abs(NearestLine);
		if (bNearer || bSameCorner)
		{
			Nearest = FMath::Min(Nearest, Distance);
			NearestLine = Line;
		}
	}
	// The deep water is on the edge's right
	const double ToDeepWater = NearestLine >= 0.0 ? Nearest : -Nearest;

	// The plateau, and its face down into the basin
	const double ReefTop = FMath::Max(WaterLine - ReefDepth, BasinTop);
	double Height = FMath::Clamp(ReefTop - ToDeepWater * FMath::Tan(FMath::DegreesToRadians(double(ReefFaceSlope))), BasinTop, ReefTop);
	if (BeachLength > 0.f)
	{
		const double Rise = WaterLine + LandHeight - BasinTop;
		Height = FMath::Max(Height, BasinTop + (X - (PoolLength - BeachLength)) / BeachLength * Rise);
	}
	return Height;
}

#if WITH_EDITOR

uint32 AFlipSurfPool::ComputeBottomSignature(const ALandscape* InLandscape) const
{
	const UFlipFluidComponent* Fluid = GetFlipFluidComponent();
	const float WaterLine = Fluid != nullptr ? Fluid->WaterHeight : 0.f;

	// The shape of the bottom: the break, the bump, or none
	const bool bBump = PoolType == EFlipSurfPoolType::StandingWave;
	const uint8 Shape = PoolType == EFlipSurfPoolType::Surf ? uint8(Break) : uint8(bBump ? MAX_uint8 - 1 : MAX_uint8);
	uint32 Hash = GetTypeHash(Shape);
	if (bBump)
	{
		for (const float Value : { BumpHeight, BumpCrest, BumpFaceLength, BumpBackLength })
		{
			Hash = HashCombine(Hash, GetTypeHash(Value));
		}
	}
	for (const float Value : { PoolLength, PoolWidth, ReefDepth, float(GetReefStart()), PeelAngle, PeelAngleEnd, ChannelWidth, ReefFaceSlope, BeachLength, LandHeight, WaterLine, float(GetBasinHeight()) })
	{
		Hash = HashCombine(Hash, GetTypeHash(Value));
	}
	for (const AActor* Actor : { static_cast<const AActor*>(this), static_cast<const AActor*>(InLandscape) })
	{
		const FTransform Placement = Actor->GetActorTransform();
		Hash = HashCombine(Hash, GetTypeHash(Placement.GetLocation()));
		Hash = HashCombine(Hash, GetTypeHash(Placement.Rotator().Euler()));
		Hash = HashCombine(Hash, GetTypeHash(Placement.GetScale3D()));
	}
	// Zero stands for a bottom never written
	return Hash != 0 ? Hash : 1;
}

void AFlipSurfPool::WriteBottom(bool bForce)
{
	const UWorld* World = GetWorld();
	if (!bBuildBottom || World == nullptr || World->WorldType != EWorldType::Editor || IsTemplate() || bIsEditorPreviewActor || GEditor == nullptr)
	{
		return;
	}
	// An undo or redo reruns the construction, and puts the landscape back by itself where a write is part of it: a
	// write queued from here would be a new transaction, and that drops the redo history
	if (GIsTransacting)
	{
		return;
	}

	// Only a landscape picked for the pool is written. One found in the level could be anyone's, sculpted or not
	if (Landscape == nullptr)
	{
		if (bForce || !bWarnedNoLandscape)
		{
			bWarnedNoLandscape = true;
			UE_LOGF(LogFlipSurfPool, Warning, "%ls: Build Bottom is on and Landscape is not set, so no bottom is written. Set Landscape to the landscape under the pool, or turn Build Bottom off.", *GetPathName());
		}
		return;
	}
	// Another landscape picked in the place of the one written is written as well, also across a reload and after the
	// written one was deleted. A pool saved without the written landscape's id takes the one it has for it.
	const FGuid LandscapeGuid = Landscape->GetLandscapeGuid();
	if (!WrittenLandscapeGuid.IsValid() && BottomSignature != 0)
	{
		WrittenLandscapeGuid = LandscapeGuid;
	}
	const bool bLandscapeChanged = WrittenLandscapeGuid != LandscapeGuid;
	if (bBottomWritePending || (!bForce && !bLandscapeChanged && ComputeBottomSignature(Landscape) == BottomSignature))
	{
		return;
	}

	// On the next editor tick, not from inside the construction: one write a frame however often the construction
	// reruns, and the landscape is not edited while this actor is being rebuilt
	bBottomWritePending = true;
	GEditor->GetTimerManager()->SetTimerForNextTick(FTimerDelegate::CreateUObject(this, &AFlipSurfPool::WritePendingBottom));
}

void AFlipSurfPool::WritePendingBottom()
{
	using namespace FlipSurfPoolLocal;

	bBottomWritePending = false;

	// Build Bottom can have been turned off between the construction that queued this write and this tick
	if (!bBuildBottom)
	{
		return;
	}

	// The first edit layer: layers above it still add to the heights the fluid reads
	ALandscape* WriteTarget = Landscape;
	ULandscapeInfo* LandscapeInfo = WriteTarget != nullptr ? WriteTarget->GetLandscapeInfo() : nullptr;
	const ULandscapeEditLayerBase* EditLayer = WriteTarget != nullptr ? WriteTarget->GetEditLayer(0) : nullptr;
	int32 MinX = 0;
	int32 MinY = 0;
	int32 MaxX = 0;
	int32 MaxY = 0;
	if (LandscapeInfo == nullptr || EditLayer == nullptr || !LandscapeInfo->GetLandscapeExtent(MinX, MinY, MaxX, MaxY))
	{
		UE_LOGF(LogFlipSurfPool, Warning, "%ls: the landscape has no extent or edit layer to write the bottom into", *GetPathName());
		return;
	}
	if (EditLayer->IsLocked())
	{
		UE_LOGF(LogFlipSurfPool, Warning, "%ls: the first edit layer of %ls is locked, so no bottom is written", *GetPathName(), *WriteTarget->GetPathName());
		return;
	}

	TArray<FVector2D> Edge;
	BuildReefEdge(Edge);
	const double AcrossSign = GetAcrossSign();
	const FTransform PoolToWorld = GetActorTransform();
	const FTransform LandscapeToWorld = WriteTarget->LandscapeActorToWorld();
	const double LandscapeBase = LandscapeToWorld.GetLocation().Z;
	const double LandscapeScale = FMath::Max(FMath::Abs(LandscapeToWorld.GetScale3D().Z), UE_DOUBLE_SMALL_NUMBER);

	const FVector SampleSpacing = LandscapeToWorld.GetScale3D().GetAbs();
	const double Margin = FMath::Max(BlendMarginSamples * FMath::Max(SampleSpacing.X, SampleSpacing.Y), MinBlendMargin);
	// The margin blends toward the landscape's height one cell's diagonal past its far side: the nearest place where
	// all four samples around a point are ones the pool never writes. Blending toward the height a margin sample has
	// itself would mix in the last write's blend, and the margin would flatten a little more with every write
	const double AnchorReach = Margin + PoolToWorld.InverseTransformVector(LandscapeToWorld.TransformVector(FVector(1.0, 1.0, 0.0))).Size2D();

	// Bounds, in landscape samples, of the box grown by a reach on every side
	const auto GetSampleBounds = [this, &PoolToWorld, &LandscapeToWorld](double Reach)
	{
		FBox2D Bounds(ForceInit);
		for (const double SignX : { -1.0, 1.0 })
		{
			for (const double SignY : { -1.0, 1.0 })
			{
				const FVector Corner(SignX * (0.5 * PoolLength + Reach), SignY * (0.5 * PoolWidth + Reach), 0.0);
				Bounds += FVector2D(LandscapeToWorld.InverseTransformPosition(PoolToWorld.TransformPosition(Corner)));
			}
		}
		return Bounds;
	};

	// Written: the samples of the box and its margin, and none past them
	const FBox2D WriteBounds = GetSampleBounds(Margin);
	const int32 FirstX = FMath::CeilToInt32(FMath::Clamp(WriteBounds.Min.X, double(MinX), double(MaxX) + 1.0));
	const int32 FirstY = FMath::CeilToInt32(FMath::Clamp(WriteBounds.Min.Y, double(MinY), double(MaxY) + 1.0));
	const int32 LastX = FMath::FloorToInt32(FMath::Clamp(WriteBounds.Max.X, double(MinX) - 1.0, double(MaxX)));
	const int32 LastY = FMath::FloorToInt32(FMath::Clamp(WriteBounds.Max.Y, double(MinY) - 1.0, double(MaxY)));
	if (FirstX > LastX || FirstY > LastY)
	{
		UE_LOGF(LogFlipSurfPool, Warning, "%ls: %ls does not lie under the pool, so no bottom is written", *GetPathName(), *WriteTarget->GetPathName());
		return;
	}
	const int32 SizeX = LastX - FirstX + 1;
	const int32 SizeY = LastY - FirstY + 1;

	// Read: those and the samples around the points the margin blends toward
	const FBox2D ReadBounds = GetSampleBounds(AnchorReach);
	const int32 ReadFirstX = FMath::FloorToInt32(FMath::Clamp(ReadBounds.Min.X, double(MinX), double(MaxX)));
	const int32 ReadFirstY = FMath::FloorToInt32(FMath::Clamp(ReadBounds.Min.Y, double(MinY), double(MaxY)));
	const int32 ReadLastX = FMath::CeilToInt32(FMath::Clamp(ReadBounds.Max.X, double(MinX), double(MaxX)));
	const int32 ReadLastY = FMath::CeilToInt32(FMath::Clamp(ReadBounds.Max.Y, double(MinY), double(MaxY)));
	const int32 ReadSizeX = ReadLastX - ReadFirstX + 1;
	const int32 ReadSizeY = ReadLastY - ReadFirstY + 1;

	// Where the landscape has components missing, their samples are not read (and not written either): its own zero
	// height stands in for them
	TArray<uint16> Existing;
	Existing.Init(LandscapeDataAccess::GetTexHeight(0.f), ReadSizeX * ReadSizeY);
	TArray<uint16> Heights;
	Heights.SetNumUninitialized(SizeX * SizeY);

	{
		// Open before the heights are read: the accessor saves each heightmap for undo the first time it touches it,
		// and the read is that first time
		FScopedTransaction Transaction(NSLOCTEXT("FlipSurfPool", "WriteBottom", "Write Surf Pool Bottom"));

		FHeightmapAccessor<false> HeightmapAccessor(LandscapeInfo);
		HeightmapAccessor.SetEditLayer(EditLayer->GetGuid());
		HeightmapAccessor.GetDataFast(ReadFirstX, ReadFirstY, ReadLastX, ReadLastY, Existing.GetData());

		// The landscape's own height, in its local units, at a point given in samples; the nearest it has past its edge.
		// That nearest sample can be one this write changes: a pool nearer to the landscape's edge than its margin
		// flattens the rim on that side a little more with every write, down to the rim's own height
		const auto GetExistingHeight = [&Existing, ReadFirstX, ReadFirstY, ReadSizeX, ReadSizeY](const FVector2D& Sample)
		{
			const double X = FMath::Clamp(Sample.X - ReadFirstX, 0.0, double(ReadSizeX - 1));
			const double Y = FMath::Clamp(Sample.Y - ReadFirstY, 0.0, double(ReadSizeY - 1));
			const int32 X0 = FMath::FloorToInt32(X);
			const int32 Y0 = FMath::FloorToInt32(Y);
			const int32 X1 = FMath::Min(X0 + 1, ReadSizeX - 1);
			const int32 Y1 = FMath::Min(Y0 + 1, ReadSizeY - 1);
			return FMath::BiLerp(
				double(LandscapeDataAccess::GetLocalHeight(Existing[Y0 * ReadSizeX + X0])),
				double(LandscapeDataAccess::GetLocalHeight(Existing[Y0 * ReadSizeX + X1])),
				double(LandscapeDataAccess::GetLocalHeight(Existing[Y1 * ReadSizeX + X0])),
				double(LandscapeDataAccess::GetLocalHeight(Existing[Y1 * ReadSizeX + X1])),
				X - X0,
				Y - Y0);
		};

		for (int32 Y = 0; Y < SizeY; ++Y)
		{
			for (int32 X = 0; X < SizeX; ++X)
			{
				const FVector InPool = PoolToWorld.InverseTransformPosition(LandscapeToWorld.TransformPosition(FVector(FirstX + X, FirstY + Y, 0.0)));
				const double PoolX = InPool.X + 0.5 * PoolLength;
				const double PoolY = AcrossSign * InPool.Y + 0.5 * PoolWidth;
				// From the nearest point of the box to the sample: zero for a sample in the box
				const FVector2D FromBox(PoolX - FMath::Clamp(PoolX, 0.0, double(PoolLength)), PoolY - FMath::Clamp(PoolY, 0.0, double(PoolWidth)));
				const double Outside = FromBox.Size();
				uint16& Height = Heights[Y * SizeX + X];
				if (Outside >= Margin)
				{
					// The rectangle holds samples the margin does not reach, at its corners and wherever the pool is
					// turned against the landscape: they go back as they were read
					Height = Existing[(FirstY + Y - ReadFirstY) * ReadSizeX + (FirstX + X - ReadFirstX)];
					continue;
				}

				// The pool stands upright and unscaled, so a height above the actor is a height in the world
				const double WorldHeight = PoolToWorld.GetLocation().Z + EvaluateBottom(Edge, PoolX, PoolY);
				double LocalHeight = (WorldHeight - LandscapeBase) / LandscapeScale;
				if (Outside > 0.0)
				{
					// Straight out from the box through the sample, the rim's height eases into the landscape's, level
					// at the wall and level where it arrives
					const FVector2D Anchor = FVector2D(PoolX, PoolY) + FromBox * ((AnchorReach - Outside) / Outside);
					const FVector AnchorInPool(Anchor.X - 0.5 * PoolLength, AcrossSign * (Anchor.Y - 0.5 * PoolWidth), InPool.Z);
					const FVector2D AnchorSample(LandscapeToWorld.InverseTransformPosition(PoolToWorld.TransformPosition(AnchorInPool)));
					LocalHeight = FMath::Lerp(LocalHeight, GetExistingHeight(AnchorSample), FMath::SmoothStep(0.0, Margin, Outside));
				}
				Height = LandscapeDataAccess::GetTexHeight(float(LocalHeight));
			}
		}

		// SetData does not say whether it wrote: components of a locked or hidden level are skipped, and the bottom
		// still counts as written below. Rebuild Bottom writes it again.
		HeightmapAccessor.SetData(FirstX, FirstY, LastX, LastY, Heights.GetData());
	}

	// Kept out of the transaction: undoing the write then leaves the pool counting this bottom as written, so it does
	// not write it straight back. It writes again when a setting that shapes the bottom changes, or when forced
	BottomSignature = ComputeBottomSignature(WriteTarget);
	WrittenLandscapeGuid = WriteTarget->GetLandscapeGuid();
	MarkPackageDirty();

	// One restart after the last of several writes: setting the timer again moves it
	GEditor->GetTimerManager()->SetTimer(RestartTimerHandle, FTimerDelegate::CreateWeakLambda(this, [this]()
	{
		if (UFlipFluidComponent* Fluid = GetFlipFluidComponent())
		{
			Fluid->PushSettings(true);
		}
	}), RestartDelaySeconds, false);
}

#endif // WITH_EDITOR
