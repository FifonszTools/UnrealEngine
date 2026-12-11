// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Series/ChaosVDSeriesSources.h"

#include "ChaosVDRecording.h"
#include "ChaosVDRecordingReader.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "DataWrappers/ChaosVDCharacterGroundConstraintDataWrappers.h"
#include "DataWrappers/ChaosVDCollisionDataWrappers.h"
#include "DataWrappers/ChaosVDParticleDataWrapper.h"
#include "DataWrappers/ChaosVDParticleExtraDataContainer.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "JsonObjectConverter.h"
#include "Misc/ScopeRWLock.h"
#include "UObject/Class.h"
#include "UObject/StructOnScope.h"
#include "UObject/UObjectGlobals.h"

namespace UE::ChaosVDToolset::Series
{
	namespace Private
	{
		const FString FrameSourceName = TEXT("Frame");
		const FString ParticleSourceName = TEXT("Particle");
		const FString GroundConstraintSourceName = TEXT("GroundConstraint");

		/** Custom frame data that has its own source, or that is not reflected. */
		bool IsCustomTypeWithOwnSource(FName TypeName)
		{
			static const FName ExtraDataContainerName(TEXT("ChaosVDParticleExtraDataContainer"));
			static const FName MoverContainerName(TEXT("MoverCVDSimDataContainer"));
			return TypeName == ExtraDataContainerName || TypeName == MoverContainerName;
		}

		TSharedRef<FJsonValue> VectorJson(const FVector& Vector)
		{
			const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("X"), Vector.X);
			Json->SetNumberField(TEXT("Y"), Vector.Y);
			Json->SetNumberField(TEXT("Z"), Vector.Z);
			return MakeShared<FJsonValueObject>(Json);
		}

		TSharedRef<FJsonObject> FrameJson(const FChaosVDSolverFrameData& FrameData, int32 SolverFrame, int32 ServerFrame)
		{
			const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
			Json->SetNumberField(TEXT("SolverFrame"), SolverFrame);
			Json->SetNumberField(TEXT("ServerFrame"), ServerFrame);
			Json->SetNumberField(TEXT("InternalFrame"), FrameData.InternalFrameNumber);
			Json->SetNumberField(TEXT("NetworkTickOffset"), FrameData.NetworkTickOffset);
			Json->SetBoolField(TEXT("bResim"), FrameData.bIsResimulated);
			Json->SetBoolField(TEXT("bKeyFrame"), FrameData.bIsKeyFrame);
			Json->SetNumberField(TEXT("StartTime"), FrameData.StartTime);
			Json->SetNumberField(TEXT("EndTime"), FrameData.EndTime);

			TArray<TSharedPtr<FJsonValue>> Stages;
			for (const FChaosVDFrameStageData& Stage : FrameData.SolverSteps)
			{
				const TSharedRef<FJsonObject> StageJson = MakeShared<FJsonObject>();
				StageJson->SetStringField(TEXT("Name"), Stage.StepName);
				StageJson->SetNumberField(TEXT("ParticleWrites"), Stage.RecordedParticlesData.Num());
				StageJson->SetNumberField(TEXT("Constraints"), Stage.RecordedConstraints.Num());
				StageJson->SetNumberField(TEXT("MidPhases"), Stage.RecordedMidPhases.Num());
				StageJson->SetNumberField(TEXT("JointConstraints"), Stage.RecordedJointConstraints.Num());
				Stages.Add(MakeShared<FJsonValueObject>(StageJson));
			}
			Json->SetArrayField(TEXT("Stages"), Stages);
			return Json;
		}

		/** Collision channel index to display name from the recording, or the index as text. */
		FString ChannelName(const TSharedPtr<FChaosVDCollisionChannelsInfoContainer>& Channels, int32 ChannelIndex)
		{
			if (Channels.IsValid())
			{
				for (const FChaosVDCollisionChannelInfo& Info : Channels->CollisionChannelInfos)
				{
					if (Info.CollisionChannel == ChannelIndex && !Info.DisplayName.IsEmpty())
					{
						return Info.DisplayName;
					}
				}
			}
			return FString::Printf(TEXT("Channel%d"), ChannelIndex);
		}

		TArray<TSharedPtr<FJsonValue>> ChannelMaskToJson(const TSharedPtr<FChaosVDCollisionChannelsInfoContainer>& Channels, uint64 Mask)
		{
			TArray<TSharedPtr<FJsonValue>> Names;
			for (int32 Bit = 0; Bit < 64; ++Bit)
			{
				if (Mask & (1ull << Bit))
				{
					Names.Add(MakeShared<FJsonValueString>(ChannelName(Channels, Bit)));
				}
			}
			return Names;
		}

		/** Per-shape collision filtering, which reflection cannot reach because the filter struct is not a USTRUCT. */
		TArray<TSharedPtr<FJsonValue>> ShapeCollisionDataToJson(const TArray<FChaosVDShapeCollisionData>& Shapes, const TSharedPtr<FChaosVDCollisionChannelsInfoContainer>& Channels)
		{
			TArray<TSharedPtr<FJsonValue>> Result;
			for (const FChaosVDShapeCollisionData& Shape : Shapes)
			{
				const TSharedRef<FJsonObject> ShapeJson = MakeShared<FJsonObject>();
				ShapeJson->SetBoolField(TEXT("bIsValid"), Shape.bIsValid);
				ShapeJson->SetBoolField(TEXT("bSimCollision"), Shape.bSimCollision);
				ShapeJson->SetBoolField(TEXT("bQueryCollision"), Shape.bQueryCollision);
				ShapeJson->SetBoolField(TEXT("bIsProbe"), Shape.bIsProbe);
				ShapeJson->SetBoolField(TEXT("bIsComplex"), Shape.bIsComplex);
				ShapeJson->SetStringField(TEXT("CollisionTraceType"), StaticEnum<EChaosVDCollisionTraceFlag>()->GetNameStringByValue(static_cast<int64>(Shape.CollisionTraceType)));

				const FChaosVDCollisionFilterDataV2& Filter = Shape.FilterData;
				const int32 ChannelIndex = GetObjectChannelIndex(Filter);
				const TSharedRef<FJsonObject> FilterJson = MakeShared<FJsonObject>();
				FilterJson->SetNumberField(TEXT("OwnerId"), Filter.OwnerId);
				FilterJson->SetNumberField(TEXT("ComponentId"), Filter.ComponentId);
				if (ChannelIndex != INDEX_NONE)
				{
					FilterJson->SetNumberField(TEXT("ObjectChannelIndex"), ChannelIndex);
					FilterJson->SetStringField(TEXT("ObjectChannel"), ChannelName(Channels, ChannelIndex));
				}
				FilterJson->SetArrayField(TEXT("BlocksChannels"), ChannelMaskToJson(Channels, Filter.BlockMask));
				FilterJson->SetArrayField(TEXT("OverlapsChannels"), ChannelMaskToJson(Channels, Filter.OverlapMask));
				FilterJson->SetArrayField(TEXT("CollisionChannelMask"), ChannelMaskToJson(Channels, Filter.CollisionChannelMask));
				FilterJson->SetNumberField(TEXT("MaskFilter"), Filter.GetMaskFilter());
				FilterJson->SetNumberField(TEXT("Flags"), Filter.GetFlags());
				FilterJson->SetBoolField(TEXT("bLoadedFromLegacy"), Filter.bLoadedFromLegacy);
				ShapeJson->SetObjectField(TEXT("FilterData"), FilterJson);

				Result.Add(MakeShared<FJsonValueObject>(ShapeJson));
			}
			return Result;
		}

		/** World-space view of a merged particle wrapper, using the frame's simulation transform as CVD does when drawing. */
		TSharedRef<FJsonObject> ParticleJson(const FChaosVDParticleDataWrapper& Merged, const FTransform& SimulationTransform, const TSharedPtr<FChaosVDCollisionChannelsInfoContainer>& Channels)
		{
			const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();

			if (Merged.ParticlePositionRotation.HasValidData())
			{
				const FQuat Rotation = SimulationTransform.GetRotation() * Merged.ParticlePositionRotation.MR;
				Json->SetField(TEXT("Pos"), VectorJson(SimulationTransform.TransformPosition(Merged.ParticlePositionRotation.MX)));

				const TSharedRef<FJsonObject> RotationJson = MakeShared<FJsonObject>();
				RotationJson->SetNumberField(TEXT("X"), Rotation.X);
				RotationJson->SetNumberField(TEXT("Y"), Rotation.Y);
				RotationJson->SetNumberField(TEXT("Z"), Rotation.Z);
				RotationJson->SetNumberField(TEXT("W"), Rotation.W);
				Json->SetObjectField(TEXT("Rot"), RotationJson);
				Json->SetNumberField(TEXT("Yaw"), Rotation.Rotator().Yaw);
			}

			if (Merged.ParticleVelocities.HasValidData())
			{
				Json->SetField(TEXT("LinVel"), VectorJson(SimulationTransform.TransformVectorNoScale(Merged.ParticleVelocities.MV)));
				const FVector AngularVelocity = SimulationTransform.TransformVectorNoScale(Merged.ParticleVelocities.MW);
				Json->SetField(TEXT("AngVel"), VectorJson(FVector(FMath::RadiansToDegrees(AngularVelocity.X), FMath::RadiansToDegrees(AngularVelocity.Y), FMath::RadiansToDegrees(AngularVelocity.Z))));
			}

			if (Merged.ParticleDynamicsMisc.HasValidData())
			{
				Json->SetStringField(TEXT("ObjectState"), StaticEnum<EChaosVDObjectStateType>()->GetNameStringByValue(static_cast<int64>(Merged.ParticleDynamicsMisc.MObjectState)));
			}

			Json->SetArrayField(TEXT("Shapes"), ShapeCollisionDataToJson(Merged.CollisionDataPerShape, Channels));
			Json->SetObjectField(TEXT("Raw"), StructToJson(FChaosVDParticleDataWrapper::StaticStruct(), &Merged));
			return Json;
		}

		FString StructShortName(const FString& TypePath)
		{
			int32 DotIndex = INDEX_NONE;
			return TypePath.FindLastChar(TEXT('.'), DotIndex) ? TypePath.Mid(DotIndex + 1) : TypePath;
		}

		/** Lists an entry once per source and type; the first reason is kept. */
		void AddUndecoded(TArray<FUndecodedEntry>& OutUndecoded, const FString& Source, const FString& TypePath, const FString& Reason)
		{
			const bool bAlreadyListed = OutUndecoded.ContainsByPredicate([&Source, &TypePath](const FUndecodedEntry& Entry)
			{
				return Entry.Source == Source && Entry.TypePath == TypePath;
			});
			if (!bAlreadyListed)
			{
				OutUndecoded.Add({ Source, TypePath, Reason });
			}
		}

		/** Decodes this frame's extra data for the particle into the carried sources. */
		void ApplyExtraData(const FChaosVDSolverFrameData& FrameData, const FWalkRequest& Request, TMap<FString, TSharedRef<FJsonObject>>& InOutCarried, TSet<FString>& OutWritten, TArray<FUndecodedEntry>& OutUndecoded)
		{
			using namespace Chaos::VisualDebugger;

			const TSharedPtr<FChaosVDParticleExtraDataContainer> Container = FrameData.GetCustomData().GetData<FChaosVDParticleExtraDataContainer>();
			if (!Container || !IsSourceWanted(Request, TEXT("ExtraData")))
			{
				return;
			}

			const TMap<int32, TSharedPtr<FChaosVDParticleExtraData>>* PerParticle = Container->DataBySolverAndParticleID.Find(Request.SolverId);
			const TSharedPtr<FChaosVDParticleExtraData>* ExtraData = PerParticle ? PerParticle->Find(Request.ParticleIndex) : nullptr;
			if (!ExtraData || !ExtraData->IsValid())
			{
				return;
			}

			for (const FChaosVDExtraDataCategory& Category : (*ExtraData)->Categories)
			{
				TMap<FString, int32> RepeatCountByStruct;
				for (const FChaosVDExtraDataStructEntry& Entry : Category.Entries)
				{
					const FString TypePath = Entry.StructTypePath.ToString();
					const FString ShortName = StructShortName(TypePath);
					const int32 RepeatIndex = RepeatCountByStruct.FindOrAdd(ShortName)++;
					const FString Source = RepeatIndex == 0
						? FString::Printf(TEXT("ExtraData.%s.%s"), *Category.CategoryName.ToString(), *ShortName)
						: FString::Printf(TEXT("ExtraData.%s.%s_%d"), *Category.CategoryName.ToString(), *ShortName, RepeatIndex + 1);

					if (!IsSourceWanted(Request, Source))
					{
						continue;
					}

					if (!Container->NameTable.IsValid())
					{
						AddUndecoded(OutUndecoded, Source, TypePath, TEXT("The extra data container has no name table."));
						continue;
					}

					FString Error;
					if (const TSharedPtr<FJsonObject> Json = ExtraDataEntryToJson(Entry, Container->NameTable.ToSharedRef(), Error))
					{
						InOutCarried.Add(Source, Json.ToSharedRef());
						OutWritten.Add(Source);
					}
					else
					{
						AddUndecoded(OutUndecoded, Source, TypePath, Error);
					}
				}
			}
		}

		void ApplyGroundConstraint(const FChaosVDSolverFrameData& FrameData, const FWalkRequest& Request, TMap<FString, TSharedRef<FJsonObject>>& InOutCarried, TSet<FString>& OutWritten)
		{
			if (!IsSourceWanted(Request, GroundConstraintSourceName))
			{
				return;
			}

			// Every substep records the whole constraint container again, so the frame's last entry for the character is its
			// end of frame state, and a frame without one means the character has no constraint.
			const int32 ParticleIndex = Request.ParticleIndex;
			for (int32 Index = FrameData.RecordedCharacterGroundConstraints.Num() - 1; Index >= 0; --Index)
			{
				const TSharedPtr<FChaosVDCharacterGroundConstraint>& Constraint = FrameData.RecordedCharacterGroundConstraints[Index];
				if (!Constraint || Constraint->CharacterParticleIndex != ParticleIndex)
				{
					continue;
				}

				const TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
				Json->SetNumberField(TEXT("GroundParticleIndex"), Constraint->GroundParticleIndex);
				Json->SetObjectField(TEXT("State"), StructToJson(FChaosVDCharacterGroundConstraintStateDataWrapper::StaticStruct(), &Constraint->State));
				Json->SetObjectField(TEXT("Settings"), StructToJson(FChaosVDCharacterGroundConstraintSettingsDataWrapper::StaticStruct(), &Constraint->Settings));
				Json->SetObjectField(TEXT("Data"), StructToJson(FChaosVDCharacterGroundConstraintDataDataWrapper::StaticStruct(), &Constraint->Data));
				InOutCarried.Add(GroundConstraintSourceName, Json);
				OutWritten.Add(GroundConstraintSourceName);
				return;
			}
			InOutCarried.Remove(GroundConstraintSourceName);
		}

		/** Drops the carried sources of a particle that was destroyed. */
		void ForgetParticleSources(TMap<FString, TSharedRef<FJsonObject>>& InOutCarried)
		{
			for (TMap<FString, TSharedRef<FJsonObject>>::TIterator It = InOutCarried.CreateIterator(); It; ++It)
			{
				if (It.Key() == GroundConstraintSourceName || It.Key().StartsWith(TEXT("ExtraData.")))
				{
					It.RemoveCurrent();
				}
			}
		}

		void ApplyCustomData(const FChaosVDSolverFrameData& FrameData, const FWalkRequest& Request, TMap<FString, TSharedRef<FJsonObject>>& InOutCarried, TSet<FString>& OutWritten)
		{
			FrameData.GetCustomData().ForEachData([&Request, &InOutCarried, &OutWritten](FName TypeName, const FStructOnScope& Data)
			{
				if (IsCustomTypeWithOwnSource(TypeName))
				{
					return;
				}
				const FString Source = FString::Printf(TEXT("Custom.%s"), *TypeName.ToString());
				if (!IsSourceWanted(Request, Source))
				{
					return;
				}
				InOutCarried.Add(Source, StructToJson(Data.GetStruct(), Data.GetStructMemory()));
				OutWritten.Add(Source);
			});
		}
	}

	bool IsSourceWanted(const FWalkRequest& Request, const FString& SourceName)
	{
		if (Request.WantedSources.IsEmpty())
		{
			return true;
		}

		for (const FString& Wanted : Request.WantedSources)
		{
			const bool bWantedStartsSource = SourceName.StartsWith(Wanted, ESearchCase::CaseSensitive)
				&& (SourceName.Len() == Wanted.Len() || SourceName[Wanted.Len()] == TEXT('.'));
			const bool bWantedIsInsideSource = Wanted.StartsWith(SourceName, ESearchCase::CaseSensitive)
				&& Wanted.Len() > SourceName.Len() && Wanted[SourceName.Len()] == TEXT('.');
			if (bWantedStartsSource || bWantedIsInsideSource)
			{
				return true;
			}
		}
		return false;
	}

	TSharedRef<FJsonObject> StructToJson(const UStruct* Struct, const void* Data)
	{
		TSharedRef<FJsonObject> Json = MakeShared<FJsonObject>();
		if (Struct && Data)
		{
			FJsonObjectConverter::UStructToJsonObject(Struct, Data, Json, /* CheckFlags = */ 0, /* SkipFlags = */ 0, /* ExportCb = */ nullptr, EJsonObjectConversionFlags::SkipStandardizeCase);
		}
		return Json;
	}

	int32 GetObjectChannelIndex(const FChaosVDCollisionFilterDataV2& Filter)
	{
		// The filter stores the object channel as a one-bit mask, as the CVD details panel reads it.
		return Filter.CollisionChannelMask != 0 ? static_cast<int32>(FMath::CountTrailingZeros64(Filter.CollisionChannelMask)) : INDEX_NONE;
	}

	void MergeParticleWrapper(const FChaosVDParticleDataWrapper& Source, FChaosVDParticleDataWrapper& Merged, bool& bInOutHasAny)
	{
		if (!bInOutHasAny)
		{
			Merged = Source;
			bInOutHasAny = true;
			return;
		}

		Merged.ParticleIndex = Source.ParticleIndex;
		Merged.SolverID = Source.SolverID;
		Merged.Type = Source.Type;
		Merged.DirtyFlagsBits = Source.DirtyFlagsBits;
		Merged.ParticleContext = Source.ParticleContext;
		Merged.GeometryHash = Source.GeometryHash;

		if (Source.ParticlePositionRotation.HasValidData()) { Merged.ParticlePositionRotation = Source.ParticlePositionRotation; }
		if (Source.ParticleVelocities.HasValidData()) { Merged.ParticleVelocities = Source.ParticleVelocities; }
		if (Source.ParticleInflatedBounds.HasValidData()) { Merged.ParticleInflatedBounds = Source.ParticleInflatedBounds; }
		if (Source.ParticleKinematicTarget.HasValidData()) { Merged.ParticleKinematicTarget = Source.ParticleKinematicTarget; }
		if (Source.ParticleVWSmooth.HasValidData()) { Merged.ParticleVWSmooth = Source.ParticleVWSmooth; }
		if (Source.ParticleDynamics.HasValidData()) { Merged.ParticleDynamics = Source.ParticleDynamics; }
		if (Source.ParticleDynamicsMisc.HasValidData()) { Merged.ParticleDynamicsMisc = Source.ParticleDynamicsMisc; }
		if (Source.ParticleMassProps.HasValidData()) { Merged.ParticleMassProps = Source.ParticleMassProps; }
		if (Source.ParticleCluster.HasValidData()) { Merged.ParticleCluster = Source.ParticleCluster; }
		if (Source.CollisionDataPerShape.Num() > 0) { Merged.CollisionDataPerShape = Source.CollisionDataPerShape; }
	}

	TSharedPtr<FJsonObject> ExtraDataEntryToJson(
		const Chaos::VisualDebugger::FChaosVDExtraDataStructEntry& Entry,
		const TSharedRef<Chaos::VisualDebugger::FChaosVDSerializableNameTable>& NameTable,
		FString& OutError)
	{
		using namespace Chaos::VisualDebugger;

		const FString TypePath = Entry.StructTypePath.ToString();
		const UScriptStruct* Struct = Entry.FindStructType();
		if (!Struct)
		{
			OutError = FString::Printf(TEXT("CVD can't show '%s': it isn't a traced struct type, and the recording doesn't describe it."), *TypePath);
			return nullptr;
		}

		FStructOnScope Scope(Struct);
		if (!Entry.ReadInto(*Struct, Scope.GetStructMemory(), NameTable))
		{
			OutError = FString::Printf(TEXT("Failed to read '%s' (%d bytes); the entry is malformed."), *TypePath, Entry.Bytes.Num());
			return nullptr;
		}

		return StructToJson(Struct, Scope.GetStructMemory());
	}

	bool WalkFrames(FChaosVDRecording& Recording, const FWalkRequest& Request, TFunctionRef<void(const FSourceFrame&)> Visitor, TArray<FUndecodedEntry>& OutUndecoded)
	{
		using namespace Private;

		FReadScopeLock ReadLock(Recording.GetRecordingDataLock());

		const TArray<FChaosVDSolverFrameData>* SolverFrames = Recording.GetAvailableSolvers_AssumesLocked().Find(Request.SolverId);
		if (!SolverFrames)
		{
			return false;
		}

		const int32 FirstFrame = FMath::Max(Request.FrameStart, 0);
		const int32 LastFrame = Request.FrameEnd < 0 ? SolverFrames->Num() - 1 : FMath::Min(Request.FrameEnd, SolverFrames->Num() - 1);
		const bool bIsServerSolver = Recording.IsServerSolver_AssumesLocked(Request.SolverId);
		const bool bParticleScope = Request.ParticleIndex != INDEX_NONE;

		TMap<FString, TSharedRef<FJsonObject>> Carried;
		FChaosVDParticleDataWrapper Merged;
		bool bHasParticle = false;

		// Walked from the first frame so every source carries values written before the range.
		// TODO: The cost grows with the recording, not the range: every frame before FrameStart is fully decoded, the
		// particle is found by scanning each stage's writes, and all of it holds the recording read lock. Before the range,
		// keep only each source's last raw entry and decode those once at FrameStart; look the particle up through
		// FChaosVDFrameStageData::CurrentRecordedParticlesIndexes if it is still filled after analysis (unverified); and
		// build no particle sources for Frame-only queries.
		for (int32 SolverFrame = 0; SolverFrame <= LastFrame; ++SolverFrame)
		{
			const FChaosVDSolverFrameData& FrameData = (*SolverFrames)[SolverFrame];
			const bool bEmit = SolverFrame >= FirstFrame;

			FSourceFrame Frame;
			Frame.SolverFrame = SolverFrame;
			Frame.ServerFrame = CalculateServerFrame(FrameData, bIsServerSolver);
			Frame.bResim = FrameData.bIsResimulated;

			if (bParticleScope)
			{
				bool bWroteParticle = false;
				bool bDestroyed = false;
				TOptional<FChaosVDParticleDataWrapper> StageSnapshot;
				bool bStageSnapshotHasParticle = false;
				bool bWroteParticleByStage = false;

				for (const FChaosVDFrameStageData& Stage : FrameData.SolverSteps)
				{
					for (const TSharedPtr<FChaosVDParticleDataWrapper>& Wrapper : Stage.RecordedParticlesData)
					{
						if (Wrapper && Wrapper->ParticleIndex == Request.ParticleIndex)
						{
							MergeParticleWrapper(*Wrapper, Merged, bHasParticle);
							bWroteParticle = true;
						}
					}

					if (Stage.ParticlesDestroyedIDs.Contains(Request.ParticleIndex))
					{
						bHasParticle = false;
						bDestroyed = true;
						Merged = FChaosVDParticleDataWrapper();
					}

					// Substeps repeat stage names; the last occurrence is the one closest to the end of the frame.
					if (!Request.Stage.IsEmpty() && Stage.StepName == Request.Stage)
					{
						StageSnapshot = Merged;
						bStageSnapshotHasParticle = bHasParticle;
						bWroteParticleByStage = bWroteParticle;
					}
				}

				if (FrameData.ParticlesDestroyedIDs.Contains(Request.ParticleIndex))
				{
					bHasParticle = false;
					bDestroyed = true;
					Merged = FChaosVDParticleDataWrapper();
				}

				Frame.bStageFound = Request.Stage.IsEmpty() || StageSnapshot.IsSet();

				if (bEmit && IsSourceWanted(Request, ParticleSourceName))
				{
					const bool bUseStage = StageSnapshot.IsSet();
					const bool bKnown = bUseStage ? bStageSnapshotHasParticle : bHasParticle;
					if (bKnown)
					{
						Frame.Sources.Add(ParticleSourceName, ParticleJson(bUseStage ? StageSnapshot.GetValue() : Merged, FrameData.SimulationTransform, Recording.GetCollisionChannelsInfoContainer()));
						if (bUseStage ? bWroteParticleByStage : bWroteParticle)
						{
							Frame.WrittenThisFrame.Add(ParticleSourceName);
						}
					}
				}

				ApplyExtraData(FrameData, Request, Carried, Frame.WrittenThisFrame, OutUndecoded);
				ApplyGroundConstraint(FrameData, Request, Carried, Frame.WrittenThisFrame);
				if (bDestroyed)
				{
					ForgetParticleSources(Carried);
				}
			}
			else
			{
				ApplyCustomData(FrameData, Request, Carried, Frame.WrittenThisFrame);
			}

			if (!bEmit)
			{
				continue;
			}

			for (const TPair<FString, TSharedRef<FJsonObject>>& Source : Carried)
			{
				Frame.Sources.Add(Source.Key, Source.Value);
			}
			Frame.Sources.Add(FrameSourceName, FrameJson(FrameData, SolverFrame, Frame.ServerFrame));
			Frame.WrittenThisFrame.Add(FrameSourceName);

			Visitor(Frame);
		}

		return true;
	}
}
