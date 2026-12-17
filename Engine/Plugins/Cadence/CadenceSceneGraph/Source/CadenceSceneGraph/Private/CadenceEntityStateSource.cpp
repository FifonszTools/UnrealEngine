// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceEntityStateSource.h"

#include "CadencePredictsTickSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/World.h"
#include "EntityVerseEngineSubsystem.h"
#include "HAL/IConsoleManager.h"
#include "IVersePredictsModule.h"
#include "Net/Iris/ReplicationSystem/EngineReplicationBridge.h"
#include "Net/Iris/ReplicationSystem/ReplicationSystemUtil.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "SimulationEntity.h"
#include "UObject/Class.h"
#include "UObject/CoreNet.h"
#include "UObject/Package.h"
#include "Utils/ContentScopeRepository.h"
#include "VerseVM/VVMContentScope.h"

static bool GEnableExternalPoseCache = true;
static FAutoConsoleVariableRef CVarEnableExternalPoseCache(TEXT("cadence.ExternalPoseCache"), GEnableExternalPoseCache,
	TEXT("A pawn root its CMC moves on a client records, per frame, the poses its <predicts> phases read and, on the owning client, the CMC move they belong to: ")
	TEXT("a resim poses it per phase as it read, and on the owning client a CMC correction shifts the recorded poses onto the corrected moves."),
	ECVF_Default);

namespace
{
	constexpr uint8 MovementSlotVersion = 1;

	enum EMovementSlotFlags : uint8
	{
		MovementSlotHasMoveKey = 1 << 0,
		MovementSlotDiscontinuous = 1 << 1,
	};

	// Mapping selects the first slot at or past the server instant; contiguous stamped history normally brackets it with the preceding slot. Stop if history cannot bracket it.
	constexpr int32 MaxAlignmentStepSlotsBack = 8;
	/** How far back a part of a resimulated step looks for the capture before its instant: captures are sparser than frames on a fast client. */
	constexpr uint64 MaxPartStepFramesBack = 64;

	/** Whether this copy of the component replicates its local transform: DisableTransformReplication deactivates that one property in the object's custom condition state, and the component deactivates no other. A client's copy knows only what was called on it. */
	bool ReplicatesLocalTransform(const verse::transform_component& TransformComponent)
	{
		UClass* Class = TransformComponent.GetClass();
		Class->SetUpRuntimeReplicationData();
		FCustomPropertyConditionState ConditionState(Class->ClassReps.Num());
		static_cast<const UObject&>(TransformComponent).GetReplicatedCustomConditionState(ConditionState);
		for (int32 RepIndex = 0; RepIndex < ConditionState.GetNumProperties(); ++RepIndex)
		{
			if (!ConditionState.GetActiveState(static_cast<uint16>(RepIndex)))
			{
				return false;
			}
		}
		return true;
	}

	void WriteOptionalKey(FArchive& Ar, const TOptional<double>& Key)
	{
		uint8 bHasKey = Key.IsSet() ? 1 : 0;
		Ar << bHasKey;
		if (bHasKey)
		{
			double Value = *Key;
			Ar << Value;
		}
	}

	TOptional<double> ReadOptionalKey(FArchive& Ar)
	{
		uint8 bHasKey = 0;
		Ar << bHasKey;
		if (bHasKey == 0)
		{
			return {};
		}
		double Value = 0.0;
		Ar << Value;
		return Value;
	}

	// Identity, the common case, costs one byte.
	void WriteDependent(FArchive& Ar, const FTransform& Dependent)
	{
		uint8 bHasDependent = Dependent.Equals(FTransform::Identity) ? 0 : 1;
		Ar << bHasDependent;
		if (bHasDependent)
		{
			FVector Location = Dependent.GetLocation();
			FQuat Rotation = Dependent.GetRotation();
			FVector Scale = Dependent.GetScale3D();
			Ar << Location << Rotation << Scale;
		}
	}

	FTransform ReadDependent(FArchive& Ar)
	{
		uint8 bHasDependent = 0;
		Ar << bHasDependent;
		if (bHasDependent == 0)
		{
			return FTransform::Identity;
		}
		FVector Location;
		FQuat Rotation;
		FVector Scale;
		Ar << Location << Rotation << Scale;
		return FTransform(Rotation, Location, Scale);
	}

	// Applies a world-space shift to a pose that was relative to Dependent when sampled.
	void ShiftLocalPose(const FTransform& Dependent, const FVector& Translation, const FQuat& Rotation, FVector& Location, FQuat& LocalRotation)
	{
		FTransform Global = FTransform(LocalRotation, Location) * Dependent;
		Global.SetLocation(Global.GetLocation() + Translation);
		Global.SetRotation((Rotation * Global.GetRotation()).GetNormalized());
		const FTransform Local = Global.GetRelativeTransform(Dependent);
		Location = Local.GetLocation();
		LocalRotation = Local.GetRotation();
	}

}

void FCadenceEntityTransformStateSource::FMovementSlot::Write(TArray<uint8>& OutBytes) const
{
	OutBytes.Reset();
	FMemoryWriter Writer(OutBytes);

	uint8 Version = MovementSlotVersion;
	Writer << Version;

	uint8 Flags = static_cast<uint8>((MoveKey.IsSet() ? MovementSlotHasMoveKey : 0) | (bDiscontinuous ? MovementSlotDiscontinuous : 0));
	Writer << Flags;
	if (MoveKey.IsSet())
	{
		double Key = *MoveKey;
		Writer << Key;
	}

	FVector Location = PredictedLocation;
	FQuat Rotation = PredictedRotation;
	Writer << Location << Rotation;
	WriteDependent(Writer, Dependent);

	uint8 NumPhasePoses = static_cast<uint8>(FMath::Min(PhasePoses.Num(), 255));
	Writer << NumPhasePoses;
	for (int32 Index = 0; Index < NumPhasePoses; ++Index)
	{
		const FMovementPose& Pose = PhasePoses[Index];
		uint8 Phase = static_cast<uint8>(Pose.Phase);
		FVector PoseLocation = Pose.Location;
		FQuat PoseRotation = Pose.Rotation;
		Writer << Phase << PoseLocation << PoseRotation;
		WriteDependent(Writer, Pose.Dependent);
		WriteOptionalKey(Writer, Pose.MoveKey);
	}
}

bool FCadenceEntityTransformStateSource::FMovementSlot::Read(TConstArrayView<uint8> Bytes)
{
	*this = FMovementSlot();
	if (Bytes.IsEmpty())
	{
		return false;
	}

	FMemoryReaderView Reader(Bytes);
	uint8 Version = 0;
	Reader << Version;
	if (Version != MovementSlotVersion)
	{
		return false;
	}

	uint8 Flags = 0;
	Reader << Flags;
	if (Flags & MovementSlotHasMoveKey)
	{
		double Key = 0.0;
		Reader << Key;
		MoveKey = Key;
	}
	bDiscontinuous = (Flags & MovementSlotDiscontinuous) != 0;

	Reader << PredictedLocation << PredictedRotation;
	Dependent = ReadDependent(Reader);

	uint8 NumPhasePoses = 0;
	Reader << NumPhasePoses;
	PhasePoses.Reserve(NumPhasePoses);
	for (int32 Index = 0; Index < NumPhasePoses && !Reader.IsError(); ++Index)
	{
		FMovementPose& Pose = PhasePoses.AddDefaulted_GetRef();
		uint8 Phase = 0;
		Reader << Phase << Pose.Location << Pose.Rotation;
		Pose.Phase = static_cast<ETickingGroup>(Phase);
		Pose.Dependent = ReadDependent(Reader);
		Pose.MoveKey = ReadOptionalKey(Reader);
	}

	if (Reader.IsError())
	{
		*this = FMovementSlot();
		return false;
	}
	return true;
}

FCadenceEntityTransformStateSource::FCadenceEntityTransformStateSource(verse::transform_component* InTransform, verse::possessable_component* InPossessable)
	: Transform(InTransform)
	, Possessable(InPossessable)
{
	ResolveMovement();
}

FCadenceEntityTransformStateSource::~FCadenceEntityTransformStateSource()
{
	if (UCadencePredictsTickSubsystem* PredictsTick = Movement ? Movement->PredictsTick.Get() : nullptr)
	{
		PredictsTick->OnPhaseHandlersBegin().Remove(Movement->PhaseHandlersBeginHandle);
		PredictsTick->OnPhaseHandlersEnd().Remove(Movement->PhaseHandlersEndHandle);
	}
}

void FCadenceEntityTransformStateSource::ResolveMovement() const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	const UWorld* World = TransformComponent ? TransformComponent->GetWorld() : nullptr;
	if (Movement || World == nullptr || !World->IsNetMode(NM_Client))
	{
		return;
	}
	/** A resimulated frame makes no pawn of an entity: the lookup waits for the next forward capture. */
	if (UCadenceSubsystem::IsResimulatingFrame(World))
	{
		return;
	}

	const verse::entity* Entity = TransformComponent->GetEntity();
	TUniquePtr<FCadenceCharacterMovementPredictor> Predictor = Entity ? FCadenceCharacterMovementPredictor::Create(*Entity) : nullptr;
	if (!Predictor)
	{
		return;
	}

	Movement = MakeUnique<FMovementTracking>();
	Movement->Predictor = MoveTemp(Predictor);
	Movement->Predictor->OnCorrectionApplied.BindRaw(this, &FCadenceEntityTransformStateSource::HandleCorrectionApplied);
	if (UCadencePredictsTickSubsystem* PredictsTick = World->GetSubsystem<UCadencePredictsTickSubsystem>())
	{
		Movement->PredictsTick = PredictsTick;
		Movement->PhaseHandlersBeginHandle = PredictsTick->OnPhaseHandlersBegin().AddRaw(this, &FCadenceEntityTransformStateSource::HandlePhaseHandlersBegin);
		Movement->PhaseHandlersEndHandle = PredictsTick->OnPhaseHandlersEnd().AddRaw(this, &FCadenceEntityTransformStateSource::HandlePhaseHandlersEnd);
	}
}

bool FCadenceEntityTransformStateSource::IsServerStateInFlight_GameThread() const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	return TransformComponent != nullptr && VersePredicts().ClientIsStateInFlight(*TransformComponent);
}

ECadenceServerSends FCadenceEntityTransformStateSource::GetServerSends_GameThread() const
{
	ResolveMovement();
	const verse::transform_component* TransformComponent = Transform.Get();
	const UWorld* World = TransformComponent ? TransformComponent->GetWorld() : nullptr;
	if (World == nullptr)
	{
		return ECadenceServerSends::Unknown;
	}
	/** A pawn root its movement component places, and a transform whose replication is switched off on this copy, stand where no state the server sent put them: none the cache holds is the server's to deliver again. */
	if (Movement || !ReplicatesLocalTransform(*TransformComponent))
	{
		return ECadenceServerSends::Never;
	}
	/** With the server frame stamp off on this client (SceneGraph.Transform.AllowServerFrameStamp 0) no replicated transform reaches Cadence: the one it holds is not the server's newest, and none is delivered again. */
	static const IConsoleVariable* StampCVar = nullptr;
	StampCVar = (StampCVar != nullptr) ? StampCVar : IConsoleManager::Get().FindConsoleVariable(TEXT("SceneGraph.Transform.AllowServerFrameStamp"));
	if (StampCVar != nullptr && !StampCVar->GetBool())
	{
		return ECadenceServerSends::Never;
	}
	/** One that is no replicated object on this client, as the transform of an actor's root entity, is sent by nothing this source can see. */
	const UEngineReplicationBridge* Bridge = UE::Net::FReplicationSystemUtil::GetEngineReplicationBridge(World);
	return (Bridge != nullptr && Bridge->GetReplicatedRefHandle(TransformComponent).IsValid()) ? ECadenceServerSends::OnChange : ECadenceServerSends::Unknown;
}

void FCadenceEntityTransformStateSource::RestoreDependentTransform_GameThread(const FCadenceDependentTransform* Dependent)
{
	verse::transform_component* TransformComponent = Transform.Get();
	verse::entity* Entity = TransformComponent ? TransformComponent->GetEntity() : nullptr;
	if (Entity == nullptr || !UE::FTransformResimulationUtils::ResimulatesEntityOrigins())
	{
		return;
	}
	if (!ReplicatedOriginProxy.IsSet())
	{
		ReplicatedOriginProxy.Emplace(UE::FTransformResimulationUtils::GetOriginProxy(*TransformComponent));
	}
	UObject* Replicated = ReplicatedOriginProxy->Get();

	UObject* OriginProxy = nullptr;
	if (Dependent == nullptr)
	{
		// A record of none tells no more than that the capture followed no entity origin: anything else replication left stays in place.
		OriginProxy = Cast<verse::origin_proxy>(Replicated) == nullptr ? Replicated : nullptr;
	}
	else
	{
		verse::entity* OriginEntity = Cast<verse::entity>(Dependent->Object.Get());
		// An entity out of its scene is read through the proxy's fallback transform, as one that is gone.
		if (OriginEntity != nullptr && !OriginEntity->IsInitialized())
		{
			OriginEntity = nullptr;
		}
		if (Replicated != nullptr && OriginEntity != nullptr && Dependent->Tag == GetTypeHash(FObjectKey(Replicated)))
		{
			OriginProxy = Replicated;
		}
		else
		{
			// The entity of an entity_origin_proxy is set once, so one that follows another entity than the capture did is replaced.
			if (!ResimulatedOriginProxy.IsValid() || ResimulatedOriginProxy->GetEntity() != OriginEntity)
			{
				UContentScopeRepository::FScopeGuard ScopeGuard(UEntityVerseEngineSubsystem::Get()->GetContentScopeRepository(), ASimulationEntity::GetEntityOwner(Entity));
				// Under no entity: the proxy never replicates.
				// One kept between resimulations must hold nothing of the transform's entity or of its world.
				ResimulatedOriginProxy.Reset(NewObject<verse::entity_origin_proxy>(GetTransientPackage(), NAME_None, verse::GetInstantiationFlags() | RF_Transient));
				if (OriginEntity != nullptr)
				{
					ResimulatedOriginProxy->SetEntity(TNonNullPtr<verse::entity>(OriginEntity));
				}
			}
			ResimulatedOriginProxy->SetFallbackFTransform(Dependent->Transform);
			OriginProxy = ResimulatedOriginProxy.Get();
		}
	}
	UE::FTransformResimulationUtils::SetOriginProxy(*TransformComponent, OriginProxy);
}

void FCadenceEntityTransformStateSource::RestoreLiveDependentTransform_GameThread()
{
	verse::transform_component* TransformComponent = Transform.Get();
	if (TransformComponent != nullptr && ReplicatedOriginProxy.IsSet())
	{
		UE::FTransformResimulationUtils::SetOriginProxy(*TransformComponent, ReplicatedOriginProxy->Get());
	}
	ReplicatedOriginProxy.Reset();
	// A proxy with no entity stays for the next resimulation.
	// One on an entity goes, so that no proxy holds an entity between resimulations.
	if (ResimulatedOriginProxy.IsValid() && ResimulatedOriginProxy->GetEntity() != nullptr)
	{
		ResimulatedOriginProxy.Reset();
	}
}

bool FCadenceEntityTransformStateSource::HasActiveMovementBinding() const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	/** For a simulated proxy as for the owning client: its root moves outside predicted code too, when a movement update lands or smoothing plays it out. */
	return Movement && TransformComponent && Movement->Predictor->IsMovingRoot(*TransformComponent);
}

bool FCadenceEntityTransformStateSource::IsRecordingMovement() const
{
	return GEnableExternalPoseCache && HasActiveMovementBinding();
}

void FCadenceEntityTransformStateSource::SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const
{
	ResolveMovement();

	const verse::transform_component* TransformComponent = Transform.Get();
	// While a client loads a new level, the old pawn's transform component can be outside any world for a frame.
	const UWorld* World = TransformComponent ? TransformComponent->GetWorld() : nullptr;
	if (World == nullptr || !IsRecordingMovement())
	{
		if (Movement)
		{
			Movement->PendingPhasePoses.Reset();
			Movement->LastCapturedLocation.Reset();
			Movement->LastCapturedFrame = TNumericLimits<uint64>::Max();
		}
		return;
	}

	FMovementSlot Slot;
	Slot.MoveKey = Movement->Predictor->GetMoveKey();
	const FTransform Predicted = Movement->Predictor->GetPredictedPose();
	Slot.PredictedLocation = Predicted.GetLocation();
	Slot.PredictedRotation = Predicted.GetRotation();
	Slot.Dependent = TransformComponent->GetDependentTransform();

	const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(World);
	/** A root this client does not predict travels where its entity does: its capsule jumps at each movement update, which smoothing plays out on the entity. */
	const FVector TravelLocation = Slot.MoveKey.IsSet() ? Slot.PredictedLocation : TransformComponent->GetGlobalFTransformUntracked().GetLocation();
	Slot.bDiscontinuous = !Movement->LastCapturedLocation.IsSet();
	if (Movement->LastCapturedLocation.IsSet())
	{
		Slot.bDiscontinuous = FVector::Distance(TravelLocation, *Movement->LastCapturedLocation) > Movement->Predictor->GetMaxTravel(World->GetDeltaSeconds());
	}
	Movement->LastCapturedLocation = TravelLocation;
	Movement->LastCapturedFrame = Frame + 1;

	if (Movement->PendingFrame == Frame)
	{
		Slot.PhasePoses = MoveTemp(Movement->PendingPhasePoses);
	}
	Movement->PendingPhasePoses.Reset();

	Slot.Write(OutBytes);
}

void FCadenceEntityTransformStateSource::HandlePhaseHandlersBegin(ETickingGroup Phase) const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	const UWorld* World = TransformComponent ? TransformComponent->GetWorld() : nullptr;
	const UCadenceSubsystem* Cadence = World ? World->GetSubsystem<UCadenceSubsystem>() : nullptr;
	if (Cadence == nullptr || !IsRecordingMovement())
	{
		return;
	}

	if (Cadence->IsAlignmentStepActive())
	{
		// The step's handlers read the pose at the server's instant; HandlePhaseHandlersEnd puts the pose the phase found back.
		if (!Movement->AlignmentStepEntryPose.IsSet())
		{
			const FTransform Local = TransformComponent->GetLocalFTransform();
			FMovementPose& Entry = Movement->AlignmentStepEntryPose.Emplace();
			Entry.Location = Local.GetLocation();
			Entry.Rotation = Local.GetRotation();
		}
		if (!PoseAlignmentStep())
		{
			Movement->AlignmentStepEntryPose.Reset();
		}
	}
	else if (UCadenceSubsystem::IsResimulatingFrame(World))
	{
		PoseResimulatedPhase(Phase);
	}
	else
	{
		const uint64 Frame = Cadence->GetCadenceFrameNumber();
		if (Movement->PendingFrame != Frame)
		{
			Movement->PendingPhasePoses.Reset();
			Movement->PendingFrame = Frame;
		}

		const FTransform Local = TransformComponent->GetLocalFTransform();
		FMovementPose Pose;
		Pose.Phase = Phase;
		Pose.Location = Local.GetLocation();
		Pose.Rotation = Local.GetRotation();
		Pose.Dependent = TransformComponent->GetDependentTransform();
		Pose.MoveKey = Movement->Predictor->GetMoveKey();

		// The move has to match too, since a correction can shift the poses of two moves differently.
		const FMovementPose* Previous = Movement->PendingPhasePoses.IsEmpty() ? nullptr : &Movement->PendingPhasePoses.Last();
		if (Previous == nullptr || !Previous->Location.Equals(Pose.Location) || !Previous->Rotation.Equals(Pose.Rotation) || !Previous->Dependent.Equals(Pose.Dependent)
			|| Previous->MoveKey != Pose.MoveKey)
		{
			Movement->PendingPhasePoses.Add(Pose);
		}
	}
}

// Keyed to the saved pose alone: whatever gates changed while the handlers ran, a pose that was moved for the step goes back.
void FCadenceEntityTransformStateSource::HandlePhaseHandlersEnd(ETickingGroup Phase) const
{
	if (Movement && Movement->AlignmentStepEntryPose.IsSet())
	{
		SetLocalPose(Movement->AlignmentStepEntryPose->Location, Movement->AlignmentStepEntryPose->Rotation);
		Movement->AlignmentStepEntryPose.Reset();
	}
}

// Frame F's phase poses sit in slot F + 1, the slot its capture wrote. A phase with no pose of its own keeps the latest earlier one; the frame's start came from slot F.
void FCadenceEntityTransformStateSource::PoseResimulatedPhase(ETickingGroup Phase) const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	const UWorld* World = TransformComponent->GetWorld();
	const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(World);
	/** A part that ends at a server's instant reads the pose at that instant, between the captures either side of it, as the alignment step's handlers do; the part that ends the step reads the phase's. */
	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	const double PartEndInstant = (Cadence != nullptr) ? Cadence->GetResimulatedPartEndInstant() : -1.0;
	const UCadenceStateCacheSubsystem* PartStateCache = (PartEndInstant >= 0.0) ? UCadenceStateCacheSubsystem::GetActiveFor(World) : nullptr;
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(World);
	if (PartStateCache != nullptr && StepSeconds > 0.0)
	{
		/** The capture the step ends in, and the newest one at or before the instant: a frame without a capture of its own reads the one after it, so each is found by its own frame. */
		const uint64 AfterFrame = PartStateCache->SnapToCaptureFrame(Frame + 1);
		const FCadenceFrameMeta* AfterMeta = PartStateCache->FindFrameMeta(AfterFrame);
		const bool bAfterStamped = AfterMeta != nullptr && AfterMeta->ServerStamp != INDEX_NONE;
		/** The live slot is stamped only when its frame ends: until then its instant is its frame's start plus that frame's length, as the alignment step reads it. */
		const FCadenceFrameMeta* AfterStartMeta = (!bAfterStamped && AfterFrame > 0) ? PartStateCache->FindFrameMeta(AfterFrame - 1) : nullptr;
		const bool bAfterInstantKnown = bAfterStamped || (AfterStartMeta != nullptr && AfterStartMeta->ServerStamp != INDEX_NONE);
		FCadenceSourceState Before;
		double BeforeInstant = 0.0;
		bool bBracketed = false;
		for (uint64 Back = 0; Back <= MaxPartStepFramesBack && Back <= Frame && !bBracketed; ++Back)
		{
			const uint64 BeforeFrame = Frame - Back;
			const FCadenceFrameMeta* Meta = PartStateCache->FindFrameMeta(BeforeFrame);
			if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE)
			{
				break;
			}
			BeforeInstant = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
			bBracketed = BeforeInstant <= PartEndInstant && PartStateCache->SnapToCaptureFrame(BeforeFrame) == BeforeFrame && PartStateCache->ReadCapturedState(TransformComponent, BeforeFrame, Before);
		}
		FCadenceSourceState After;
		if (bBracketed && bAfterInstantKnown && PartStateCache->ReadCapturedState(TransformComponent, AfterFrame, After))
		{
			const double AfterInstant = bAfterStamped
				? static_cast<double>(AfterMeta->ServerStamp) + AfterMeta->CarrySeconds / StepSeconds
				: static_cast<double>(AfterStartMeta->ServerStamp) + (AfterStartMeta->CarrySeconds + AfterStartMeta->FrameDt) / StepSeconds;
			FMovementSlot AfterSlot;
			AfterSlot.Read(After.Opaque);
			const double Alpha = (AfterSlot.bDiscontinuous || AfterInstant <= BeforeInstant) ? 0.0 : FMath::Clamp((PartEndInstant - BeforeInstant) / (AfterInstant - BeforeInstant), 0.0, 1.0);
			SetLocalPose(FMath::Lerp(Before.Summary.X, After.Summary.X, Alpha), FQuat::Slerp(Before.Summary.R, After.Summary.R, Alpha).GetNormalized());
			return;
		}
	}
	if (!Movement->ResimulatedFrame.IsSet() || *Movement->ResimulatedFrame != Frame)
	{
		TArray<uint8> Bytes;
		const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
		if (StateCache == nullptr || !StateCache->ReadRecordedOpaqueState(TransformComponent, Frame + 1, Bytes))
		{
			Bytes.Reset();
		}
		Movement->ResimulatedSlot.Read(Bytes);
		Movement->ResimulatedFrame = Frame;
	}

	const FMovementPose* Pose = nullptr;
	for (const FMovementPose& Candidate : Movement->ResimulatedSlot.PhasePoses)
	{
		if (Candidate.Phase > Phase)
		{
			break;
		}
		Pose = &Candidate;
	}
	if (Pose)
	{
		SetLocalPose(Pose->Location, Pose->Rotation);
	}
}

// The step runs from the server's instant to the slot it aligns, with the world delta as its length; the transform takes the pose between the slots bracketing that instant. False when no slot brackets it.
bool FCadenceEntityTransformStateSource::PoseAlignmentStep() const
{
	const verse::transform_component* TransformComponent = Transform.Get();
	const UWorld* World = TransformComponent->GetWorld();
	const UCadenceSubsystem* Cadence = World->GetSubsystem<UCadenceSubsystem>();
	const UCadenceStateCacheSubsystem* StateCache = UCadenceStateCacheSubsystem::GetActiveFor(World);
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(World);
	const int64 EndStamp = Cadence->GetResimulatedFrameStamp();
	if (StateCache == nullptr || StepSeconds <= 0.0 || EndStamp == INDEX_NONE)
	{
		return false;
	}

	const uint64 SlotFrame = Cadence->GetCadenceFrameNumber() + 1;
	const FCadenceFrameMeta* EndMeta = StateCache->FindFrameMeta(SlotFrame);
	const FCadenceFrameMeta* FrameMeta = StateCache->FindFrameMeta(SlotFrame - 1);
	if ((EndMeta == nullptr || EndMeta->ServerStamp == INDEX_NONE) && (FrameMeta == nullptr || FrameMeta->ServerStamp == INDEX_NONE))
	{
		return false;
	}

	// The alignment step's delta ends at the raw physics clock, not the packed stamp; the live slot's end is its start plus the measured clock advance.
	const double EndSteps = (EndMeta != nullptr && EndMeta->ServerStamp != INDEX_NONE)
		? static_cast<double>(EndMeta->ServerStamp) + EndMeta->CarrySeconds / StepSeconds
		: static_cast<double>(FrameMeta->ServerStamp) + (FrameMeta->CarrySeconds + FrameMeta->FrameDt) / StepSeconds;
	const double StartSteps = EndSteps - static_cast<double>(World->GetDeltaSeconds()) / StepSeconds;

	FCadenceSourceState After;
	if (!StateCache->ReadCapturedState(TransformComponent, SlotFrame, After))
	{
		return false;
	}
	double AfterSteps = EndSteps;

	FCadenceSourceState Before;
	double BeforeSteps = 0.0;
	bool bBracketed = false;
	for (int32 Back = 1; Back <= MaxAlignmentStepSlotsBack && static_cast<uint64>(Back) <= SlotFrame; ++Back)
	{
		const uint64 Frame = SlotFrame - Back;
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Frame);
		FCadenceSourceState State;
		if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || !StateCache->ReadCapturedState(TransformComponent, Frame, State))
		{
			break;
		}

		const double Steps = static_cast<double>(Meta->ServerStamp) + Meta->CarrySeconds / StepSeconds;
		if (Steps <= StartSteps)
		{
			Before = MoveTemp(State);
			BeforeSteps = Steps;
			bBracketed = true;
			break;
		}
		After = MoveTemp(State);
		AfterSteps = Steps;
	}
	if (!bBracketed)
	{
		UE_LOGF(LogCadenceExternalPose, Verbose, "%ls has no captured pose before the alignment step's instant %.3f (slot %llu).", *GetDebugName(), StartSteps,
			static_cast<unsigned long long>(SlotFrame));
		return false;
	}

	FMovementSlot AfterSlot;
	AfterSlot.Read(After.Opaque);
	if (AfterSlot.bDiscontinuous || AfterSteps <= BeforeSteps)
	{
		return SetLocalPose(Before.Summary.X, Before.Summary.R);
	}
	const double Alpha = FMath::Clamp((StartSteps - BeforeSteps) / (AfterSteps - BeforeSteps), 0.0, 1.0);
	return SetLocalPose(FMath::Lerp(Before.Summary.X, After.Summary.X, Alpha), FQuat::Slerp(Before.Summary.R, After.Summary.R, Alpha).GetNormalized());
}

// Each corrected move's end is compared with the CMC pose the slot ending that move recorded; the recorded poses from the acknowledged move onward take the shift of their move, interpolated between moves and clamped past the ends, each through the dependent transform it was sampled against.
void FCadenceEntityTransformStateSource::HandleCorrectionApplied(const FCadenceCharacterMovementPredictor::FCorrection& Correction) const
{
	verse::transform_component* TransformComponent = Transform.Get();
	UCadenceStateCacheSubsystem* StateCache = TransformComponent ? UCadenceStateCacheSubsystem::GetActiveFor(TransformComponent->GetWorld()) : nullptr;
	if (StateCache == nullptr)
	{
		return;
	}
	Movement->ResimulatedFrame.Reset();

	struct FMoveShift
	{
		double Key = 0.0;
		FVector Translation = FVector::ZeroVector;
		FQuat Rotation = FQuat::Identity;
	};
	TArray<FMoveShift, TInlineAllocator<16>> MoveShifts;

	auto IsCorrected = [&Correction](const TOptional<double>& MoveKey)
	{
		return MoveKey.IsSet() && *MoveKey >= Correction.AckedMoveKey;
	};

	// Newest first, down to the first slot that ends a move older than the correction.
	StateCache->ReviseCapturedStates(TransformComponent, [&Correction, &MoveShifts, &IsCorrected](uint64 Frame, FCadenceSourceState& State)
		{
			FMovementSlot Slot;
			if (!Slot.Read(State.Opaque) || !Slot.MoveKey.IsSet())
			{
				return true;
			}
			if (!IsCorrected(Slot.MoveKey))
			{
				return false;
			}
			for (const FCadenceCharacterMovementPredictor::FMove& Move : Correction.Moves)
			{
				const bool bShiftKnown = MoveShifts.ContainsByPredicate([&Move](const FMoveShift& Shift)
					{
						return Shift.Key == Move.Key;
					});
				if (Move.Key == *Slot.MoveKey && !bShiftKnown)
				{
					MoveShifts.Add({ Move.Key, Move.Location - Slot.PredictedLocation, (Move.Rotation * Slot.PredictedRotation.Inverse()).GetNormalized() });
				}
			}
			return true;
		});
	if (MoveShifts.IsEmpty())
	{
		return;
	}
	MoveShifts.Sort([](const FMoveShift& A, const FMoveShift& B)
		{
			return A.Key < B.Key;
		});

	auto ShiftFor = [&MoveShifts](double MoveKey, FVector& OutTranslation, FQuat& OutRotation)
	{
		const FMoveShift* Before = &MoveShifts[0];
		const FMoveShift* After = &MoveShifts.Last();
		for (const FMoveShift& MoveShift : MoveShifts)
		{
			if (MoveShift.Key <= MoveKey)
			{
				Before = &MoveShift;
			}
			if (MoveShift.Key >= MoveKey)
			{
				After = &MoveShift;
				break;
			}
		}

		OutTranslation = Before->Translation;
		OutRotation = Before->Rotation;
		if (After->Key > Before->Key)
		{
			const double Alpha = (MoveKey - Before->Key) / (After->Key - Before->Key);
			OutTranslation = FMath::Lerp(Before->Translation, After->Translation, Alpha);
			OutRotation = FQuat::Slerp(Before->Rotation, After->Rotation, Alpha).GetNormalized();
		}
	};

	int32 ShiftedPoses = 0;
	double MaxShift = 0.0;
	auto ShiftPose = [&ShiftFor, &ShiftedPoses, &MaxShift](const FTransform& Dependent, double MoveKey, FVector& Location, FQuat& Rotation)
	{
		FVector Translation;
		FQuat RotationShift;
		ShiftFor(MoveKey, Translation, RotationShift);
		ShiftLocalPose(Dependent, Translation, RotationShift, Location, Rotation);
		++ShiftedPoses;
		MaxShift = FMath::Max(MaxShift, Translation.Size());
	};

	for (FMovementPose& Pose : Movement->PendingPhasePoses)
	{
		if (IsCorrected(Pose.MoveKey))
		{
			ShiftPose(Pose.Dependent, *Pose.MoveKey, Pose.Location, Pose.Rotation);
		}
	}

	FMovementTracking& Tracking = *Movement;
	StateCache->ReviseCapturedStates(TransformComponent, [&IsCorrected, &ShiftFor, &ShiftPose, &Tracking](uint64 Frame, FCadenceSourceState& State)
		{
			FMovementSlot Slot;
			if (!Slot.Read(State.Opaque) || !Slot.MoveKey.IsSet())
			{
				return true;
			}
			if (!IsCorrected(Slot.MoveKey))
			{
				return false;
			}

			ShiftPose(Slot.Dependent, *Slot.MoveKey, State.Summary.X, State.Summary.R);

			FVector Translation;
			FQuat RotationShift;
			ShiftFor(*Slot.MoveKey, Translation, RotationShift);
			Slot.PredictedLocation += Translation;
			Slot.PredictedRotation = (RotationShift * Slot.PredictedRotation).GetNormalized();
			if (Frame == Tracking.LastCapturedFrame)
			{
				Tracking.LastCapturedLocation = Slot.PredictedLocation;
			}

			for (FMovementPose& Pose : Slot.PhasePoses)
			{
				if (IsCorrected(Pose.MoveKey))
				{
					ShiftPose(Pose.Dependent, *Pose.MoveKey, Pose.Location, Pose.Rotation);
				}
			}
			Slot.Write(State.Opaque);
			return true;
		});

	UE_LOGF(LogCadenceExternalPose, Verbose, "%ls's movement applied a correction at move %.4f: moves=%d shifted=%d maxShiftCm=%.3f",
		*GetDebugName(), Correction.AckedMoveKey, MoveShifts.Num(), ShiftedPoses, MaxShift);
}
