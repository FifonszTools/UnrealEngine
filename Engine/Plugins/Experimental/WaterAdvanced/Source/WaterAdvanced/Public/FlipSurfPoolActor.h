// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Engine/TimerHandle.h"
#include "FlipFluidActor.h"
#include "Math/Vector2D.h"
#include "Misc/Guid.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"
#include "FlipSurfPoolActor.generated.h"

#define UE_API WATERADVANCED_API

class ALandscape;
class UNiagaraSystem;

/** What the pool is. */
UENUM(BlueprintType)
enum class EFlipSurfPoolType : uint8
{
	/** A tank: still water over a flat bottom. No reef, no beach, no pusher. */
	Static,
	/** A reef, a beach and a pusher: a wave runs down the pool each time the fluid starts. */
	Surf,
	/** A stream from the -X wall to the +X wall over a bump across the bed: a wave that stands over the bump. */
	StandingWave UMETA(DisplayName = "Standing Wave")
};

/** How the wave breaks, which is the shape of the reef edge it meets. Left and right are for a surfer facing the far wall. */
UENUM(BlueprintType)
enum class EFlipSurfPoolBreak : uint8
{
	/** The channel along the -Y wall, the reef toward +Y: the wave peels to the surfer's left. */
	Left,
	/** The channel along the +Y wall, the reef toward -Y: the wave peels to the surfer's right. */
	Right,
	/** The reef is a point facing the wave, with a channel along each wall: the wave breaks at the peak and peels both ways. */
	AFrame UMETA(DisplayName = "A-Frame"),
	/** The reef edge is square to the wave from wall to wall: the whole crest breaks at once. */
	Closeout
};

/**
 * A FLIP surf pool: the wave machine's wave from a few settings. A sphere pushes into the pool through the -X wall and
 * stays in (the water it displaces is the wave, a bore that keeps its height while the pusher moves), the bore runs down
 * the deep water, and it breaks along the edge of a shallow reef. Break is the shape of that edge: at an angle across
 * the pool, so the break travels along it (a left or a right), a point facing the wave (an A-frame), or square to the
 * wave (a closeout). The bottom is written into the first edit layer of the landscape picked in Landscape, which is
 * what the fluid reads: the basin, the reef and its face, a beach at the far end, and a rim of land that eases into the
 * landscape's own heights over a margin. Nothing past that margin is written, and each write can be undone. Depths are
 * measured from the fluid's Water Height. Pool Type Static leaves a tank of still water over a flat bottom. Needs a
 * system that exposes the pusher's user parameters (User.Pusher Size, User.Pusher Start, User.Pusher Velocity and
 * User.Pusher Drag) and Use Landscape Collisions.
 *
 * Pool Type Standing Wave is a river wave instead: a stream runs the length of the pool over a bump across the bed, and
 * the water stands up over the bump as a wave that stays in place. It needs a belt system, one that drives the stream
 * from its user parameter User.Belt Speed, and Use Landscape Collisions.
 *
 * Keep the actor upright, unscaled and at Z = 0: the fluid fills to the world height Water Height, not to that height
 * above the actor, and the bottom is written as heights above the actor.
 */
UCLASS(MinimalAPI, BlueprintType)
class AFlipSurfPool : public AFlipFluid
{
	GENERATED_BODY()

public:
	UE_API AFlipSurfPool(const FObjectInitializer& ObjectInitializer);

	/** Static is a tank of still water over a flat bottom; Surf adds the reef, the beach and the wave; Standing Wave is a stream over a bump. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool")
	EFlipSurfPoolType PoolType = EFlipSurfPoolType::Surf;

	/** Along the pool, cm, from the pusher's wall (a standing wave's inlet) to the far wall. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool", meta = (ClampMin = "100.0", Units = "cm"))
	float PoolLength = 2000.f;

	/** Across the pool, cm: the length of the wave's crest. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool", meta = (ClampMin = "100.0", Units = "cm"))
	float PoolWidth = 800.f;

	/** Height of the fluid box, cm: the water rises as the pusher comes in, and the wave and its spray stand on that. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool", meta = (ClampMin = "50.0", Units = "cm"))
	float DomainHeight = 300.f;

	/**
	 * Write the bottom into Landscape whenever a setting that shapes it changes: the pool's box and a margin around it,
	 * nothing farther out. Off leaves the landscape alone. A write does not take back an earlier one: a pool moved or
	 * made smaller leaves the bottom it wrote before where it was, to undo or sculpt away. A part of the landscape that
	 * is not loaded when the bottom is written stays as it was: load it and use Rebuild Bottom.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool")
	bool bBuildBottom = true;

#if WITH_EDITORONLY_DATA
	/**
	 * The landscape the bottom is written into (its first edit layer, which must not be locked); it must lie under the
	 * whole pool. Unset, nothing is written: the pool never picks a landscape by itself.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool", meta = (EditCondition = "bBuildBottom"))
	TObjectPtr<ALandscape> Landscape;
#endif

	/**
	 * Height of the land around the pool above the water line, cm: the rim the box is cut into, which eases into the
	 * landscape's own heights over a margin. A surf pool's beach climbs to it.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool", meta = (ClampMin = "0.0", Units = "cm"))
	float LandHeight = 40.f;

	/** How the wave breaks: the shape of the reef edge it meets. Each break keeps its own reef start. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	EFlipSurfPoolBreak Break = EFlipSurfPoolBreak::Left;

	/** Water over the reef plateau, cm. Shallower trips the wave harder; the deep water beside it stays deep. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float ReefDepth = 28.f;

	/** Where the reef edge leaves the reef-side wall, cm from the pusher's wall: where a left or a right first breaks. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf && (Break == EFlipSurfPoolBreak::Left || Break == EFlipSurfPoolBreak::Right)", EditConditionHides))
	float ReefStart = 430.f;

	/**
	 * Where an A-frame's peak stands, cm from the pusher's wall. It has its own distance because it wants a different
	 * one: far enough down the pool for the wave to have left the pusher and stand as a wall before it meets the peak.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (DisplayName = "A-Frame Reef Start", ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf && Break == EFlipSurfPoolBreak::AFrame", EditConditionHides))
	float AFrameReefStart = 650.f;

	/**
	 * Where a closeout's reef begins from wall to wall, cm from the pusher's wall. Its own distance, as the A-frame's:
	 * about half way down the pool the wave arrives as a clean wall, stands up on the reef and breaks all at once.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf && Break == EFlipSurfPoolBreak::Closeout", EditConditionHides))
	float CloseoutReefStart = 900.f;

	/**
	 * Angle of the reef edge against the crest where the wave first meets it, degrees. The break runs along the edge at
	 * the wave's speed over the sine of the angle: a small angle is a fast section, toward 90 the break only keeps up
	 * with the wave. An A-frame's edges leave its peak at this angle on both sides.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "5.0", ClampMax = "85.0", Units = "Degrees", EditCondition = "PoolType == EFlipSurfPoolType::Surf && Break != EFlipSurfPoolBreak::Closeout", EditConditionHides))
	float PeelAngle = 42.f;

	/** Angle of the reef edge against the crest where it reaches the channel, degrees. The edge turns late, so most of it holds the first angle. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "5.0", ClampMax = "85.0", Units = "Degrees", EditCondition = "PoolType == EFlipSurfPoolType::Surf && Break != EFlipSurfPoolBreak::Closeout", EditConditionHides))
	float PeelAngleEnd = 74.f;

	/** Deep water kept along the channel wall to the far end, cm: the reef edge comes no closer to that wall. An A-frame keeps it along both walls. At the pool's width or more (half of it for an A-frame) no reef is left. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf && Break != EFlipSurfPoolBreak::Closeout", EditConditionHides))
	float ChannelWidth = 120.f;

	/** Slope of the reef's face from the plateau down to the basin, degrees. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Reef", meta = (ClampMin = "5.0", ClampMax = "85.0", Units = "Degrees", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float ReefFaceSlope = 38.f;

	/** Run of the beach ramp back from the far wall, cm; 0 for none. It climbs from the basin to Land Height above the water. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Beach", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float BeachLength = 400.f;

	/** Speed the pusher starts with, cm/s. The wave's height follows it: about three quarters of sqrt(g x Water Depth) gives a bore two thirds as high as the water is deep. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Wave", meta = (ClampMin = "0.0", Units = "cm/s", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float WaveSpeed = 268.f;

	/** How far the pusher comes in before it stops, cm: it slows evenly from Wave Speed, and the wave lasts while it moves. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Wave", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float WaveTravel = 800.f;

	/** Radius of the sphere that pushes the water, cm. At five eighths of the pool's width its front spans the pool. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Wave", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::Surf", EditConditionHides))
	float PusherRadius = 500.f;

	/**
	 * Speed of the stream, cm/s. A wave stands over the bump while the stream is faster than waves travel on it,
	 * sqrt(g x Water Depth): about twice that gives a smooth face, and close to it the bump dams the stream instead.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Standing Wave", meta = (ClampMin = "0.0", Units = "cm/s", EditCondition = "PoolType == EFlipSurfPoolType::StandingWave", EditConditionHides))
	float StreamSpeed = 400.f;

	/** Height of the bump across the bed, cm. The water rises over it by about as much again, so the wave's face is higher than the bump. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Standing Wave", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::StandingWave", EditConditionHides))
	float BumpHeight = 25.f;

	/** Where the bump's crest stands, cm from the inlet wall. The stream needs a run of flat bed before it to settle. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Standing Wave", meta = (ClampMin = "0.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::StandingWave", EditConditionHides))
	float BumpCrest = 300.f;

	/** Run of the bump's side that faces the stream, cm, from the flat bed up to the crest: the wave's face stands over it. Shorter is steeper. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Standing Wave", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::StandingWave", EditConditionHides))
	float BumpFaceLength = 110.f;

	/** Run of the bump's far side, cm, from the crest back down to the flat bed. */
	UPROPERTY(EditAnywhere, BlueprintReadOnly, Category = "Surf Pool|Standing Wave", meta = (ClampMin = "1.0", Units = "cm", EditCondition = "PoolType == EFlipSurfPoolType::StandingWave", EditConditionHides))
	float BumpBackLength = 110.f;

	/** Water over the basin, which is the whole of a static pool, the deep water of a surf pool and a standing wave's stream, cm: Water Height less the basin floor. Derived. */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Transient, Category = "Surf Pool", meta = (Units = "cm"))
	float WaterDepth = 0.f;

	/** Writes the bottom into Landscape and restarts the fluid, whether or not a setting changed. */
	UFUNCTION(CallInEditor, Category = "Surf Pool", meta = (DisplayName = "Rebuild Bottom"))
	UE_API void RebuildBottom();

	/**
	 * Height of the bottom above the actor, cm, at a point of the actor's frame (X along the pool, Y across, from the
	 * actor). Outside the box it is the rim's height, before the written bottom eases into the landscape.
	 */
	UFUNCTION(BlueprintPure, Category = "Surf Pool")
	UE_API float GetBottomHeight(FVector2D LocalPosition) const;

	//~ Begin AActor Interface
	UE_API virtual void OnConstruction(const FTransform& Transform) override;
	UE_API virtual void BeginPlay() override;
	//~ End AActor Interface

private:
	// Sizes the fluid's box from the pool and pushes the pusher, or a standing wave's stream, to the system
	void UpdatePool();

	// Height of a standing wave's bump above the basin floor, cm, at a distance from the inlet wall: level at the flat
	// bed on both sides and at the crest, so the stream meets no corner
	double EvaluateBump(double X) const;

	// Top of the basin floor above the actor: the fluid's solid border and half a cell, as in the wave machine map; a
	// standing wave's flat bed lies just under the top of that border instead
	double GetBasinHeight() const;

	// Pool coordinates run along the pool from the pusher's wall and across it from the channel wall, which is the -Y
	// wall (1) for every break but a right (-1)
	double GetAcrossSign() const;

	// Where the wave first meets the reef, cm from the pusher's wall: each break keeps its own distance
	double GetReefStart() const;

	// The reef edge in pool coordinates, with the deep water on its right. A left or a right: from the reef-side wall
	// across to Channel Width off the channel wall, then along the channel past the far wall. An A-frame: that edge
	// from the centerline, and its mirror image. A closeout: straight across. Empty for a static pool.
	void BuildReefEdge(TArray<FVector2D>& OutEdge) const;

	// Bottom height above the actor at pool coordinates, for an edge from BuildReefEdge
	double EvaluateBottom(const TArray<FVector2D>& Edge, double X, double Y) const;

#if WITH_EDITOR
	// Everything the written bottom depends on, so a construction that changed none of it leaves the landscape alone
	uint32 ComputeBottomSignature(const ALandscape* InLandscape) const;

	// Queues a write of the bottom into Landscape when the signature moved (or always, when forced). With no landscape
	// picked it writes nothing and warns: every time when forced, once for the writes the construction asks for
	void WriteBottom(bool bForce);

	// The queued write, as one transaction: the box and the margin around it where the rim eases into the heights the
	// landscape has. Then restarts the fluid once the landscape has rebuilt its collision, which is what the fluid reads
	void WritePendingBottom();
#endif

#if WITH_EDITORONLY_DATA
	/** Signature of the bottom last written into the landscape. */
	UPROPERTY()
	uint32 BottomSignature = 0;

	/** The landscape that bottom was written into: the signature holds a landscape's placement, not which one it is. */
	UPROPERTY()
	FGuid WrittenLandscapeGuid;

	// A write is queued for the next editor tick: one per frame however often the construction reruns
	bool bBottomWritePending = false;

	// The construction reruns on every edit and move, so the warning for a missing landscape is issued once
	bool bWarnedNoLandscape = false;


	// The fluid's restart after a write; a later write moves it instead of adding another
	FTimerHandle RestartTimerHandle;
#endif

	// What the pusher and the stream were last given: the pusher reads its settings when it spawns and the stream's
	// water starts with its speed, so a change restarts the fluid
	uint32 PusherSignature = 0;

	// The system the missing-parameter warning was last issued for, so it fires once per system rather than per edit
	TWeakObjectPtr<const UNiagaraSystem> WarnedSystem;
};

#undef UE_API
