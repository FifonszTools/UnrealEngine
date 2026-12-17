// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Component.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/NonNullPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "Tests.predicts_transform_probe.gen.h"

// The entity a probe access went to: a child of the probe's entity, told apart by the Y it was created at
// and never moves on, the probe's own entity, the late read target a spec exposes to chosen kinds of run only,
// the origin read target whose global follows an origin entity, read once a spec exposes it,
// the one-shot write target written a single time, at one heartbeat count, by the specs that create it,
// the child created without a transform component, written once a spec exposes it,
// the write target again when the probe's C++ native moved it through the Scene Graph API,
// the origin write target, another entity following the origin entity, written once a spec exposes it,
// the origin read target read through a C++ native rather than the Verse getter, once a spec exposes that,
// the scale write target, grown by the specs that create it,
// the probe's own entity hidden by the collect of a pickup probe, in the run that set its Collected var,
// the entity whose sound the handler played, once a spec hands the probe one,
// or the entity whose mesh the handler asked for its bounds, once a spec hands the probe one.
enum class EPredictedTransformTarget : uint8 { Read, Write, UnreplicatedWrite, DescendantRead, SelfWrite, LateRead, OriginRead, OneShotWrite, NoTransformWrite, NativeWrite, OriginWrite, OriginNativeRead, ScaleWrite, Collect, SoundPlay, BoundsQuery };

namespace UE::CadenceSceneGraphTests::PredictedTransformTargets
{
	// The Y each target is created at.
	// The descendant read target is the first child of the entity at DescendantParentY,
	// and the entities at OriginReadY and OriginWriteY have the entity at OriginY as their origin.
	constexpr double ReadY = 100.0;
	constexpr double WriteY = 200.0;
	constexpr double UnreplicatedWriteY = 300.0;
	constexpr double DescendantParentY = 400.0;
	constexpr double LateReadY = 500.0;
	constexpr double OriginY = 600.0;
	constexpr double OriginReadY = 700.0;
	constexpr double OneShotWriteY = 800.0;
	constexpr double OriginWriteY = 900.0;
	constexpr double ScaleWriteY = 1000.0;
	// The Y of the unit, a sibling of a pickup probe's entity under the test's container
	// rather than one of its children.
	constexpr double UnitY = 1100.0;

	// How fast a predicted write moves its target along X, in units per second.
	// One run moves this times the delta time it ran with.
	constexpr double WriteSpeedX = 600.0;
	// How fast a predicted scale write grows its target on every axis, per second
	// (PredictedScaleSpeed in PredictsTransformProbe.native.verse).
	// One run grows this times the delta time it ran with.
	constexpr double ScaleSpeed = 0.5;
	// The X the one-shot write puts its target at.
	constexpr double OneShotWriteX = 300.0;
	// The X the write to the target without a transform component asks for
	// (NoTransformWriteX in PredictsTransformProbe.native.verse).
	constexpr double NoTransformWriteX = 150.0;
	// The X the origin write asks for (OriginWriteX in PredictsTransformProbe.native.verse).
	constexpr double OriginWriteX = 250.0;
	// The heartbeat count of the handler run that makes the one-shot write
	// (OneShotWriteHeartbeat in PredictsTransformProbe.native.verse).
	constexpr int32 OneShotWriteHeartbeat = 90;
	// The unit's forward position at which a pickup probe collects its entity
	// (UnitCollectX in PredictsTransformProbe.native.verse).
	constexpr double UnitCollectX = 500.0;
	// The Up a collected pickup is hidden at (HiddenUp in PredictsTransformProbe.native.verse).
	constexpr double HiddenUp = -10000.0;
	// The yaw a collected pickup is turned to as it is hidden (HiddenYaw in PredictsTransformProbe.native.verse).
	constexpr double HiddenYaw = 90.0;
}

// One access of the probe's <predicts> handler: the target, whether its frame was a resimulation,
// that world's Cadence frame, the global X it read or wrote,
// the scale's X for a scale write and the Up the pickup was hidden at for the collect,
// and the delta time the handler ran with, a fraction of a frame when the variable frame's alignment step ran it.
struct FPredictedTransformAccess
{
	EPredictedTransformTarget Target = EPredictedTransformTarget::Read;
	bool bResimulating = false;
	uint64 Frame = 0;
	double X = 0.0;
	double DeltaTime = 0.0;
};

namespace verse
{

class predicts_transform_probe : public component
{
	PREDICTS_TRANSFORM_PROBE_BODY();

public:
	// Every access of this instance's handler, in order.
	// The server's instance logs the server side, a client's instance its own.
	TArray<FPredictedTransformAccess> Accesses;

	// Run at the start and at the end of every run of the handler, around its accesses,
	// with that world's Cadence frame and whether the frame is a resimulation:
	// a spec's way to read the world at the instant a replayed frame first runs,
	// and the state a forward run leaves behind.
	TFunction<void(uint64 Frame, bool bResimulating)> OnRunBegin;
	TFunction<void(uint64 Frame, bool bResimulating)> OnRunEnd;

	// The late read target is handed to the handler only in the kinds of run switched on here,
	// so a spec can make its first access a replayed one.
	bool bLateReadTargetInResims = false;
	bool bLateReadTargetInForwardRuns = false;

	// The child without a transform component is handed to the handler only while a spec switches this on.
	bool bNoTransformTargetExposed = false;
	// While set as well, the child is handed out in replayed runs only, and only from this Cadence frame on:
	// a spec makes the write that adds its component a replayed one, at a frame every later replay finds it at again.
	TOptional<uint64> NoTransformTargetInResimsFromFrame;
	// While set as well, the handler moves the child forward each run instead of placing it, from this Cadence frame on:
	// in replayed runs at first, so the write that adds its component is a replayed one,
	// then in forward runs too, once the component is there.
	TOptional<uint64> NoTransformTargetMovedFromFrame;
	// That child, kept from the run that found it without a transform component:
	// the write gives it one, and a handler that writes an entity goes on writing it, in a replayed run too.
	TWeakObjectPtr<entity> NoTransformEntity;

	// The origin read target is handed to the handler only once a spec switches this on: a client refuses the read.
	bool bOriginReadTargetExposed = false;

	// The entity the origin write places, handed to the handler while set: a spec sets it on both probes.
	// Held by pointer rather than found by its Y, since the write moves it.
	TWeakObjectPtr<entity> OriginWriteEntity;

	// The origin read target is handed to the native read only once a spec switches this on.
	bool bOriginNativeReadExposed = false;

	// The entity whose sound the handler plays, handed to the handler while set.
	// Held by pointer: a spec gives the sound to whichever target it wants played.
	TWeakObjectPtr<entity> SoundEntity;

	// The entity whose mesh the handler asks for its bounds, handed to the handler while set.
	// Held by pointer: a spec gives the mesh to whichever target it wants asked.
	TWeakObjectPtr<entity> BoundsEntity;

	// The event whose <predicts> handler collects the pickup,
	// signaled by a test on the server from outside any tick handler.
	TVal<TInterfaceInstance<verse::listenable>> CollectEvent{ EDefaultConstructNonNullPtr::UnsafeDoNotUse };

	int32 CountAccesses(EPredictedTransformTarget Target, bool bResimulating) const;

	// The last LastAccesses accesses, one line each: "frame target forward|resim X".
	FString Dump(int32 LastAccesses = 40) const;

	// Verse API: each target among the children of this probe's entity, unset while it has none.
	TOptional<TNonNullPtr<entity>> ReadTarget();
	TOptional<TNonNullPtr<entity>> WriteTarget();
	TOptional<TNonNullPtr<entity>> UnreplicatedWriteTarget();
	TOptional<TNonNullPtr<entity>> DescendantReadTarget();
	TOptional<TNonNullPtr<entity>> LateReadTarget();
	TOptional<TNonNullPtr<entity>> OriginReadTarget();
	TOptional<TNonNullPtr<entity>> OneShotWriteTarget();
	TOptional<TNonNullPtr<entity>> NoTransformTarget();
	TOptional<TNonNullPtr<entity>> NoTransformMoveTarget();
	TOptional<TNonNullPtr<entity>> OriginWriteTarget();
	TOptional<TNonNullPtr<entity>> OriginNativeReadTarget();
	TOptional<TNonNullPtr<entity>> ScaleWriteTarget();
	TOptional<TNonNullPtr<entity>> UnitTarget();
	TOptional<TNonNullPtr<entity>> SoundTarget();
	TOptional<TNonNullPtr<entity>> BoundsTarget();
	void BeginRun(double DeltaTime);
	void EndRun(double DeltaTime);
	void RecordAccess(int64 Target, double X, double DeltaTime);
	// The target moved forward by DeltaTime's share of WriteSpeedX through the Scene Graph API, read and write both native:
	// a write on behalf of <predicts> code that never passes through the Verse extensions.
	// Returns the X asked for.
	double MoveNatively(TNonNullPtr<entity> Target, double DeltaTime);
	// The target's global X through the Scene Graph API: a native read on behalf of <predicts> code.
	double ReadGlobalX(TNonNullPtr<entity> Target);
	// The X the world bounds of the target's mesh end at, asked of its mesh component: a native bounds query on behalf of <predicts> code.
	// Zero for a target without a mesh.
	double ReadGlobalBoundsX(TNonNullPtr<entity> Target);

private:
	// Parent's child at local Y, or null: the probe's own children for the targets, its entity's siblings for the unit.
	static entity* FindChildAtY(const entity* Parent, double Y);
	static TOptional<TNonNullPtr<entity>> AsTarget(entity* Entity);
	// The first child found without a transform component, kept in NoTransformEntity from then on, or null.
	entity* KeptNoTransformEntity();
	// The frame is Cadence's own counter while it runs, the one a replay rewinds
	// and re-advances (see predicts_tick_events_probe::Record).
	void FrameAndResimulating(uint64& OutFrame, bool& bOutResimulating) const;
};

} // namespace verse
