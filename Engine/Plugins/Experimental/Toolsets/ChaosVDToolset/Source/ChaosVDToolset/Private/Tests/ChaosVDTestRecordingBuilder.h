// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ChaosVDRecording.h"
#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Math/Vector.h"
#include "Templates/SharedPointer.h"

class UScriptStruct;

namespace UE::ChaosVDToolset::Tests
{
	/** Builds an in-memory CVD recording for tests. Writes go to the last frame added for the solver. */
	class FTestRecordingBuilder
	{
	public:
		/** Server solvers get a name containing "Server", which is how FChaosVDRecording tells them apart. */
		FTestRecordingBuilder& AddSolver(int32 SolverId, bool bIsServer);

		FTestRecordingBuilder& AddFrame(int32 SolverId, int32 InternalFrame, int32 NetworkTickOffset, bool bResim, bool bKeyFrame);

		/** Writes to the last stage of that name in the last frame, adding the stage when the frame has none. */
		FTestRecordingBuilder& WriteParticle(int32 SolverId, int32 ParticleIndex, FVector Position, FVector LinearVelocity, const FString& StageName = TEXT("Evolution End"));

		/** Adds a stage to the last frame even when one of that name exists, as each substep records its own stages. */
		FTestRecordingBuilder& AddStage(int32 SolverId, const FString& StageName);

		/** Adds a collision shape to the particle's last write in the last frame. */
		FTestRecordingBuilder& WriteParticleShape(int32 SolverId, int32 ParticleIndex, uint64 CollisionChannelMask);

		/** Writes Struct the way CVD_TRACE_PARTICLE_EXTRA_DATA does, which also makes T a traced struct type. */
		template <typename T>
		FTestRecordingBuilder& WriteExtraData(int32 SolverId, int32 ParticleIndex, FName Category, const T& Struct)
		{
			(void)&Chaos::VisualDebugger::TChaosVDTracedStructRegistration<T>::Instance;
			return WriteExtraDataStruct(SolverId, ParticleIndex, Category, T::StaticStruct(), &Struct);
		}

		FTestRecordingBuilder& WriteExtraDataStruct(int32 SolverId, int32 ParticleIndex, FName Category, UScriptStruct* Struct, const void* Data);

		FTestRecordingBuilder& WriteExtraDataRaw(int32 SolverId, int32 ParticleIndex, FName Category, FName StructTypePath, TArray<uint8> Bytes);

		/** Records a character ground constraint on the last frame, as CVD records the whole container every step. */
		FTestRecordingBuilder& WriteGroundConstraint(int32 SolverId, int32 CharacterParticleIndex, int32 GroundParticleIndex);

		/** Records the destruction of a particle on the last frame and its last stage, as the trace analyzer does. */
		FTestRecordingBuilder& DestroyParticle(int32 SolverId, int32 ParticleIndex);

		TSharedRef<FChaosVDRecording> Build();

	private:
		FChaosVDSolverFrameData& LastFrame(int32 SolverId);

		TArray<int32> SolverOrder;
		TMap<int32, FName> SolverNames;
		TMap<int32, TArray<FChaosVDSolverFrameData>> FramesBySolver;
	};
}

#endif // WITH_DEV_AUTOMATION_TESTS
