// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadenceTestWorlds.h"

#include "Cadence/CadenceReports.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Components/SceneComponent.h"
#include "Containers/Map.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/IConsoleManager.h"
#include "Math/Transform.h"
#include "Misc/AutomationTest.h"
#include "Misc/Optional.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::Cadence::Tests::Private::ReportsSpec
{
	/** A tracked source with one byte of opaque state, standing in for state a source caches beyond its transform (Verse <predicts> vars). */
	class FOpaqueSource : public ICadenceStateSource
	{
	public:
		explicit FOpaqueSource(AActor* InActor)
			: Actor(InActor)
		{
		}

		uint8 Value = 3;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return Actor.IsValid() && Actor->SetActorLocationAndRotation(State.X, State.R);
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}
		virtual void SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const override
		{
			OutBytes = { Value };
		}
		virtual void LoadOpaqueState_GameThread(TConstArrayView<uint8> Bytes) override
		{
			Value = Bytes.Num() > 0 ? Bytes[0] : 0;
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	/** A tracked source that holds a scale besides its actor's pose and is judged on it, as an entity transform is. */
	class FScaleSource : public ICadenceStateSource
	{
	public:
		explicit FScaleSource(AActor* InActor)
			: Actor(InActor)
		{
		}

		FVector Scale = FVector::OneVector;
		/** What the source declares; a spec narrows it to make the scale a field nobody may judge. */
		ECadenceStateFields ComparedFields = ECadenceStateFields::TransformOnly | ECadenceStateFields::Scale;
		/** False for a scale the source writes into its state and never takes back. */
		bool bRestoresScale = true;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			OutState.S = Scale;
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			if (bRestoresScale)
			{
				Scale = State.S;
			}
			return Actor.IsValid() && Actor->SetActorLocationAndRotation(State.X, State.R);
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}
		virtual ECadenceStateFields GetComparedFields() const override
		{
			return ComparedFields;
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	/** A tracked source that draws at its actor's pose and counts the render offsets it is handed, as an entity's mesh does. */
	class FDrawnSource : public ICadenceStateSource
	{
	public:
		explicit FDrawnSource(AActor* InActor)
			: Actor(InActor)
		{
		}

		/** The offsets handed over, the clears left out. */
		int32 NumOffsets = 0;
		/** The longest of them, in cm. */
		double LongestOffsetCm = 0.0;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return Actor.IsValid() && Actor->SetActorLocationAndRotation(State.X, State.R);
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}
		virtual bool GetVisualTransform_GameThread(FTransform& OutWorld) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutWorld = Actor->GetActorTransform();
			return true;
		}
		virtual void SetVisualOffset_GameThread(const FVector* Translation, const FQuat* Rotation, const FVector* Scale) override
		{
			if (Translation != nullptr && Rotation != nullptr)
			{
				++NumOffsets;
				LongestOffsetCm = FMath::Max(LongestOffsetCm, Translation->Size());
			}
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	/**
	 * A drawn source whose pose is relative to something it follows, as an entity's transform is to its parent.
	 * A rewind can leave it following something else.
	 */
	class FFollowingSource : public FDrawnSource
	{
	public:
		FFollowingSource(AActor* InActor, const UObject* InFollowed)
			: FDrawnSource(InActor)
			, Followed(InFollowed)
		{
		}

		/** What the next rewind leaves the source following, once a spec sets it. */
		TWeakObjectPtr<const UObject> FollowedAfterRewind;
		/** The times the source was told its offset is gone. */
		int32 NumClears = 0;

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			if (const UObject* Next = FollowedAfterRewind.Get())
			{
				Followed = Next;
				FollowedAfterRewind.Reset();
			}
			return FDrawnSource::RestoreState_GameThread(State);
		}
		virtual bool GetVisualLocalTransform_GameThread(FTransform& OutLocal, const UObject*& OutFollowed) const override
		{
			OutFollowed = Followed.Get();
			return GetVisualTransform_GameThread(OutLocal);
		}
		virtual void SetVisualOffset_GameThread(const FVector* Translation, const FQuat* Rotation, const FVector* Scale) override
		{
			NumClears += (Translation == nullptr || Rotation == nullptr) ? 1 : 0;
			FDrawnSource::SetVisualOffset_GameThread(Translation, Rotation, Scale);
		}

	private:
		TWeakObjectPtr<const UObject> Followed;
	};

	/**
	 * A tracked source whose state is relative to a dependent it names, as an entity transform under an origin is.
	 * It keeps what a replay hands back.
	 */
	class FDependentSource : public ICadenceStateSource
	{
	public:
		explicit FDependentSource(AActor* InActor)
			: Actor(InActor)
		{
		}

		/** What one call of a replay handed the source. */
		enum class ERestore : uint8
		{
			/** The dependent a capture recorded. */
			Recorded,
			/** That the source named no dependent at a capture. */
			None,
			/** Its own dependent, to take back. */
			Live
		};

		/** One call of a replay: what it handed and, for a dependent a capture recorded, its transform with the tag and the object it came with. */
		struct FRestore
		{
			FTransform DependentTransform = FTransform::Identity;
			uint32 DependentTag = 0;
			TWeakObjectPtr<UObject> DependentObject;
			ERestore Restore = ERestore::Recorded;
		};

		/** The dependent as it stands and the tag that tells it from another: a test moves the one and changes the other. */
		FTransform DependentTransform = FTransform::Identity;
		uint32 DependentTag = 1;
		/** The object the dependent follows, for a test that names one. */
		TWeakObjectPtr<UObject> DependentObject;
		/** False while the source's state is relative to nothing. */
		bool bNamesDependent = true;
		/** Every call of a replay, in order. */
		TArray<FRestore> Restores;
		mutable int32 NumDependentReads = 0;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			return Actor.IsValid() && Actor->SetActorLocationAndRotation(State.X, State.R);
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}
		virtual bool ReadDependentTransform_GameThread(FCadenceDependentTransform& OutDependent) const override
		{
			++NumDependentReads;
			OutDependent.Transform = DependentTransform;
			OutDependent.Tag = DependentTag;
			OutDependent.Object = DependentObject;
			return bNamesDependent;
		}
		/** The source's own dependent stays as it is: a replay hands a capture's over, and the source keeps its own aside meanwhile. */
		virtual void RestoreDependentTransform_GameThread(const FCadenceDependentTransform* InDependent) override
		{
			Restores.Add(InDependent != nullptr ? FRestore{ InDependent->Transform, InDependent->Tag, InDependent->Object } : FRestore{ FTransform::Identity, 0, nullptr, ERestore::None });
		}
		virtual void RestoreLiveDependentTransform_GameThread() override
		{
			Restores.Add({ FTransform::Identity, 0, nullptr, ERestore::Live });
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	/** A tracked source whose state reads or not, switched by the first rewind that restores it once a test arms the switch. */
	class FSwitchedSource : public ICadenceStateSource
	{
	public:
		explicit FSwitchedSource(AActor* InActor)
			: Actor(InActor)
		{
		}

		bool bReadable = true;
		/** What bReadable becomes when a rewind next restores the source. */
		TOptional<bool> ReadableAfterRestore;

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			if (!bReadable || !Actor.IsValid())
			{
				return false;
			}
			OutState.X = Actor->GetActorLocation();
			OutState.R = Actor->GetActorQuat();
			return true;
		}
		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			if (ReadableAfterRestore.IsSet())
			{
				bReadable = ReadableAfterRestore.GetValue();
				ReadableAfterRestore.Reset();
			}
			return Actor.IsValid() && Actor->SetActorLocationAndRotation(State.X, State.R);
		}
		virtual bool IsValid_GameThread() const override
		{
			return Actor.IsValid();
		}

	private:
		TWeakObjectPtr<AActor> Actor;
	};

	static AActor* SpawnTrackableActor(UWorld& World, const FVector& Location)
	{
		AActor* Actor = World.SpawnActor<AActor>();
		if (Actor == nullptr)
		{
			return nullptr;
		}
		USceneComponent* Root = NewObject<USceneComponent>(Actor, TEXT("Root"));
		Actor->SetRootComponent(Root);
		Root->RegisterComponent();
		Actor->SetActorLocation(Location);
		return Actor;
	}

	/** What the <predicts> payload stream has done when a spec's replicated transform arrives. */
	enum class EPayloadStream : uint8
	{
		/** No payload has ever arrived in the world. */
		Never,
		/** Payloads arrive, none of them with a copy of the object's transform. */
		NotForObject,
		/** The object's transform came along a payload. */
		WithObjectCopy,
	};
}

/** cadence.Debug.Reports: what a client reports when it compares server state with its prediction, and when it resimulates. */
BEGIN_DEFINE_CADENCE_SPEC(FCadenceReportsSpec, UE::Cadence::Tests::FWorldsSpecBase, "Cadence.Tests.Reports", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	TArray<FCadenceCorrectionReport> Corrections;
	TArray<FCadenceResimReport> Resims;
	FDelegateHandle CorrectionHandle;
	FDelegateHandle ResimHandle;
	UCadenceStateCacheSubsystem* StateCache = nullptr;

	/** The default worlds with cadence.Debug.Reports on, Cadence engaged on both sides and the report listeners attached; false (with an error) if any of that fails. */
	virtual bool SetUpWorlds() override;

	/** A recent client frame whose slot has a server stamp, and the server frame that maps onto it; false if none. */
	bool FindStampedFrame(int32 FramesBack, uint64& OutLocalFrame, int32& OutServerFrame) const;

	/**
	 * A new client actor at Location tracked through a source that names a dependent.
	 * Null, with an error, when it could not be tracked.
	 */
	TSharedPtr<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource> TrackDependentSource(const FVector& Location, AActor*& OutActor);

	/**
	 * Runs the ticks a dozen captures take, with the dependent of each of Sources one step further along X in each tick.
	 * OutCapturedX holds, per capture frame, the X its capture read.
	 */
	void CaptureMovingDependents(TConstArrayView<TSharedPtr<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource>> Sources, TMap<uint64, double>& OutCapturedX);

	/** A tracked client actor at Location with a dozen captures behind it and the payload stream standing at OutPayloadServer, 8 frames back, where the actor's payload copy landed; false, with an error, if any of that fails. */
	bool SetUpPayloadStream(const FVector& Location, AActor*& OutActor, int32& OutPayloadServer, int32* OutSourceId = nullptr, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream Stream = UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::WithObjectCopy);

	/**
	 * Turns the empty payloads of a <predicts> server in this process off, so the payload stream is the test's alone.
	 * False, with an error, when the cvar is there and did not take.
	 */
	bool StopEmptyPayloads();

	/**
	 * The frames from FirstFrame up to the live slot, that slot left out, at which Object's source holds a capture.
	 * They are what a replay from FirstFrame restores, in order.
	 */
	TArray<uint64> CapturedFramesFrom(const UObject* Object, uint64 FirstFrame) const;

	/**
	 * The newest capture at least FramesBack frames behind Frame, for a replay to rewind to.
	 * False, with an error, when none is held.
	 */
	bool FindCaptureBehind(uint64 Frame, uint64 FramesBack, uint64& OutCaptureFrame);

	/**
	 * The calls a replay makes on the state cache from RewindFrame to the live slot.
	 * They are the resim bracket, the rewind, then the recapture of every frame up to the present.
	 */
	void ResimFrom(uint64 RewindFrame);

	/** Checks that a replay handed Source what Expected holds, in order, one per frame of Frames, then had it take its own dependent back. */
	void CheckRestores(const UE::Cadence::Tests::Private::ReportsSpec::FDependentSource& Source, TConstArrayView<uint64> Frames,
		TConstArrayView<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource::FRestore> Expected);
END_DEFINE_CADENCE_SPEC(FCadenceReportsSpec)

bool FCadenceReportsSpec::SetUpWorlds()
{
	Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 1);
	/** The tests on a dependent transform read what a replay hands back: the switch is set here, whatever the environment holds. */
	Fixture.CVars.SetInt(TEXT("cadence.StateCache.RestoreDependentTransforms"), 1);
	const IConsoleVariable* RestoreDependentsCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.StateCache.RestoreDependentTransforms"));
	if (!TestNotNull(TEXT("cadence.StateCache.RestoreDependentTransforms exists"), RestoreDependentsCVar))
	{
		return false;
	}
	if (!TestTrue(TEXT("cadence.StateCache.RestoreDependentTransforms reads 1"), RestoreDependentsCVar->GetInt() == 1))
	{
		return false;
	}
	if (!UE::Cadence::Tests::FWorldsSpecBase::SetUpWorlds())
	{
		return false;
	}
	const bool bEngaged = Fixture.TickUntilEngaged(300);
	StateCache = UCadenceStateCacheSubsystem::GetActiveFor(Fixture.ClientContext.World);
	if (!bEngaged || StateCache == nullptr)
	{
		AddError(TEXT("Cadence didn't engage on the client within 300 ticks"));
		return false;
	}
	CorrectionHandle = UE::Cadence::Reports::OnCorrection().AddLambda([this](const FCadenceCorrectionReport& Report) { Corrections.Add(Report); });
	ResimHandle = UE::Cadence::Reports::OnResim().AddLambda([this](const FCadenceResimReport& Report) { Resims.Add(Report); });
	return true;
}

bool FCadenceReportsSpec::FindStampedFrame(int32 FramesBack, uint64& OutLocalFrame, int32& OutServerFrame) const
{
	const UWorld* ClientWorld = Fixture.ClientContext.World;
	const uint64 Current = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
	// Fixed Tick maps server to local frames through the tick offset, which GetCadenceServerFrameNumber applies; no slot carries a stamp.
	if (CadenceMode == UE::Cadence::Tests::ECadenceMode::FixedTick)
	{
		const uint64 CurrentServer = UCadenceSubsystem::GetCadenceServerFrameNumber(ClientWorld);
		if (CurrentServer <= static_cast<uint64>(FramesBack))
		{
			return false;
		}
		const int32 ServerFrame = static_cast<int32>(CurrentServer - static_cast<uint64>(FramesBack));
		uint64 Mapped = 0;
		if (!StateCache->MapServerFrameToLocal(ServerFrame, Mapped))
		{
			return false;
		}
		OutLocalFrame = Mapped;
		OutServerFrame = ServerFrame;
		return true;
	}
	const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(ClientWorld);
	for (int32 Back = FramesBack; Back < FramesBack + 8 && static_cast<uint64>(Back) < Current; ++Back)
	{
		const uint64 Frame = Current - Back;
		const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(Frame);
		if (Meta == nullptr || Meta->ServerStamp == INDEX_NONE || StepSeconds <= 0.0)
		{
			continue;
		}
		const int32 ServerFrame = static_cast<int32>(UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds));
		uint64 Mapped = 0;
		if (StateCache->MapServerFrameToLocal(ServerFrame, Mapped))
		{
			OutLocalFrame = Mapped;
			OutServerFrame = ServerFrame;
			return true;
		}
	}
	return false;
}

TSharedPtr<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource> FCadenceReportsSpec::TrackDependentSource(const FVector& Location, AActor*& OutActor)
{
	using namespace UE::Cadence::Tests::Private::ReportsSpec;

	OutActor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
	if (OutActor == nullptr)
	{
		AddError(TEXT("Couldn't spawn an actor on the client"));
		return nullptr;
	}
	const TSharedRef<FDependentSource> Source = MakeShared<FDependentSource>(OutActor);
	if (StateCache->RegisterSource(Source, OutActor) == INDEX_NONE)
	{
		AddError(TEXT("Couldn't track a source with a dependent on the client"));
		return nullptr;
	}
	return Source;
}

bool FCadenceReportsSpec::SetUpPayloadStream(const FVector& Location, AActor*& OutActor, int32& OutPayloadServer, int32* OutSourceId, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream Stream)
{
	using namespace UE::Cadence::Tests::Private::ReportsSpec;

	/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
	uint64 PayloadLocal = 0;
	for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, OutPayloadServer) && Step < 60; ++Step)
	{
		Fixture.Tick(1);
	}
	OutActor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
	if (OutActor == nullptr)
	{
		AddError(TEXT("Couldn't spawn an actor on the client"));
		return false;
	}
	const TSharedPtr<FDependentSource> Source = MakeShared<FDependentSource>(OutActor);
	const int32 SourceId = StateCache->RegisterSource(Source.ToSharedRef(), OutActor);
	if (SourceId == INDEX_NONE)
	{
		AddError(TEXT("Couldn't track a source with a dependent on the client"));
		return false;
	}
	if (OutSourceId != nullptr)
	{
		*OutSourceId = SourceId;
	}
	TMap<uint64, double> CapturedX;
	CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
	if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, OutPayloadServer)))
	{
		return false;
	}
	if (Stream == EPayloadStream::WithObjectCopy)
	{
		/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
		StateCache->TryConsumeAuthoritativeState(OutActor, OutPayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
	}
	else if (Stream == EPayloadStream::NotForObject)
	{
		StateCache->NotePayloadServerFrame(OutPayloadServer);
	}
	TArray<FCadenceGTResimTarget> Queued;
	StateCache->TakePendingGTResims(Queued);
	return true;
}

bool FCadenceReportsSpec::StopEmptyPayloads()
{
	Fixture.CVars.SetInt(TEXT("Verse.Predicts.SendEmptyPayloads"), 0);
	/** A build without the Verse cvars has no <predicts> payload either, which is the same premise. */
	const IConsoleVariable* SendEmptyPayloads = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.SendEmptyPayloads"));
	if (SendEmptyPayloads != nullptr && !TestEqual(TEXT("Verse.Predicts.SendEmptyPayloads as the test set it"), SendEmptyPayloads->GetInt(), 0))
	{
		return false;
	}
	return true;
}

void FCadenceReportsSpec::CaptureMovingDependents(TConstArrayView<TSharedPtr<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource>> Sources, TMap<uint64, double>& OutCapturedX)
{
	const UWorld* ClientWorld = Fixture.ClientContext.World;
	const uint64 FirstCapture = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1;
	uint64 NewestCapture = FirstCapture;
	/** A dozen captures, however many ticks they take: the fixed tick runs a frame every few ticks. */
	for (int32 Step = 1; NewestCapture < FirstCapture + 12 && Step <= 240; ++Step)
	{
		const double X = 100.0 * Step;
		for (const TSharedPtr<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource>& Source : Sources)
		{
			Source->DependentTransform.SetLocation(FVector(X, 0.0, 0.0));
		}
		Fixture.Tick(1);
		/** A tick can take several captures or none, and each one it took read the dependent where this step put it. */
		const uint64 Captured = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1;
		for (uint64 Frame = NewestCapture + 1; Frame <= Captured; ++Frame)
		{
			OutCapturedX.Add(Frame, X);
		}
		NewestCapture = Captured;
	}
}

TArray<uint64> FCadenceReportsSpec::CapturedFramesFrom(const UObject* Object, uint64 FirstFrame) const
{
	TArray<uint64> Frames;
	const uint64 LiveSlotFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
	FCadenceSourceState Captured;
	for (uint64 Frame = FirstFrame; Frame < LiveSlotFrame; ++Frame)
	{
		if (StateCache->ReadCapturedState(Object, Frame, Captured))
		{
			Frames.Add(Frame);
		}
	}
	return Frames;
}

bool FCadenceReportsSpec::FindCaptureBehind(uint64 Frame, uint64 FramesBack, uint64& OutCaptureFrame)
{
	OutCaptureFrame = (Frame > FramesBack) ? StateCache->FreshFrameAtOrBefore(Frame - FramesBack) : TNumericLimits<uint64>::Max();
	if (OutCaptureFrame == TNumericLimits<uint64>::Max())
	{
		AddError(FString::Printf(TEXT("No capture %llu frames behind frame %llu"), static_cast<unsigned long long>(FramesBack), static_cast<unsigned long long>(Frame)));
		return false;
	}
	return true;
}

void FCadenceReportsSpec::CheckRestores(const UE::Cadence::Tests::Private::ReportsSpec::FDependentSource& Source, TConstArrayView<uint64> Frames,
	TConstArrayView<UE::Cadence::Tests::Private::ReportsSpec::FDependentSource::FRestore> Expected)
{
	using ERestore = UE::Cadence::Tests::Private::ReportsSpec::FDependentSource::ERestore;

	if (!TestEqual(TEXT("The replay made one call per capture it restored, then one for the source to take its own dependent back"), Source.Restores.Num(), Expected.Num() + 1))
	{
		return;
	}
	for (int32 Index = 0; Index < Expected.Num(); ++Index)
	{
		const FString Where = Frames.IsValidIndex(Index) ? FString::Printf(TEXT("Frame %llu"), static_cast<unsigned long long>(Frames[Index])) : FString(TEXT("A capture past the frames given"));
		const bool bExpectsNone = Expected[Index].Restore == ERestore::None;
		if (!TestTrue(FString::Printf(TEXT("%s was handed %s"), *Where, bExpectsNone ? TEXT("that it named no dependent") : TEXT("the dependent it recorded")), Source.Restores[Index].Restore == Expected[Index].Restore) || bExpectsNone)
		{
			continue;
		}
		const double ExpectedX = Expected[Index].DependentTransform.GetLocation().X;
		const double HandedX = Source.Restores[Index].DependentTransform.GetLocation().X;
		TestTrue(FString::Printf(TEXT("%s was handed the dependent at X %.0f: got X %.1f"), *Where, ExpectedX, HandedX), FMath::IsNearlyEqual(HandedX, ExpectedX, 0.01));
		TestEqual(FString::Printf(TEXT("%s was handed it under the tag it was captured under"), *Where), Source.Restores[Index].DependentTag, Expected[Index].DependentTag);
		TestTrue(FString::Printf(TEXT("%s was handed it with %s"), *Where, Expected[Index].DependentObject.IsValid() ? TEXT("the object it was captured with") : TEXT("no object")),
			Source.Restores[Index].DependentObject.IsValid() == Expected[Index].DependentObject.IsValid() && Source.Restores[Index].DependentObject == Expected[Index].DependentObject);
	}
	TestTrue(TEXT("The last call had the source take its own dependent back"), Source.Restores.Last().Restore == ERestore::Live);
}

void FCadenceReportsSpec::ResimFrom(uint64 RewindFrame)
{
	const uint64 LiveSlotFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
	TArray<UObject*> Restored;
	TArray<UObject*> Skipped;
	StateCache->SetResimInProgress(true);
	StateCache->RewindAllToFrame(RewindFrame, Restored, Skipped, LiveSlotFrame);
	for (uint64 Frame = RewindFrame + 1; Frame <= LiveSlotFrame; ++Frame)
	{
		StateCache->RecaptureFrame(Frame, Restored, LiveSlotFrame);
	}
	StateCache->SetResimInProgress(false);
}

void FCadenceReportsSpec::Define()
{
	using namespace UE::Cadence::Tests::Private::ReportsSpec;

	AfterEach([this]()
	{
		UE::Cadence::Reports::OnCorrection().Remove(CorrectionHandle);
		UE::Cadence::Reports::OnResim().Remove(ResimHandle);
		Corrections.Reset();
		Resims.Reset();
		StateCache = nullptr;
		Fixture.TearDown();
	});

	DefineForEachCadenceMode([this]()
	{
		It("reports a client's position and rotation error against the server's state, and the resim it queued", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const FVector Location(100.0, 0.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*ClientWorld, Location);
			if (Actor == nullptr || StateCache->RegisterActorSource(Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);

			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			const FQuat ServerRotation(FVector::UpVector, UE_DOUBLE_HALF_PI);
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), ServerRotation, nullptr, nullptr, nullptr, nullptr);

			if (Corrections.Num() != 1)
			{
				AddError(FString::Printf(TEXT("Expected one correction report, got %d"), Corrections.Num()));
				return;
			}
			const FCadenceCorrectionReport& Correction = Corrections[0];
			TestTrue(TEXT("The client world"), Correction.World == ClientWorld);
			TestTrue(TEXT("The tracked actor"), Correction.Object == Actor);
			TestEqual(TEXT("The local frame the server frame maps to"), Correction.LocalFrame, LocalFrame);
			TestEqual(TEXT("The server frame"), Correction.ServerFrame, ServerFrame);
			TestEqual(TEXT("200 cm of position error"), Correction.PosErrCm, 200.0, 0.01);
			TestEqual(TEXT("90 degrees of rotation error"), Correction.RotErrDeg, 90.0, 0.01);
			TestFalse(TEXT("Not opaque state"), Correction.bOpaque);
			TestTrue(TEXT("Above the state cache's thresholds"), Correction.bAboveThreshold);

			Fixture.Tick(3);
			const FCadenceResimReport* Resim = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (Resim == nullptr)
			{
				AddError(TEXT("No resim report from the client"));
				return;
			}
			TestEqual(TEXT("The resim rewinds to the corrected frame"), Resim->RewindFrame, LocalFrame);
			TestTrue(TEXT("The head is at or past the rewind frame"), Resim->HeadFrame + 1 >= Resim->RewindFrame);
			/** With the FromClientState alignment the resim starts a capture before the rewind frame, on the client's own state. */
			const uint64 FramesBeforeRewind = UE::Cadence::Tests::IsAlignmentFromClientState() ? 1 : 0;
			TestEqual(TEXT("Replays every recorded frame from where the resim starts to the head"), static_cast<uint64>(Resim->ResimulatedFrames), Resim->HeadFrame + 1 - Resim->RewindFrame + FramesBeforeRewind);
			TestTrue(TEXT("At least the corrected actor is a target"), Resim->NumTargets >= 1);
			TestTrue(TEXT("Measured some CPU time, under a second"), Resim->CpuSeconds > 0.0 && Resim->CpuSeconds < 1.0);
			AddInfo(FString::Printf(TEXT("Resim over %d frame(s) took %.9f s"), Resim->ResimulatedFrames, Resim->CpuSeconds));
		});

		It("reports a head correction for each object read both before and after a resim, in the order read before it", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const FVector Location(100.0, 0.0, 50.0);
			AActor* Corrected = SpawnTrackableActor(*ClientWorld, Location);
			AActor* Still = SpawnTrackableActor(*ClientWorld, FVector(0.0, 300.0, 50.0));
			AActor* Leaving = SpawnTrackableActor(*ClientWorld, FVector(0.0, -300.0, 50.0));
			AActor* Arriving = SpawnTrackableActor(*ClientWorld, FVector(300.0, 300.0, 50.0));
			if (Corrected == nullptr || Still == nullptr || Leaving == nullptr || Arriving == nullptr)
			{
				AddError(TEXT("Couldn't spawn the actors on the client"));
				return;
			}
			const TSharedRef<FSwitchedSource> LeavingSource = MakeShared<FSwitchedSource>(Leaving);
			const TSharedRef<FSwitchedSource> ArrivingSource = MakeShared<FSwitchedSource>(Arriving);
			if (StateCache->RegisterActorSource(Corrected) == INDEX_NONE || StateCache->RegisterSource(LeavingSource, Leaving) == INDEX_NONE
				|| StateCache->RegisterActorSource(Still) == INDEX_NONE || StateCache->RegisterSource(ArrivingSource, Arriving) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the actors on the client"));
				return;
			}
			Fixture.Tick(10);

			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Corrected, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			LeavingSource->ReadableAfterRestore = false;
			ArrivingSource->bReadable = false;
			ArrivingSource->ReadableAfterRestore = true;

			TArray<FCadenceTrackedState> Before;
			StateCache->ReadTrackedStates(Before);
			TArray<const UObject*> Expected;
			for (const FCadenceTrackedState& Tracked : Before)
			{
				if (Tracked.Object.Get() != Leaving)
				{
					Expected.Add(Tracked.Object.Get());
				}
			}
			TestTrue(TEXT("The leaving actor is read before the resim"), Expected.Num() + 1 == Before.Num());
			TestFalse(TEXT("The arriving actor is not read before the resim"), Expected.Contains(Arriving));

			Resims.Reset();
			Fixture.Tick(3);
			const FCadenceResimReport* Resim = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (Resim == nullptr)
			{
				AddError(TEXT("No resim report from the client"));
				return;
			}
			TestFalse(TEXT("The resim's rewind stopped the leaving actor from being read"), LeavingSource->bReadable);
			TestTrue(TEXT("The resim's rewind started the arriving actor being read"), ArrivingSource->bReadable);

			TArray<const UObject*> Reported;
			for (const FCadenceHeadCorrection& Head : Resim->HeadCorrections)
			{
				Reported.Add(Head.Object);
			}
			TestTrue(FString::Printf(TEXT("One head correction per object read on both sides, in the order read before the resim: expected %d, got %d"), Expected.Num(), Reported.Num()), Reported == Expected);
			TestFalse(TEXT("No head correction for the actor that stopped being read"), Reported.Contains(Leaving));
			TestFalse(TEXT("No head correction for the actor that started being read"), Reported.Contains(Arriving));

			const FCadenceHeadCorrection* CorrectedHead = Resim->HeadCorrections.FindByPredicate([Corrected](const FCadenceHeadCorrection& Head) { return Head.Object == Corrected; });
			const FCadenceHeadCorrection* StillHead = Resim->HeadCorrections.FindByPredicate([Still](const FCadenceHeadCorrection& Head) { return Head.Object == Still; });
			if (!TestNotNull(TEXT("A head correction for the corrected actor"), CorrectedHead) || !TestNotNull(TEXT("A head correction for the actor nobody corrected"), StillHead))
			{
				return;
			}
			TestEqual(TEXT("The corrected actor moved the 200 cm the server put it"), CorrectedHead->PosCm, 200.0, 0.01);
			TestEqual(TEXT("The corrected actor did not turn"), CorrectedHead->RotDeg, 0.0, 0.01);
			TestEqual(TEXT("The corrected actor moved along its forward axis"), CorrectedHead->AlongHeadingCm, 200.0, 0.01);
			TestEqual(TEXT("The actor nobody corrected did not move"), StillHead->PosCm, 0.0, 0.01);
			TestTrue(TEXT("The largest head correction is at least the corrected actor's"), Resim->MaxHeadCorrectionCm >= CorrectedHead->PosCm);
		});

		It("reports only the second resim's head corrections when a client resimulates twice", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const FVector Location(100.0, 0.0, 50.0);
			AActor* Corrected = SpawnTrackableActor(*ClientWorld, Location);
			AActor* Still = SpawnTrackableActor(*ClientWorld, FVector(0.0, 300.0, 50.0));
			AActor* Leaving = SpawnTrackableActor(*ClientWorld, FVector(0.0, -300.0, 50.0));
			if (Corrected == nullptr || Still == nullptr || Leaving == nullptr)
			{
				AddError(TEXT("Couldn't spawn the actors on the client"));
				return;
			}
			const TSharedRef<FSwitchedSource> LeavingSource = MakeShared<FSwitchedSource>(Leaving);
			if (StateCache->RegisterActorSource(Corrected) == INDEX_NONE || StateCache->RegisterSource(LeavingSource, Leaving) == INDEX_NONE || StateCache->RegisterActorSource(Still) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the actors on the client"));
				return;
			}
			Fixture.Tick(10);

			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp for the first resim"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Corrected, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Resims.Reset();
			Fixture.Tick(3);
			const FCadenceResimReport* First = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (First == nullptr)
			{
				AddError(TEXT("No report of the first resim from the client"));
				return;
			}
			TestEqual(TEXT("The first resim reports a head correction for each of the three actors"), First->HeadCorrections.Num(), 3);
			Fixture.Tick(10);

			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp for the second resim"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Corrected, ServerFrame, Location + FVector(350.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			LeavingSource->ReadableAfterRestore = false;

			TArray<FCadenceTrackedState> Before;
			StateCache->ReadTrackedStates(Before);
			TArray<const UObject*> Expected;
			for (const FCadenceTrackedState& Tracked : Before)
			{
				if (Tracked.Object.Get() != Leaving)
				{
					Expected.Add(Tracked.Object.Get());
				}
			}

			Resims.Reset();
			Fixture.Tick(3);
			const FCadenceResimReport* Second = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (Second == nullptr)
			{
				AddError(TEXT("No report of the second resim from the client"));
				return;
			}
			TestFalse(TEXT("The second resim's rewind stopped the leaving actor from being read"), LeavingSource->bReadable);

			TArray<const UObject*> Reported;
			for (const FCadenceHeadCorrection& Head : Second->HeadCorrections)
			{
				Reported.Add(Head.Object);
			}
			TestTrue(FString::Printf(TEXT("The second report holds only its own head corrections: expected %d, got %d"), Expected.Num(), Reported.Num()), Reported == Expected);
			TestFalse(TEXT("No head correction in the second report for the actor that stopped being read"), Reported.Contains(Leaving));

			const FCadenceHeadCorrection* CorrectedHead = Second->HeadCorrections.FindByPredicate([Corrected](const FCadenceHeadCorrection& Head) { return Head.Object == Corrected; });
			const FCadenceHeadCorrection* StillHead = Second->HeadCorrections.FindByPredicate([Still](const FCadenceHeadCorrection& Head) { return Head.Object == Still; });
			if (!TestNotNull(TEXT("A head correction for the corrected actor in the second report"), CorrectedHead) || !TestNotNull(TEXT("A head correction for the actor nobody corrected in the second report"), StillHead))
			{
				return;
			}
			TestEqual(TEXT("The second resim moved the corrected actor the 150 cm between the two server states"), CorrectedHead->PosCm, 150.0, 0.01);
			TestEqual(TEXT("The actor nobody corrected did not move in the second resim"), StillHead->PosCm, 0.0, 0.01);
		});

		It("reports a state within the thresholds as not above them", [this]()
		{
			const FVector Location(0.0, 100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			if (Actor == nullptr || StateCache->RegisterActorSource(Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(0.001, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (Corrections.Num() != 1)
			{
				AddError(FString::Printf(TEXT("Expected one correction report, got %d"), Corrections.Num()));
				return;
			}
			TestEqual(TEXT("A thousandth of a centimetre"), Corrections[0].PosErrCm, 0.001, 0.0001);
			TestFalse(TEXT("Not above the thresholds"), Corrections[0].bAboveThreshold);
		});

		It("scale divergence is replayed", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const FVector Location(200.0, 0.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*ClientWorld, Location);
			const TSharedRef<FScaleSource> Source = MakeShared<FScaleSource>(Actor);
			if (Actor == nullptr || StateCache->RegisterSource(Source, Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track a scaled source on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			// The pose the client predicted and another scale: the variable frame may not skip the resim on the pose alone.
			const FVector ServerScale(2.0, 2.0, 2.0);
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location, FQuat::Identity, &ServerScale, nullptr, nullptr, nullptr);
			if (Corrections.Num() != 1)
			{
				AddError(FString::Printf(TEXT("Expected one correction report, got %d"), Corrections.Num()));
				return;
			}
			TestEqual(TEXT("No position error"), Corrections[0].PosErrCm, 0.0, 0.01);
			TestEqual(TEXT("A scale error of one, the server's 2 against the predicted 1"), Corrections[0].ScaleErr, 1.0, 0.001);
			TestTrue(TEXT("Above the thresholds, by the scale alone"), Corrections[0].bAboveThreshold);

			Fixture.Tick(3);
			const FCadenceResimReport* Resim = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (Resim == nullptr)
			{
				AddError(TEXT("No resim report from the client"));
				return;
			}
			TestFalse(TEXT("The resim replayed, not skipped on the matching pose"), Resim->bSkipped);
			TestTrue(FString::Printf(TEXT("The source took the server's scale %s, got %s"), *ServerScale.ToString(), *Source->Scale.ToString()), Source->Scale.Equals(ServerScale, 0.001));
		});

		It("reports whether opaque state matched", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			AActor* Actor = SpawnTrackableActor(*ClientWorld, FVector(0.0, 0.0, 50.0));
			if (Actor == nullptr || StateCache->RegisterSource(MakeShared<FOpaqueSource>(Actor), Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an opaque source on the client"));
				return;
			}
			Fixture.Tick(10);
			const uint64 Current = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
			TArray<uint8> Cached;
			if (Current < 3 || !StateCache->ReadOpaqueState(Actor, Current - 2, Cached) || !StateCache->ReadOpaqueState(Actor, Current - 3, Cached))
			{
				AddError(TEXT("No cached opaque state"));
				return;
			}

			const uint8 Matching[] = { 3 };
			const uint8 Different[] = { 7 };
			StateCache->TryConsumeAuthoritativeOpaqueState(Actor, Current - 2, Matching);
			StateCache->TryConsumeAuthoritativeOpaqueState(Actor, Current - 3, Different);
			if (Corrections.Num() != 2)
			{
				AddError(FString::Printf(TEXT("Expected two correction reports, got %d"), Corrections.Num()));
				return;
			}
			TestTrue(TEXT("Matching: the client world and the actor"), Corrections[0].World == ClientWorld && Corrections[0].Object == Actor);
			TestEqual(TEXT("Matching: the local frame"), Corrections[0].LocalFrame, Current - 2);
			TestTrue(TEXT("Matching: opaque"), Corrections[0].bOpaque);
			TestTrue(TEXT("Matching: matched"), Corrections[0].bOpaqueMatched);
			TestFalse(TEXT("Matching: not above the thresholds"), Corrections[0].bAboveThreshold);
			TestTrue(TEXT("Different: opaque"), Corrections[1].bOpaque);
			TestFalse(TEXT("Different: not matched"), Corrections[1].bOpaqueMatched);
			TestTrue(TEXT("Different: above the thresholds"), Corrections[1].bAboveThreshold);
		});

		It("reports a correction once the server's state is stored, so a listener may untrack the source", [this]()
		{
			const FVector Location(-100.0, 0.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			const int32 SourceId = Actor ? StateCache->RegisterActorSource(Actor) : INDEX_NONE;
			if (SourceId == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			bool bStoredWhenReported = false;
			const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this, SourceId, &bStoredWhenReported](const FCadenceCorrectionReport& Report)
			{
				TArray<UObject*> Authoritative;
				StateCache->GetAuthoritativeObjectsAtFrame(Report.LocalFrame, Authoritative);
				bStoredWhenReported = Authoritative.Contains(Report.Object);
				StateCache->UnregisterSource(SourceId);
			});
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			UE::Cadence::Reports::OnCorrection().Remove(Handle);
			TestTrue(TEXT("The server's state was in the slot when the correction was reported"), bStoredWhenReported);
			TestFalse(TEXT("The listener untracked the source"), StateCache->IsTracked(Actor));
			Fixture.Tick(3);
		});

		It("reports an opaque correction once the server's state is stored, so a listener may untrack the source", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			AActor* Actor = SpawnTrackableActor(*ClientWorld, FVector(0.0, -100.0, 50.0));
			const int32 SourceId = Actor ? StateCache->RegisterSource(MakeShared<FOpaqueSource>(Actor), Actor) : INDEX_NONE;
			if (SourceId == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an opaque source on the client"));
				return;
			}
			Fixture.Tick(10);
			const uint64 Frame = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) - 2;
			TArray<uint8> Cached;
			if (!StateCache->ReadOpaqueState(Actor, Frame, Cached))
			{
				AddError(TEXT("No cached opaque state"));
				return;
			}
			TArray<uint8> StoredWhenReported;
			const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this, SourceId, &StoredWhenReported](const FCadenceCorrectionReport& Report)
			{
				StateCache->ReadOpaqueState(Report.Object, Report.LocalFrame, StoredWhenReported);
				StateCache->UnregisterSource(SourceId);
			});
			const uint8 Different[] = { 7 };
			StateCache->TryConsumeAuthoritativeOpaqueState(Actor, Frame, Different);
			UE::Cadence::Reports::OnCorrection().Remove(Handle);
			TestTrue(TEXT("The server's opaque state was in the slot when the correction was reported"), StoredWhenReported.Num() == 1 && StoredWhenReported[0] == 7);
			TestFalse(TEXT("The listener untracked the source"), StateCache->IsTracked(Actor));
			Fixture.Tick(3);
		});

		It("a correction dropped with its source keeps its frame", [this]()
		{
			/**
			 * A divergent landing counts its frame and queues the resim that would apply it,
			 * and unregistering the source drops that resim.
			 * The object keeps its local state until the server writes it again,
			 * and the frame goes on ordering later payload copies.
			 */
			const FVector Location(100.0, -100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			const int32 SourceId = Actor != nullptr ? StateCache->RegisterActorSource(Actor) : INDEX_NONE;
			if (SourceId == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			if (!TestTrue(TEXT("The divergent state lands"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr)))
			{
				return;
			}
			StateCache->UnregisterSource(SourceId);
			TestFalse(TEXT("The source is gone"), StateCache->IsTracked(Actor));
			Corrections.Reset();
			TestTrue(TEXT("A payload copy older than the landed frame is still refused"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame - 1, Location + FVector(100.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			TestTrue(TEXT("The refusal is reported as older, under the copy's frame"),
				Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::Older && Corrections[0].ServerFrame == ServerFrame - 1);
			TestFalse(TEXT("A copy newer than the landed frame reaches the stock path"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame + 1, Location + FVector(300.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
		});

		It("captures of an added object", [this]()
		{
			/**
			 * A predicted write that created its object announces it as an add, frames ahead of the registration.
			 * Until the add the object read as the default state, so the captures up to the add frame hold that.
			 * The captures after the add were taken with no source to read: they hold what the object holds at registration.
			 * An object a plain write announced was there before, at a state nobody recorded.
			 */
			const FVector Location(100.0, 200.0, 50.0);
			AActor* Added = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			AActor* Written = SpawnTrackableActor(*Fixture.ClientContext.World, Location + FVector(0.0, 300.0, 0.0));
			if (Added == nullptr || Written == nullptr)
			{
				AddError(TEXT("Couldn't spawn two actors on the client"));
				return;
			}
			Fixture.Tick(10);
			const uint64 AddFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			const uint64 CaptureBeforeAdd = StateCache->FreshFrameAtOrBefore(AddFrame);
			if (CaptureBeforeAdd == TNumericLimits<uint64>::Max())
			{
				AddError(TEXT("No capture at or before the add frame"));
				return;
			}
			StateCache->TrackPredictedState(Added, IReplicatedMovementHandler::EPredictedAccess::Add);
			StateCache->TrackPredictedState(Written, IReplicatedMovementHandler::EPredictedAccess::Write);
			/** Frames between the add and the registration, as when the add ran inside a replay or early in a frame of several steps. */
			Fixture.Tick(3);
			/** The newest capture, the frame after the head: the state the next frame starts from. */
			const uint64 NewestCapture = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
			if (!TestTrue(TEXT("Captures lie between the add and the newest one"), AddFrame + 1 < NewestCapture))
			{
				return;
			}
			if (StateCache->RegisterActorSource(Added) == INDEX_NONE || StateCache->RegisterActorSource(Written) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the two actors on the client"));
				return;
			}

			FCadenceSourceState Captured;
			if (TestTrue(TEXT("The added actor holds a slot at the capture before its add"), StateCache->ReadCapturedState(Added, CaptureBeforeAdd, Captured)))
			{
				TestTrue(FString::Printf(TEXT("That slot holds the default state, not the actor's place; got %s"), *Captured.Summary.X.ToString()),
					Captured.Summary.X.IsNearlyZero() && Captured.Summary.R.Equals(FQuat::Identity) && Captured.Summary.S.Equals(FVector::OneVector) && Captured.Opaque.IsEmpty());
			}
			if (TestTrue(TEXT("The added actor holds a slot at the first capture after its add"), StateCache->ReadCapturedState(Added, AddFrame + 1, Captured)))
			{
				TestTrue(FString::Printf(TEXT("That slot holds the actor's place; got %s"), *Captured.Summary.X.ToString()), Captured.Summary.X.Equals(Location, 0.01));
			}
			if (TestTrue(TEXT("The added actor holds a slot at the newest capture"), StateCache->ReadCapturedState(Added, NewestCapture, Captured)))
			{
				TestTrue(FString::Printf(TEXT("That slot holds the actor's place; got %s"), *Captured.Summary.X.ToString()), Captured.Summary.X.Equals(Location, 0.01));
			}
			TestFalse(TEXT("An actor a plain write announced holds no slot before its write"), StateCache->ReadCapturedState(Written, CaptureBeforeAdd, Captured));
			TestFalse(TEXT("It holds none after its write either, until its first capture as a registered source"), StateCache->ReadCapturedState(Written, AddFrame + 1, Captured));
		});

		It("replay for an added object written again", [this]()
		{
			/**
			 * Predicted code that writes an object again after the write that created it, before the registration,
			 * moved it through captures no source recorded, which the registration can only fill with one state.
			 * The registration then asks for a replay from the capture at or before the add, which records each frame's own state.
			 * An added object nothing wrote again holds the state of every capture after its add: no replay is asked for.
			 */
			const FVector Location(100.0, 200.0, 50.0);
			AActor* WrittenLater = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			AActor* WrittenSameFrame = SpawnTrackableActor(*Fixture.ClientContext.World, Location + FVector(0.0, 300.0, 0.0));
			AActor* WrittenOnce = SpawnTrackableActor(*Fixture.ClientContext.World, Location + FVector(0.0, 600.0, 0.0));
			if (WrittenLater == nullptr || WrittenSameFrame == nullptr || WrittenOnce == nullptr)
			{
				AddError(TEXT("Couldn't spawn three actors on the client"));
				return;
			}
			Fixture.Tick(10);
			const uint64 AddFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			const uint64 CaptureBeforeAdd = StateCache->FreshFrameAtOrBefore(AddFrame);
			if (CaptureBeforeAdd == TNumericLimits<uint64>::Max())
			{
				AddError(TEXT("No capture at or before the add frame"));
				return;
			}
			StateCache->TrackPredictedState(WrittenLater, IReplicatedMovementHandler::EPredictedAccess::Add);
			StateCache->TrackPredictedState(WrittenOnce, IReplicatedMovementHandler::EPredictedAccess::Add);
			/** Written again in the frame of its add, as a replay of that frame writes an object no rewind could restore yet. */
			StateCache->TrackPredictedState(WrittenSameFrame, IReplicatedMovementHandler::EPredictedAccess::Add);
			StateCache->TrackPredictedState(WrittenSameFrame, IReplicatedMovementHandler::EPredictedAccess::Write);
			Fixture.Tick(1);
			StateCache->TrackPredictedState(WrittenLater, IReplicatedMovementHandler::EPredictedAccess::Write);
			Fixture.Tick(2);
			if (StateCache->RegisterActorSource(WrittenLater) == INDEX_NONE || StateCache->RegisterActorSource(WrittenSameFrame) == INDEX_NONE || StateCache->RegisterActorSource(WrittenOnce) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the three actors on the client"));
				return;
			}

			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			for (const AActor* Actor : { WrittenLater, WrittenSameFrame })
			{
				const TCHAR* When = Actor == WrittenLater ? TEXT("a frame after its add") : TEXT("in the frame of its add");
				const FCadenceGTResimTarget* Resim = Queued.FindByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; });
				if (TestNotNull(*FString::Printf(TEXT("The registration queues a replay for the actor written again %s"), When), Resim))
				{
					TestTrue(FString::Printf(TEXT("That replay starts at the capture at or before the add, frame %llu: got frame %llu"), (unsigned long long)CaptureBeforeAdd, (unsigned long long)Resim->LocalFrame), Resim->LocalFrame == CaptureBeforeAdd);
					TestTrue(FString::Printf(TEXT("Only a replay serves it, and it records captures with nothing to correct from, for the actor written again %s"), When), Resim->bResimsInput && Resim->bRecordsCaptures);
				}
			}
			TestFalse(TEXT("The actor nothing wrote again after its add gets no replay"),
				Queued.ContainsByPredicate([WrittenOnce](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == WrittenOnce; }));
		});

		It("last real state of an added object", [this]()
		{
			/**
			 * The server holds no state for an object a predicted write created,
			 * so its last real state is the default one it read as until the add.
			 * A resim queued for it that fell out of the restorable history is corrected at the head from that state,
			 * where an object the server sent no state for keeps its prediction.
			 * So does an added object whose resim was queued to record captures: no state disagreed with its prediction.
			 */
			const FVector Location(100.0, 200.0, 50.0);
			const FVector WrittenLocation = Location + FVector(0.0, 300.0, 0.0);
			const FVector RecordedLocation = Location + FVector(0.0, 600.0, 0.0);
			AActor* Added = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			AActor* Written = SpawnTrackableActor(*Fixture.ClientContext.World, WrittenLocation);
			AActor* Recorded = SpawnTrackableActor(*Fixture.ClientContext.World, RecordedLocation);
			if (Added == nullptr || Written == nullptr || Recorded == nullptr)
			{
				AddError(TEXT("Couldn't spawn three actors on the client"));
				return;
			}
			Fixture.Tick(10);
			StateCache->TrackPredictedState(Added, IReplicatedMovementHandler::EPredictedAccess::Add);
			StateCache->TrackPredictedState(Written, IReplicatedMovementHandler::EPredictedAccess::Write);
			StateCache->TrackPredictedState(Recorded, IReplicatedMovementHandler::EPredictedAccess::Add);
			if (StateCache->RegisterActorSource(Added) == INDEX_NONE || StateCache->RegisterActorSource(Written) == INDEX_NONE || StateCache->RegisterActorSource(Recorded) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the three actors on the client"));
				return;
			}
			/** A few captures, so both actors hold a live slot whatever the registration gave them. */
			Fixture.Tick(3);

			/** The frame flow's own call and arguments, with a resim queued one frame below the history for each actor. */
			const uint64 LiveFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
			const uint64 OldestRestorable = StateCache->GetOldestRestorableFrame(LiveFrame);
			if (OldestRestorable == 0)
			{
				AddError(TEXT("The history starts at frame 0: no frame is below it"));
				return;
			}
			FCadenceGTResimTarget TooOld[3];
			TooOld[0].Object = Added;
			TooOld[0].LocalFrame = OldestRestorable - 1;
			TooOld[1].Object = Written;
			TooOld[1].LocalFrame = OldestRestorable - 1;
			TooOld[2].Object = Recorded;
			TooOld[2].LocalFrame = OldestRestorable - 1;
			TooOld[2].bResimsInput = true;
			TooOld[2].bRecordsCaptures = true;
			StateCache->RequeuePendingGTResims(TooOld);
			AddExpectedMessagePlain(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Corrections.Reset();
			TestEqual(TEXT("The three queued resims are below the history"), StateCache->AgeOutPendingGTResims(OldestRestorable, LiveFrame), 3);

			TestTrue(TEXT("The added actor is corrected at the head from its last real state"),
				Corrections.ContainsByPredicate([Added](const FCadenceCorrectionReport& Correction) { return Correction.Object == Added && Correction.bTimeoutCorrected; }));
			FCadenceSourceState Live;
			const bool bAddedLive = StateCache->ReadCapturedState(Added, LiveFrame, Live);
			TestTrue(FString::Printf(TEXT("The added actor's live slot holds the default state; got %s"), *Live.Summary.X.ToString()), bAddedLive && Live.Summary.X.IsNearlyZero());
			TestFalse(TEXT("The actor a plain write announced gets no correction: the server sent no state for it"),
				Corrections.ContainsByPredicate([Written](const FCadenceCorrectionReport& Correction) { return Correction.Object == Written; }));
			const bool bWrittenLive = StateCache->ReadCapturedState(Written, LiveFrame, Live);
			TestTrue(FString::Printf(TEXT("Its live slot keeps the prediction; got %s"), *Live.Summary.X.ToString()), bWrittenLive && Live.Summary.X.Equals(WrittenLocation, 0.01));
			TestFalse(TEXT("The added actor whose resim was queued to record captures gets no correction: no state disagreed with its prediction"),
				Corrections.ContainsByPredicate([Recorded](const FCadenceCorrectionReport& Correction) { return Correction.Object == Recorded; }));
			const bool bRecordedLive = StateCache->ReadCapturedState(Recorded, LiveFrame, Live);
			TestTrue(FString::Printf(TEXT("Its live slot keeps the prediction; got %s"), *Live.Summary.X.ToString()), bRecordedLive && Live.Summary.X.Equals(RecordedLocation, 0.01));

			/** The correction is applied at the head: the added actor stands at the default state, the others where they were. */
			Fixture.Tick(2);
			TestTrue(FString::Printf(TEXT("The added actor stands at the default state after the correction; got %s"), *Added->GetActorLocation().ToString()), Added->GetActorLocation().IsNearlyZero(0.01));
			TestTrue(FString::Printf(TEXT("The actor a plain write announced stands where it was; got %s"), *Written->GetActorLocation().ToString()), Written->GetActorLocation().Equals(WrittenLocation, 0.01));
			TestTrue(FString::Printf(TEXT("The actor whose resim recorded captures stands where it was; got %s"), *Recorded->GetActorLocation().ToString()), Recorded->GetActorLocation().Equals(RecordedLocation, 0.01));
		});

		It("add older than the frame records", [this]()
		{
			/**
			 * A predicted add no source registers for is forgotten once the frame records have turned over.
			 * A registration that comes later is that of an object that was there all along:
			 * no capture is filled for it and it has no last real state.
			 */
			const FVector Location(100.0, 200.0, 50.0);
			UWorld* ClientWorld = Fixture.ClientContext.World;
			AActor* Added = SpawnTrackableActor(*ClientWorld, Location);
			if (Added == nullptr)
			{
				AddError(TEXT("Couldn't spawn an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			StateCache->TrackPredictedState(Added, IReplicatedMovementHandler::EPredictedAccess::Add);
			const uint64 ForgottenPast = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + static_cast<uint64>(StateCache->GetFrameRecordCapacity()) + 1;
			for (int32 Guard = 4 * StateCache->GetFrameRecordCapacity() + 100; UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) <= ForgottenPast && Guard > 0; --Guard)
			{
				Fixture.Tick(1);
			}
			if (UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) <= ForgottenPast)
			{
				AddError(TEXT("The client didn't run past the frame records it holds"));
				return;
			}
			if (StateCache->RegisterActorSource(Added) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track the actor on the client"));
				return;
			}
			FCadenceSourceState Captured;
			TestFalse(TEXT("The registration fills no capture: the actor holds no slot at the newest one"), StateCache->ReadCapturedState(Added, UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1, Captured));

			/** A resim queued below the history then finds no last real state to correct from, and the actor keeps its place. */
			Fixture.Tick(3);
			const uint64 LiveFrame = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld) + 1;
			const uint64 OldestRestorable = StateCache->GetOldestRestorableFrame(LiveFrame);
			if (OldestRestorable == 0)
			{
				AddError(TEXT("The history starts at frame 0: no frame is below it"));
				return;
			}
			FCadenceGTResimTarget TooOld;
			TooOld.Object = Added;
			TooOld.LocalFrame = OldestRestorable - 1;
			StateCache->RequeuePendingGTResims(MakeArrayView(&TooOld, 1));
			AddExpectedMessagePlain(TEXT("the oldest the state rings can restore"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
			Corrections.Reset();
			TestEqual(TEXT("The queued resim is below the history"), StateCache->AgeOutPendingGTResims(OldestRestorable, LiveFrame), 1);
			TestFalse(TEXT("The actor gets no correction: its add was forgotten, and the server sent no state for it"),
				Corrections.ContainsByPredicate([Added](const FCadenceCorrectionReport& Correction) { return Correction.Object == Added; }));
			Fixture.Tick(2);
			TestTrue(FString::Printf(TEXT("The actor stands where it was; got %s"), *Added->GetActorLocation().ToString()), Added->GetActorLocation().Equals(Location, 0.01));
		});

		It("replication behind a payload's frame", [this]()
		{
			/**
			 * Untracked, so the record alone judges each arrival, and the stock path applies what the cache declines.
			 * Replication sends the newest state and its packets apply in order,
			 * so its copy of a write whose payload landed first is no older write.
			 */
			const FVector Location(100.0, -100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			if (Actor == nullptr)
			{
				AddError(TEXT("Couldn't spawn an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			TestFalse(TEXT("The payload's copy of a write reaches the stock path"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			Corrections.Reset();
			TestFalse(TEXT("Replication's copy of that write, stamped a frame earlier, reaches the stock path too"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame - 1, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			TestEqual(TEXT("Nothing dropped while replication arrives behind the payload"), Corrections.Num(), 0);
			TestTrue(TEXT("A payload copy stamped that earlier frame is still claimed"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame - 1, Location + FVector(100.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			TestTrue(TEXT("It is dropped as older, under its frame"),
				Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::Older && Corrections[0].ServerFrame == ServerFrame - 1);
		});

		It("a payload copy behind replication at one frame", [this]()
		{
			/** Untracked, so the record alone judges each arrival, and the stock path applies what the cache declines. */
			const FVector Location(100.0, -100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			if (Actor == nullptr)
			{
				AddError(TEXT("Couldn't spawn an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			TestFalse(TEXT("Replication's copy of the frame reaches the stock path"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			Corrections.Reset();
			TestTrue(TEXT("The payload's copy of that frame, with another state, is claimed"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(100.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			TestTrue(TEXT("The drop is reported as older, under the copy's frame"),
				Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::Older && Corrections[0].ServerFrame == ServerFrame);

			/**
			 * The other order: the payload's copy of a frame applies,
			 * and replication's copy of that frame then takes it over.
			 */
			Corrections.Reset();
			TestFalse(TEXT("The payload's copy of a newer frame reaches the stock path"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame + 1, Location + FVector(300.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			TestFalse(TEXT("Replication's copy of that frame reaches the stock path behind it"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame + 1, Location + FVector(400.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			TestEqual(TEXT("Nothing dropped while replication arrives second"), Corrections.Num(), 0);
			TestTrue(TEXT("A second payload copy of the frame replication took over is claimed"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame + 1, Location + FVector(300.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
		});

		It("a payload copy behind replication the stock path applied", [this]()
		{
			/**
			 * Tracked, with the game-thread resim off:
			 * the cache declines replication's copy of a frame and the stock path applies it.
			 */
			const FVector Location(100.0, -100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			if (Actor == nullptr || StateCache->RegisterActorSource(Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			FCadenceSourceState Cached;
			if (!TestTrue(TEXT("The ring holds a prediction for the stamped frame"), StateCache->ReadCapturedState(Actor, LocalFrame, Cached)))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			TestFalse(TEXT("The game-thread resim reads off"), UCadenceSubsystem::IsClientPredictionEnabled());
			TestFalse(TEXT("Replication's copy of the frame reaches the stock path while the resim is off"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			TestTrue(TEXT("The game-thread resim reads on again"), UCadenceSubsystem::IsClientPredictionEnabled());

			/**
			 * The resim back on, the payload's copy of that frame finds a slot holding the prediction alone:
			 * the record still puts it behind.
			 */
			Corrections.Reset();
			const int32 ResimsBefore = Resims.Num();
			TestTrue(TEXT("The payload's copy of that frame is claimed"),
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(100.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
					IReplicatedMovementHandler::EChannel::Payload));
			TestTrue(TEXT("It is dropped as older, under its frame"),
				Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::Older && Corrections[0].ServerFrame == ServerFrame);
			Fixture.Tick(3);
			TestEqual(TEXT("No resim ran for the dropped copy"), Resims.Num(), ResimsBefore);
		});

		It("reports nothing while the reports cvar is off", [this]()
		{
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 0);
			const FVector Location(100.0, 100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			if (Actor == nullptr || StateCache->RegisterActorSource(Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Fixture.Tick(3);
			TestEqual(TEXT("No correction reports"), Corrections.Num(), 0);
			TestEqual(TEXT("No resim reports"), Resims.Num(), 0);
		});

		It("frees the resim report storage at the first resim after the reports cvar is turned off", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const UCadenceSubsystem* Cadence = UCadenceSubsystem::GetActiveFor(ClientWorld);
			const FVector Location(100.0, 100.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*ClientWorld, Location);
			if (Cadence == nullptr || Actor == nullptr || StateCache->RegisterActorSource(Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track an actor on the client"));
				return;
			}

			/** The driver's other scratch arrays only grow, so a drop in this entry is the report storage going away. */
			const auto ResimAndReadScratchBytes = [this, Cadence, Actor, &Location](double OffsetCm, uint64& OutBytes)
			{
				Fixture.Tick(10);
				uint64 LocalFrame = 0;
				int32 ServerFrame = 0;
				if (!FindStampedFrame(2, LocalFrame, ServerFrame))
				{
					return false;
				}
				const uint64 ResimsBefore = Cadence->GetDriverStats().TotalPhysicsResims + Cadence->GetDriverStats().TotalGameThreadResims + Cadence->GetDriverStats().TotalHeadGameThreadResims;
				StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(OffsetCm, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
				Fixture.Tick(3);
				UE::Cadence::FCadenceMemoryFootprint Footprint;
				Cadence->GetMemoryFootprint(Footprint);
				const UE::Cadence::FCadenceMemoryFootprint::FEntry* Scratch = Footprint.Find(TEXT("Driver.Scratch"));
				OutBytes = Scratch ? Scratch->Bytes : 0;
				return Cadence->GetDriverStats().TotalPhysicsResims + Cadence->GetDriverStats().TotalGameThreadResims + Cadence->GetDriverStats().TotalHeadGameThreadResims > ResimsBefore;
			};

			uint64 BytesWithReports = 0;
			uint64 BytesAfterReportsOff = 0;
			if (!ResimAndReadScratchBytes(200.0, BytesWithReports))
			{
				AddError(TEXT("No resim on the client with reports on"));
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.Debug.Reports"), 0);
			if (!ResimAndReadScratchBytes(350.0, BytesAfterReportsOff))
			{
				AddError(TEXT("No resim on the client with reports off"));
				return;
			}
			TestTrue(FString::Printf(TEXT("The driver's scratch shrank once a resim found reports off: %llu bytes with reports, %llu after"), BytesWithReports, BytesAfterReportsOff), BytesAfterReportsOff < BytesWithReports);
		});

		It("teleport-sized correction snaps", [this]()
		{
			const FVector Location(500.0, 0.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*Fixture.ClientContext.World, Location);
			const TSharedRef<FDrawnSource> Source = MakeShared<FDrawnSource>(Actor);
			if (Actor == nullptr || StateCache->RegisterSource(Source, Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track a drawn source on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			// The correction is the length of a teleport across a map, and the shipped cadence.RenderSmoothing.MaxErrorCm judges it: the spec sets no cvar.
			const uint64 SnapsBefore = StateCache->GetCounters().NumVisualSnaps;
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(5800.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Fixture.Tick(3);

			TestEqual(FString::Printf(TEXT("No render offset handed over for a correction of 5,800 cm (the longest was %.1f cm)"), Source->LongestOffsetCm), Source->NumOffsets, 0);
			TestEqual(TEXT("One visual snap counted"), static_cast<int64>(StateCache->GetCounters().NumVisualSnaps - SnapsBefore), static_cast<int64>(1));
		});

		It("changed followed object drops fade", [this]()
		{
			const FVector Location(500.0, 0.0, 50.0);
			UWorld& ClientWorld = *Fixture.ClientContext.World;
			AActor* Actor = SpawnTrackableActor(ClientWorld, Location);
			AActor* Followed = SpawnTrackableActor(ClientWorld, FVector::ZeroVector);
			AActor* FollowedNext = SpawnTrackableActor(ClientWorld, FVector::ZeroVector);
			const TSharedRef<FFollowingSource> Source = MakeShared<FFollowingSource>(Actor, Followed);
			if (Actor == nullptr || Followed == nullptr || FollowedNext == nullptr || StateCache->RegisterSource(Source, Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track a following source on the client"));
				return;
			}
			// A fade long against the spec: the first correction's offset is still close to whole when the second lands.
			Fixture.CVars.SetString(TEXT("cadence.RenderSmoothing.HalfLife"), TEXT("2.0"));
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(200.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Fixture.Tick(3);
			FVector Translation;
			FQuat Rotation;
			FVector Scale;
			if (!TestTrue(TEXT("A correction across which the source follows the same object leaves it a fading offset"), StateCache->GetVisualOffset(Actor, Translation, Rotation, Scale)))
			{
				return;
			}

			// The next correction's rewind leaves the source following another object.
			// Its poses on either side of the correction are relative to two things.
			Source->FollowedAfterRewind = FollowedNext;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp for the second correction"));
				return;
			}
			const int32 ClearsBefore = Source->NumClears;
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location + FVector(400.0, 0.0, 0.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Fixture.Tick(3);

			if (Source->FollowedAfterRewind.IsValid())
			{
				AddError(TEXT("The second correction didn't rewind the source"));
				return;
			}
			TestFalse(TEXT("No offset is left fading, 2 s of half-life or not: neither the first correction's nor one for the second"), StateCache->GetVisualOffset(Actor, Translation, Rotation, Scale));
			TestEqual(TEXT("The source was told once that its offset is gone"), Source->NumClears - ClearsBefore, 1);
		});

		It("replay restores the dependent transform", [this]()
		{
			/**
			 * A source whose state is relative to a dependent names that dependent's transform with every capture.
			 * A replay hands each capture it restores its own back, under the tag the source named with it.
			 * A source that never named a dependent gets no call.
			 */
			AActor* Actor = nullptr;
			AActor* FreeActor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			const TSharedPtr<FDependentSource> FreeSource = TrackDependentSource(FVector(100.0, 600.0, 50.0), FreeActor);
			if (!Source.IsValid() || !FreeSource.IsValid())
			{
				return;
			}
			FreeSource->bNamesDependent = false;
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from the rewind frame to the head"), Frames.Num() >= 2))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add({ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), Source->DependentTag });
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
			TestEqual(TEXT("The source that never named a dependent got no call"), FreeSource->Restores.Num(), 0);
		});

		It("dependent transform back after replay", [this]()
		{
			/**
			 * A source keeps its own dependent aside while a replay hands it those of its captures.
			 * The replay has it take its own back once, after every capture's: at the live slot, or when it ends short of it.
			 * It reads no dependent of the source meanwhile.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			const auto IsLive = [](const FDependentSource::FRestore& Restore) { return Restore.Restore == FDependentSource::ERestore::Live; };
			const int32 ReadsBefore = Source->NumDependentReads;

			ResimFrom(RewindFrame);
			TestTrue(FString::Printf(TEXT("A replay up to the live slot handed captures' dependents, then had the source take its own back, once and last: %d calls, %d of them for its own"),
				Source->Restores.Num(), Source->Restores.FilterByPredicate(IsLive).Num()),
				Source->Restores.Num() >= 2 && IsLive(Source->Restores.Last()) && Source->Restores.FilterByPredicate(IsLive).Num() == 1);
			TestEqual(TEXT("The replay read no dependent of the source, which may be a capture's by then"), Source->NumDependentReads - ReadsBefore, 0);

			/** Cut short: the rewind alone, with no frame replayed up to the live slot. */
			Source->Restores.Reset();
			TArray<UObject*> Restored;
			TArray<UObject*> Skipped;
			StateCache->SetResimInProgress(true);
			StateCache->RewindAllToFrame(RewindFrame, Restored, Skipped, UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1);
			StateCache->SetResimInProgress(false);
			TestTrue(FString::Printf(TEXT("A replay cut short handed the rewind frame's dependent, then had the source take its own back: %d calls, %d of them for its own"),
				Source->Restores.Num(), Source->Restores.FilterByPredicate(IsLive).Num()),
				Source->Restores.Num() == 2 && !IsLive(Source->Restores[0]) && IsLive(Source->Restores[1]));
		});

		It("dependent transform back with the prediction", [this]()
		{
			/**
			 * A replay that is skipped or stops short puts the head's prediction back and replays no frame up to the live slot.
			 * The source takes its own dependent back with that prediction, so what is computed before the bracket closes reads it where it stands.
			 * Closing the bracket then has nothing left to hand back.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			const auto IsLive = [](const FDependentSource::FRestore& Restore) { return Restore.Restore == FDependentSource::ERestore::Live; };
			const uint64 LiveSlotFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) + 1;
			TArray<UObject*> Restored;
			TArray<UObject*> Skipped;
			StateCache->SetResimInProgress(true);
			StateCache->RewindAllToFrame(RewindFrame, Restored, Skipped, LiveSlotFrame);
			StateCache->RestorePredictedAtFrame(LiveSlotFrame, Restored);
			/** Read while the bracket is open and judged once it is closed, so a failure leaves the state cache out of the bracket. */
			const TArray<FDependentSource::FRestore> BeforeClose = Source->Restores;
			StateCache->SetResimInProgress(false);

			TestTrue(TEXT("The rewind restored the source"), Restored.Contains(Actor));
			TestTrue(FString::Printf(TEXT("The prediction put back had the source take its own dependent back, after the rewind frame's: %d calls before the bracket closed, %d of them for its own"),
				BeforeClose.Num(), BeforeClose.FilterByPredicate(IsLive).Num()),
				BeforeClose.Num() == 2 && !IsLive(BeforeClose[0]) && IsLive(BeforeClose[1]));
			TestEqual(TEXT("Closing the bracket handed nothing more back"), Source->Restores.Num(), BeforeClose.Num());
		});

		It("replay hands back the tag of each capture", [this]()
		{
			/**
			 * A capture taken under another dependent than the one in place recorded a transform in that dependent's space.
			 * A replay hands it back under the tag it was captured under, which is how the source tells.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from the rewind frame to the head"), Frames.Num() >= 2))
			{
				return;
			}
			/** Another dependent from here on, as a change of what the source follows that brought no state with it. */
			const FVector PresentLocation(-500.0, 0.0, 0.0);
			const uint32 CapturedTag = Source->DependentTag;
			const uint32 PresentTag = CapturedTag + 1;
			Source->DependentTag = PresentTag;
			Source->DependentTransform.SetLocation(PresentLocation);
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add({ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), CapturedTag });
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
		});

		It("dependent object gone comes back null", [this]()
		{
			/**
			 * A source may name the object its dependent follows, and a replay hands it back with the capture that read it.
			 * The record holds it weakly: once the object is gone a replay hands the same captures back with their transform and no object.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			AActor* Followed = SpawnTrackableActor(*Fixture.ClientContext.World, FVector(100.0, 900.0, 50.0));
			if (!Source.IsValid() || !TestNotNull(TEXT("The actor the dependent follows"), Followed))
			{
				return;
			}
			Source->DependentObject = Followed;
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from the rewind frame to the head"), Frames.Num() >= 2))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add({ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), Source->DependentTag, Followed });
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);

			/** The followed object goes, and the source names none from then on. */
			Followed->Destroy();
			Source->DependentObject = nullptr;
			Source->Restores.Reset();
			for (FDependentSource::FRestore& Restore : Expected)
			{
				Restore.DependentObject = nullptr;
			}
			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
		});

		It("replicated state moves the dependent record", [this]()
		{
			/**
			 * A replicated state that lands under another dependent than its capture recorded is in the new dependent's space,
			 * and so is every capture after it: their records take the dependent in place, and the captures before keep theirs.
			 * A payload copy tells nothing of what a state follows and moves no record.
			 */
			const FVector Location(100.0, 300.0, 50.0);
			const FVector PayloadLocation(100.0, 600.0, 50.0);
			AActor* Actor = nullptr;
			AActor* PayloadActor = nullptr;
			const TSharedPtr<FDependentSource> Sources[] = { TrackDependentSource(Location, Actor), TrackDependentSource(PayloadLocation, PayloadActor) };
			if (!Sources[0].IsValid() || !Sources[1].IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(Sources, CapturedX);
			/** Another dependent in place for both, then one state for each at the same frame: replication's and a payload copy. */
			const FVector PresentLocation(-500.0, 0.0, 0.0);
			const uint32 CapturedTag = Sources[0]->DependentTag;
			const uint32 PresentTag = CapturedTag + 1;
			for (const TSharedPtr<FDependentSource>& Source : Sources)
			{
				Source->DependentTag = PresentTag;
				Source->DependentTransform.SetLocation(PresentLocation);
			}
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(3, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(PayloadActor, ServerFrame, PayloadLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr,
				IReplicatedMovementHandler::EChannel::Payload);
			/** The states sit in their slots: the replays they asked for are left out, the test runs its own from further back. */
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const uint64 LandedFrame = StateCache->SnapToCaptureFrame(LocalFrame);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(LandedFrame, 2, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			const TArray<uint64> PayloadFrames = CapturedFramesFrom(PayloadActor, RewindFrame);
			if (!TestTrue(FString::Printf(TEXT("Both sources hold captures on each side of the landed frame %llu"), static_cast<unsigned long long>(LandedFrame)),
				Frames.Num() >= 2 && Frames[0] < LandedFrame && Frames.Contains(LandedFrame) && PayloadFrames == Frames))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			TArray<FDependentSource::FRestore> PayloadExpected;
			for (const uint64 Frame : Frames)
			{
				const FDependentSource::FRestore Recorded = { FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), CapturedTag };
				const FDependentSource::FRestore Moved = { FTransform(PresentLocation), PresentTag };
				Expected.Add(Frame < LandedFrame ? Recorded : Moved);
				PayloadExpected.Add(Recorded);
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Sources[0], Frames, Expected);
			CheckRestores(*Sources[1], PayloadFrames, PayloadExpected);
		});

		It("capture that named no dependent hands none back", [this]()
		{
			/**
			 * A source may name a dependent at some captures and none at others.
			 * A replay hands each capture what it recorded: the dependent, or that the source named none.
			 * The captures a source holds from before it first named one count as naming none.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			/** None, then a dependent, then none again: a dozen captures of each. */
			TMap<uint64, double> UnnamedX;
			TMap<uint64, double> CapturedX;
			Source->bNamesDependent = false;
			CaptureMovingDependents(MakeArrayView(&Source, 1), UnnamedX);
			Source->bNamesDependent = true;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			Source->bNamesDependent = false;
			CaptureMovingDependents(MakeArrayView(&Source, 1), UnnamedX);
			TArray<uint64> NamedFrames;
			CapturedX.GetKeys(NamedFrames);
			NamedFrames.Sort();
			uint64 RewindFrame = 0;
			if (!TestTrue(TEXT("The source named a dependent at some captures"), NamedFrames.Num() > 0) || !FindCaptureBehind(NamedFrames[0], 3, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from before it named a dependent to after it named none again"),
				Frames.Num() >= 3 && Frames[0] < NamedFrames[0] && Frames.Contains(NamedFrames[0]) && Frames.Last() > NamedFrames.Last()))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				const double* NamedX = CapturedX.Find(Frame);
				Expected.Add(NamedX != nullptr ? FDependentSource::FRestore{ FTransform(FVector(*NamedX, 0.0, 0.0)), Source->DependentTag } : FDependentSource::FRestore{ FTransform::Identity, 0, nullptr, FDependentSource::ERestore::None });
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
		});

		It("replicated state records a dependent set or reset", [this]()
		{
			/**
			 * A replicated state may land with no dependent in place where its capture recorded one, or with one in place where it recorded none.
			 * Either is another dependent than the capture's.
			 * The captures from the landed one on take what is in place, and the captures before keep theirs.
			 * A source that had named no dependent before the landing holds its earlier captures as naming none.
			 */
			const FVector ResetLocation(100.0, 300.0, 50.0);
			const FVector SetLocation(100.0, 600.0, 50.0);
			AActor* ResetActor = nullptr;
			AActor* SetActor = nullptr;
			const TSharedPtr<FDependentSource> ResetSource = TrackDependentSource(ResetLocation, ResetActor);
			const TSharedPtr<FDependentSource> SetSource = TrackDependentSource(SetLocation, SetActor);
			if (!ResetSource.IsValid() || !SetSource.IsValid())
			{
				return;
			}
			SetSource->bNamesDependent = false;
			const TSharedPtr<FDependentSource> Sources[] = { ResetSource, SetSource };
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(Sources, CapturedX);
			/** The one names none from here on, the other names a dependent, then one replicated state for each at the same frame. */
			const FVector PresentLocation(-500.0, 0.0, 0.0);
			ResetSource->bNamesDependent = false;
			SetSource->bNamesDependent = true;
			SetSource->DependentTransform.SetLocation(PresentLocation);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(3, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->TryConsumeAuthoritativeState(ResetActor, ServerFrame, ResetLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(SetActor, ServerFrame, SetLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			/** The states sit in their slots: the replays they asked for are left out, the test runs its own from further back. */
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const uint64 LandedFrame = StateCache->SnapToCaptureFrame(LocalFrame);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(LandedFrame, 2, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(ResetActor, RewindFrame);
			if (!TestTrue(FString::Printf(TEXT("Both sources hold captures on each side of the landed frame %llu"), static_cast<unsigned long long>(LandedFrame)),
				Frames.Num() >= 2 && Frames[0] < LandedFrame && Frames.Contains(LandedFrame) && CapturedFramesFrom(SetActor, RewindFrame) == Frames))
			{
				return;
			}
			TArray<FDependentSource::FRestore> ResetExpected;
			TArray<FDependentSource::FRestore> SetExpected;
			for (const uint64 Frame : Frames)
			{
				const FDependentSource::FRestore Recorded = { FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), ResetSource->DependentTag };
				const FDependentSource::FRestore InPlace = { FTransform(PresentLocation), SetSource->DependentTag };
				const FDependentSource::FRestore Unnamed = { FTransform::Identity, 0, nullptr, FDependentSource::ERestore::None };
				ResetExpected.Add(Frame < LandedFrame ? Recorded : Unnamed);
				SetExpected.Add(Frame < LandedFrame ? Unnamed : InPlace);
			}

			ResimFrom(RewindFrame);
			CheckRestores(*ResetSource, Frames, ResetExpected);
			CheckRestores(*SetSource, Frames, SetExpected);
		});

		It("dependent change lands at its server frame", [this]()
		{
			/**
			 * A change of what a source's state is relative to comes with the server frame it was made at, and with no state.
			 * The captures from the one that frame lands in on take the dependent in place, and the captures before keep theirs.
			 * It queues no resim: a replay that comes for another reason reads the frames against the right dependent.
			 * A source first captured after that frame has every capture it holds take the dependent in place.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			/** Tracked late: its first capture comes after the frame the change is stamped with. */
			AActor* LateActor = nullptr;
			const TSharedPtr<FDependentSource> LateSource = TrackDependentSource(FVector(100.0, 600.0, 50.0), LateActor);
			if (!LateSource.IsValid())
			{
				return;
			}
			/** A few captures of it, however many ticks they take. */
			const uint64 TrackedAtFrame = UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World);
			for (int32 Step = 0; UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World) < TrackedAtFrame + 3 && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			/** Another dependent in place for both, as replication leaves it, and no state with it. */
			const FVector PresentLocation(-500.0, 0.0, 0.0);
			const uint32 CapturedTag = Source->DependentTag;
			const uint32 PresentTag = CapturedTag + 1;
			for (const TSharedPtr<FDependentSource>& Changed : { Source, LateSource })
			{
				Changed->DependentTag = PresentTag;
				Changed->DependentTransform.SetLocation(PresentLocation);
			}
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(6, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			TArray<FCadenceGTResimTarget> QueuedBefore;
			StateCache->TakePendingGTResims(QueuedBefore);
			StateCache->ConsumeAuthoritativeDependentChange(Actor, ServerFrame);
			StateCache->ConsumeAuthoritativeDependentChange(LateActor, ServerFrame);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			TestEqual(TEXT("A change of dependent queued no resim"), Queued.Num(), 0);

			const uint64 LandedFrame = StateCache->SnapToCaptureFrame(LocalFrame);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(LandedFrame, 2, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			const TArray<uint64> LateFrames = CapturedFramesFrom(LateActor, RewindFrame);
			if (!TestTrue(FString::Printf(TEXT("The first source holds captures on each side of the landed frame %llu, the late one only after it"), static_cast<unsigned long long>(LandedFrame)),
				Frames.Num() >= 2 && Frames[0] < LandedFrame && Frames.Contains(LandedFrame) && LateFrames.Num() >= 1 && LateFrames[0] > LandedFrame))
			{
				return;
			}
			const FDependentSource::FRestore Moved = { FTransform(PresentLocation), PresentTag };
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add(Frame < LandedFrame ? FDependentSource::FRestore{ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), CapturedTag } : Moved);
			}
			TArray<FDependentSource::FRestore> LateExpected;
			LateExpected.Init(Moved, LateFrames.Num());

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
			/** A replay from before a source's first capture leaves that source out: one from that capture hands it its own. */
			LateSource->Restores.Reset();
			ResimFrom(LateFrames[0]);
			CheckRestores(*LateSource, LateFrames, LateExpected);
		});

		It("dependent change older than the history moves every record", [this]()
		{
			/**
			 * A change of what a source's state is relative to may be stamped with a frame from before the oldest capture held.
			 * Every capture held was then taken after it: all of them take the dependent in place.
			 */
			/**
			 * A server frame that maps to a frame with no capture held at or before it.
			 * It is counted back from the oldest capture's own, which the walk back from the head finds.
			 */
			const auto FindServerFrameBeforeEveryCapture = [this](int32& OutServerFrame)
			{
				const UWorld* ClientWorld = Fixture.ClientContext.World;
				const uint64 Head = UCadenceSubsystem::GetCadenceFrameNumber(ClientWorld);
				uint64 OldestCapture = TNumericLimits<uint64>::Max();
				for (uint64 Frame = StateCache->FreshFrameAtOrBefore(Head); Frame != TNumericLimits<uint64>::Max(); Frame = (Frame > 0) ? StateCache->FreshFrameAtOrBefore(Frame - 1) : TNumericLimits<uint64>::Max())
				{
					OldestCapture = Frame;
				}
				for (int64 Back = 1; OldestCapture != TNumericLimits<uint64>::Max() && Back <= 16; ++Back)
				{
					int64 Candidate = 0;
					if (CadenceMode == UE::Cadence::Tests::ECadenceMode::FixedTick)
					{
						/** Fixed Tick maps through the tick offset, which the head's server frame carries. */
						Candidate = static_cast<int64>(UCadenceSubsystem::GetCadenceServerFrameNumber(ClientWorld)) - static_cast<int64>(Head - OldestCapture) - Back;
					}
					else
					{
						const FCadenceFrameMeta* Meta = StateCache->FindFrameMeta(OldestCapture);
						Candidate = (Meta != nullptr && Meta->ServerStamp > Back) ? UCadenceSubsystem::EncodeStamp(Meta->ServerStamp - Back, 0.0) : 0;
					}
					uint64 MappedFrame = 0;
					if (Candidate > 0 && StateCache->MapServerFrameToLocal(static_cast<int32>(Candidate), MappedFrame) && StateCache->FreshFrameAtOrBefore(MappedFrame) == TNumericLimits<uint64>::Max())
					{
						OutServerFrame = static_cast<int32>(Candidate);
						return true;
					}
				}
				return false;
			};
			/**
			 * Under the variable frame the first captures predate the clocks' stamps, and no stamp maps before them.
			 * The history turns over first.
			 */
			int32 ServerFrame = 0;
			for (int32 Turn = 0; !FindServerFrameBeforeEveryCapture(ServerFrame) && Turn < 40; ++Turn)
			{
				Fixture.Tick(16);
			}

			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			/** Another dependent in place, as replication leaves it, and no state with it. */
			const FVector PresentLocation(-500.0, 0.0, 0.0);
			const uint32 PresentTag = Source->DependentTag + 1;
			Source->DependentTag = PresentTag;
			Source->DependentTransform.SetLocation(PresentLocation);
			if (!TestTrue(TEXT("A server frame maps before the oldest capture held"), FindServerFrameBeforeEveryCapture(ServerFrame)))
			{
				return;
			}
			StateCache->ConsumeAuthoritativeDependentChange(Actor, ServerFrame);

			/** Every capture the source holds, from its first one. */
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, 0);
			if (!TestTrue(TEXT("The source holds captures up to the head"), Frames.Num() >= 2))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			Expected.Init({ FTransform(PresentLocation), PresentTag }, Frames.Num());

			ResimFrom(Frames[0]);
			CheckRestores(*Source, Frames, Expected);
		});

		It("dependent change that cannot be filed moves no record", [this]()
		{
			/**
			 * A change that comes with no server frame cannot be filed at one, and a change for an object nothing tracks has no record to move.
			 * A replay then hands every capture the dependent it recorded.
			 */
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			AActor* Untracked = SpawnTrackableActor(*Fixture.ClientContext.World, FVector(100.0, 900.0, 50.0));
			if (!Source.IsValid() || !TestNotNull(TEXT("The actor nothing tracks"), Untracked))
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			/** Another dependent in place, as replication leaves it, and no state with it. */
			const uint32 CapturedTag = Source->DependentTag;
			Source->DependentTag = CapturedTag + 1;
			Source->DependentTransform.SetLocation(FVector(-500.0, 0.0, 0.0));
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(6, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			StateCache->ConsumeAuthoritativeDependentChange(Actor, 0);
			StateCache->ConsumeAuthoritativeDependentChange(Actor, INDEX_NONE);
			StateCache->ConsumeAuthoritativeDependentChange(Untracked, ServerFrame);

			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(StateCache->SnapToCaptureFrame(LocalFrame), 2, RewindFrame))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from the rewind frame to the head"), Frames.Num() >= 2))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add({ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), CapturedTag });
			}

			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
		});

		It("dependent restore cvar off", [this]()
		{
			/** The kill switch: the captures still record the dependent, and a replay hands nothing back. */
			Fixture.CVars.SetInt(TEXT("cadence.StateCache.RestoreDependentTransforms"), 0);
			const IConsoleVariable* RestoreCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.StateCache.RestoreDependentTransforms"));
			CADENCE_TEST_NOT_NULL(TEXT("cadence.StateCache.RestoreDependentTransforms exists"), RestoreCVar);
			if (!TestTrue(TEXT("cadence.StateCache.RestoreDependentTransforms reads 0"), RestoreCVar->GetInt() == 0))
			{
				return;
			}
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(FVector(100.0, 300.0, 50.0), Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			uint64 RewindFrame = 0;
			if (!FindCaptureBehind(UCadenceSubsystem::GetCadenceFrameNumber(Fixture.ClientContext.World), 4, RewindFrame))
			{
				return;
			}
			ResimFrom(RewindFrame);
			TestEqual(TEXT("With the cvar at 0 the replay handed no dependent transform back"), Source->Restores.Num(), 0);

			/** The cvar back at 1, the captures taken while it was 0 hand back what they recorded. */
			Fixture.CVars.SetInt(TEXT("cadence.StateCache.RestoreDependentTransforms"), 1);
			if (!TestTrue(TEXT("cadence.StateCache.RestoreDependentTransforms reads 1 again"), RestoreCVar->GetInt() == 1))
			{
				return;
			}
			const TArray<uint64> Frames = CapturedFramesFrom(Actor, RewindFrame);
			if (!TestTrue(TEXT("The source holds captures from the rewind frame to the head"), Frames.Num() >= 2))
			{
				return;
			}
			TArray<FDependentSource::FRestore> Expected;
			for (const uint64 Frame : Frames)
			{
				Expected.Add({ FTransform(FVector(CapturedX.FindRef(Frame), 0.0, 0.0)), Source->DependentTag });
			}
			ResimFrom(RewindFrame);
			CheckRestores(*Source, Frames, Expected);
		});
	});

	// Only the variable frame has a skip test.
	// Only it keeps a replicated transform aside for the payload stream.
	DefineForCadenceMode(UE::Cadence::Tests::ECadenceMode::VariableTick, [this]()
	{
		It("undeclared scale is not judged", [this]()
		{
			UWorld* ClientWorld = Fixture.ClientContext.World;
			const FVector Location(400.0, 0.0, 50.0);
			AActor* Actor = SpawnTrackableActor(*ClientWorld, Location);
			const TSharedRef<FScaleSource> Source = MakeShared<FScaleSource>(Actor);
			Source->ComparedFields = ECadenceStateFields::TransformOnly;
			Source->bRestoresScale = false;
			if (Actor == nullptr || StateCache->RegisterSource(Source, Actor) == INDEX_NONE)
			{
				AddError(TEXT("Couldn't track a source on the client"));
				return;
			}
			Fixture.Tick(10);
			uint64 LocalFrame = 0;
			int32 ServerFrame = 0;
			if (!FindStampedFrame(2, LocalFrame, ServerFrame))
			{
				AddError(TEXT("No recent client frame with a server stamp"));
				return;
			}
			// A scale the captures did not hold and the rewind does not take back: the aligned state differs from the slot's prediction on a field the source does not declare.
			Source->Scale = FVector(5.0, 5.0, 5.0);
			Resims.Reset();
			StateCache->TryConsumeAuthoritativeState(Actor, ServerFrame, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);

			Fixture.Tick(3);
			const FCadenceResimReport* Resim = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			if (Resim == nullptr)
			{
				AddError(TEXT("No resim report from the client"));
				return;
			}
			TestTrue(TEXT("The resim was skipped on the matching pose: the source does not declare its scale"), Resim->bSkipped);
		});

		It("transform the stream has passed lands in the payload's capture", [this]()
		{
			/**
			 * A replicated transform ahead of the payload stream is kept aside and lands once the stream is past its frame.
			 * A stream that goes past that frame without a payload for it, as when nothing changed in that frame, lands the transform again
			 * in the capture the newest payload landed in: its resim starts there, not before.
			 */
			/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
			uint64 PayloadLocal = 0;
			int32 PayloadServer = 0;
			for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, PayloadServer) && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			const FVector Location(100.0, 300.0, 50.0);
			const FVector OtherLocation(100.0, 600.0, 50.0);
			AActor* Actor = nullptr;
			AActor* OtherActor = nullptr;
			const TSharedPtr<FDependentSource> Sources[] = { TrackDependentSource(Location, Actor), TrackDependentSource(OtherLocation, OtherActor) };
			if (!Sources[0].IsValid() || !Sources[1].IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(Sources, CapturedX);
			/** Three frames, oldest first: the payload stream's, the transform's right after it, and the one the stream goes on to. */
			uint64 TransformLocal = 0;
			uint64 LaterLocal = 0;
			int32 TransformServer = 0;
			int32 LaterServer = 0;
			if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, PayloadServer))
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the transform"), FindStampedFrame(7, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the later payload"), FindStampedFrame(3, LaterLocal, LaterServer)))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const uint64 LaterFrame = StateCache->SnapToCaptureFrame(LaterLocal);
			if (!TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d) and the transform's capture %llu is before the later payload's %llu"), PayloadServer, TransformServer, LaterServer,
				static_cast<unsigned long long>(TransformFrame), static_cast<unsigned long long>(LaterFrame)), PayloadServer < TransformServer && TransformServer < LaterServer && TransformFrame < LaterFrame))
			{
				return;
			}
			const auto ResimOf = [](const TArray<FCadenceGTResimTarget>& Targets, const AActor* Of)
			{
				return Targets.FindByPredicate([Of](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Of; });
			};
			/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			Corrections.Reset();
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			TestTrue(TEXT("The replicated transform of the next frame is claimed"), StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			/** Kept aside it is reported as left to the payload and lands nowhere yet; otherwise it lands in its own capture. */
			const ECadenceDroppedArrival ExpectedOnArrival = ECadenceDroppedArrival::LeftToPayload;
			if (!TestTrue(TEXT("It is reported once for its own capture when it arrives"), Corrections.Num() == 1 && Corrections[0].Dropped == ExpectedOnArrival && Corrections[0].ServerFrame == TransformServer && Corrections[0].LocalFrame == TransformFrame))
			{
				return;
			}
			StateCache->TakePendingGTResims(Queued);
			if (!TestNull(TEXT("It queues no resim while the payload stream is short of its frame"), ResimOf(Queued, Actor)))
			{
				return;
			}
			/** Another object's payload copy takes the stream past the transform's frame, to a later capture. */
			StateCache->TryConsumeAuthoritativeState(OtherActor, LaterServer, OtherLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TakePendingGTResims(Queued);
			const FCadenceGTResimTarget* Resim = ResimOf(Queued, Actor);
			CADENCE_TEST_NOT_NULL(TEXT("The stream going past its frame queues the transform's resim"), Resim);
			TestEqual(TEXT("The resim starts at the capture the newest payload landed in, not at the transform's own"), Resim->LocalFrame, LaterFrame);
			FCadenceBodyState Landed;
			const bool bRead = StateCache->ReadCachedState(Actor, LaterFrame, Landed);
			TestTrue(FString::Printf(TEXT("That capture holds the transform (up %.1f, moved to %.1f)"), Landed.X.Z, Moved.Z), bRead && FMath::IsNearlyEqual(Landed.X.Z, Moved.Z, 0.1));
		});

		It("newer write stands over passed transform", [this]()
		{
			/**
			 * A replicated transform waits ahead of the payload stream. The payload's copy of a newer write of the same object arrives next,
			 * then another object's payload takes the stream on to a later capture, all before the driver takes its targets.
			 * The payload that reached the waiting transform's frame is the newer write's: the transform is behind it, and is not landed again past it.
			 */
			/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
			uint64 PayloadLocal = 0;
			int32 PayloadServer = 0;
			for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, PayloadServer) && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			const FVector Location(100.0, 300.0, 50.0);
			const FVector OtherLocation(100.0, 600.0, 50.0);
			AActor* Actor = nullptr;
			AActor* OtherActor = nullptr;
			const TSharedPtr<FDependentSource> Sources[] = { TrackDependentSource(Location, Actor), TrackDependentSource(OtherLocation, OtherActor) };
			if (!Sources[0].IsValid() || !Sources[1].IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(Sources, CapturedX);
			/** Four frames, oldest first: the payload stream's, the waiting transform's right after it, the newer write's, and the one the stream goes on to. */
			uint64 TransformLocal = 0;
			uint64 NewerLocal = 0;
			uint64 LaterLocal = 0;
			int32 TransformServer = 0;
			int32 NewerServer = 0;
			int32 LaterServer = 0;
			if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, PayloadServer))
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the waiting transform"), FindStampedFrame(7, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 5 frames back, for the newer write"), FindStampedFrame(5, NewerLocal, NewerServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the later payload"), FindStampedFrame(3, LaterLocal, LaterServer)))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const uint64 NewerFrame = StateCache->SnapToCaptureFrame(NewerLocal);
			const uint64 LaterFrame = StateCache->SnapToCaptureFrame(LaterLocal);
			if (!TestTrue(FString::Printf(TEXT("The four server frames come in order (%d, %d, %d, %d) and so do the captures of the last three (%llu, %llu, %llu)"), PayloadServer, TransformServer, NewerServer, LaterServer,
				static_cast<unsigned long long>(TransformFrame), static_cast<unsigned long long>(NewerFrame), static_cast<unsigned long long>(LaterFrame)),
				PayloadServer < TransformServer && TransformServer < NewerServer && NewerServer < LaterServer && TransformFrame < NewerFrame && NewerFrame < LaterFrame))
			{
				return;
			}
			/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			TestTrue(TEXT("The replicated transform of the next frame is claimed"), StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			/** Two payloads before the driver's next pass: the copy of a newer write of the object, then another object's, on a later capture. */
			const FVector MovedAgain = Location + FVector(0.0, 0.0, 900.0);
			StateCache->TryConsumeAuthoritativeState(Actor, NewerServer, MovedAgain, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TryConsumeAuthoritativeState(OtherActor, LaterServer, OtherLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TakePendingGTResims(Queued);
			FCadenceBodyState AtNewer;
			FCadenceBodyState AtLater;
			const bool bReadNewer = StateCache->ReadCachedState(Actor, NewerFrame, AtNewer);
			const bool bReadLater = StateCache->ReadCachedState(Actor, LaterFrame, AtLater);
			TestTrue(FString::Printf(TEXT("The newer write's capture holds it (up %.1f, moved to %.1f)"), AtNewer.X.Z, MovedAgain.Z), bReadNewer && FMath::IsNearlyEqual(AtNewer.X.Z, MovedAgain.Z, 0.1));
			TestTrue(FString::Printf(TEXT("The later payload's capture does not hold the older transform (up %.1f, the older transform at %.1f)"), AtLater.X.Z, Moved.Z), bReadLater && !FMath::IsNearlyEqual(AtLater.X.Z, Moved.Z, 0.1));
		});

		It("later transform of a batch reaches the object", [this]()
		{
			/**
			 * Two replicated transforms of one object wait ahead of the payload stream, in two captures: the first where the client predicted it, the second elsewhere.
			 * A payload then reaches each of their frames before the driver's next pass, as when a client frame takes in several server frames.
			 * The second transform is the newer server state: the object ends on it.
			 */
			/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
			uint64 PayloadLocal = 0;
			int32 PayloadServer = 0;
			for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, PayloadServer) && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			const FVector Location(100.0, 300.0, 50.0);
			const FVector OtherLocation(100.0, 600.0, 50.0);
			AActor* Actor = nullptr;
			AActor* OtherActor = nullptr;
			const TSharedPtr<FDependentSource> Sources[] = { TrackDependentSource(Location, Actor), TrackDependentSource(OtherLocation, OtherActor) };
			if (!Sources[0].IsValid() || !Sources[1].IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(Sources, CapturedX);
			/** Three frames, oldest first: the payload stream's, the first transform's right after it, and the second transform's. */
			uint64 FirstLocal = 0;
			uint64 SecondLocal = 0;
			int32 FirstServer = 0;
			int32 SecondServer = 0;
			if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, PayloadServer))
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the first transform"), FindStampedFrame(7, FirstLocal, FirstServer))
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the second transform"), FindStampedFrame(4, SecondLocal, SecondServer)))
			{
				return;
			}
			const uint64 FirstFrame = StateCache->SnapToCaptureFrame(FirstLocal);
			const uint64 SecondFrame = StateCache->SnapToCaptureFrame(SecondLocal);
			if (!TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d) and the first transform's capture %llu is before the second's %llu"), PayloadServer, FirstServer, SecondServer,
				static_cast<unsigned long long>(FirstFrame), static_cast<unsigned long long>(SecondFrame)), PayloadServer < FirstServer && FirstServer < SecondServer && FirstFrame < SecondFrame))
			{
				return;
			}
			/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			StateCache->TryConsumeAuthoritativeState(Actor, FirstServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(Actor, SecondServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			/** Two payloads before the driver's next pass, each reaching one of the transforms in its capture. */
			StateCache->TryConsumeAuthoritativeState(OtherActor, FirstServer, OtherLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TryConsumeAuthoritativeState(OtherActor, SecondServer, OtherLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			/** A transform is reached by a payload past its stamp: one more, just past the second. */
			StateCache->NotePayloadServerFrame(SecondServer + 1);
			/** The case is the landing in the payload's capture: that payload has to map past the second transform's own capture. */
			uint64 PastLocal = 0;
			TestTrue(TEXT("The payload past the second transform lands in a later capture than the transform's own"), StateCache->MapServerFrameToLocal(SecondServer + 1, PastLocal) && StateCache->SnapToCaptureFrame(PastLocal) > SecondFrame);
			Resims.Reset();
			Fixture.Tick(3);
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const FCadenceResimReport* Resim = Resims.FindByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; });
			CADENCE_TEST_NOT_NULL(TEXT("A resim report from the client"), Resim);
			TestFalse(TEXT("The pass was not skipped on the first transform's capture, which matched the prediction"), Resim->bSkipped);
			TestTrue(FString::Printf(TEXT("The object took the second transform in the pass that queued both (up %.1f, the second transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("waiting transform lands when resim goes off", [this]()
		{
			/**
			 * A replicated transform waits ahead of the payload stream when cadence.ClientPrediction goes to 0: the resim it was left to will not run.
			 * It was claimed when it landed, so the object takes it then, and nothing of it is left to queue once the resim is back on.
			 */
			/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
			uint64 PayloadLocal = 0;
			int32 PayloadServer = 0;
			for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, PayloadServer) && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(Location, Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			/** Two frames, oldest first: the payload stream's and the transform's. */
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, PayloadServer))
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the transform"), FindStampedFrame(4, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform of the later frame waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			if (!TestFalse(TEXT("The game-thread resim reads off"), UCadenceSubsystem::IsClientPredictionEnabled()))
			{
				return;
			}
			Fixture.Tick(3);
			TestTrue(FString::Printf(TEXT("The object took the waiting transform when the resim it was left to could not run (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));

			/** The resim back on, for longer than a wait takes to run out: no transform is left waiting, so none is queued. */
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			if (!TestTrue(TEXT("The game-thread resim reads on again"), UCadenceSubsystem::IsClientPredictionEnabled()))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			Resims.Reset();
			constexpr double BackOnSeconds = 0.5;
			const double BackOnUntil = ClientWorld->GetTimeSeconds() + BackOnSeconds;
			for (int32 Step = 0; ClientWorld->GetTimeSeconds() < BackOnUntil && Step < 600; ++Step)
			{
				Fixture.Tick(1);
			}
			TestTrue(FString::Printf(TEXT("No waiting transform was queued in the %.1f s after the resim came back on"), BackOnSeconds), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore);
			TestFalse(TEXT("No resim ran on the client in that time"), Resims.ContainsByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld; }));
			TestTrue(FString::Printf(TEXT("The object stayed on the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));

			/** A payload copy of a frame before the transform's arrives late: the object ended on the transform, so the copy is behind it and does not take the object back. */
			if (!TestTrue(FString::Printf(TEXT("A server frame between the payload stream's %d and the transform's %d"), PayloadServer, TransformServer), PayloadServer + 1 < TransformServer))
			{
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer - 1, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			/** Past the misprediction timeout's limit, so a last real state put back behind the transform would be delivered. */
			const double PastLimitUntil = ClientWorld->GetRealTimeSeconds() + 1.5;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < PastLimitUntil && Step < 1200; ++Step)
			{
				Fixture.Tick(1);
			}
			TestTrue(FString::Printf(TEXT("The object stayed on the transform its source took when an older payload copy arrived (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("transform waits while payloads arrive", [this]()
		{
			/**
			 * A replicated transform waits ahead of the payload stream while payloads keep arriving, each short of its frame.
			 * The stream is alive and will reach it, so the transform is not queued on its own however long that takes.
			 * Once the stream has been silent for cadence.VariableFrame.TransformWaitsForPayloadSeconds, it is.
			 */
			if (!StopEmptyPayloads())
			{
				return;
			}
			/** The wait the two phases below are timed against: set here, whatever the environment holds. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("0.25"));
			const IConsoleVariable* WaitCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"));
			CADENCE_TEST_NOT_NULL(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds exists"), WaitCVar);
			if (!TestTrue(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds reads 0.25"), WaitCVar->GetFloat() == 0.25f))
			{
				return;
			}
			/** The first frames predate the clocks' stamps: the captures below are taken once a frame carries one, so each of them does. */
			uint64 PayloadLocal = 0;
			int32 PayloadServer = 0;
			for (int32 Step = 0; !FindStampedFrame(0, PayloadLocal, PayloadServer) && Step < 60; ++Step)
			{
				Fixture.Tick(1);
			}
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			const TSharedPtr<FDependentSource> Source = TrackDependentSource(Location, Actor);
			if (!Source.IsValid())
			{
				return;
			}
			TMap<uint64, double> CapturedX;
			CaptureMovingDependents(MakeArrayView(&Source, 1), CapturedX);
			/** Three frames, oldest first: the payload stream's, the one the later payloads stamp, and the transform's. */
			uint64 ShortLocal = 0;
			uint64 TransformLocal = 0;
			int32 ShortServer = 0;
			int32 TransformServer = 0;
			if (!TestTrue(TEXT("A stamped client frame 8 frames back, for the payload stream"), FindStampedFrame(8, PayloadLocal, PayloadServer))
				|| !TestTrue(TEXT("A stamped client frame 6 frames back, for the later payloads"), FindStampedFrame(6, ShortLocal, ShortServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transform"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d)"), PayloadServer, ShortServer, TransformServer), PayloadServer < ShortServer && ShortServer < TransformServer))
			{
				return;
			}
			/** A payload copy: the source's state arrives along the payload from here, and the stream stands at that frame. Its own resim is left out. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			/** Longer than the wait and short of twice the wait, where it ends whatever the stream does, with a payload in every tick that stamps a frame short of the transform's. */
			constexpr double FedSeconds = 0.4;
			const double FedFromRealSeconds = ClientWorld->GetRealTimeSeconds();
			const double FedUntil = ClientWorld->GetTimeSeconds() + FedSeconds;
			for (int32 Step = 0; ClientWorld->GetTimeSeconds() < FedUntil && Step < 600; ++Step)
			{
				StateCache->NotePayloadServerFrame(ShortServer);
				Fixture.Tick(1);
			}
			const double FedRealSeconds = ClientWorld->GetRealTimeSeconds() - FedFromRealSeconds;
			TestTrue(FString::Printf(TEXT("The payloads were fed for longer than the wait in real time, which the wait is counted in (%.2f s)"), FedRealSeconds), FedRealSeconds > 0.25);
			if (!TestTrue(FString::Printf(TEXT("The transform was not queued on its own in %.1f s of payloads short of its frame"), FedSeconds), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore))
			{
				return;
			}
			/** No more payloads: the wait runs out. */
			constexpr double SilentSeconds = 1.0;
			const double SilentUntil = ClientWorld->GetTimeSeconds() + SilentSeconds;
			for (int32 Step = 0; ClientWorld->GetTimeSeconds() < SilentUntil && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 1200; ++Step)
			{
				Fixture.Tick(1);
			}
			TestTrue(FString::Printf(TEXT("The transform was queued once the payload stream had fallen silent, within %.1f s"), SilentSeconds), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore + 1);
			Fixture.Tick(3);
			TestTrue(FString::Printf(TEXT("The object took the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("transform kept aside lands once with its payload", [this]()
		{
			/** A replicated transform ahead of the payload stream is in no slot while it waits, so its capture still holds the prediction. The stream reaching its frame lands it: one compare and one correction report for the one server state. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the transform"), FindStampedFrame(4, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const auto IsAuthoritativeAt = [this, Actor](uint64 Frame)
			{
				TArray<UObject*> Authoritative;
				StateCache->GetAuthoritativeObjectsAtFrame(Frame, Authoritative);
				return Authoritative.Contains(Actor);
			};
			const auto ResimOf = [](const TArray<FCadenceGTResimTarget>& Targets, const AActor* Of)
			{
				return Targets.FindByPredicate([Of](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Of; });
			};
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const FCadenceStateCacheCounters Before = StateCache->GetCounters();
			Corrections.Reset();
			TestTrue(TEXT("The replicated transform of the later frame is claimed"), StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
			if (!TestTrue(TEXT("It is reported as left to the payload, once"), Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::LeftToPayload && Corrections[0].ServerFrame == TransformServer)
				|| !TestFalse(TEXT("Its capture holds no server state of the object while it waits"), IsAuthoritativeAt(TransformFrame))
				|| !TestTrue(TEXT("Nothing was compared while it waits"), StateCache->GetCounters().NumCompares == Before.NumCompares))
			{
				return;
			}
			FCadenceBodyState Waiting;
			const bool bReadWaiting = StateCache->ReadCachedState(Actor, TransformFrame, Waiting);
			TestTrue(FString::Printf(TEXT("Its capture still holds the prediction (up %.1f, predicted at %.1f)"), Waiting.X.Z, Location.Z), bReadWaiting && FMath::IsNearlyEqual(Waiting.X.Z, Location.Z, 0.1));
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			if (!TestNull(TEXT("It queues no resim while the payload stream is short of its frame"), ResimOf(Queued, Actor)))
			{
				return;
			}
			/** The stream goes past its stamp: the transform lands in the capture that payload lands in, its own or the next. */
			uint64 PastLocal = 0;
			if (!TestTrue(TEXT("The stamp just past the transform's maps to a client frame"), StateCache->MapServerFrameToLocal(TransformServer + 1, PastLocal)))
			{
				return;
			}
			const uint64 LandingFrame = FMath::Max(TransformFrame, StateCache->SnapToCaptureFrame(PastLocal));
			Corrections.Reset();
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			StateCache->TakePendingGTResims(Queued);
			const FCadenceGTResimTarget* Resim = ResimOf(Queued, Actor);
			CADENCE_TEST_NOT_NULL(TEXT("The stream going past its stamp queues the transform's resim"), Resim);
			TestEqual(TEXT("The resim starts at the capture the transform landed in"), Resim->LocalFrame, LandingFrame);
			TestTrue(TEXT("That capture holds the server state now"), IsAuthoritativeAt(LandingFrame));
			TestTrue(TEXT("One correction report for the one server state"), Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::None && Corrections[0].ServerFrame == TransformServer && Corrections[0].LocalFrame == LandingFrame);
			TestTrue(TEXT("One compare for the one server state"), StateCache->GetCounters().NumCompares == Before.NumCompares + 1);
		});

		It("transform written after its frame's pass lands with the next payload", [this]()
		{
			/** A write an input handler makes after a frame's <predicts> pass replicates under that frame's stamp, while its vars and the payload's copy of it travel with the next pass. Kept aside, the transform is not released by the payload of its own stamp, the pass before its write. The next payload's copy lands with the vars, and the kept one is behind it. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			uint64 CopyLocal = 0;
			int32 TransformServer = 0;
			int32 CopyServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the transform"), FindStampedFrame(7, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the next pass"), FindStampedFrame(4, CopyLocal, CopyServer)))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const uint64 CopyFrame = StateCache->SnapToCaptureFrame(CopyLocal);
			if (!TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d) and the transform's capture %llu is before the next pass's %llu"), PayloadServer, TransformServer, CopyServer,
				static_cast<unsigned long long>(TransformFrame), static_cast<unsigned long long>(CopyFrame)), PayloadServer < TransformServer && TransformServer < CopyServer && TransformFrame < CopyFrame))
			{
				return;
			}
			const auto IsAuthoritativeAt = [this, Actor](uint64 Frame)
			{
				TArray<UObject*> Authoritative;
				StateCache->GetAuthoritativeObjectsAtFrame(Frame, Authoritative);
				return Authoritative.Contains(Actor);
			};
			const auto ResimOf = [](const TArray<FCadenceGTResimTarget>& Targets, const AActor* Of)
			{
				return Targets.FindByPredicate([Of](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Of; });
			};
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			/** The payload of the transform's own stamp: the pass before its write. */
			StateCache->NotePayloadServerFrame(TransformServer);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			if (!TestNull(TEXT("The payload of its own stamp does not queue the transform's resim"), ResimOf(Queued, Actor))
				|| !TestFalse(TEXT("Its capture holds no server state of the object"), IsAuthoritativeAt(TransformFrame)))
			{
				return;
			}
			/** The next pass: the payload's copy of the write, where its vars land. */
			Corrections.Reset();
			StateCache->TryConsumeAuthoritativeState(Actor, CopyServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TakePendingGTResims(Queued);
			const FCadenceGTResimTarget* Resim = ResimOf(Queued, Actor);
			CADENCE_TEST_NOT_NULL(TEXT("The payload's copy queues the resim"), Resim);
			TestEqual(TEXT("The resim starts at the capture the copy landed in"), Resim->LocalFrame, CopyFrame);
			TestTrue(TEXT("The kept transform is dropped as behind the copy"), Corrections.ContainsByPredicate([TransformServer](const FCadenceCorrectionReport& Correction) { return Correction.ServerFrame == TransformServer && Correction.Dropped == ECadenceDroppedArrival::Older; }));
			TestFalse(TEXT("The transform's own capture never held it"), IsAuthoritativeAt(TransformFrame));
			FCadenceBodyState Landed;
			const bool bRead = StateCache->ReadCachedState(Actor, CopyFrame, Landed);
			TestTrue(FString::Printf(TEXT("The copy's capture holds the write (up %.1f, moved to %.1f)"), Landed.X.Z, Moved.Z), bRead && FMath::IsNearlyEqual(Landed.X.Z, Moved.Z, 0.1));
		});

		It("payload copy under the same stamp lands and the kept transform is a repeat", [this]()
		{
			/** A tick handler's write replicates under the stamp its payload carries, the payload a packet later. The transform kept aside does not count as received, so the payload's copy lands with the vars; once a payload is past the stamp the kept one is a repeat of what its capture holds. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the transform"), FindStampedFrame(4, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Corrections.Reset();
			TestTrue(TEXT("The payload's copy of the same stamp is claimed"), StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload));
			if (!TestTrue(TEXT("The copy lands in the transform's capture"), Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::None && Corrections[0].ServerFrame == TransformServer && Corrections[0].LocalFrame == TransformFrame))
			{
				return;
			}
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			TestTrue(TEXT("The copy queues the resim, at its capture"), Queued.ContainsByPredicate([Actor, TransformFrame](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor && Target.LocalFrame == TransformFrame; }));
			/** A payload past the stamp ends the kept transform's wait. */
			const uint64 ComparesBefore = StateCache->GetCounters().NumCompares;
			Corrections.Reset();
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			StateCache->TakePendingGTResims(Queued);
			TestTrue(TEXT("The kept transform is a repeat of what its capture holds"), Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::Repeat && Corrections[0].ServerFrame == TransformServer);
			TestTrue(TEXT("It is not compared a second time"), StateCache->GetCounters().NumCompares == ComparesBefore);
			TestFalse(TEXT("It queues no second resim"), Queued.ContainsByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; }));
		});

		It("kept transform that differs from the payload copy of its stamp lands with the next payload", [this]()
		{
			/** The payload's copy under a stamp is the object's state at that frame's <predicts> pass; replication's is the frame's last state, a write after the pass included. Where the two differ, the copy stays in the capture of its pass and replication's state lands with the payload past its stamp, where the vars of that later write land. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			uint64 LaterLocal = 0;
			int32 TransformServer = 0;
			int32 LaterServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the transform"), FindStampedFrame(7, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the later payload"), FindStampedFrame(3, LaterLocal, LaterServer)))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const uint64 LaterFrame = StateCache->SnapToCaptureFrame(LaterLocal);
			if (!TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d) and the transform's capture %llu is before the later payload's %llu"), PayloadServer, TransformServer, LaterServer,
				static_cast<unsigned long long>(TransformFrame), static_cast<unsigned long long>(LaterFrame)), PayloadServer < TransformServer && TransformServer < LaterServer && TransformFrame < LaterFrame))
			{
				return;
			}
			const FVector AfterThePass = Location + FVector(0.0, 0.0, 500.0);
			const FVector AtThePass = Location + FVector(0.0, 0.0, 900.0);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, AfterThePass, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, AtThePass, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->NotePayloadServerFrame(LaterServer);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			FCadenceBodyState AtOwn;
			FCadenceBodyState AtLater;
			const bool bReadOwn = StateCache->ReadCachedState(Actor, TransformFrame, AtOwn);
			const bool bReadLater = StateCache->ReadCachedState(Actor, LaterFrame, AtLater);
			TestTrue(FString::Printf(TEXT("The capture of its pass keeps the payload's copy (up %.1f, the copy at %.1f)"), AtOwn.X.Z, AtThePass.Z), bReadOwn && FMath::IsNearlyEqual(AtOwn.X.Z, AtThePass.Z, 0.1));
			TestTrue(FString::Printf(TEXT("The later payload's capture holds replication's state (up %.1f, replication's at %.1f)"), AtLater.X.Z, AfterThePass.Z), bReadLater && FMath::IsNearlyEqual(AtLater.X.Z, AfterThePass.Z, 0.1));
			TestTrue(TEXT("A resim of the object is queued"), Queued.ContainsByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; }));
		});

		It("several transforms of one object ahead of the stream start no resim", [this]()
		{
			/** A handler moves an object every tick and replication runs three frames ahead of the payload stream: no replicated transform queues a resim or lands another early, and each is resolved by the payload's copy of its own write. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 Locals[3] = { 0, 0, 0 };
			int32 Servers[3] = { 0, 0, 0 };
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the first transform"), FindStampedFrame(7, Locals[0], Servers[0]))
				|| !TestTrue(TEXT("A stamped client frame 5 frames back, for the second transform"), FindStampedFrame(5, Locals[1], Servers[1]))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the third transform"), FindStampedFrame(3, Locals[2], Servers[2])))
			{
				return;
			}
			const uint64 Frames[3] = { StateCache->SnapToCaptureFrame(Locals[0]), StateCache->SnapToCaptureFrame(Locals[1]), StateCache->SnapToCaptureFrame(Locals[2]) };
			if (!TestTrue(FString::Printf(TEXT("The four server frames come in order (%d, %d, %d, %d) and so do the three captures (%llu, %llu, %llu)"), PayloadServer, Servers[0], Servers[1], Servers[2],
				static_cast<unsigned long long>(Frames[0]), static_cast<unsigned long long>(Frames[1]), static_cast<unsigned long long>(Frames[2])),
				PayloadServer < Servers[0] && Servers[0] < Servers[1] && Servers[1] < Servers[2] && Frames[0] < Frames[1] && Frames[1] < Frames[2]))
			{
				return;
			}
			const auto IsAuthoritativeAt = [this, Actor](uint64 Frame)
			{
				TArray<UObject*> Authoritative;
				StateCache->GetAuthoritativeObjectsAtFrame(Frame, Authoritative);
				return Authoritative.Contains(Actor);
			};
			const auto ResimOf = [](const TArray<FCadenceGTResimTarget>& Targets, const AActor* Of)
			{
				return Targets.FindByPredicate([Of](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Of; });
			};
			const FVector Moves[3] = { Location + FVector(0.0, 0.0, 300.0), Location + FVector(0.0, 0.0, 600.0), Location + FVector(0.0, 0.0, 900.0) };
			const uint64 ComparesBefore = StateCache->GetCounters().NumCompares;
			TArray<FCadenceGTResimTarget> Queued;
			/** The three replicated transforms, each arriving while the ones before it still wait. */
			for (int32 Index = 0; Index < 3; ++Index)
			{
				TestTrue(FString::Printf(TEXT("Replicated transform %d is claimed"), Index + 1), StateCache->TryConsumeAuthoritativeState(Actor, Servers[Index], Moves[Index], FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
				StateCache->TakePendingGTResims(Queued);
				if (!TestNull(FString::Printf(TEXT("Replicated transform %d queues no resim, and lands none of those before it"), Index + 1), ResimOf(Queued, Actor))
					|| !TestFalse(FString::Printf(TEXT("No capture holds a server state of the object after replicated transform %d"), Index + 1), IsAuthoritativeAt(Frames[0]) || IsAuthoritativeAt(Frames[1]) || IsAuthoritativeAt(Frames[2])))
				{
					return;
				}
			}
			/** The payloads follow, one write each: each copy lands in its own capture and queues the resim there, and the replicated transform before it is a repeat. */
			for (int32 Index = 0; Index < 3; ++Index)
			{
				Corrections.Reset();
				StateCache->TryConsumeAuthoritativeState(Actor, Servers[Index], Moves[Index], FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
				StateCache->TakePendingGTResims(Queued);
				const FCadenceGTResimTarget* Resim = ResimOf(Queued, Actor);
				if (!TestNotNull(FString::Printf(TEXT("Payload copy %d queues a resim"), Index + 1), Resim))
				{
					return;
				}
				TestEqual(FString::Printf(TEXT("The resim of payload copy %d starts at its own capture, not at an earlier transform's"), Index + 1), Resim->LocalFrame, Frames[Index]);
				TestTrue(FString::Printf(TEXT("Payload copy %d lands in its own capture"), Index + 1), IsAuthoritativeAt(Frames[Index]));
				TestFalse(FString::Printf(TEXT("No later capture holds a server state after payload copy %d"), Index + 1), (Index < 1 && IsAuthoritativeAt(Frames[1])) || (Index < 2 && IsAuthoritativeAt(Frames[2])));
				const int32 ResolvedServer = (Index > 0) ? Servers[Index - 1] : INDEX_NONE;
				TestTrue(FString::Printf(TEXT("The replicated transform before payload copy %d is a repeat of what its capture holds"), Index + 1),
					Index == 0 || Corrections.ContainsByPredicate([ResolvedServer](const FCadenceCorrectionReport& Correction) { return Correction.ServerFrame == ResolvedServer && Correction.Dropped == ECadenceDroppedArrival::Repeat; }));
			}
			/** A payload past the last stamp resolves the last replicated transform the same way. */
			StateCache->NotePayloadServerFrame(Servers[2] + 1);
			StateCache->TakePendingGTResims(Queued);
			TestNull(TEXT("The last replicated transform queues no resim either"), ResimOf(Queued, Actor));
			TestTrue(TEXT("Three compares for the three server states, the payload copies'"), StateCache->GetCounters().NumCompares == ComparesBefore + 3);
		});

		for (const UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream Stream : { UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::Never, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::NotForObject })
		{
			const bool bNoPayloadAtAll = Stream == UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::Never;
			It(bNoPayloadAtAll ? TEXT("transform lands on arrival when no payload is ever sent") : TEXT("transform lands on arrival when payloads never carry the object's transform"), [this, Stream]()
			{
				/** With no payload copy to wait for, a replicated transform of a predicted object lands when it arrives and queues its resim at once: nothing is kept. */
				const FVector Location(100.0, 300.0, 50.0);
				AActor* Actor = nullptr;
				int32 PayloadServer = 0;
				uint64 TransformLocal = 0;
				int32 TransformServer = 0;
				if (!SetUpPayloadStream(Location, Actor, PayloadServer, nullptr, Stream)
					|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the transform"), FindStampedFrame(4, TransformLocal, TransformServer))
					|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the stamp 8 frames back, %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
				{
					return;
				}
				const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
				const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
				const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
				const UWorld* ClientWorld = Fixture.ClientContext.World;
				Corrections.Reset();
				Resims.Reset();
				TestTrue(TEXT("The replicated transform is claimed"), StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr));
				TestTrue(TEXT("It lands in its own capture when it arrives"), Corrections.Num() == 1 && Corrections[0].Dropped == ECadenceDroppedArrival::None && Corrections[0].ServerFrame == TransformServer && Corrections[0].LocalFrame == TransformFrame);
				TestTrue(TEXT("Nothing waits for a payload"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore);
				/** The resim it queued is the driver's to take: the next tick runs it. */
				Fixture.Tick(1);
				TestTrue(TEXT("Its resim ran in the next tick"), Resims.ContainsByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld && !Report.bSkipped; }));
				TestTrue(FString::Printf(TEXT("The object took the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
			});
		}

		It("move outside a handler lands with the first payload past its stamp", [this]()
		{
			/** The object's transform came by payload before, and these two writes are carried by none: each lands with the first payload past its stamp and is judged there, so the one that matches the prediction replays nothing and the one that differs moves the object. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 Locals[4] = { 0, 0, 0, 0 };
			int32 Servers[4] = { 0, 0, 0, 0 };
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the write that matches"), FindStampedFrame(7, Locals[0], Servers[0]))
				|| !TestTrue(TEXT("A stamped client frame 6 frames back, for the payload past it"), FindStampedFrame(6, Locals[1], Servers[1]))
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the write that differs"), FindStampedFrame(4, Locals[2], Servers[2]))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the payload past it"), FindStampedFrame(3, Locals[3], Servers[3]))
				|| !TestTrue(FString::Printf(TEXT("The five server frames come in order (%d, %d, %d, %d, %d)"), PayloadServer, Servers[0], Servers[1], Servers[2], Servers[3]),
					PayloadServer < Servers[0] && Servers[0] < Servers[1] && Servers[1] < Servers[2] && Servers[2] < Servers[3]))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const auto ResimOf = [](const TArray<FCadenceGTResimTarget>& Targets, const AActor* Of)
			{
				return Targets.FindByPredicate([Of](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Of; });
			};
			TArray<FCadenceGTResimTarget> Queued;
			/** The write that matches the prediction: not released by the payload of its own stamp, landed by the one past it, and the pass it queues is skipped. */
			StateCache->TryConsumeAuthoritativeState(Actor, Servers[0], Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->NotePayloadServerFrame(Servers[0]);
			StateCache->TakePendingGTResims(Queued);
			if (!TestNull(TEXT("The payload of its own stamp does not queue the matching write"), ResimOf(Queued, Actor)))
			{
				return;
			}
			Corrections.Reset();
			Resims.Reset();
			StateCache->NotePayloadServerFrame(Servers[1]);
			Fixture.Tick(2);
			TestTrue(TEXT("The matching write landed with the payload past its stamp"), Corrections.ContainsByPredicate([Actor, MatchingServer = Servers[0]](const FCadenceCorrectionReport& Correction) { return Correction.Object == Actor && Correction.ServerFrame == MatchingServer && Correction.Dropped == ECadenceDroppedArrival::None; }));
			TestFalse(TEXT("No resim of the client replayed for a write that matches the prediction"), Resims.ContainsByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld && !Report.bSkipped; }));
			TestTrue(FString::Printf(TEXT("The object stayed where it was predicted (up %.1f, predicted at %.1f)"), Actor->GetActorLocation().Z, Location.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Location.Z, 1.0));
			/** The write that differs: the same wait, then a resim that replays and puts the object on it. */
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			StateCache->TryConsumeAuthoritativeState(Actor, Servers[2], Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->NotePayloadServerFrame(Servers[2]);
			StateCache->TakePendingGTResims(Queued);
			if (!TestNull(TEXT("The payload of its own stamp does not queue the differing write"), ResimOf(Queued, Actor)))
			{
				return;
			}
			Resims.Reset();
			StateCache->NotePayloadServerFrame(Servers[3]);
			Fixture.Tick(2);
			TestTrue(TEXT("A resim of the client replayed for the write that differs"), Resims.ContainsByPredicate([ClientWorld](const FCadenceResimReport& Report) { return Report.World == ClientWorld && !Report.bSkipped; }));
			TestTrue(FString::Printf(TEXT("The object took the write that differs (up %.1f, the write at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("transforms keep landing after the payload stream stops for good", [this]()
		{
			/** The payload stream ran and then stops, while the server keeps moving the object for 300 ticks: every replicated transform lands within twice the wait of its arrival, the object ends on the last one, and nothing is left waiting. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("0.25"));
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			/** Each transform sent, with the real time it was sent at. */
			TArray<TPair<int32, double>> Sent;
			int32 NewestLanded = INDEX_NONE;
			double WorstLandingLagSeconds = 0.0;
			/** The transforms sent that no landing has reached or passed yet: the ones that wait. */
			int32 NumWaiting = 0;
			int32 MaxNumWaiting = 0;
			FVector LastSent = Location;
			const auto NoteLandings = [this, Actor, ClientWorld, &Sent, &NewestLanded, &WorstLandingLagSeconds, &NumWaiting, &MaxNumWaiting]()
			{
				for (const FCadenceCorrectionReport& Correction : Corrections)
				{
					if (Correction.Object == Actor && Correction.Dropped == ECadenceDroppedArrival::None && !Correction.bTimeoutCorrected && Correction.ServerFrame > NewestLanded)
					{
						NewestLanded = Correction.ServerFrame;
					}
				}
				Corrections.Reset();
				/** The oldest transform newer than the newest landed is the one that has waited longest. */
				NumWaiting = 0;
				for (const TPair<int32, double>& Entry : Sent)
				{
					if (Entry.Key > NewestLanded)
					{
						WorstLandingLagSeconds = (NumWaiting == 0) ? FMath::Max(WorstLandingLagSeconds, ClientWorld->GetRealTimeSeconds() - Entry.Value) : WorstLandingLagSeconds;
						++NumWaiting;
					}
				}
				MaxNumWaiting = FMath::Max(MaxNumWaiting, NumWaiting);
			};
			Corrections.Reset();
			constexpr int32 NumMovingTicks = 300;
			for (int32 Tick = 0; Tick < NumMovingTicks; ++Tick)
			{
				uint64 NewestLocal = 0;
				int32 NewestServer = 0;
				if (FindStampedFrame(3, NewestLocal, NewestServer) && NewestServer > PayloadServer && (Sent.IsEmpty() || NewestServer > Sent.Last().Key))
				{
					LastSent = Location + FVector(0.0, 0.0, 2.0 * (Sent.Num() + 1));
					StateCache->TryConsumeAuthoritativeState(Actor, NewestServer, LastSent, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
					Sent.Emplace(NewestServer, ClientWorld->GetRealTimeSeconds());
				}
				Fixture.Tick(1);
				NoteLandings();
			}
			/** The server stops moving it: the last transforms land within the wait. */
			const double DrainUntil = ClientWorld->GetRealTimeSeconds() + 1.0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < DrainUntil && Step < 1200; ++Step)
			{
				Fixture.Tick(1);
				NoteLandings();
			}
			if (!TestTrue(FString::Printf(TEXT("The server moved the object in at least 100 of the %d ticks (%d transforms sent)"), NumMovingTicks, Sent.Num()), Sent.Num() >= 100))
			{
				return;
			}
			TestTrue(FString::Printf(TEXT("No transform waited longer than twice the wait of 0.25 s, and a frame, to be passed by a landing (worst %.2f s)"), WorstLandingLagSeconds), WorstLandingLagSeconds < 0.6);
			TestEqual(TEXT("The newest transform landed is the last one sent"), NewestLanded, Sent.Last().Key);
			AddInfo(FString::Printf(TEXT("CADENCEWAITING|sent=%d|maxWaiting=%d|waitingAtEnd=%d|worstLandingLagSeconds=%.3f"), Sent.Num(), MaxNumWaiting, NumWaiting, WorstLandingLagSeconds));
			TestTrue(FString::Printf(TEXT("The transforms waiting at once stay bounded by the wait (%d at most) and none waits at the end (%d)"), MaxNumWaiting, NumWaiting), MaxNumWaiting <= 64 && NumWaiting == 0);
			TestTrue(FString::Printf(TEXT("The object ended on the last transform (up %.1f, the last at %.1f)"), Actor->GetActorLocation().Z, LastSent.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, LastSent.Z, 1.0));
			/** A payload past every stamp would release whatever still waited: nothing does. */
			StateCache->NotePayloadServerFrame(Sent.Last().Key + 100000);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			Fixture.Tick(2);
			NoteLandings();
			TestFalse(TEXT("Nothing was left waiting for a payload"), Queued.ContainsByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; }));
		});

		It("second write under one stamp is the one that lands", [this]()
		{
			/** Two writes of one server frame reach the client as two replicated transforms under one stamp, both ahead of the payload stream. The stream then passes their frame in a later capture: the later arrival is the frame's last state, and the object ends on it. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			uint64 LaterLocal = 0;
			int32 TransformServer = 0;
			int32 LaterServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the two transforms"), FindStampedFrame(7, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the later payload"), FindStampedFrame(3, LaterLocal, LaterServer)))
			{
				return;
			}
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			const uint64 LaterFrame = StateCache->SnapToCaptureFrame(LaterLocal);
			if (!TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d) and the transforms' capture %llu is before the later payload's %llu"), PayloadServer, TransformServer, LaterServer,
				static_cast<unsigned long long>(TransformFrame), static_cast<unsigned long long>(LaterFrame)), PayloadServer < TransformServer && TransformServer < LaterServer && TransformFrame < LaterFrame))
			{
				return;
			}
			const FVector First = Location + FVector(0.0, 0.0, 500.0);
			const FVector Second = Location + FVector(0.0, 0.0, 900.0);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Second, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->NotePayloadServerFrame(LaterServer);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			TestTrue(TEXT("The stream going past the stamp queued the object's resim"), Queued.ContainsByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; }));
			FCadenceBodyState Landed;
			const bool bRead = StateCache->ReadCachedState(Actor, LaterFrame, Landed);
			TestTrue(FString::Printf(TEXT("The later payload's capture holds the second write (up %.1f, the first at %.1f, the second at %.1f)"), Landed.X.Z, First.Z, Second.Z), bRead && FMath::IsNearlyEqual(Landed.X.Z, Second.Z, 0.1));
		});

		It("newer write stands when a waiting transform goes to its source", [this]()
		{
			/** A replicated transform waits ahead of the payload stream. A newer write of the object is turned away to the stock path, which applies it. The source then goes: the waiting transform is behind what the object holds, so it is not applied over it. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			int32 SourceId = INDEX_NONE;
			uint64 TransformLocal = 0;
			uint64 NewerLocal = 0;
			int32 TransformServer = 0;
			int32 NewerServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer, &SourceId)
				|| !TestTrue(TEXT("A stamped client frame 6 frames back, for the waiting transform"), FindStampedFrame(6, TransformLocal, TransformServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the newer write"), FindStampedFrame(3, NewerLocal, NewerServer))
				|| !TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d)"), PayloadServer, TransformServer, NewerServer), PayloadServer < TransformServer && TransformServer < NewerServer))
			{
				return;
			}
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const FVector MovedAgain = Location + FVector(0.0, 0.0, 900.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			/** With client prediction off the cache turns the newer write away, and the caller applies it as the stock path does. */
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 0);
			const bool bClaimed = StateCache->TryConsumeAuthoritativeState(Actor, NewerServer, MovedAgain, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			Fixture.CVars.SetInt(TEXT("cadence.ClientPrediction"), 1);
			if (!TestFalse(TEXT("The newer write is turned away to the stock path"), bClaimed))
			{
				return;
			}
			Actor->SetActorLocation(MovedAgain);
			StateCache->UnregisterSource(SourceId);
			Fixture.Tick(1);
			TestTrue(FString::Printf(TEXT("The object keeps the newer write when its source goes (up %.1f, the waiting transform at %.1f, the newer write at %.1f)"), Actor->GetActorLocation().Z, Moved.Z, MovedAgain.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, MovedAgain.Z, 1.0));
		});

		It("waiting transform goes to its source when another object's landing removes that source", [this]()
		{
			/** Two objects have a transform waiting and the payload stream passes both in one pass. A listener of the first landing removes the second object's source: that object still takes its transform, which was claimed when it arrived. */
			const FVector FirstLocation(100.0, 300.0, 50.0);
			const FVector SecondLocation(400.0, 300.0, 50.0);
			AActor* FirstActor = nullptr;
			AActor* SecondActor = nullptr;
			int32 FirstPayloadServer = 0;
			int32 SecondPayloadServer = 0;
			int32 SecondSourceId = INDEX_NONE;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(FirstLocation, FirstActor, FirstPayloadServer)
				|| !SetUpPayloadStream(SecondLocation, SecondActor, SecondPayloadServer, &SecondSourceId)
				|| !TestTrue(TEXT("Two objects"), FirstActor != SecondActor)
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transforms"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transforms' server frame %d is past both payload streams (%d, %d)"), TransformServer, FirstPayloadServer, SecondPayloadServer), FirstPayloadServer < TransformServer && SecondPayloadServer < TransformServer))
			{
				return;
			}
			const FVector FirstMoved = FirstLocation + FVector(0.0, 0.0, 500.0);
			const FVector SecondMoved = SecondLocation + FVector(0.0, 0.0, 700.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(FirstActor, TransformServer, FirstMoved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(SecondActor, TransformServer, SecondMoved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("Both replicated transforms wait for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 2))
			{
				return;
			}
			bool bRemoved = false;
			const FDelegateHandle Handle = UE::Cadence::Reports::OnCorrection().AddLambda([this, FirstActor, SecondSourceId, &bRemoved](const FCadenceCorrectionReport& Report)
			{
				if (!bRemoved && Report.Object == FirstActor && Report.Dropped == ECadenceDroppedArrival::None)
				{
					bRemoved = true;
					StateCache->UnregisterSource(SecondSourceId);
				}
			});
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			UE::Cadence::Reports::OnCorrection().Remove(Handle);
			TestTrue(TEXT("The first object's landing was reported and its listener removed the second object's source"), bRemoved);
			TestTrue(FString::Printf(TEXT("The second object took its waiting transform (up %.1f, the transform at %.1f)"), SecondActor->GetActorLocation().Z, SecondMoved.Z), FMath::IsNearlyEqual(SecondActor->GetActorLocation().Z, SecondMoved.Z, 1.0));
		});

		It("earlier write under one stamp does not land over a later one that landed while it waited", [this]()
		{
			/** A transform waits; the stream passes its stamp; a second write under the same stamp arrives before the driver's pass and lands. The first one, out of its wait, leaves it alone. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 5 frames back, for the two writes"), FindStampedFrame(5, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("Their server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const FVector First = Location + FVector(0.0, 0.0, 500.0);
			const FVector Second = Location + FVector(0.0, 0.0, 900.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The first write waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Second, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			TestTrue(TEXT("The second write, behind the stream by now, does not wait"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1);
			Fixture.Tick(4);
			TestTrue(FString::Printf(TEXT("The object ends on the second write (up %.1f, the first at %.1f, the second at %.1f)"), Actor->GetActorLocation().Z, First.Z, Second.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Second.Z, 1.0));
		});

		It("waiting transform that lands past the object's request keeps that request from being skipped", [this]()
		{
			/** A payload copy that differs queues a request at its capture. A transform of a later frame waits, differs for real and lands past that request: the compare at the request's capture does not see it, so the request is marked. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 EarlierLocal = 0;
			uint64 TransformLocal = 0;
			int32 EarlierServer = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 7 frames back, for the payload copy"), FindStampedFrame(7, EarlierLocal, EarlierServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transform"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d)"), PayloadServer, EarlierServer, TransformServer), PayloadServer < EarlierServer && EarlierServer < TransformServer))
			{
				return;
			}
			const uint64 EarlierFrame = StateCache->SnapToCaptureFrame(EarlierLocal);
			const uint64 TransformFrame = StateCache->SnapToCaptureFrame(TransformLocal);
			if (!TestTrue(TEXT("The payload copy's capture is before the transform's"), EarlierFrame < TransformFrame))
			{
				return;
			}
			StateCache->TryConsumeAuthoritativeState(Actor, EarlierServer, Location + FVector(0.0, 0.0, 200.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Location + FVector(0.0, 0.0, 700.0), FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			TArray<FCadenceGTResimTarget> Queued;
			StateCache->TakePendingGTResims(Queued);
			const FCadenceGTResimTarget* Request = Queued.FindByPredicate([Actor](const FCadenceGTResimTarget& Target) { return Target.Object.Get() == Actor; });
			CADENCE_TEST_NOT_NULL(TEXT("The object has one request"), Request);
			TestEqual(TEXT("It starts at the payload copy's capture"), Request->LocalFrame, EarlierFrame);
			TestTrue(TEXT("It is marked as landing later too, so a match at its own capture does not skip it"), Request->bLandsLater);
		});

		It("timeout correction stays while a transform stamped after its capture waits, and gives way when that transform lands", [this]()
		{
			/** The timeout took a prediction back. A replicated transform for the object then waits for the payload stream: the object stays on the corrected state while it waits, not on the old prediction again, and takes the server's when the transform lands. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("0.5"));
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			const FVector OtherLocation(400.0, 300.0, 50.0);
			AActor* OtherActor = nullptr;
			int32 OtherPayloadServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer) || !SetUpPayloadStream(OtherLocation, OtherActor, OtherPayloadServer))
			{
				return;
			}
			/** Heard a second time, with the same state: the timeout judges a source that cannot say what the server sends only once it was heard twice. */
			Fixture.Tick(2);
			uint64 AgainLocal = 0;
			int32 AgainServer = 0;
			if (!TestTrue(TEXT("A stamped client frame for the object's second state"), FindStampedFrame(0, AgainLocal, AgainServer)) || !TestTrue(TEXT("It is past the first"), AgainServer > PayloadServer))
			{
				return;
			}
			PayloadServer = AgainServer;
			StateCache->TryConsumeAuthoritativeState(Actor, AgainServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			Fixture.Tick(2);
			const FVector Mispredicted = Location + FVector(0.0, 0.0, 900.0);
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			Actor->SetActorLocation(Mispredicted);
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			Corrections.Reset();
			auto TimeoutCorrected = [this, Actor]() { return Corrections.ContainsByPredicate([Actor](const FCadenceCorrectionReport& Correction) { return Correction.Object == Actor && Correction.bTimeoutCorrected; }); };
			const double CorrectedUntil = ClientWorld->GetRealTimeSeconds() + 3.0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < CorrectedUntil && !TimeoutCorrected() && Step < 2400; ++Step)
			{
				/** The server keeps speaking, of another object: it is known past the misprediction, so the silence about this one counts. */
				uint64 HeardLocal = 0;
				int32 HeardServer = 0;
				if (FindStampedFrame(0, HeardLocal, HeardServer) && HeardServer > PayloadServer)
				{
					PayloadServer = HeardServer;
					StateCache->TryConsumeAuthoritativeState(OtherActor, HeardServer, OtherLocation, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
				}
				Fixture.Tick(1);
			}
			Fixture.Tick(4);
			if (!TestTrue(TEXT("The timeout took the unconfirmed prediction back within 3 s"), TimeoutCorrected())
				|| !TestTrue(FString::Printf(TEXT("The object is back on the last real state (up %.1f, that state at %.1f)"), Actor->GetActorLocation().Z, Location.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Location.Z, 1.0))
				|| !TestTrue(TEXT("A stamped client frame for the transform"), FindStampedFrame(0, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			double FarthestWhileWaiting = 0.0;
			for (int32 Step = 0; Step < 6 && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore; ++Step)
			{
				Fixture.Tick(1);
				if (StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore)
				{
					FarthestWhileWaiting = FMath::Max(FarthestWhileWaiting, FMath::Abs(Actor->GetActorLocation().Z - Location.Z));
				}
			}
			TestTrue(FString::Printf(TEXT("While the transform waits the object stays on the corrected state (%.1f cm from it at the farthest, its old prediction %.1f cm away)"), FarthestWhileWaiting, Mispredicted.Z - Location.Z), FarthestWhileWaiting < 1.0);
			const double LandedUntil = ClientWorld->GetRealTimeSeconds() + 2.0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < LandedUntil && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 2400; ++Step)
			{
				Fixture.Tick(1);
			}
			Fixture.Tick(3);
			TestTrue(FString::Printf(TEXT("The object took the transform when it landed (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("later write under one stamp lands over one that landed before any payload came", [this]()
		{
			/** A write lands the stock way while no payload has ever arrived. Payloads then start, short of its stamp, and a second write under that stamp waits for them: it is the later one and lands when the stream is past it. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer, nullptr, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::Never)
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the two writes"), FindStampedFrame(4, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("Their server frame %d is past the frame the payloads will start at, %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const FVector First = Location + FVector(0.0, 0.0, 500.0);
			const FVector Second = Location + FVector(0.0, 0.0, 900.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("With no payload ever the first write does not wait"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore))
			{
				return;
			}
			/** The object's transform comes along a payload from here, of a frame short of the writes'. */
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Second, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The second write waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			Fixture.Tick(4);
			TestTrue(FString::Printf(TEXT("The object ends on the second write (up %.1f, the first at %.1f, the second at %.1f)"), Actor->GetActorLocation().Z, First.Z, Second.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Second.Z, 1.0));
		});

		for (const bool bKeptWrite : { false, true })
		{
			It(bKeptWrite ? "write repeated under one stamp after a later one was kept leaves the kept one behind it" : "write repeated under one stamp, with no other write kept, is a repeat", [this, bKeptWrite]()
			{
				/** A write lands; a second write under its stamp may wait for the payload stream; the stream passes the stamp and the server's first value arrives again, a repeat of what the capture holds and the server's last word. A kept one, out of its wait, is behind it. */
				const FVector Location(100.0, 300.0, 50.0);
				AActor* Actor = nullptr;
				int32 PayloadServer = 0;
				uint64 TransformLocal = 0;
				int32 TransformServer = 0;
				if (!SetUpPayloadStream(Location, Actor, PayloadServer, nullptr, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::Never)
					|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the three writes"), FindStampedFrame(4, TransformLocal, TransformServer))
					|| !TestTrue(FString::Printf(TEXT("Their server frame %d is past the frame the payloads will start at, %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
				{
					return;
				}
				const FVector First = Location + FVector(0.0, 0.0, 500.0);
				const FVector Second = Location + FVector(0.0, 0.0, 900.0);
				const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
				Corrections.Reset();
				StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
				if (!TestTrue(TEXT("With no payload ever the first write does not wait"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore))
				{
					return;
				}
				StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
				if (bKeptWrite)
				{
					StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Second, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
					if (!TestTrue(TEXT("The second write waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
					{
						return;
					}
				}
				StateCache->NotePayloadServerFrame(TransformServer + 1);
				const uint64 AwaitingAtRepeat = StateCache->GetCounters().NumReplicationAwaitingPayload;
				StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
				TestTrue(TEXT("The repeat of the first write, behind the stream by now, does not wait"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingAtRepeat);
				Fixture.Tick(4);
				int32 NumRepeats = 0;
				for (const FCadenceCorrectionReport& Correction : Corrections) //-V1078
				{
					NumRepeats += (Correction.ServerFrame == TransformServer && Correction.Dropped == ECadenceDroppedArrival::Repeat) ? 1 : 0;
				}
				AddInfo(FString::Printf(TEXT("REPEATEDWRITE|kept %d|the object ends up %.1f; the payload's copy at %.1f, the repeated write at %.1f, the kept one at %.1f; %d repeat(s) reported for the stamp"), bKeptWrite ? 1 : 0, Actor->GetActorLocation().Z, Location.Z, First.Z, Second.Z, NumRepeats));
				TestEqual(TEXT("The repeated write is reported as a repeat, and so is the kept one once it is out of its wait"), NumRepeats, bKeptWrite ? 2 : 1);
				TestFalse(FString::Printf(TEXT("The kept write, older than the repeat, does not land over it (up %.1f, the kept one at %.1f)"), Actor->GetActorLocation().Z, Second.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Second.Z, 1.0));
			});
		}

		It("source removed while a write waits behind a later one of its stamp leaves the object on the later one", [this]()
		{
			/** A write lands; a second under its stamp waits for the payload stream; the first value arrives again, the later arrival, and holds the capture. The source goes before anything replays: the object takes the later arrival, not the waiting one. */
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			int32 SourceId = INDEX_NONE;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer, &SourceId, UE::Cadence::Tests::Private::ReportsSpec::EPayloadStream::Never)
				|| !TestTrue(TEXT("A stamped client frame 4 frames back, for the three writes"), FindStampedFrame(4, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("Their server frame %d is past the frame the payloads will start at, %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const FVector First = Location + FVector(0.0, 0.0, 500.0);
			const FVector Second = Location + FVector(0.0, 0.0, 900.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->TryConsumeAuthoritativeState(Actor, PayloadServer, Location, FQuat::Identity, nullptr, nullptr, nullptr, nullptr, IReplicatedMovementHandler::EChannel::Payload);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Second, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The second write waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			StateCache->NotePayloadServerFrame(TransformServer + 1);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, First, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			StateCache->UnregisterSource(SourceId);
			Fixture.Tick(1);
			AddInfo(FString::Printf(TEXT("REPEATEDWRITE|source removed|the object ends up %.1f; the waiting write at %.1f, the later arrival of the stamp at %.1f"), Actor->GetActorLocation().Z, Second.Z, First.Z));
			TestTrue(FString::Printf(TEXT("The object holds the later arrival of the stamp when its source goes (up %.1f, the waiting write at %.1f, the later arrival at %.1f)"), Actor->GetActorLocation().Z, Second.Z, First.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, First.Z, 1.0));
		});

		It("stale payloads do not hold a transform past twice the wait", [this]()
		{
			/** A replicated transform waits ahead of the payload stream while payloads keep arriving that never reach its frame. Twice cadence.VariableFrame.TransformWaitsForPayloadSeconds after it arrived it is queued on its own, whatever the stream does. */
			if (!StopEmptyPayloads())
			{
				return;
			}
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("0.25"));
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 ShortLocal = 0;
			uint64 TransformLocal = 0;
			int32 ShortServer = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 6 frames back, for the later payloads"), FindStampedFrame(6, ShortLocal, ShortServer))
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transform"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The three server frames come in order (%d, %d, %d)"), PayloadServer, ShortServer, TransformServer), PayloadServer < ShortServer && ShortServer < TransformServer))
			{
				return;
			}
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			const double ArrivedAt = ClientWorld->GetRealTimeSeconds();
			constexpr double FedSeconds = 1.0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < ArrivedAt + FedSeconds && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 1200; ++Step)
			{
				StateCache->NotePayloadServerFrame(ShortServer);
				Fixture.Tick(1);
			}
			const double WaitedSeconds = ClientWorld->GetRealTimeSeconds() - ArrivedAt;
			TestTrue(FString::Printf(TEXT("The transform was queued on its own after twice the wait of 0.25 s, with a payload short of its frame in every tick (waited %.2f s)"), WaitedSeconds),
				StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore + 1 && WaitedSeconds > 0.5 && WaitedSeconds < 0.7);
			Fixture.Tick(3);
			TestTrue(FString::Printf(TEXT("The object took the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("waiting transform is no silence to the timeout", [this]()
		{
			/** The client predicts a move and the server's transform that confirms it waits ahead of a payload stream gone silent. It is server word in no slot: the timeout does not take the object back to the older state it last landed. */
			if (!StopEmptyPayloads())
			{
				return;
			}
			/** A wait longer than the timeout's limit (the delivery lag and 150 ms), so the judge has the time to act inside it. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("1.0"));
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transform"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			/** The prediction the kept transform confirms: without the server's word the timeout would have it to take back. */
			Actor->SetActorLocation(Moved);
			Fixture.Tick(2);
			if (!TestTrue(TEXT("A stamped client frame for the transform, after the predicted move"), FindStampedFrame(1, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			Corrections.Reset();
			constexpr double SilentSeconds = 3.0;
			const double SilentUntil = ClientWorld->GetRealTimeSeconds() + SilentSeconds;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < SilentUntil && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 1200; ++Step)
			{
				Fixture.Tick(1);
			}
			TestTrue(FString::Printf(TEXT("The transform was queued once the payload stream had been silent, within %.1f s"), SilentSeconds), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore + 1);
			Fixture.Tick(3);
			TestFalse(TEXT("No timeout correction of the object while the transform waited or when it landed"), Corrections.ContainsByPredicate([Actor](const FCadenceCorrectionReport& Correction) { return Correction.Object == Actor && Correction.bTimeoutCorrected; }));
			TestTrue(FString::Printf(TEXT("The object took the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("waiting transform is not delivered by the timeout while it waits", [this]()
		{
			/** The client's prediction differs from the transform that waits: the timeout does not deliver the kept state as its own correction inside the wait, the landing does, once. */
			if (!StopEmptyPayloads())
			{
				return;
			}
			/** A wait longer than the timeout's limit (the delivery lag and 150 ms), so the judge has the time to act inside it. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("1.0"));
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer))
			{
				return;
			}
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const FVector Mispredicted = Location + FVector(0.0, 0.0, 900.0);
			Actor->SetActorLocation(Mispredicted);
			Fixture.Tick(2);
			if (!TestTrue(TEXT("A stamped client frame for the transform, after the predicted move"), FindStampedFrame(1, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			Corrections.Reset();
			constexpr double SilentSeconds = 3.0;
			const double SilentUntil = ClientWorld->GetRealTimeSeconds() + SilentSeconds;
			int32 NumTimeoutCorrectionsWhileWaiting = 0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < SilentUntil && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 1200; ++Step)
			{
				/** The tick that releases the transform included: a correction the timeout made in it is one made before the landing. */
				Fixture.Tick(1);
				NumTimeoutCorrectionsWhileWaiting += Corrections.ContainsByPredicate([Actor](const FCadenceCorrectionReport& Correction) { return Correction.Object == Actor && Correction.bTimeoutCorrected; }) ? 1 : 0;
			}
			TestTrue(FString::Printf(TEXT("The transform was queued once the payload stream had been silent, within %.1f s"), SilentSeconds), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore + 1);
			TestEqual(TEXT("No timeout correction of the object while the transform waited"), NumTimeoutCorrectionsWhileWaiting, 0);
			Fixture.Tick(3);
			TestTrue(FString::Printf(TEXT("The object took the transform (up %.1f, the transform at %.1f)"), Actor->GetActorLocation().Z, Moved.Z), FMath::IsNearlyEqual(Actor->GetActorLocation().Z, Moved.Z, 1.0));
		});

		It("waiting transform outlasts a frame longer than the wait", [this]()
		{
			/** Packets are received before a frame's real time is added, so after a hitch the frame's whole length would count against a transform that arrived in it: its wait starts at the first pass that sees it. */
			if (!StopEmptyPayloads())
			{
				return;
			}
			const FVector Location(100.0, 300.0, 50.0);
			AActor* Actor = nullptr;
			int32 PayloadServer = 0;
			uint64 TransformLocal = 0;
			int32 TransformServer = 0;
			if (!SetUpPayloadStream(Location, Actor, PayloadServer)
				|| !TestTrue(TEXT("A stamped client frame 3 frames back, for the transform"), FindStampedFrame(3, TransformLocal, TransformServer))
				|| !TestTrue(FString::Printf(TEXT("The transform's server frame %d is past the payload stream's %d"), TransformServer, PayloadServer), PayloadServer < TransformServer))
			{
				return;
			}
			const FVector Moved = Location + FVector(0.0, 0.0, 500.0);
			const uint64 AwaitingBefore = StateCache->GetCounters().NumReplicationAwaitingPayload;
			StateCache->TryConsumeAuthoritativeState(Actor, TransformServer, Moved, FQuat::Identity, nullptr, nullptr, nullptr, nullptr);
			if (!TestTrue(TEXT("The replicated transform waits for the payload stream"), StateCache->GetCounters().NumReplicationAwaitingPayload == AwaitingBefore + 1))
			{
				return;
			}
			const uint64 QueuedAfterWaitBefore = StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait;
			/** The wait is set, not read: shorter than the 0.3 s frame below. */
			Fixture.CVars.SetString(TEXT("cadence.VariableFrame.TransformWaitsForPayloadSeconds"), TEXT("0.25"));
			Fixture.TickTimes(0.3f, 0.3f);
			TestEqual(TEXT("The frame it arrived in, longer than the wait, does not end its wait"), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait, QueuedAfterWaitBefore);
			const UWorld* ClientWorld = Fixture.ClientContext.World;
			const double SilentUntil = ClientWorld->GetRealTimeSeconds() + 1.0;
			for (int32 Step = 0; ClientWorld->GetRealTimeSeconds() < SilentUntil && StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait == QueuedAfterWaitBefore && Step < 1200; ++Step)
			{
				Fixture.Tick(1);
			}
			TestEqual(TEXT("The stream's silence ends it afterwards"), StateCache->GetCounters().NumReplicationQueuedAfterPayloadWait, QueuedAfterWaitBefore + 1);
		});
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
