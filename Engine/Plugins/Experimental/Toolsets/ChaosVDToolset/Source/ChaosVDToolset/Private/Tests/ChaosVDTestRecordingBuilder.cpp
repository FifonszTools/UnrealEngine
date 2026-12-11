// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tests/ChaosVDTestRecordingBuilder.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVDSerializedNameTable.h"
#include "DataWrappers/ChaosVDCharacterGroundConstraintDataWrappers.h"
#include "DataWrappers/ChaosVDParticleDataWrapper.h"
#include "DataWrappers/ChaosVDParticleExtraDataContainer.h"
#include "UObject/Class.h"

namespace UE::ChaosVDToolset::Tests
{
	namespace Private
	{
		Chaos::VisualDebugger::FChaosVDExtraDataCategory& FindOrAddCategory(FChaosVDSolverFrameData& Frame, int32 SolverId, int32 ParticleIndex, FName Category, TSharedPtr<Chaos::VisualDebugger::FChaosVDSerializableNameTable>& OutNameTable)
		{
			using namespace Chaos::VisualDebugger;

			const TSharedPtr<FChaosVDParticleExtraDataContainer> Container = Frame.GetCustomData().GetOrAddDefaultData<FChaosVDParticleExtraDataContainer>();
			if (!Container->NameTable.IsValid())
			{
				Container->NameTable = MakeShared<FChaosVDSerializableNameTable>();
			}
			OutNameTable = Container->NameTable;

			TSharedPtr<FChaosVDParticleExtraData>& ExtraData = Container->DataBySolverAndParticleID.FindOrAdd(SolverId).FindOrAdd(ParticleIndex);
			if (!ExtraData.IsValid())
			{
				ExtraData = MakeShared<FChaosVDParticleExtraData>();
				ExtraData->SolverID = SolverId;
				ExtraData->ParticleID = ParticleIndex;
			}

			if (FChaosVDExtraDataCategory* Existing = ExtraData->Categories.FindByPredicate([Category](const FChaosVDExtraDataCategory& Candidate) { return Candidate.CategoryName == Category; }))
			{
				return *Existing;
			}

			FChaosVDExtraDataCategory& NewCategory = ExtraData->Categories.AddDefaulted_GetRef();
			NewCategory.CategoryName = Category;
			return NewCategory;
		}
	}

	FTestRecordingBuilder& FTestRecordingBuilder::AddSolver(int32 SolverId, bool bIsServer)
	{
		SolverOrder.AddUnique(SolverId);
		SolverNames.Add(SolverId, FName(bIsServer ? TEXT("Server | Test Solver") : TEXT("Client | Test Solver")));
		FramesBySolver.FindOrAdd(SolverId);
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::AddFrame(int32 SolverId, int32 InternalFrame, int32 NetworkTickOffset, bool bResim, bool bKeyFrame)
	{
		TArray<FChaosVDSolverFrameData>& Frames = FramesBySolver.FindOrAdd(SolverId);
		FChaosVDSolverFrameData& Frame = Frames.AddDefaulted_GetRef();
		Frame.DebugFName = SolverNames.FindRef(SolverId);
		Frame.SolverID = SolverId;
		Frame.InternalFrameNumber = InternalFrame;
		Frame.NetworkTickOffset = NetworkTickOffset;
		Frame.bIsResimulated = bResim;
		Frame.bIsKeyFrame = bKeyFrame;
		Frame.StartTime = Frames.Num() - 1;
		Frame.EndTime = Frame.StartTime + 0.5;
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::WriteParticle(int32 SolverId, int32 ParticleIndex, FVector Position, FVector LinearVelocity, const FString& StageName)
	{
		FChaosVDSolverFrameData& Frame = LastFrame(SolverId);

		FChaosVDFrameStageData* Stage = nullptr;
		for (int32 StageIndex = Frame.SolverSteps.Num() - 1; StageIndex >= 0 && !Stage; --StageIndex)
		{
			if (Frame.SolverSteps[StageIndex].StepName == StageName)
			{
				Stage = &Frame.SolverSteps[StageIndex];
			}
		}
		if (!Stage)
		{
			Stage = &Frame.SolverSteps.AddDefaulted_GetRef();
			Stage->StepName = StageName;
		}

		const TSharedPtr<FChaosVDParticleDataWrapper> Particle = MakeShared<FChaosVDParticleDataWrapper>();
		Particle->ParticleIndex = ParticleIndex;
		Particle->SolverID = SolverId;
		Particle->ParticlePositionRotation.MX = Position;
		Particle->ParticlePositionRotation.MR = FQuat::Identity;
		Particle->ParticlePositionRotation.MarkAsValid();
		Particle->ParticleVelocities.MV = LinearVelocity;
		Particle->ParticleVelocities.MW = FVector::ZeroVector;
		Particle->ParticleVelocities.MarkAsValid();
		Particle->MarkAsValid();
		Stage->RecordedParticlesData.Add(Particle);
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::WriteExtraDataStruct(int32 SolverId, int32 ParticleIndex, FName Category, UScriptStruct* Struct, const void* Data)
	{
		TSharedPtr<Chaos::VisualDebugger::FChaosVDSerializableNameTable> NameTable;
		Chaos::VisualDebugger::FChaosVDExtraDataCategory& TargetCategory = Private::FindOrAddCategory(LastFrame(SolverId), SolverId, ParticleIndex, Category, NameTable);

		Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry = TargetCategory.Entries.AddDefaulted_GetRef();
		Entry.SerializeFrom(*Struct, Data, NameTable.ToSharedRef());
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::WriteExtraDataRaw(int32 SolverId, int32 ParticleIndex, FName Category, FName StructTypePath, TArray<uint8> Bytes)
	{
		TSharedPtr<Chaos::VisualDebugger::FChaosVDSerializableNameTable> NameTable;
		Chaos::VisualDebugger::FChaosVDExtraDataCategory& TargetCategory = Private::FindOrAddCategory(LastFrame(SolverId), SolverId, ParticleIndex, Category, NameTable);

		Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry = TargetCategory.Entries.AddDefaulted_GetRef();
		Entry.StructTypePath = StructTypePath;
		Entry.Bytes = MoveTemp(Bytes);
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::AddStage(int32 SolverId, const FString& StageName)
	{
		LastFrame(SolverId).SolverSteps.AddDefaulted_GetRef().StepName = StageName;
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::WriteParticleShape(int32 SolverId, int32 ParticleIndex, uint64 CollisionChannelMask)
	{
		FChaosVDSolverFrameData& Frame = LastFrame(SolverId);
		for (int32 StageIndex = Frame.SolverSteps.Num() - 1; StageIndex >= 0; --StageIndex)
		{
			TArray<TSharedPtr<FChaosVDParticleDataWrapper>>& Particles = Frame.SolverSteps[StageIndex].RecordedParticlesData;
			for (int32 Index = Particles.Num() - 1; Index >= 0; --Index)
			{
				if (Particles[Index] && Particles[Index]->ParticleIndex == ParticleIndex)
				{
					FChaosVDShapeCollisionData& Shape = Particles[Index]->CollisionDataPerShape.AddDefaulted_GetRef();
					Shape.bIsValid = true;
					Shape.FilterData.CollisionChannelMask = CollisionChannelMask;
					return *this;
				}
			}
		}
		check(false);
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::WriteGroundConstraint(int32 SolverId, int32 CharacterParticleIndex, int32 GroundParticleIndex)
	{
		FChaosVDSolverFrameData& Frame = LastFrame(SolverId);
		const TSharedPtr<FChaosVDCharacterGroundConstraint> Constraint = MakeShared<FChaosVDCharacterGroundConstraint>();
		Constraint->ConstraintIndex = Frame.RecordedCharacterGroundConstraints.Num();
		Constraint->SolverID = SolverId;
		Constraint->CharacterParticleIndex = CharacterParticleIndex;
		Constraint->GroundParticleIndex = GroundParticleIndex;
		Frame.RecordedCharacterGroundConstraints.Add(Constraint);
		return *this;
	}

	FTestRecordingBuilder& FTestRecordingBuilder::DestroyParticle(int32 SolverId, int32 ParticleIndex)
	{
		FChaosVDSolverFrameData& Frame = LastFrame(SolverId);
		Frame.ParticlesDestroyedIDs.Add(ParticleIndex);
		if (!Frame.SolverSteps.IsEmpty())
		{
			Frame.SolverSteps.Last().ParticlesDestroyedIDs.Add(ParticleIndex);
		}
		return *this;
	}

	TSharedRef<FChaosVDRecording> FTestRecordingBuilder::Build()
	{
		TSharedRef<FChaosVDRecording> Recording = MakeShared<FChaosVDRecording>();
		for (const int32 SolverId : SolverOrder)
		{
			for (FChaosVDSolverFrameData& Frame : FramesBySolver.FindChecked(SolverId))
			{
				Recording->AddFrameForSolver(SolverId, MoveTemp(Frame));
			}
		}
		FramesBySolver.Reset();
		return Recording;
	}

	FChaosVDSolverFrameData& FTestRecordingBuilder::LastFrame(int32 SolverId)
	{
		TArray<FChaosVDSolverFrameData>& Frames = FramesBySolver.FindChecked(SolverId);
		check(!Frames.IsEmpty());
		return Frames.Last();
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
