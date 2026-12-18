// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/Set.h"
#include "CoreTypes.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Math/Vector2D.h"
#include "NetPhysTestChecks.h"
#include "NetPhysTestFixture.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestRecorder.h"
#include "NetPhysTestSpec.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/** Readings of a pawn's callback rows shared by the network physics component flow specs. */
namespace UE::NetPhysics::Tests::NpcRows
{

/** Which rows a count takes: forward steps, resimulated steps or both. */
enum class EStep : uint8
{
	Forward,
	Resim,
	Any,
};

inline bool IsStep(const FNetPhysPawnCallbackRow& Row, EStep Step)
{
	return Step == EStep::Any || Row.bIsResim == (Step == EStep::Resim);
}

/** Rows of one kind whose server frame is in [FromFrame, ToFrame]. */
inline int32 Count(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, EStep Step, int32 FromFrame = MIN_int32, int32 ToFrame = MAX_int32)
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		NumRows += (Row.Kind == Kind && IsStep(Row, Step) && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame) ? 1 : 0;
	}
	return NumRows;
}

/** Rows of one kind in the frame range whose value differs from Value. */
inline int32 CountOtherValue(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, EStep Step, float Value, int32 FromFrame, int32 ToFrame)
{
	int32 NumRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		NumRows += (Row.Kind == Kind && IsStep(Row, Step) && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame && Row.Value != Value) ? 1 : 0;
	}
	return NumRows;
}

/** Server frames of [FromFrame, ToFrame] that have no forward row of the kind, or more than one. */
inline int32 CountFramesWithoutExactlyOne(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, int32 FromFrame, int32 ToFrame)
{
	TArray<int32> NumPerFrame;
	NumPerFrame.SetNumZeroed(FMath::Max(ToFrame - FromFrame + 1, 0));
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == Kind && !Row.bIsResim && Row.ServerFrame >= FromFrame && Row.ServerFrame <= ToFrame)
		{
			++NumPerFrame[Row.ServerFrame - FromFrame];
		}
	}
	int32 NumFrames = 0;
	for (int32 FrameIndex = 0; FrameIndex < NumPerFrame.Num(); ++FrameIndex)
	{
		NumFrames += NumPerFrame[FrameIndex] != 1 ? 1 : 0;
	}
	return NumFrames;
}

/** Rows that repeat the callback kind, local frame and pass of an earlier row; validations are left out, a step can validate several inputs. */
inline int32 CountRepeated(const TArray<FNetPhysPawnCallbackRow>& Rows)
{
	TSet<uint64> Seen;
	int32 NumRepeated = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == ENetPhysPawnCallback::ValidateInput)
		{
			continue;
		}
		const uint64 Key = (static_cast<uint64>(static_cast<uint32>(Row.LocalFrame)) << 24) | (static_cast<uint64>(Row.Pass & 0xFFFF) << 8) | static_cast<uint64>(Row.Kind);
		bool bAlreadySeen = false;
		Seen.Add(Key, &bAlreadySeen);
		NumRepeated += bAlreadySeen ? 1 : 0;
	}
	return NumRepeated;
}

/** The place of a callback within one step: validation, state, input, consumer, build input, simulate, build state. */
inline int32 GetOrderInStep(ENetPhysPawnCallback Kind)
{
	return Kind == ENetPhysPawnCallback::ValidateInput ? -1 : static_cast<int32>(Kind);
}

/** Rows that come after a row of a later callback in the same step and pass. */
inline int32 CountOutOfOrder(const TArray<FNetPhysPawnCallbackRow>& Rows)
{
	int32 NumOutOfOrder = 0;
	for (int32 RowIndex = 1; RowIndex < Rows.Num(); ++RowIndex)
	{
		const FNetPhysPawnCallbackRow& Previous = Rows[RowIndex - 1];
		const FNetPhysPawnCallbackRow& Row = Rows[RowIndex];
		const bool bSameStep = Row.LocalFrame == Previous.LocalFrame && Row.Pass == Previous.Pass;
		NumOutOfOrder += (bSameStep && GetOrderInStep(Row.Kind) < GetOrderInStep(Previous.Kind)) ? 1 : 0;
	}
	return NumOutOfOrder;
}

/** True for the callbacks the network physics component makes with a data struct. */
inline bool IsDataCallback(ENetPhysPawnCallback Kind)
{
	return Kind != ENetPhysPawnCallback::ProcessInputs && Kind != ENetPhysPawnCallback::Simulate;
}

/** Data callbacks, and how many of them came through the payload model's implementation interface. */
inline void CountDataRows(const TArray<FNetPhysPawnCallbackRow>& Rows, int32& OutNumDataRows, int32& OutNumPayloadRows)
{
	OutNumDataRows = 0;
	OutNumPayloadRows = 0;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (IsDataCallback(Row.Kind))
		{
			++OutNumDataRows;
			OutNumPayloadRows += (Row.Flags & FNetPhysPawnCallbackRow::PayloadModelFlag) != 0 ? 1 : 0;
		}
	}
}

/** The newest server frame a row of the kind has; INDEX_NONE without one. */
inline int32 GetLastFrame(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, EStep Step)
{
	int32 LastFrame = INDEX_NONE;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == Kind && IsStep(Row, Step))
		{
			LastFrame = FMath::Max(LastFrame, Row.ServerFrame);
		}
	}
	return LastFrame;
}

/** The oldest server frame a row of the kind has; INDEX_NONE without one. */
inline int32 GetFirstFrame(const TArray<FNetPhysPawnCallbackRow>& Rows, ENetPhysPawnCallback Kind, EStep Step)
{
	int32 FirstFrame = MAX_int32;
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.Kind == Kind && IsStep(Row, Step))
		{
			FirstFrame = FMath::Min(FirstFrame, Row.ServerFrame);
		}
	}
	return FirstFrame == MAX_int32 ? INDEX_NONE : FirstFrame;
}

/** Feeds the rows from server frame FromFrame on into the hash, with frames relative to BaseFrame. */
inline void AddToHash(FNetPhysRecorderHash& Hash, const TArray<FNetPhysPawnCallbackRow>& Rows, int32 BaseFrame, int32 FromFrame = MIN_int32)
{
	for (const FNetPhysPawnCallbackRow& Row : Rows)
	{
		if (Row.ServerFrame < FromFrame)
		{
			continue;
		}
		Hash.Add(static_cast<int32>(Row.Kind));
		Hash.Add(Row.ServerFrame - BaseFrame);
		Hash.Add(Row.Pass);
		Hash.Add(static_cast<int32>(Row.Flags));
		Hash.Add(static_cast<double>(Row.Value));
		Hash.Add(Row.DataServerFrame - BaseFrame);
	}
}

/** Ticks until every world has the pawn and, with an owner, the owner controls it locally (checks Setup.Spawn, Setup.Synced, Setup.Bodies, Setup.Pawn). */
inline bool WaitForPawn(FNetPhysSpecBase& Spec, FNetPhysBodyId Pawn, bool bHasOwner)
{
	FNetPhysFixture& Fixture = Spec.Fixture;
	if (!Spec.Check(TEXT("Setup.Spawn"), Pawn.IsValid(), TEXT("the host spawned the pawn")) || !Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	if (!bHasOwner)
	{
		return true;
	}
	const bool bControlled = Fixture.TickUntil([&Fixture, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	return Spec.Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames"));
}

/** Spawns a floor and the pawn, at rest on it, and waits for it; an invalid id when a set-up check failed. */
inline FNetPhysBodyId SpawnPawnAndWait(FNetPhysSpecBase& Spec, FNetPhysPawnParams Params)
{
	IHost& Host = Spec.Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	Params.Location = FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0);
	const FNetPhysBodyId Pawn = Host.SpawnPawn(Params);
	return WaitForPawn(Spec, Pawn, Params.OwnerClient != INDEX_NONE) ? Pawn : FNetPhysBodyId();
}

/** The move the drive of a world is fed on one engine frame: pairs of opposite moves whose size changes from pair to pair, so no two frames in a row carry the same value and the pawn stays where it is. */
inline float GetChangingMove(int32 EngineFrame)
{
	const float Size = 0.25f + 0.125f * static_cast<float>((EngineFrame / 2) % 5);
	return (EngineFrame % 2) == 0 ? Size : -Size;
}

/** A move that changes every engine frame and always pushes the same way, hard enough to beat the floor's friction, so the pawn travels: five values in a row, then again. */
inline float GetDrivingMove(int32 EngineFrame)
{
	return 0.45f + 0.02f * static_cast<float>(EngineFrame % 5);
}

/** Ticks NumEngineFrames frames, feeding the drive of one world a move that changes every frame; bDriving picks the move the pawn travels with. */
inline void TickWithChangingInput(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 WorldIndex, int32 NumEngineFrames, bool bDriving = false)
{
	for (int32 Index = 0; Index < NumEngineFrames; ++Index)
	{
		const int32 EngineFrame = Fixture.GetEngineFrame();
		Fixture.GetHost().SetPawnMoveInputInWorld(Pawn, WorldIndex, FVector2D(bDriving ? GetDrivingMove(EngineFrame) : GetChangingMove(EngineFrame), 0.0));
		Fixture.TickFrames(1);
	}
}

/** The inputs the server applied on its last NumFrames frames against the ones the drive of FeederWorld built for those frames. */
inline FNetPhysInputComparison CompareLastInputs(FNetPhysFixture& Fixture, FNetPhysBodyId Pawn, int32 FeederWorld, int32 NumFrames)
{
	IHost& Host = Fixture.GetHost();
	const int32 ToFrame = Fixture.GetUpcomingServerFrame(FNetPhysFixture::ServerWorldIndex) - 1;
	return CompareAppliedInputs(Host.GetPawnCallbackRows(Pawn, FNetPhysFixture::ServerWorldIndex), Host.GetPawnCallbackRows(Pawn, FeederWorld), ToFrame - NumFrames + 1, ToFrame);
}

inline FString DescribeInputs(const FNetPhysInputComparison& Comparison)
{
	return FString::Printf(TEXT("the server applied an input on %d frames and %d of them are the input built for that frame (%d another value, first at frame %d; %d nothing was built for; %d not flagged received)"),
		Comparison.NumServerFrames, Comparison.NumEqual, Comparison.NumDifferent, Comparison.FirstDifferentServerFrame, Comparison.NumWithoutOwnerInput, Comparison.NumNotReceived);
}

inline void AddToHash(FNetPhysRecorderHash& Hash, const FNetPhysInputComparison& Comparison)
{
	Hash.Add(Comparison.NumServerFrames);
	Hash.Add(Comparison.NumEqual);
	Hash.Add(Comparison.NumDifferent);
	Hash.Add(Comparison.NumWithoutOwnerInput);
}

/** The suffix of a case id and of a case name for one data model: nothing and "legacy", "p" and "payload". */
inline const TCHAR* GetIdSuffix(ENetPhysPawnModel Model)
{
	return Model == ENetPhysPawnModel::Payload ? TEXT("p") : TEXT("");
}

inline const TCHAR* GetName(ENetPhysPawnModel Model)
{
	return Model == ENetPhysPawnModel::Payload ? TEXT("payload") : TEXT("legacy");
}

} // namespace UE::NetPhysics::Tests::NpcRows

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
