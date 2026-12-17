// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceVisualDebugger.h"

#include "Cadence/CadenceSubsystem.h"
#include "Math/UnrealMathUtility.h"
#include "Serialization/Archive.h"

#if WITH_CHAOS_VISUAL_DEBUGGER
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceVisualDebuggerPrivate.h"
#include "CadenceMemory.h"
#include "Chaos/Box.h"
#include "Chaos/ImplicitObject.h"
#include "Chaos/ParticleDirtyFlags.h"
#include "Chaos/ShapeInstance.h"
#include "ChaosVDRuntimeModule.h"
#include "ChaosVisualDebugger/ChaosVDContextProvider.h"
#include "ChaosVisualDebugger/ChaosVDMemWriterReader.h"
#include "ChaosVisualDebugger/ChaosVDTraceMacros.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Components/PrimitiveComponent.h"
#include "Components/SceneComponent.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "CoreGlobals.h"
#include "DataWrappers/ChaosVDCollisionDataWrappers.h"
#include "DataWrappers/ChaosVDParticleDataWrapper.h"
#include "Engine/Engine.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "Internationalization/Internationalization.h"
#include "Internationalization/Text.h"
#include "Math/Box.h"
#include "Math/IntVector.h"
#include "Math/Transform.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Guid.h"
#include "PhysicsEngine/BodyInstance.h"
#include "PhysicsProxy/SingleParticlePhysicsProxy.h"
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/ObjectKey.h"
#endif

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceVisualDebugger)

FStringView FCadenceVDFrameInfo::WrapperTypeName = TEXT("FCadenceVDFrameInfo");

void FCadenceVDFrameInfo::SetStamp(int64 InEncodedStamp)
{
	EncodedStamp = InEncodedStamp;
	StampFractionBits = UCadenceSubsystem::GetStampFractionBits();
	if (InEncodedStamp >= 0)
	{
		int64 DecodedStep = INDEX_NONE;
		double DecodedFraction = 0.0;
		UCadenceSubsystem::DecodeStamp(InEncodedStamp, DecodedStep, DecodedFraction);
		Step = DecodedStep;
		SubStepFraction = static_cast<float>(DecodedFraction);
	}
	else
	{
		Step = INDEX_NONE;
		SubStepFraction = 0.0f;
	}
}

void FCadenceVDFrameInfo::SetFrameEnd(int64 InFrameEndStamp, int64 InClockEndStamp)
{
	FrameEndStamp = InFrameEndStamp;
	ClockEndStamp = InClockEndStamp;
	bFrameEndStampMatched = (InFrameEndStamp == InClockEndStamp);
}

void FCadenceVDFrameInfo::SetResultsState(
	double InResultsTimeSeconds,
	double InCarrySeconds,
	double InStepSeconds,
	bool bInterpolated,
	float InResultsLagSteps)
{
	ResultsTimeSeconds = InResultsTimeSeconds;
	ResultsLagSteps = bInterpolated ? InResultsLagSteps : 0.0f;
	ResultsAlpha = 0.0f;
	ResultsStep = INDEX_NONE;
	if (Step < 0)
	{
		return;
	}

	/** The step the clock stood at when it was read: the stamp's, plus the steps the frame dispatched. */
	const int64 StepAfter = Step + static_cast<int64>(PhysicsStepsDispatched);
	if (!bInterpolated)
	{
		ResultsStep = StepAfter - 1;
		return;
	}

	if (InStepSeconds <= 0.0)
	{
		return;
	}

	/** From the raw carry, not ExternalTime: a flush that dispatches a step of the banked time leaves ExternalTime off the dispatched count for good. The tolerance keeps a position a rounding error under a step boundary on it. */
	constexpr double BoundaryTolerance = 1.e-6;
	const double ResultsPosition = InCarrySeconds / InStepSeconds - static_cast<double>(ResultsLagSteps);
	const double ResultsStepOffset = FMath::FloorToDouble(ResultsPosition + BoundaryTolerance);
	ResultsStep = StepAfter + static_cast<int64>(ResultsStepOffset);
	ResultsAlpha = static_cast<float>(FMath::Clamp(ResultsPosition - ResultsStepOffset, 0.0, 1.0));
}

bool FCadenceVDFrameInfo::Serialize(FArchive& Ar)
{
	/**
	 * Bumped when fields are appended or a field's type changes; a reader of an older version reads the fields it knows and leaves the rest.
	 * Version 3 stores SubStepFraction as a float in 0..1, where versions 1 and 2 stored it as a uint16 in 65536ths.
	 * Version 4 appends StampFractionBits, FrameEndStamp, ClockEndStamp, bFrameEndStampMatched, HandlerDeltaSeconds, bResimSkipped,
	 * MaxSlotCorrectionCm and MaxSlotCorrectionObject.
	 * Version 5 appends ResimSpreadSlice and ResimSpreadSlicesAllowed.
	 */
	constexpr int32 CurrentVersion = 5;
	int32 Version = CurrentVersion;
	Ar << Version;
	if (Version < 1)
	{
		Ar.SetError();
		return false;
	}

	Ar << bHasValidData;
	Ar << SolverID;
	Ar << EncodedStamp;
	Ar << Step;
	if (Version >= 3)
	{
		Ar << SubStepFraction;
	}
	else
	{
		uint16 SubStepFraction65536ths = 0;
		Ar << SubStepFraction65536ths;
		SubStepFraction = static_cast<float>(SubStepFraction65536ths) / 65536.f;
	}
	Ar << CarrySeconds;
	Ar << StepSeconds;
	Ar << PhysicsStepsDispatched;
	Ar << FrameDt;
	Ar << TimeSeconds;
	Ar << bResimulated;
	Ar << RewindSlotStamp;
	Ar << ResimKind;
	Ar << ResimMode;
	Ar << CompareResult;
	if (Version >= 2)
	{
		Ar << CadenceFrameNumber;
	}
	if (Version >= 3)
	{
		Ar << ResultsLagSteps;
		Ar << ResultsStep;
		Ar << ResultsAlpha;
		Ar << ResultsTimeSeconds;
	}
	else
	{
		ResultsLagSteps = 0.0f;
		ResultsStep = INDEX_NONE;
		ResultsAlpha = 0.0f;
		ResultsTimeSeconds = 0.0;
	}
	if (Version >= 4)
	{
		Ar << StampFractionBits;
		Ar << FrameEndStamp;
		Ar << ClockEndStamp;
		Ar << bFrameEndStampMatched;
		Ar << HandlerDeltaSeconds;
		Ar << bResimSkipped;
		Ar << MaxSlotCorrectionCm;
		Ar << MaxSlotCorrectionObject;
	}
	else
	{
		StampFractionBits = 6;
		FrameEndStamp = INDEX_NONE;
		ClockEndStamp = INDEX_NONE;
		bFrameEndStampMatched = false;
		HandlerDeltaSeconds = 0.0f;
		bResimSkipped = false;
		MaxSlotCorrectionCm = 0.0f;
		MaxSlotCorrectionObject.Reset();
	}
	if (Version >= 5)
	{
		Ar << ResimSpreadSlice;
		Ar << ResimSpreadSlicesAllowed;
	}
	else
	{
		ResimSpreadSlice = 0;
		ResimSpreadSlicesAllowed = 0;
	}
	return !Ar.IsError();
}

#if WITH_CHAOS_VISUAL_DEBUGGER

#define LOCTEXT_NAMESPACE "CadenceVisualDebugger"

namespace UE::Cadence::VD
{
	/** By hand rather than CVD_DEFINE_OPTIONAL_DATA_CHANNEL: the macro names the channel by its bare id and calls the deprecated CreateDataChannel. Off by default, like the other two Cadence channels: it is switched on before or during a recording. */
	TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel> CVDDC_CadenceGameThread = Chaos::VisualDebugger::CreateDataChannelShared(
		FName("CadenceGameThread"),
		MakeShared<FText>(LOCTEXT("CadenceGameThreadChannelName", "Cadence Game Thread")),
		EChaosVDDataChannelInitializationFlags::CanChangeEnabledState);

	namespace Private
	{
		struct FGameThreadTrack
		{
			int32 SolverId = INDEX_NONE;

			/** Built on the first traced frame: a world's net mode and PIE instance do not change over its life. */
			FString TrackName;

			/** The trace session the network tick offset was last traced in: the viewer keeps offsets per recording. */
			FGuid TickOffsetTraceGuid;

			/** The info of the track's open frame (frames do not nest), traced as the frame closes. */
			FCadenceVDFrameInfo OpenFrameInfo;

			FCadenceVDStats Stats;

			/** The tracked sources' particles on the track, kept across frames so their ids and boxes stay put. */
			FSourceParticles Particles;

			/** Counts the track's opened frames, so a particle traced in the open frame is told from one traced earlier. */
			uint64 FrameSerial = 0;

			/** The FrameSerial of the last frame that traced the particles (TraceTrackedSourceParticles). */
			uint64 ParticlesFrameSerial = 0;

			/** The particle indexes the ParticlesFrameSerial frame traced. */
			TSet<int32> TracedParticleIds;

			/** Moves with each trace session the track sees (with TickOffsetTraceGuid), so the particles' names are traced into every recording. */
			uint32 RecordingGeneration = 0;
		};

		/** Game thread only. Each track is its own allocation, so a frame's track stays put while another world's is added. */
		static TMap<TObjectKey<UWorld>, TUniquePtr<FGameThreadTrack>>& GetTracks()
		{
			static TMap<TObjectKey<UWorld>, TUniquePtr<FGameThreadTrack>> Tracks;
			return Tracks;
		}

		static FGameThreadTrack* FindTrack(const UWorld& World)
		{
			check(IsInGameThread());
			TUniquePtr<FGameThreadTrack>* Found = GetTracks().Find(TObjectKey<UWorld>(&World));
			return Found ? Found->Get() : nullptr;
		}

		static FGameThreadTrack& FindOrAddTrack(const UWorld& World)
		{
			if (FGameThreadTrack* Found = FindTrack(World))
			{
				return *Found;
			}

			LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
			/** Ids are never reused, so a destroyed world's track only holds memory; drop those while a new one is added, which is rare. */
			TMap<TObjectKey<UWorld>, TUniquePtr<FGameThreadTrack>>& Tracks = GetTracks();
			for (TMap<TObjectKey<UWorld>, TUniquePtr<FGameThreadTrack>>::TIterator It = Tracks.CreateIterator(); It; ++It)
			{
				if (It.Key().ResolveObjectPtr() == nullptr)
				{
					It.RemoveCurrent();
				}
			}
			return *Tracks.Add(TObjectKey<UWorld>(&World), MakeUnique<FGameThreadTrack>());
		}

		FCadenceVDStats& FindOrAddStats(const UWorld& World)
		{
			return FindOrAddTrack(World).Stats;
		}

		FCadenceVDStats* FindStats(const UWorld& World)
		{
			FGameThreadTrack* Track = FindTrack(World);
			return Track ? &Track->Stats : nullptr;
		}

		static FGameThreadTrack& FindOrAddTrackWithId(const UWorld& World)
		{
			FGameThreadTrack& Track = FindOrAddTrack(World);
			if (Track.SolverId == INDEX_NONE)
			{
				Track.SolverId = FChaosVDRuntimeModule::Get().GenerateUniqueID();
			}
			return Track;
		}

		/** The game-thread frame open on the game thread, if any; frames do not nest, so one is enough. Read and written on the game thread only. */
		static int32 GOpenFrameSolverId = INDEX_NONE;
		static int32 GOpenFrameAttributes = 0;
		static EGameThreadFrameKind GOpenFrameKind = EGameThreadFrameKind::Forward;
		static FGameThreadTrack* GOpenFrameTrack = nullptr;

		/** Frames refused because another was open, still in scope: their stages must not trace into the open frame. Game thread only. */
		static int32 GSuppressedFrameDepth = 0;

		/** A dedicated or listen server: its track is named as the server's. */
		static bool IsServerWorld(const UWorld& World)
		{
			const ENetMode NetMode = World.GetNetMode();
			return NetMode == NM_DedicatedServer || NetMode == NM_ListenServer;
		}

		static uint8 GetResimKind(EGameThreadFrameKind Kind)
		{
			switch (Kind)
			{
			case EGameThreadFrameKind::ResimFrame:
				return FCadenceVDFrameInfo::ResimKindResimFrame;
			case EGameThreadFrameKind::AlignmentStep:
				return FCadenceVDFrameInfo::ResimKindAlignmentStep;
			default:
				return FCadenceVDFrameInfo::ResimKindForward;
			}
		}

		/** A frame's info as far as its start knows it; the frame driver adds the clock and the resim details through GetOpenFrameInfo. */
		static FCadenceVDFrameInfo MakeFrameInfo(const UWorld& World, int32 SolverId, int64 EncodedStamp, EGameThreadFrameKind Kind)
		{
			FCadenceVDFrameInfo Info;
			Info.SolverID = SolverId;
			Info.SetStamp(EncodedStamp);
			Info.bResimulated = Kind != EGameThreadFrameKind::Forward;
			Info.ResimKind = GetResimKind(Kind);
			Info.ResimMode = (UCadenceSubsystem::IsVariableFrame(&World) && !UCadenceSubsystem::IsVariableFrameResimAlways()) ? 1 : 0;
			return Info;
		}

		static int32 FindStageNameIndex(const TCHAR* StageName)
		{
			for (int32 Index = 0; Index < NumGameThreadStageNames; ++Index)
			{
				if (FCString::Strcmp(GameThreadStageNames[Index], StageName) == 0)
				{
					return Index;
				}
			}
			return INDEX_NONE;
		}

		static FChaosVDContext MakeTrackContext(int32 SolverId, int32 Attributes, const TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel>& DataChannel)
		{
			FChaosVDContext Context;
			Context.Id = SolverId;
			Context.Type = static_cast<int32>(EChaosVDContextType::Solver);
			Context.Attributes = Attributes;
			Context.SetDataChannel(DataChannel);
			return Context;
		}

		static bool IsTrackContextOnTop(int32 SolverId)
		{
			const FChaosVDContext* Top = FChaosVDThreadContext::Get().GetCurrentContext(EChaosVDContextType::Solver);
			return Top != nullptr && Top->Id == SolverId;
		}

		/** A tracked source's world pose for its particle, without scale; false when it has none (an opaque-only source). */
		static bool GetSourcePose(const ICadenceStateSource& Source, FTransform& OutTransform)
		{
			FTransform SourceTransform;
			if (!Source.GetVisualTransform_GameThread(SourceTransform))
			{
				FCadenceBodyState State;
				if (!EnumHasAnyFlags(Source.GetComparedFields(), ECadenceStateFields::Position) || !Source.ReadState_GameThread(State))
				{
					return false;
				}
				SourceTransform = FTransform(State.R, State.X);
			}
			OutTransform = FTransform(SourceTransform.GetRotation(), SourceTransform.GetLocation());
			return true;
		}

		/** The default box's half extents for a source: its actor's root component's or its own scene component's bounds, else Body's, else the pose marker's. */
		static FVector GetDefaultBoxHalfExtentCm(const UObject& Object, const FBodyInstance* Body)
		{
			const USceneComponent* Component = Cast<USceneComponent>(&Object);
			if (const AActor* Actor = Cast<AActor>(&Object))
			{
				Component = Actor->GetRootComponent();
			}
			const FBox Bounds = Component ? Component->Bounds.GetBox() : (Body ? Body->GetBodyBounds() : FBox(ForceInit));

			/** A component with nothing to bound (a bare scene component) has zero-size bounds at its location: no better than the pose marker. */
			const bool bHasExtent = Bounds.IsValid && Bounds.GetExtent().GetMax() > UE_KINDA_SMALL_NUMBER;
			return bHasExtent ? Bounds.GetExtent() : FVector(PoseMarkerHalfExtentCm);
		}

		/**
		 * Process-wide rather than per world: CVD caches a traced geometry's hash by its pointer for the whole recording, which can outlive a world
		 * (several PIE sessions in one recording), so a freed box whose address a box of other extents reused would be drawn with the old shape.
		 * It holds one box per rounded extent ever used. Game thread only.
		 */
		static FDefaultBoxGeometryCache& GetDefaultBoxes()
		{
			static FDefaultBoxGeometryCache Boxes;
			return Boxes;
		}

		/** Game thread only; every world's metadata ids are drawn from it, as the viewer keys a recording's metadata by id alone. */
		static uint64 GNextMetadataIndex = 0;

		/** The component name of every game-thread particle's metadata, which tells it from its body's particle on the physics track. */
		static FName GetGameThreadComponentName()
		{
			static const FName ComponentName(TEXT("Cadence GameThread"));
			return ComponentName;
		}

		/** Particle's entity name, built from Source the first time. */
		static FName GetEntityName(FCadenceVDSourceParticle& Particle, const ICadenceStateSource& Source, const UObject& Object)
		{
			if (Particle.EntityName.IsNone())
			{
				Particle.EntityName = MakeSourceEntityName(Source, Object);
			}
			return Particle.EntityName;
		}

		/** The metadata id that names Particle, traced first in each recording the track sees, before the particle that refers to it. */
		static uint64 TraceSourceMetadata(const FGameThreadTrack& Track, const ICadenceStateSource& Source, const UObject& Object, FCadenceVDSourceParticle& Particle)
		{
			if (Particle.MetadataId == 0)
			{
				Particle.MetadataId = GameThreadMetadataIdBase + ++GNextMetadataIndex;
			}
			if (Particle.MetadataRecordingGeneration != Track.RecordingGeneration)
			{
				FChaosVDParticleMetadata Metadata;
				Metadata.OwnerName = GetEntityName(Particle, Source, Object);
				Metadata.ComponentName = GetGameThreadComponentName();
				Metadata.MetadataID = Particle.MetadataId;

				FChaosVDScopedTLSBufferAccessor TLSDataBuffer;
				Chaos::VisualDebugger::WriteDataToBuffer(TLSDataBuffer.BufferRef, Metadata);
				FChaosVisualDebuggerTrace::TraceBinaryData(TLSDataBuffer.BufferRef, FChaosVDParticleMetadata::WrapperTypeName);
				Particle.MetadataRecordingGeneration = Track.RecordingGeneration;
			}
			return Particle.MetadataId;
		}

		/** One shape entry of a body shape's collision flags, as CVD's own particle trace copies them. */
		static void AddShapeCollisionData(FChaosVDParticleDataWrapper& Wrapper, const Chaos::FCollisionData& CollisionData)
		{
			FChaosVDShapeCollisionData& ShapeData = Wrapper.CollisionDataPerShape.AddDefaulted_GetRef();
			ShapeData.bQueryCollision = CollisionData.bQueryCollision;
			ShapeData.bSimCollision = CollisionData.bSimCollision;
			ShapeData.bIsProbe = CollisionData.bIsProbe;
			ShapeData.CollisionTraceType = static_cast<EChaosVDCollisionTraceFlag>(CollisionData.CollisionTraceType);
		}

		/** One shape entry for a default box: query-only, so the viewer draws it, at query-only opacity, under its default visibility flags. */
		static void AddDefaultBoxShapeData(FChaosVDParticleDataWrapper& Wrapper)
		{
			FChaosVDShapeCollisionData& ShapeData = Wrapper.CollisionDataPerShape.AddDefaulted_GetRef();
			ShapeData.bQueryCollision = true;
		}

		/**
		 * Where Body is drawn: the game-thread pose of what owns it (its primitive component, else what Source names, an entity's mesh), without
		 * scale; false when neither is known. Never the physics particle's game-thread pose, which a replayed frame may not have pushed yet.
		 */
		static bool GetBodyOwnerPose(const ICadenceStateSource& Source, const FBodyInstance& Body, FTransform& OutPose)
		{
			FTransform OwnerTransform;
			if (const UPrimitiveComponent* OwnerComponent = Body.OwnerComponent.Get())
			{
				OwnerTransform = OwnerComponent->GetComponentTransform();
			}
			else if (!Source.GetBodyOwnerTransformForVD(Body, OwnerTransform))
			{
				return false;
			}
			OutPose = FTransform(OwnerTransform.GetRotation(), OwnerTransform.GetLocation());
			return true;
		}

		/**
		 * Traces Source, whose correlation object is Object and pose SourcePose, as its particle in Track's open frame, drawn from Body
		 * (FindRecordsBody) when Body is not null. A body this frame already traced a particle under (a tracked child's own body, which a
		 * body-less parent finds below it) is left to that particle, and Source is traced as body-less.
		 */
		static void TraceSourceParticle(FGameThreadTrack& Track, const ICadenceStateSource& Source, const UObject& Object, const FTransform& SourcePose, const FBodyInstance* Body)
		{
			int32 BodyParticleId = GetBodyParticleId(Body);
			if (BodyParticleId != INDEX_NONE && Track.TracedParticleIds.Contains(BodyParticleId))
			{
				Body = nullptr;
				BodyParticleId = INDEX_NONE;
			}
			FCadenceVDSourceParticle& Particle = Track.Particles.FindOrAdd(Object, BodyParticleId);

			FTransform Pose = SourcePose;
			if (Body != nullptr)
			{
				GetBodyOwnerPose(Source, *Body, Pose);
			}

			/** Game thread only, reused so a particle's trace allocates nothing: each field set below is set every time, and the shape array keeps its capacity. */
			static FChaosVDParticleDataWrapper Wrapper;
			Wrapper.CollisionDataPerShape.Reset();
			Wrapper.ParticleContext = EChaosVDParticleContext::GameThread;
			Wrapper.ParticleIndex = Particle.ParticleId;
			Wrapper.SolverID = Track.SolverId;
			Wrapper.Type = EChaosVDParticleType::Kinematic;
			Wrapper.ParticlePositionRotation.MX = Pose.GetLocation();
			Wrapper.ParticlePositionRotation.MR = Pose.GetRotation();
			Wrapper.ParticlePositionRotation.MarkAsValid();
			Wrapper.ParticleDynamicsMisc.MObjectState = EChaosVDObjectStateType::Kinematic;
			Wrapper.ParticleDynamicsMisc.MarkAsValid();

			/** FindRecordsBody only returns a body with a particle. */
			Chaos::FImplicitObject* Geometry = Body != nullptr ? Body->GetPhysicsActor()->GetGameThreadAPI().GetGeometry() : nullptr;
			if (Geometry != nullptr)
			{
				for (const TUniquePtr<Chaos::FPerShapeData>& Shape : Body->GetPhysicsActor()->GetGameThreadAPI().ShapesArray())
				{
					if (Shape.IsValid())
					{
						AddShapeCollisionData(Wrapper, Shape->GetCollisionData());
					}
				}
				++Track.Stats.ParticlesWithBodyGeometry;
			}
			else
			{
				if (Particle.DefaultBox == nullptr)
				{
					Particle.DefaultBox = GetDefaultBoxes().FindOrAdd(GetDefaultBoxHalfExtentCm(Object, Body));
				}
				Geometry = Particle.DefaultBox;
				++Track.Stats.ParticlesWithDefaultBox;
			}

			/** A geometry without a shape entry would be hidden, as for the default box, which has no body shapes. */
			if (Wrapper.CollisionDataPerShape.IsEmpty())
			{
				AddDefaultBoxShapeData(Wrapper);
			}

			Particle.GeometryHash = FChaosVisualDebuggerTrace::TraceImplicitObject(Geometry);
			Wrapper.GeometryHash = Particle.GeometryHash;
			Wrapper.MetadataId = TraceSourceMetadata(Track, Source, Object, Particle);
			Wrapper.MarkAsValid();

			FChaosVDScopedTLSBufferAccessor TLSDataBuffer;
			Chaos::VisualDebugger::WriteDataToBuffer(TLSDataBuffer.BufferRef, Wrapper);
			FChaosVisualDebuggerTrace::TraceBinaryData(TLSDataBuffer.BufferRef, FChaosVDParticleDataWrapper::WrapperTypeName);

			Particle.TracedFrameSerial = Track.FrameSerial;
			Track.TracedParticleIds.Add(Particle.ParticleId);
			++Track.Stats.ParticlesTraced;
		}

		FCadenceVDSourceParticle& FSourceParticles::FindOrAdd(const UObject& Object, int32 BodyParticleId)
		{
			FCadenceVDSourceParticle& Particle = Sources.FindOrAdd(TObjectKey<UObject>(&Object));
			if (BodyParticleId != INDEX_NONE)
			{
				Particle.ParticleId = BodyParticleId;
				return Particle;
			}
			if (Particle.SyntheticParticleId == INDEX_NONE)
			{
				Particle.SyntheticParticleId = GameThreadSyntheticParticleBase + NextSyntheticIndex++;
			}
			Particle.ParticleId = Particle.SyntheticParticleId;
			return Particle;
		}

		const FCadenceVDSourceParticle* FSourceParticles::Find(const UObject& Object) const
		{
			return Sources.Find(TObjectKey<UObject>(&Object));
		}

		FCadenceVDSourceParticle* FSourceParticles::Find(const UObject& Object)
		{
			return Sources.Find(TObjectKey<UObject>(&Object));
		}

		FName MakeSourceEntityName(const ICadenceStateSource& Source, const UObject& Object)
		{
			const FString SourceName = Source.GetDebugName();
			return SourceName.IsEmpty() ? Object.GetFName() : FName(SourceName);
		}

		void FSourceParticles::RemoveDeadSources()
		{
			for (TMap<TObjectKey<UObject>, FCadenceVDSourceParticle>::TIterator It = Sources.CreateIterator(); It; ++It)
			{
				if (It.Key().ResolveObjectPtr() == nullptr)
				{
					It.RemoveCurrent();
				}
			}
		}

		Chaos::FImplicitObject* FDefaultBoxGeometryCache::FindOrAdd(const FVector& HalfExtentCm)
		{
			const FIntVector Key(
				FMath::Max(1, FMath::RoundToInt(HalfExtentCm.X)),
				FMath::Max(1, FMath::RoundToInt(HalfExtentCm.Y)),
				FMath::Max(1, FMath::RoundToInt(HalfExtentCm.Z)));
			if (const Chaos::FImplicitObjectPtr* Found = Boxes.Find(Key))
			{
				return Found->GetReference();
			}
			const Chaos::FVec3 HalfExtent(Key.X, Key.Y, Key.Z);
			return Boxes.Add(Key, MakeImplicitObjectPtr<Chaos::FImplicitBox3>(-HalfExtent, HalfExtent)).GetReference();
		}

		int32 ResolveGameThreadParticleId(const FSourceParticles& Particles, uint64 FrameSerial, const TSet<int32>& TracedParticleIds, const ICadenceStateSource& Source, const UObject& Object,
			TFunctionRef<int32()> GetRecordsBodyParticleId)
		{
			const auto FindTracedParticleId = [&Particles, FrameSerial](const UObject& Key)
			{
				const FCadenceVDSourceParticle* Particle = Particles.Find(Key);
				return (Particle != nullptr && Particle->TracedFrameSerial == FrameSerial) ? Particle->ParticleId : static_cast<int32>(INDEX_NONE);
			};

			if (const int32 OwnParticleId = FindTracedParticleId(Object); OwnParticleId != INDEX_NONE)
			{
				return OwnParticleId;
			}
			if (const UObject* OwnerObject = Source.GetRecordsOwnerObjectForVD())
			{
				if (const int32 OwnerParticleId = FindTracedParticleId(*OwnerObject); OwnerParticleId != INDEX_NONE)
				{
					return OwnerParticleId;
				}
			}
			const int32 BodyParticleId = GetRecordsBodyParticleId();
			return (BodyParticleId != INDEX_NONE && TracedParticleIds.Contains(BodyParticleId)) ? BodyParticleId : static_cast<int32>(INDEX_NONE);
		}

		/**
		 * Pushes a track's context for one trace call. FChaosVDScopeContext pops unconditionally, but PushContext refuses once tracing has
		 * stopped, so that pop could take another owner's context off; this one pops only a context it saw land.
		 */
		struct FScopedTrackContext
		{
			FScopedTrackContext(int32 SolverId, int32 Attributes, const TSharedPtr<Chaos::VisualDebugger::FChaosVDOptionalDataChannel>& DataChannel)
			{
				FChaosVDThreadContext::Get().PushContext(MakeTrackContext(SolverId, Attributes, DataChannel));
				bPushed = IsTrackContextOnTop(SolverId);
			}

			~FScopedTrackContext()
			{
				if (bPushed)
				{
					FChaosVDThreadContext::Get().PopContext();
				}
			}

			FScopedTrackContext(const FScopedTrackContext&) = delete;
			FScopedTrackContext& operator=(const FScopedTrackContext&) = delete;

			bool bPushed = false;
		};
	}

	bool IsGameThreadTrackEnabled()
	{
		return FChaosVisualDebuggerTrace::IsTracing() && CVDDC_CadenceGameThread.IsValid() && CVDDC_CadenceGameThread->IsChannelEnabled();
	}

	int32 FrameNumberFromStamp(int64 EncodedStamp)
	{
		if (EncodedStamp < 0)
		{
			return INDEX_NONE;
		}
		const int64 Step = EncodedStamp >> UCadenceSubsystem::GetStampFractionBits();
		return Step <= static_cast<int64>(MAX_int32) ? static_cast<int32>(Step) : INDEX_NONE;
	}

	int32 GetOrCreateGameThreadSolverId(const UWorld& World)
	{
		return Private::FindOrAddTrackWithId(World).SolverId;
	}

	FString MakeGameThreadTrackName(const UWorld& World)
	{
		if (Private::IsServerWorld(World))
		{
			return FString::Printf(TEXT("Server GameThread | %s"), *World.GetMapName());
		}

		const FWorldContext* WorldContext = GEngine ? GEngine->GetWorldContextFromWorld(&World) : nullptr;
		const int32 PIEInstance = (WorldContext != nullptr && WorldContext->PIEInstance != INDEX_NONE) ? WorldContext->PIEInstance : 0;
		return FString::Printf(TEXT("Client GameThread %d | %s"), PIEInstance, *World.GetMapName());
	}

	bool IsRecordingForTest()
	{
		return FChaosVisualDebuggerTrace::IsTracing();
	}

	const FCadenceVDStats& GetStatsForTest(const UWorld& World)
	{
		static const FCadenceVDStats EmptyStats;
		const Private::FGameThreadTrack* Track = Private::FindTrack(World);
		return Track ? Track->Stats : EmptyStats;
	}

	void ResetStats(const UWorld& World)
	{
		if (Private::FGameThreadTrack* Track = Private::FindTrack(World))
		{
			Track->Stats = FCadenceVDStats();
		}
	}

	FCadenceVDFrameInfo* GetOpenFrameInfo(const UWorld& World)
	{
		if (!IsInGameThread() || Private::GOpenFrameTrack == nullptr || Private::GSuppressedFrameDepth > 0)
		{
			return nullptr;
		}
		return Private::FindTrack(World) == Private::GOpenFrameTrack ? &Private::GOpenFrameTrack->OpenFrameInfo : nullptr;
	}

	float MaxSlotCorrection(const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned, FString& OutObjectName)
	{
		OutObjectName.Reset();

		TMap<TWeakObjectPtr<UObject>, FVector> AlignedPositions;
		AlignedPositions.Reserve(Aligned.Num());
		for (const FCadenceTrackedState& Tracked : Aligned)
		{
			AlignedPositions.Add(Tracked.Object, Tracked.State.X);
		}

		float MaxCm = 0.0f;
		for (const FCadenceTrackedState& Tracked : Predicted)
		{
			const FVector* AlignedPosition = AlignedPositions.Find(Tracked.Object);
			if (AlignedPosition == nullptr)
			{
				continue;
			}
			const float Cm = static_cast<float>(FVector::Dist(Tracked.State.X, *AlignedPosition));
			if (Cm > MaxCm)
			{
				MaxCm = Cm;
				OutObjectName = GetNameSafe(Tracked.Object.Get());
			}
		}
		return MaxCm;
	}

	void SetAlignmentStepOutcome(const UWorld& World, bool bSkipped, const TArray<FCadenceTrackedState>& Predicted, const TArray<FCadenceTrackedState>& Aligned)
	{
		FCadenceVDFrameInfo* FrameInfo = GetOpenFrameInfo(World);
		if (FrameInfo == nullptr || FrameInfo->ResimKind != FCadenceVDFrameInfo::ResimKindAlignmentStep)
		{
			return;
		}
		FrameInfo->bResimSkipped = bSkipped;
		FrameInfo->MaxSlotCorrectionCm = MaxSlotCorrection(Predicted, Aligned, FrameInfo->MaxSlotCorrectionObject);
	}

	FScopedGameThreadFrame::FScopedGameThreadFrame(const UWorld& InWorld, int64 EncodedStamp, EGameThreadFrameKind Kind)
	{
		if (!IsGameThreadTrackEnabled())
		{
			return;
		}

		check(IsInGameThread());
		LLM_SCOPE_BYTAG(Cadence_VisualDebugger);

		Private::FGameThreadTrack& Track = Private::FindOrAddTrackWithId(InWorld);
		if (Private::GOpenFrameSolverId != INDEX_NONE)
		{
			bSuppressed = true;
			++Private::GSuppressedFrameDepth;

			/** A resim inside its own engine frame's forward frame is the ordering the frame driver must never produce; the spec asserts the count is 0. */
			if (Kind != EGameThreadFrameKind::Forward && Private::GOpenFrameKind == EGameThreadFrameKind::Forward)
			{
				++Track.Stats.ForwardFrameOpenDuringResim;
				return;
			}
			ensureMsgf(false, TEXT("A Cadence game-thread CVD frame was opened inside another (track %d); frames do not nest, so this one is not traced."), Private::GOpenFrameSolverId);
			return;
		}

		World = &InWorld;
		if (Track.TrackName.IsEmpty())
		{
			Track.TrackName = MakeGameThreadTrackName(InWorld);
		}
		SolverId = Track.SolverId;
		Attributes = Kind != EGameThreadFrameKind::Forward ? static_cast<int32>(EChaosVDContextAttributes::Resimulated) : 0;

		const int32 FrameNumber = FrameNumberFromStamp(EncodedStamp);
		/** Only a stamp that has a value but no frame number (a step past int32 or a negative stamp other than INDEX_NONE) is a bug; INDEX_NONE is the expected "no offset yet" stamp, so the ensure only reports and its return value is not used. */
		ensureMsgf(FrameNumber != INDEX_NONE || EncodedStamp == INDEX_NONE, TEXT("Cadence stamp %lld has no CVD frame number; the game-thread frame is traced without one."), EncodedStamp);

		/** The start pushes the context when it traces; it comes straight back off so the frame's body runs under the context it had before. */
		FChaosVisualDebuggerTrace::TraceSolverFrameStart(Private::MakeTrackContext(SolverId, Attributes, CVDDC_CadenceGameThread), Track.TrackName, FrameNumber);
		bOpened = Private::IsTrackContextOnTop(SolverId);
		if (!bOpened)
		{
			++Track.Stats.FramesDroppedNotTracing;
			return;
		}
		FChaosVDThreadContext::Get().PopContext();

		Private::GOpenFrameSolverId = SolverId;
		Private::GOpenFrameAttributes = Attributes;
		Private::GOpenFrameKind = Kind;
		Private::GOpenFrameTrack = &Track;
		++Track.FrameSerial;
		Track.OpenFrameInfo = Private::MakeFrameInfo(InWorld, SolverId, EncodedStamp, Kind);
		Track.Stats.LastFrameNumber = FrameNumber;
		Track.Stats.RecentFrames[Track.Stats.TracedFrames % FCadenceVDStats::MaxRecentFrames] = FCadenceVDTracedFrame{ Kind, FrameNumber };
		++Track.Stats.TracedFrames;
		switch (Kind)
		{
		case EGameThreadFrameKind::ResimFrame:
			++Track.Stats.ResimFrames;
			break;
		case EGameThreadFrameKind::AlignmentStep:
			++Track.Stats.AlignmentStepFrames;
			break;
		default:
			++Track.Stats.ForwardFrames;
			break;
		}

		/** After the start: the viewer drops an offset for a solver id it has not seen a frame of yet. */
		FGuid SessionGuid;
		FGuid TraceGuid;
		const bool bConnected = FTraceAuxiliary::IsConnected(SessionGuid, TraceGuid);
		if (!bConnected || TraceGuid != Track.TickOffsetTraceGuid)
		{
			CVD_TRACE_NETWORK_TICK_OFFSET(0, SolverId);
			Track.TickOffsetTraceGuid = TraceGuid;
			++Track.RecordingGeneration;
		}

		/** Once the frame is open, so the raises of the frame that binds the input records' sources are recorded too. */
		Private::BeginGameThreadFrameRecords(InWorld);
	}

	FScopedGameThreadFrame::~FScopedGameThreadFrame()
	{
		if (bSuppressed)
		{
			--Private::GSuppressedFrameDepth;
		}
		if (!bOpened)
		{
			return;
		}

		LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
		/** A frame whose driver traced no particles (an alignment step, a replay without a state cache) traces them now, while it is still open: the viewer deactivates a particle a keyframe does not trace. */
		Private::FGameThreadTrack* Track = Private::FindTrack(*World);
		if (Track != nullptr && Track->ParticlesFrameSerial != Track->FrameSerial)
		{
			if (const UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(World))
			{
				TraceTrackedSourceParticles(*World, *Cache);
			}
		}

		Private::GOpenFrameSolverId = INDEX_NONE;
		Private::GOpenFrameAttributes = 0;
		Private::GOpenFrameKind = EGameThreadFrameKind::Forward;
		Private::GOpenFrameTrack = nullptr;

		if (Track == nullptr)
		{
			return;
		}

		/** Before the tracing check: the frame's buffered raises are cleared whether or not they can still be traced. */
		EndGameThreadFrameRecords(*World, Track->OpenFrameInfo);

		if (!FChaosVisualDebuggerTrace::IsTracing())
		{
			++Track->Stats.FramesDroppedNotTracing;
			return;
		}

		/** Before the next frame start, which is what ends this frame in the viewer, so the editor's processor files the info under this frame. */
		if (CVDDC_CadenceGameThread->IsChannelEnabled())
		{
			FCadenceVDFrameInfo& FrameInfo = Track->OpenFrameInfo;
			FrameInfo.MarkAsValid();
			FChaosVDScopedTLSBufferAccessor TLSDataBuffer;
			Chaos::VisualDebugger::WriteDataToBuffer(TLSDataBuffer.BufferRef, FrameInfo);
			FChaosVisualDebuggerTrace::TraceBinaryData(TLSDataBuffer.BufferRef, FCadenceVDFrameInfo::WrapperTypeName);

			++Track->Stats.FrameInfos;
			if (FrameInfo.bResimulated)
			{
				++Track->Stats.ResimulatedFrameInfos;
			}
			Track->Stats.FrameInfoPhysicsSteps += FrameInfo.PhysicsStepsDispatched;
			Track->Stats.LastFrameInfo = FrameInfo;
		}
	}

	int32 GetBodyParticleId(const FBodyInstance* Body)
	{
		if (Body == nullptr || !Body->IsValidBodyInstance())
		{
			return INDEX_NONE;
		}
		const Chaos::FSingleParticlePhysicsProxy* Proxy = Body->GetPhysicsActor();
		return Proxy ? Proxy->GetGameThreadAPI().UniqueIdx().Idx : INDEX_NONE;
	}

	const FBodyInstance* FindRecordsBody(const ICadenceStateSource& Source, bool* bOutBodyIsBelow)
	{
		check(IsInGameThread());
		if (bOutBodyIsBelow != nullptr)
		{
			*bOutBodyIsBelow = false;
		}

		/** Game thread only, reused so a recording frame allocates nothing per source. */
		static TArray<FBodyInstance*> SourceBodies;
		SourceBodies.Reset();
		Source.GetPhysicsBodies_GameThread(SourceBodies);
		const FBodyInstance* FirstBody = nullptr;
		for (const FBodyInstance* Body : SourceBodies)
		{
			if (GetBodyParticleId(Body) == INDEX_NONE)
			{
				continue;
			}

			/** An actor reports its primitives in component order, so its root's body is looked for rather than taken first. */
			const UPrimitiveComponent* OwnerComponent = Body->OwnerComponent.Get();
			const AActor* Actor = OwnerComponent ? OwnerComponent->GetOwner() : nullptr;
			if (Actor != nullptr && Actor->GetRootComponent() == OwnerComponent)
			{
				return Body;
			}
			if (FirstBody == nullptr)
			{
				FirstBody = Body;
			}
		}
		if (FirstBody != nullptr)
		{
			return FirstBody;
		}

		const FBodyInstance* BodyBelow = Source.FindRecordsPhysicsBodyForVD();
		if (GetBodyParticleId(BodyBelow) == INDEX_NONE)
		{
			return nullptr;
		}
		if (bOutBodyIsBelow != nullptr)
		{
			*bOutBodyIsBelow = true;
		}
		return BodyBelow;
	}

	int32 GetGameThreadParticleId(const UWorld& World, const ICadenceStateSource& Source, const UObject& Object)
	{
		const Private::FGameThreadTrack* Track = Private::FindTrack(World);
		if (Track == nullptr || Track->ParticlesFrameSerial != Track->FrameSerial || Track->TracedParticleIds.IsEmpty())
		{
			return INDEX_NONE;
		}
		return Private::ResolveGameThreadParticleId(Track->Particles, Track->FrameSerial, Track->TracedParticleIds, Source, Object, [&Source]()
		{
			return GetBodyParticleId(FindRecordsBody(Source));
		});
	}

	FName GetGameThreadEntityName(const UWorld& World, const ICadenceStateSource& Source, const UObject& Object)
	{
		Private::FGameThreadTrack* Track = Private::FindTrack(World);
		Private::FCadenceVDSourceParticle* Particle = Track != nullptr ? Track->Particles.Find(Object) : nullptr;
		if (Particle == nullptr)
		{
			return NAME_None;
		}
		if (Particle->EntityName.IsNone())
		{
			Particle->EntityName = Private::MakeSourceEntityName(Source, Object);
		}
		return Particle->EntityName;
	}

	void TraceTrackedSourceParticles(const UWorld& World, const UCadenceStateCacheSubsystem& Cache)
	{
		if (!IsInGameThread() || Private::GOpenFrameSolverId == INDEX_NONE || Private::GSuppressedFrameDepth > 0 || !IsGameThreadTrackEnabled())
		{
			return;
		}

		/** The particles belong to the open frame, which must be World's own. */
		Private::FGameThreadTrack* Track = Private::FindTrack(World);
		if (Track == nullptr || Track != Private::GOpenFrameTrack)
		{
			return;
		}

		LLM_SCOPE_BYTAG(Cadence_VisualDebugger);
		if (Track->ParticlesFrameSerial != Track->FrameSerial)
		{
			Track->ParticlesFrameSerial = Track->FrameSerial;
			Track->TracedParticleIds.Reset();
			Track->Particles.RemoveDeadSources();
		}
		/** Sources drawn from a body found below them go last, so a tracked child keeps its own body's index and its parent yields it. Game thread only, reused. */
		struct FDeferredSource
		{
			const ICadenceStateSource* Source = nullptr;
			const UObject* Object = nullptr;
			FTransform Pose;
			const FBodyInstance* Body = nullptr;
		};
		static TArray<FDeferredSource> Deferred;
		Deferred.Reset();
		Cache.ForEachTrackedSourceForVD([Track](const ICadenceStateSource& Source, const UObject& Object)
		{
			FTransform Pose;
			if (!Private::GetSourcePose(Source, Pose))
			{
				++Track->Stats.SourcesWithoutPose;
				return;
			}
			bool bBodyIsBelow = false;
			const FBodyInstance* Body = FindRecordsBody(Source, &bBodyIsBelow);
			if (Body != nullptr && !bBodyIsBelow)
			{
				Private::TraceSourceParticle(*Track, Source, Object, Pose, Body);
				return;
			}
			Deferred.Add(FDeferredSource{ &Source, &Object, Pose, Body });
		});
		for (const FDeferredSource& Pending : Deferred)
		{
			Private::TraceSourceParticle(*Track, *Pending.Source, *Pending.Object, Pending.Pose, Pending.Body);
		}
		Deferred.Reset();
	}

	FScopedGameThreadStage::FScopedGameThreadStage(const TCHAR* StageName)
	{
		if (!IsInGameThread() || Private::GOpenFrameSolverId == INDEX_NONE || Private::GSuppressedFrameDepth > 0)
		{
			return;
		}

		SolverId = Private::GOpenFrameSolverId;
		Attributes = Private::GOpenFrameAttributes;
		const Private::FScopedTrackContext TrackContext(SolverId, Attributes, CVDDC_CadenceGameThread);
		if (TrackContext.bPushed && CVDDC_CadenceGameThread->IsChannelEnabled())
		{
			FChaosVisualDebuggerTrace::TraceSolverStepStart(StageName);
			bStarted = true;
			if (const int32 StageIndex = Private::FindStageNameIndex(StageName); StageIndex != INDEX_NONE && Private::GOpenFrameTrack != nullptr)
			{
				++Private::GOpenFrameTrack->Stats.StageCounts[StageIndex];
			}
		}
	}

	FScopedGameThreadStage::~FScopedGameThreadStage()
	{
		if (!bStarted)
		{
			return;
		}

		/** Under the default channel, which cannot be switched off: a stage left open would make the frame's next stage nest in the viewer. */
		const Private::FScopedTrackContext TrackContext(SolverId, Attributes, CVDDC_Default);
		if (TrackContext.bPushed)
		{
			FChaosVisualDebuggerTrace::TraceSolverStepEnd();
		}
	}
}

#undef LOCTEXT_NAMESPACE

#endif // WITH_CHAOS_VISUAL_DEBUGGER
