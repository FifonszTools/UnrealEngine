// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceNetInput.h"

#include "Cadence/CadenceInputSubsystem.h"
#include "CadenceMemory.h"
#include "InputAction.h"
#include "InputActionValue.h"
#include "Iris/ReplicationState/PropertyNetSerializerInfoRegistry.h"
#include "Serialization/Archive.h"
#include "UObject/CoreNet.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(CadenceNetInput)

namespace UE::Cadence::NetInput
{
	constexpr uint32 ValueTypeBits = 2;
	constexpr uint32 TriggerEventMaskBits = 5;

	enum class EElapsedCode : uint8
	{
		Zero = 0,
		PreviousPlusStep = 1,
		Raw = 2,
	};
	constexpr uint32 ElapsedCodeBits = 2;

	/** The Iris quantized ceiling the batch is registered with, and the sender's budget under it; the header and Iris's own framing take the rest. */
	constexpr uint32 BatchQuantizedSizeBits = 1u << 18;
	constexpr uint32 BatchBitBudget = BatchQuantizedSizeBits - (1u << 13);

	/** Worst cases per entry (raw elapsed times, a three-axis value, the fraction and the part count) and per sub-step part (a fraction and a three-axis value). */
	constexpr uint32 EntryWorstCaseBits = 192;
	constexpr uint32 PartWorstCaseBits = 104;

	static void SerializeBit(FArchive& Ar, bool& bValue)
	{
		uint8 Bit = bValue ? 1 : 0;
		Ar.SerializeBits(&Bit, 1);
		bValue = Bit != 0;
	}

	/** An action that does not resolve (runtime-created, or not mapped yet) arrives null and only its window is skipped, so it is not a serialization failure. */
	static void SerializeAction(FArchive& Ar, UPackageMap* Map, TObjectPtr<const UInputAction>& Action)
	{
		/** No package map: the caller serializes outside a connection, so a placeholder the size of a typical NetGUID stands in for the reference. */
		if (Map == nullptr)
		{
			uint32 Placeholder = 0;
			Ar << Placeholder;
			if (Ar.IsLoading())
			{
				Ar.SetError();
			}
			return;
		}

		UObject* Object = const_cast<UInputAction*>(Action.Get());
		Map->SerializeObject(Ar, UInputAction::StaticClass(), Object);
		if (Ar.IsLoading())
		{
			Action = Cast<UInputAction>(Object);
		}
	}

	/** Float when the double survives the round trip (input values almost always start as floats), else the full double, so the receiver applies the bits the sender predicted with. */
	static void SerializeComponent(FArchive& Ar, double& Component)
	{
		bool bNonZero = Component != 0.0;
		SerializeBit(Ar, bNonZero);
		if (!bNonZero)
		{
			if (Ar.IsLoading())
			{
				Component = 0.0;
			}
			return;
		}

		bool bFloatExact = static_cast<double>(static_cast<float>(Component)) == Component;
		SerializeBit(Ar, bFloatExact);
		if (bFloatExact)
		{
			float AsFloat = static_cast<float>(Component);
			Ar << AsFloat;
			if (Ar.IsLoading())
			{
				Component = AsFloat;
			}
		}
		else
		{
			Ar << Component;
		}
	}

	static void SerializeValue(FArchive& Ar, EInputActionValueType ValueType, FVector& Value)
	{
		if (Ar.IsLoading())
		{
			Value = FVector::ZeroVector;
		}

		switch (ValueType)
		{
		case EInputActionValueType::Boolean:
		{
			/** Held at or below half is a third state: held for Cadence, off for Verse, which reads X > 0.5. */
			bool bPressed = !Value.IsNearlyZero();
			SerializeBit(Ar, bPressed);
			bool bOverHalf = Value.X > 0.5;
			if (bPressed)
			{
				SerializeBit(Ar, bOverHalf);
			}
			if (Ar.IsLoading())
			{
				Value.X = bPressed ? UCadenceInputSubsystem::GetBooleanLevel(FVector(bOverHalf ? 1.0 : 0.5, 0.0, 0.0)) : 0.0;
			}
			break;
		}
		case EInputActionValueType::Axis3D:
			SerializeComponent(Ar, Value.Z);
			[[fallthrough]];
		case EInputActionValueType::Axis2D:
			SerializeComponent(Ar, Value.Y);
			[[fallthrough]];
		case EInputActionValueType::Axis1D:
			SerializeComponent(Ar, Value.X);
			break;
		}
	}

	/** Elapsed times grow by the same fixed step every frame an action is held, so a held action repeats the previous step instead of sending the float. Prev and PrevStep are derived identically on both ends, from decoded values. */
	static void SerializeElapsed(FArchive& Ar, float& Elapsed, float Previous, float PreviousStep, bool bHasPrevious)
	{
		uint8 Code = static_cast<uint8>(EElapsedCode::Raw);
		if (Ar.IsSaving())
		{
			if (Elapsed == 0.0f)
			{
				Code = static_cast<uint8>(EElapsedCode::Zero);
			}
			else if (bHasPrevious && Previous + PreviousStep == Elapsed)
			{
				Code = static_cast<uint8>(EElapsedCode::PreviousPlusStep);
			}
		}
		Ar.SerializeBits(&Code, ElapsedCodeBits);

		switch (static_cast<EElapsedCode>(Code))
		{
		case EElapsedCode::Zero:
			Elapsed = 0.0f;
			break;
		case EElapsedCode::PreviousPlusStep:
			if (!bHasPrevious)
			{
				Ar.SetError();
			}
			Elapsed = Previous + PreviousStep;
			break;
		case EElapsedCode::Raw:
			Ar << Elapsed;
			break;
		default:
			Ar.SetError();
			break;
		}
		/** The saving branches reproduce the value they were chosen for, so the sender's batch is unchanged. */
	}

	static bool IsSameLevel(const FCadenceNetInputEntry& A, const FCadenceNetInputEntry& B)
	{
		return A.TriggerEventMask == B.TriggerEventMask && A.Value == B.Value;
	}

	/** Returns false on a malformed stream. */
	static bool SerializeWindow(FArchive& Ar, UPackageMap* Map, FCadenceNetInputActionWindow& Window)
	{

		bool bBySubscriptionId = Window.SubscriptionId != INDEX_NONE;
		SerializeBit(Ar, bBySubscriptionId);
		if (bBySubscriptionId)
		{
			uint32 SubscriptionId = static_cast<uint32>(Window.SubscriptionId);
			Ar.SerializeIntPacked(SubscriptionId);
			if (Ar.IsLoading())
			{
				Window.SubscriptionId = SubscriptionId <= static_cast<uint32>(MAX_int32) ? static_cast<int32>(SubscriptionId) : INDEX_NONE;
				Window.Action = nullptr;
			}
		}
		else
		{
			SerializeAction(Ar, Map, Window.Action);
			Window.SubscriptionId = INDEX_NONE;
		}

		uint8 ValueTypeIndex = Window.Entries.IsEmpty() ? 0 : Window.Entries[0].ValueType;
		Ar.SerializeBits(&ValueTypeIndex, ValueTypeBits);
		const EInputActionValueType ValueType = static_cast<EInputActionValueType>(ValueTypeIndex);

		uint32 NumEntries = static_cast<uint32>(Window.Entries.Num());
		Ar.SerializeIntPacked(NumEntries);
		if (Ar.IsLoading())
		{
			if (NumEntries == 0 || NumEntries > static_cast<uint32>(UE::Cadence::MaxInputEntriesPerRPC))
			{
				Ar.SetError();
				return false;
			}
			Window.Entries.SetNum(static_cast<int32>(NumEntries));
		}

		uint32 FirstFrame = Window.Entries[0].Frame;
		Ar.SerializeIntPacked(FirstFrame);

		/** Sub-step input: one bit per window, the per-entry fractions only when it is set. */
		bool bHasSubStep = false;
		if (Ar.IsSaving())
		{
			for (const FCadenceNetInputEntry& Entry : Window.Entries)
			{
				bHasSubStep |= Entry.SubStepFraction != 0 || !Entry.SubStepPartFractions.IsEmpty();
			}
		}
		SerializeBit(Ar, bHasSubStep);

		float PreviousStep[2] = { 0.0f, 0.0f };
		for (int32 Index = 0; Index < Window.Entries.Num(); ++Index)
		{
			FCadenceNetInputEntry& Entry = Window.Entries[Index];
			const FCadenceNetInputEntry* Previous = Index > 0 ? &Window.Entries[Index - 1] : nullptr;

			if (Previous == nullptr)
			{
				Entry.Frame = FirstFrame;
			}
			else
			{
				bool bNextFrame = Entry.Frame == Previous->Frame + 1;
				SerializeBit(Ar, bNextFrame);
				uint32 FrameDelta = bNextFrame ? 1 : Entry.Frame - Previous->Frame;
				if (!bNextFrame)
				{
					Ar.SerializeIntPacked(FrameDelta);
				}
				if (Ar.IsLoading())
				{
					if (FrameDelta == 0 || Previous->Frame > MAX_uint32 - FrameDelta)
					{
						Ar.SetError();
						return false;
					}
					Entry.Frame = Previous->Frame + FrameDelta;
				}
			}

			Entry.ValueType = ValueTypeIndex;

			bool bSameLevel = false;
			if (Previous != nullptr)
			{
				bSameLevel = IsSameLevel(Entry, *Previous);
				SerializeBit(Ar, bSameLevel);
				if (bSameLevel)
				{
					Entry.TriggerEventMask = Previous->TriggerEventMask;
					Entry.Value = Previous->Value;
				}
			}
			if (!bSameLevel)
			{
				Ar.SerializeBits(&Entry.TriggerEventMask, TriggerEventMaskBits);
				SerializeValue(Ar, ValueType, Entry.Value);
			}

			const bool bHasPrevious = Previous != nullptr;
			const float PreviousProcessed = bHasPrevious ? Previous->ElapsedProcessedTime : 0.0f;
			const float PreviousTriggered = bHasPrevious ? Previous->ElapsedTriggeredTime : 0.0f;
			SerializeElapsed(Ar, Entry.ElapsedProcessedTime, PreviousProcessed, PreviousStep[0], bHasPrevious);
			SerializeElapsed(Ar, Entry.ElapsedTriggeredTime, PreviousTriggered, PreviousStep[1], bHasPrevious);
			PreviousStep[0] = Entry.ElapsedProcessedTime - PreviousProcessed;
			PreviousStep[1] = Entry.ElapsedTriggeredTime - PreviousTriggered;

			if (bHasSubStep)
			{
				Ar.SerializeBits(&Entry.SubStepFraction, 8);
				/** Capped on save as the load caps it, so a sender can never produce a count the receiver rejects. */
				uint32 NumParts = static_cast<uint32>(FMath::Min(FMath::Min(Entry.SubStepPartFractions.Num(), Entry.SubStepPartValues.Num()), UE::Cadence::MaxSubStepPartsPerEntry));
				Ar.SerializeIntPacked(NumParts);
				if (Ar.IsLoading())
				{
					if (NumParts > static_cast<uint32>(UE::Cadence::MaxSubStepPartsPerEntry))
					{
						Ar.SetError();
						return false;
					}
					Entry.SubStepPartFractions.SetNum(static_cast<int32>(NumParts));
					Entry.SubStepPartValues.SetNum(static_cast<int32>(NumParts));
				}
				for (uint32 Part = 0; Part < NumParts; ++Part)
				{
					Ar.SerializeBits(&Entry.SubStepPartFractions[Part], 8);
					SerializeValue(Ar, ValueType, Entry.SubStepPartValues[Part]);
				}
			}
			else if (Ar.IsLoading())
			{
				Entry.SubStepFraction = 0;
				Entry.SubStepPartFractions.Reset();
				Entry.SubStepPartValues.Reset();
			}

			if (Ar.IsError())
			{
				return false;
			}
		}

		return !Ar.IsError();
	}
}

/** Iris replicates a struct member by member, ignoring its NetSerialize, unless the struct is forwarded to it explicitly; the sender trims every batch under the ceiling by EstimateWireBits. */
UE_NET_IMPLEMENT_NAMED_STRUCT_LASTRESORT_NETSERIALIZER_AND_REGISTRY_DELEGATES(CadenceNetInputBatch, {.MaxQuantizedSizeBits = UE::Cadence::NetInput::BatchQuantizedSizeBits})

bool FCadenceNetInputBatch::NetSerialize(FArchive& Ar, UPackageMap* Map, bool& bOutSuccess)
{
	using namespace UE::Cadence::NetInput;

	if (Ar.IsSaving() && !IsWithinWireLimits())
	{
		bOutSuccess = false;
		return false;
	}

	uint32 NumWindows = static_cast<uint32>(Windows.Num());
	Ar.SerializeIntPacked(NumWindows);
	if (Ar.IsLoading())
	{
		if (NumWindows > static_cast<uint32>(UE::Cadence::MaxInputActionsPerSource))
		{
			Ar.SetError();
			bOutSuccess = false;
			return false;
		}
		Windows.SetNum(static_cast<int32>(NumWindows));
	}

	int32 TotalEntries = 0;
	for (FCadenceNetInputActionWindow& Window : Windows)
	{
		if (!SerializeWindow(Ar, Map, Window))
		{
			bOutSuccess = false;
			return false;
		}
		TotalEntries += Window.Entries.Num();
		if (TotalEntries > UE::Cadence::MaxInputEntriesPerBatch)
		{
			Ar.SetError();
			bOutSuccess = false;
			return false;
		}
	}
	bOutSuccess = true;
	return true;
}

bool FCadenceNetInputBatch::IsWithinWireLimits() const
{
	if (Windows.Num() > UE::Cadence::MaxInputActionsPerSource || NumEntries() > UE::Cadence::MaxInputEntriesPerBatch || EstimateWireBits() > UE::Cadence::NetInput::BatchBitBudget)
	{
		return false;
	}

	for (const FCadenceNetInputActionWindow& Window : Windows)
	{
		if (Window.Entries.IsEmpty() || Window.Entries.Num() > UE::Cadence::MaxInputEntriesPerRPC)
		{
			return false;
		}
		const uint8 ValueType = Window.Entries[0].ValueType;
		for (int32 Index = 0; Index < Window.Entries.Num(); ++Index)
		{
			const FCadenceNetInputEntry& Entry = Window.Entries[Index];
			if (Entry.ValueType != ValueType || Entry.ValueType > static_cast<uint8>(EInputActionValueType::Axis3D))
			{
				return false;
			}
			if (Index > 0 && Entry.Frame <= Window.Entries[Index - 1].Frame)
			{
				return false;
			}
		}
	}
	return true;
}

void FCadenceNetInputBatch::TrimToWireLimits()
{
	if (Windows.Num() > UE::Cadence::MaxInputActionsPerSource)
	{
		Windows.SetNum(UE::Cadence::MaxInputActionsPerSource);
	}

	for (FCadenceNetInputActionWindow& Window : Windows)
	{
		for (int32 Index = 1; Index < Window.Entries.Num(); )
		{
			if (Window.Entries[Index].Frame <= Window.Entries[Index - 1].Frame)
			{
				Window.Entries.RemoveAt(Index);
			}
			else
			{
				++Index;
			}
		}

		if (Window.Entries.Num() > UE::Cadence::MaxInputEntriesPerRPC)
		{
			Window.Entries.RemoveAt(0, Window.Entries.Num() - UE::Cadence::MaxInputEntriesPerRPC);
		}
	}

	if (NumEntries() > UE::Cadence::MaxInputEntriesPerBatch && !Windows.IsEmpty())
	{
		const int32 PerWindow = FMath::Max(1, UE::Cadence::MaxInputEntriesPerBatch / Windows.Num());
		for (FCadenceNetInputActionWindow& Window : Windows)
		{
			if (Window.Entries.Num() > PerWindow)
			{
				Window.Entries.RemoveAt(0, Window.Entries.Num() - PerWindow);
			}
		}
	}

	/** The limits count entries; Iris caps bits. Past the budget the oldest entry of the fullest window goes, until the worst case fits. */
	while (EstimateWireBits() > UE::Cadence::NetInput::BatchBitBudget)
	{
		FCadenceNetInputActionWindow* Fullest = nullptr;
		for (FCadenceNetInputActionWindow& Window : Windows)
		{
			if (!Window.Entries.IsEmpty() && (Fullest == nullptr || Window.Entries.Num() > Fullest->Entries.Num()))
			{
				Fullest = &Window;
			}
		}
		if (Fullest == nullptr)
		{
			break;
		}
		Fullest->Entries.RemoveAt(0);
	}

	Windows.RemoveAll([](const FCadenceNetInputActionWindow& Window)
		{
			return Window.Entries.IsEmpty();
		});
}

int32 FCadenceNetInputBatch::NumEntries() const
{
	int32 Count = 0;
	for (const FCadenceNetInputActionWindow& Window : Windows)
	{
		Count += Window.Entries.Num();
	}
	return Count;
}

uint32 FCadenceNetInputBatch::EstimateWireBits() const
{
	uint32 Bits = 0;
	for (const FCadenceNetInputActionWindow& Window : Windows)
	{
		for (const auto& Entry : Window.Entries)
		{
			Bits += UE::Cadence::NetInput::EntryWorstCaseBits + UE::Cadence::NetInput::PartWorstCaseBits * static_cast<uint32>(Entry.SubStepPartFractions.Num());
		}
	}
	return Bits;
}

const FCadenceInputSubscription* FCadenceInputSubscriptionArray::FindEntry(const UInputAction* Action) const
{
	if (Action == nullptr)
	{
		return nullptr;
	}
	return Entries.FindByPredicate([Action](const FCadenceInputSubscription& Entry)
		{
			return Entry.Action == Action;
		});
}

bool FCadenceInputSubscriptionArray::AddSubscription(const UInputAction* Action, ETriggerEvent TriggerEventMask, double NowSeconds)
{
	if (Action == nullptr || TriggerEventMask == ETriggerEvent::None)
	{
		return false;
	}

	LLM_SCOPE_BYTAG(Cadence_Input);
	const uint8 NewBits = static_cast<uint8>(TriggerEventMask);
	if (FCadenceInputSubscription* Existing = const_cast<FCadenceInputSubscription*>(FindEntry(Action)))
	{
		if ((Existing->TriggerEventMask & NewBits) == NewBits)
		{
			return false;
		}
		Existing->TriggerEventMask |= NewBits;
		MarkItemDirty(*Existing);
		return true;
	}

	FCadenceInputSubscription& NewEntry = Entries.AddDefaulted_GetRef();
	NewEntry.Action = Action;
	NewEntry.TriggerEventMask = NewBits;
	NewEntry.AddedTimeSeconds = NowSeconds;
	MarkItemDirty(NewEntry);
	return true;
}

ETriggerEvent FCadenceInputSubscriptionArray::GetSubscribedEvents(const UInputAction* Action) const
{
	const FCadenceInputSubscription* Entry = FindEntry(Action);
	return Entry != nullptr ? static_cast<ETriggerEvent>(Entry->TriggerEventMask) : ETriggerEvent::None;
}

int32 FCadenceInputSubscriptionArray::FindReplicationId(const UInputAction* Action, double NotAddedAfterSeconds) const
{
	const FCadenceInputSubscription* Entry = FindEntry(Action);
	return (Entry != nullptr && Entry->AddedTimeSeconds <= NotAddedAfterSeconds) ? Entry->ReplicationID : INDEX_NONE;
}

const UInputAction* FCadenceInputSubscriptionArray::FindActionByReplicationId(int32 ReplicationId) const
{
	if (ReplicationId == INDEX_NONE)
	{
		return nullptr;
	}
	const FCadenceInputSubscription* Entry = Entries.FindByPredicate([ReplicationId](const FCadenceInputSubscription& Candidate)
		{
			return Candidate.ReplicationID == ReplicationId;
		});
	return Entry != nullptr ? Entry->Action.Get() : nullptr;
}

FString FCadenceInputNetStats::ToString() const
{
	return FString::Printf(
		TEXT("c2s: batches=%llu windows=%llu (byId=%llu, unsubscribedSkipped=%llu) entries=%llu | ")
		TEXT("server recv: batches=%llu entries=%llu rejected(unknownId=%llu stamp=%llu sanitize=%llu) tickOffsetBuffer(grows=%llu shrinks=%llu) | ")
		TEXT("s2c: batches=%llu entries=%llu | client recv: batches=%llu entries=%llu"),
		BatchesSent, WindowsSent, WindowsSentById, WindowsFilteredUnsubscribed, EntriesSent,
		BatchesReceived, EntriesReceived, WindowsRejectedUnknownId, EntriesRejectedStamp, EntriesRejectedSanitize, TickOffsetBufferGrows, TickOffsetBufferShrinks,
		FanOutBatchesSent, FanOutEntriesSent, FanOutBatchesReceived, FanOutEntriesReceived);
}
