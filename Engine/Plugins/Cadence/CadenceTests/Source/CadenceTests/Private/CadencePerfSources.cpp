// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CadencePerfSources.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Engine/Level.h"
#include "Engine/World.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "UObject/Package.h"

namespace UE::Cadence::Tests::Private
{
	/** The pose in the summary and, when asked, the velocity as opaque bytes; every object is rewound, so a resim re-derives them all. */
	class FPerfStateSource : public ICadenceStateSource
	{
	public:
		FPerfStateSource(UCadencePerfTrackedObject* InObject, bool bInWithOpaque, const TSharedRef<FPerfSourceSet::FSwitches>& InSwitches)
			: Object(InObject)
			, bWithOpaque(bInWithOpaque)
			, Switches(InSwitches)
		{
		}

		virtual bool HasPredictedWriteSince_GameThread(uint64 Frame) const override
		{
			return !Switches->bPlayedBack;
		}

		virtual void SaveOpaqueState_GameThread(TArray<uint8>& OutBytes) const override
		{
			const UCadencePerfTrackedObject* Tracked = Object.Get();
			OutBytes.Reset();
			if (bWithOpaque && Tracked != nullptr)
			{
				OutBytes.Append(reinterpret_cast<const uint8*>(&Tracked->Velocity), sizeof(FVector));
			}
		}

		virtual void LoadOpaqueState_GameThread(TConstArrayView<uint8> Bytes) override
		{
			UCadencePerfTrackedObject* Tracked = Object.Get();
			if (bWithOpaque && Tracked != nullptr && Bytes.Num() == sizeof(FVector))
			{
				FMemory::Memcpy(&Tracked->Velocity, Bytes.GetData(), sizeof(FVector));
			}
		}

		virtual bool ReadState_GameThread(FCadenceBodyState& OutState) const override
		{
			const UCadencePerfTrackedObject* Tracked = Object.Get();
			if (Tracked == nullptr || Switches->bUnreadable)
			{
				return false;
			}
			OutState.X = Tracked->Location;
			OutState.R = Tracked->Rotation;
			OutState.V = Tracked->Velocity;
			OutState.W = FVector::ZeroVector;
			OutState.bSleeping = false;
			return true;
		}

		virtual bool RestoreState_GameThread(const FCadenceBodyState& State) override
		{
			UCadencePerfTrackedObject* Tracked = Object.Get();
			if (Tracked == nullptr || Switches->bRefusesRestore)
			{
				return false;
			}
			Tracked->Location = State.X;
			Tracked->Rotation = State.R;
			Tracked->Velocity = State.V;
			return true;
		}

		virtual bool IsValid_GameThread() const override
		{
			return Object.IsValid();
		}

		virtual FString GetDebugName() const override
		{
			return GetNameSafe(Object.Get());
		}

	private:
		TWeakObjectPtr<UCadencePerfTrackedObject> Object;
		bool bWithOpaque = false;
		TSharedRef<FPerfSourceSet::FSwitches> Switches;
	};

	/** Synthetic player ids sit far above the ids AGameSession assigns, so they never meet a real player's ring. */
	constexpr int32 FirstSyntheticPlayerId = 100000;
}

namespace UE::Cadence::Tests
{
	void FPerfSourceSet::FStepTick::ExecuteTick(float DeltaTime, ELevelTick TickType, ENamedThreads::Type CurrentThread, const FGraphEventRef& MyCompletionGraphEvent)
	{
		if (Owner != nullptr)
		{
			Owner->Step(DeltaTime);
		}
	}

	FString FPerfSourceSet::FStepTick::DiagnosticMessage()
	{
		return TEXT("FPerfSourceSet::Step");
	}

	FPerfSourceSet::~FPerfSourceSet()
	{
		Destroy();
	}

	bool FPerfSourceSet::Create(UWorld* InWorld, int32 Num, double SpeedCmPerSecond, bool bWithOpaque, bool bPlayedBack)
	{
		Destroy();
		UCadenceSubsystem* CadenceSubsystem = UCadenceSubsystem::GetActiveFor(InWorld);
		UCadenceStateCacheSubsystem* Cache = UCadenceStateCacheSubsystem::GetActiveFor(InWorld);
		if (InWorld == nullptr || CadenceSubsystem == nullptr || Cache == nullptr || InWorld->PersistentLevel == nullptr)
		{
			return false;
		}
		World = InWorld;
		Cadence = CadenceSubsystem;
		StateCache = Cache;
		Speed = SpeedCmPerSecond;
		*Switches = FSwitches();
		Switches->bPlayedBack = bPlayedBack;

		Objects.Reserve(Num);
		SourceIds.Reserve(Num);
		for (int32 Index = 0; Index < Num; ++Index)
		{
			UCadencePerfTrackedObject* Object = NewObject<UCadencePerfTrackedObject>(GetTransientPackage(), NAME_None, RF_Transient);
			Object->Location = FVector(0.0, 100.0 * Index, 0.0);
			Object->Velocity = FVector(Speed, 0.0, 0.0);
			Objects.Emplace(Object);
			SourceIds.Add(Cache->RegisterSource(MakeShared<Private::FPerfStateSource>(Object, bWithOpaque, Switches), Object));
		}

		StepTick.Owner = this;
		StepTick.bCanEverTick = true;
		StepTick.bStartWithTickEnabled = true;
		StepTick.TickGroup = TG_PrePhysics;
		StepTick.RegisterTickFunction(InWorld->PersistentLevel);
		CadenceSubsystem->OrderAfterLocalInput(StepTick);
		PredictedStepHandle = CadenceSubsystem->OnPredictedStep().AddRaw(this, &FPerfSourceSet::Step);
		return true;
	}

	void FPerfSourceSet::Destroy()
	{
		if (UCadenceSubsystem* CadenceSubsystem = Cadence.Get())
		{
			CadenceSubsystem->RemoveInputOrdering(StepTick);
			CadenceSubsystem->OnPredictedStep().Remove(PredictedStepHandle);
		}
		PredictedStepHandle.Reset();
		if (StepTick.IsTickFunctionRegistered())
		{
			StepTick.UnRegisterTickFunction();
		}
		StepTick.Owner = nullptr;
		if (UCadenceStateCacheSubsystem* Cache = StateCache.Get())
		{
			for (const int32 SourceId : SourceIds)
			{
				if (SourceId != INDEX_NONE)
				{
					Cache->UnregisterSource(SourceId);
				}
			}
		}
		SourceIds.Reset();
		Objects.Reset();
		Cadence.Reset();
		StateCache.Reset();
		World.Reset();
	}

	void FPerfSourceSet::Step(float DeltaTime)
	{
		if (Speed == 0.0)
		{
			return;
		}
		const double Move = Speed * static_cast<double>(DeltaTime);
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			Object->Location.X += Move;
		}
	}

	int32 FPerfSourceSet::FeedServerState(int64 ServerStamp, double OffsetCm, bool bAtSlotInstant)
	{
		return FeedServerStateFrom(*this, ServerStamp, OffsetCm, bAtSlotInstant);
	}

	int32 FPerfSourceSet::FeedServerStateFrom(const FPerfSourceSet& Reference, int64 ServerStamp, double OffsetCm, bool bAtSlotInstant)
	{
		UCadenceStateCacheSubsystem* Cache = StateCache.Get();
		uint64 LocalFrame = 0;
		if (Cache == nullptr || ServerStamp <= 0 || !Cache->MapServerFrameToLocal(ServerStamp, LocalFrame))
		{
			return 0;
		}
		LocalFrame = Cache->SnapToCaptureFrame(LocalFrame);
		/** The slot's own clock as the stamp: the state is already at that instant, so the alignment step has nothing to bridge. */
		const FCadenceFrameMeta* Meta = bAtSlotInstant ? Cache->FindFrameMeta(LocalFrame) : nullptr;
		const double StepSeconds = UCadenceSubsystem::GetPhysicsStepSeconds(World.Get());
		if (Meta != nullptr && Meta->ServerStamp > 0 && StepSeconds > 0.0)
		{
			ServerStamp = UCadenceSubsystem::EncodeStamp(Meta->ServerStamp, Meta->CarrySeconds / StepSeconds);
		}
		int32 NumConsumed = 0;
		FCadenceBodyState State;
		const FVector Offset(OffsetCm, 0.0, 0.0);
		/** Stamps are int32 on the wire (the replicated movement handler's ServerFrame), so the cache takes int32; the fixture's frames never approach the width, and the checked cast says so. */
		const int32 WireStamp = IntCastChecked<int32>(ServerStamp);
		for (int32 Index = 0; Index < Objects.Num() && Index < Reference.Objects.Num(); ++Index)
		{
			if (!Cache->ReadCachedState(Reference.Objects[Index].Get(), LocalFrame, State))
			{
				continue;
			}
			if (Cache->TryConsumeAuthoritativeState(Objects[Index].Get(), WireStamp, State.X + Offset, State.R, nullptr, nullptr, nullptr, nullptr))
			{
				++NumConsumed;
			}
		}
		return NumConsumed;
	}

	void FPerfSourceSet::ReadLocations(TArray<double>& OutX) const
	{
		OutX.Reset(Objects.Num());
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			OutX.Add(Object->Location.X);
		}
	}

	int32 FPerfSourceSet::FeedServerOpaque(int64 ServerStamp)
	{
		UCadenceStateCacheSubsystem* Cache = StateCache.Get();
		uint64 LocalFrame = 0;
		if (Cache == nullptr || ServerStamp <= 0 || !Cache->MapServerFrameToLocal(ServerStamp, LocalFrame))
		{
			return 0;
		}
		LocalFrame = Cache->SnapToCaptureFrame(LocalFrame);
		int32 NumConsumed = 0;
		TArray<uint8> Bytes;
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			if (Cache->ReadOpaqueState(Object.Get(), LocalFrame, Bytes) && !Bytes.IsEmpty() && Cache->TryConsumeAuthoritativeOpaqueState(Object.Get(), LocalFrame, Bytes))
			{
				++NumConsumed;
			}
		}
		return NumConsumed;
	}

	int32 FPerfSourceSet::FeedServerOpaqueVelocity(int64 ServerStamp, const FVector& Velocity)
	{
		UCadenceStateCacheSubsystem* Cache = StateCache.Get();
		uint64 LocalFrame = 0;
		if (Cache == nullptr || ServerStamp <= 0 || !Cache->MapServerFrameToLocal(ServerStamp, LocalFrame))
		{
			return 0;
		}
		LocalFrame = Cache->SnapToCaptureFrame(LocalFrame);
		const TConstArrayView<uint8> Bytes(reinterpret_cast<const uint8*>(&Velocity), sizeof(FVector));
		int32 NumConsumed = 0;
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			NumConsumed += Cache->TryConsumeAuthoritativeOpaqueState(Object.Get(), LocalFrame, Bytes) ? 1 : 0;
		}
		return NumConsumed;
	}

	int32 FPerfSourceSet::CountHoldingVelocity(const FVector& Velocity, uint64 FromFrame, uint64 ToFrame, int32& OutCapturesWithout) const
	{
		OutCapturesWithout = 0;
		const UCadenceStateCacheSubsystem* Cache = StateCache.Get();
		int32 NumHolding = 0;
		TArray<uint8> Bytes;
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			NumHolding += Object->Velocity.Equals(Velocity) ? 1 : 0;
			for (uint64 Frame = FromFrame; Cache != nullptr && Frame <= ToFrame; ++Frame)
			{
				if (Cache->ReadOpaqueState(Object.Get(), Frame, Bytes) && Bytes.Num() == sizeof(FVector))
				{
					FVector Captured;
					FMemory::Memcpy(&Captured, Bytes.GetData(), sizeof(FVector));
					OutCapturesWithout += Captured.Equals(Velocity) ? 0 : 1;
				}
			}
		}
		return NumHolding;
	}

	void FPerfSourceSet::SetPlayedBack(bool bPlayedBack)
	{
		Switches->bPlayedBack = bPlayedBack;
	}

	void FPerfSourceSet::SetUnreadable(bool bUnreadable)
	{
		Switches->bUnreadable = bUnreadable;
	}

	void FPerfSourceSet::SetRefusesRestore(bool bRefusesRestore)
	{
		Switches->bRefusesRestore = bRefusesRestore;
	}

	double FPerfSourceSet::MaxCachedErrorFrom(const FPerfSourceSet& Reference, uint64 LocalFrame, double OffsetCm) const
	{
		const UCadenceStateCacheSubsystem* Cache = StateCache.Get();
		double MaxErrorCm = -1.0;
		FCadenceBodyState Own;
		FCadenceBodyState Other;
		for (int32 Index = 0; Cache != nullptr && Index < Objects.Num() && Index < Reference.Objects.Num(); ++Index)
		{
			if (Cache->ReadCachedState(Objects[Index].Get(), LocalFrame, Own) && Cache->ReadCachedState(Reference.Objects[Index].Get(), LocalFrame, Other))
			{
				MaxErrorCm = FMath::Max(MaxErrorCm, FMath::Abs(Own.X.X - (Other.X.X + OffsetCm)));
			}
		}
		return MaxErrorCm;
	}

	void FPerfSourceSet::GetObjects(TArray<UObject*>& OutObjects) const
	{
		for (const TStrongObjectPtr<UCadencePerfTrackedObject>& Object : Objects)
		{
			OutObjects.Add(Object.Get());
		}
	}

	bool FPerfInputFeeder::Create(UWorld* ServerWorld, int32 InNumPlayers, int32 NumActions)
	{
		Destroy();
		if (ServerWorld == nullptr || ServerWorld->GetSubsystem<UCadenceInputSubsystem>() == nullptr)
		{
			return false;
		}
		World = ServerWorld;
		NumPlayers = InNumPlayers;
		for (int32 Index = 0; Index < NumActions; ++Index)
		{
			UInputAction* Action = NewObject<UInputAction>(GetTransientPackage(), *FString::Printf(TEXT("CadencePerfAction%d"), Index), RF_Transient);
			Action->ValueType = EInputActionValueType::Axis2D;
			Actions.Emplace(Action);
		}
		return true;
	}

	void FPerfInputFeeder::Destroy()
	{
		Actions.Reset();
		World.Reset();
		NumPlayers = 0;
		Counter = 0;
	}

	int32 FPerfInputFeeder::IngestFrame()
	{
		UWorld* ServerWorld = World.Get();
		UCadenceInputSubsystem* Input = ServerWorld ? ServerWorld->GetSubsystem<UCadenceInputSubsystem>() : nullptr;
		const UCadenceSubsystem* CadenceSubsystem = UCadenceSubsystem::GetActiveFor(ServerWorld);
		if (Input == nullptr || CadenceSubsystem == nullptr)
		{
			return 0;
		}
		const uint64 Frame = CadenceSubsystem->GetCadenceFrameNumber() + 1;
		const double Phase = static_cast<double>(Counter++) * 0.05;
		FCadenceInputEntry Entry;
		Entry.TriggerEventMask = ETriggerEvent::Triggered;
		Entry.Value = FInputActionValue(FVector2D(FMath::Sin(Phase), FMath::Cos(Phase)));
		Entry.ElapsedProcessedTime = static_cast<float>(Phase);
		Entry.ElapsedTriggeredTime = static_cast<float>(Phase);
		int32 NumIngested = 0;
		for (int32 Player = 0; Player < NumPlayers; ++Player)
		{
			for (const TStrongObjectPtr<UInputAction>& Action : Actions)
			{
				Input->IngestEntry(Private::FirstSyntheticPlayerId + Player, Frame, Action.Get(), Entry);
				++NumIngested;
			}
		}
		return NumIngested;
	}
}
