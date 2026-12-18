// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/EngineBaseTypes.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "HAL/UnrealMemory.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetErrorContext.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitLegSnapshotTypes.h"
#include "NetPhysUnitLegTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Physics/NetworkPhysicsSnapshot.h"
#include "RewindData.h"
#include "Templates/RefCounting.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/CoreNet.h"
#include "UObject/UnrealType.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitSnapshot
{
	using FSnpInputHelper = TNetworkPhysicsDataHelper<FNetPhysUnitLegInput, /*bLegacyData*/ true>;
	using FSnpStateHelper = TNetworkPhysicsDataHelper<FNetPhysUnitLegState, /*bLegacyData*/ true>;
	using FSnpBlobHelper = TNetworkPhysicsDataHelper<FNetPhysUnitLegBlob, /*bLegacyData*/ true>;

	/** Registers a states and inputs pair for the snapshot while in scope. */
	struct FSnpScopedType
	{
		FSnpScopedType(const FString& InStatesTypeName, const FString& InInputsTypeName, TUniquePtr<FNetworkPhysicsDataHelper>&& StateHelper, TUniquePtr<FNetworkPhysicsDataHelper>&& InputHelper)
			: StatesTypeName(InStatesTypeName)
			, InputsTypeName(InInputsTypeName)
		{
			UE::NetworkPhysics::RegisterSnapshotDataType(StatesTypeName, InputsTypeName, MoveTemp(StateHelper), MoveTemp(InputHelper), nullptr, /*bReplicateMovement*/ false);
		}

		~FSnpScopedType()
		{
			UE::NetworkPhysics::UnregisterSnapshotDataType(StatesTypeName, InputsTypeName);
		}

		FSnpScopedType(const FSnpScopedType&) = delete;
		FSnpScopedType& operator=(const FSnpScopedType&) = delete;

		uint32 GetTypeId() const
		{
			return UE::NetworkPhysics::GetSnapshotTypeId(StatesTypeName, InputsTypeName);
		}

		const FString StatesTypeName;
		const FString InputsTypeName;
	};

	static TUniquePtr<FSnpScopedType> RegisterUnitTypes()
	{
		return MakeUnique<FSnpScopedType>(FNetPhysUnitLegState::StaticStruct()->GetName(), FNetPhysUnitLegInput::StaticStruct()->GetName(), MakeUnique<FSnpStateHelper>(), MakeUnique<FSnpInputHelper>(ENetworkPhysicsDataRole::Input));
	}

	static TUniquePtr<FSnpScopedType> RegisterBlobTypes()
	{
		const FString BlobTypeName = FNetPhysUnitLegBlob::StaticStruct()->GetName();
		return MakeUnique<FSnpScopedType>(BlobTypeName, BlobTypeName, MakeUnique<FSnpBlobHelper>(), MakeUnique<FSnpBlobHelper>(ENetworkPhysicsDataRole::Input));
	}

	template<typename DataType>
	static TUniquePtr<Chaos::FBaseRewindHistory> MakeHistory(const int32 FirstFrame, const int32 NumEntries, const float FirstValue)
	{
		TUniquePtr<Chaos::FBaseRewindHistory> History = TNetworkPhysicsDataHelper<DataType, /*bLegacyData*/ true>().CreateUniqueRewindHistory(NumEntries);
		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			DataType Data;
			Data.LocalFrame = FirstFrame + Index;
			Data.ServerFrame = FirstFrame + Index;
			Data.Value = FirstValue + static_cast<float>(Index);
			History->RecordData(Data.LocalFrame, &Data);
		}
		return History;
	}

	static TUniquePtr<Chaos::FBaseRewindHistory> MakeBlobHistory(const int32 FirstFrame, const int32 NumEntries)
	{
		TUniquePtr<Chaos::FBaseRewindHistory> History = FSnpBlobHelper().CreateUniqueRewindHistory(NumEntries);
		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			FNetPhysUnitLegBlob Data;
			Data.LocalFrame = FirstFrame + Index;
			Data.ServerFrame = FirstFrame + Index;
			FMemory::Memset(Data.Blob, 0xA5, FNetPhysUnitLegBlob::NumBlobBytes);
			History->RecordData(Data.LocalFrame, &Data);
		}
		return History;
	}

	/** Whether History holds NumEntries consecutive frames from FirstFrame with the values MakeHistory gives them. */
	template<typename DataType>
	static bool HoldsEntries(Chaos::FBaseRewindHistory* History, const int32 FirstFrame, const int32 NumEntries, const float FirstValue)
	{
		if (History == nullptr)
		{
			return false;
		}
		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			DataType Data;
			if (!History->ExtractData(FirstFrame + Index, /*bResetSolver*/ false, &Data, /*bExactFrame*/ true) || Data.ServerFrame != FirstFrame + Index || Data.Value != FirstValue + static_cast<float>(Index))
			{
				return false;
			}
		}
		return true;
	}

	struct FSnpWire
	{
		TArray<uint8> Bytes;
		int64 NumBits = 0;
	};

	static bool WriteSnapshot(UE::NetworkPhysics::FSnapshotPayload& Payload, FSnpWire& OutWire)
	{
		FNetBitWriter Writer(0);
		const bool bSuccess = UE::NetworkPhysics::Private::SerializeSnapshotForTest(Writer, Payload, nullptr, /*ConnectionId*/ 0) && !Writer.IsError();
		if (bSuccess)
		{
			OutWire.NumBits = Writer.GetNumBits();
			OutWire.Bytes = TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes()));
		}
		return bSuccess;
	}

	static bool ReadSnapshot(const FSnpWire& Wire, UE::NetworkPhysics::FSnapshotPayload& OutPayload, bool& bOutArchiveError)
	{
		FNetBitReader Reader(nullptr, Wire.Bytes.GetData(), Wire.NumBits);
		const bool bSuccess = UE::NetworkPhysics::Private::SerializeSnapshotForTest(Reader, OutPayload, nullptr, /*ConnectionId*/ 0);
		bOutArchiveError = Reader.IsError();
		return bSuccess;
	}

	struct FSnpSerializerWrite
	{
		FName Error;
		int32 NumNonZeroWords = 0;
		bool bHasError = false;
		bool bOverflown = false;
	};

	/** Writes a snapshot through the Iris serializer of the replicated snapshot property, as a send to one connection does. */
	static FSnpSerializerWrite WriteThroughSerializer(FNetworkPhysicsSnapshot& Snapshot)
	{
		const UE::Net::FNetSerializer& Serializer = UE_NET_GET_SERIALIZER(UE::Net::FNetworkPhysicsSnapshotNetSerializer);
		void* Quantized = FMemory::MallocZeroed(Serializer.QuantizedTypeSize, Serializer.QuantizedTypeAlignment);

		UE::Net::FNetSerializationContext QuantizeContext;
		UE::Net::FNetQuantizeArgs QuantizeArgs;
		QuantizeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		QuantizeArgs.Source = UE::Net::NetSerializerValuePointer(&Snapshot);
		QuantizeArgs.Target = UE::Net::NetSerializerValuePointer(Quantized);
		Serializer.Quantize(QuantizeContext, QuantizeArgs);

		/** Room for twice the limit, so only the serializer's own limit can stop the write. */
		TArray<uint32> Buffer;
		Buffer.SetNumZeroed(2 * 256 * 1024 / 4);
		UE::Net::FNetBitStreamWriter Writer;
		Writer.InitBytes(Buffer.GetData(), static_cast<uint32>(Buffer.Num() * sizeof(uint32)));
		UE::Net::FNetSerializationContext WriteContext(&Writer);
		UE::Net::FNetSerializeArgs SerializeArgs;
		SerializeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		SerializeArgs.Source = UE::Net::NetSerializerValuePointer(Quantized);
		Serializer.Serialize(WriteContext, SerializeArgs);

		FSnpSerializerWrite Result;
		Result.bHasError = WriteContext.HasError();
		Result.Error = WriteContext.GetError();
		Result.bOverflown = Writer.IsOverflown();
		if (!Result.bOverflown)
		{
			Writer.CommitWrites();
		}
		for (int32 Index = 0; Index < Buffer.Num(); ++Index)
		{
			Result.NumNonZeroWords += Buffer[Index] != 0 ? 1 : 0;
		}

		UE::Net::FNetFreeDynamicStateArgs FreeArgs;
		FreeArgs.NetSerializerConfig = UE::Net::NetSerializerConfigParam(Serializer.DefaultConfig);
		FreeArgs.Source = UE::Net::NetSerializerValuePointer(Quantized);
		Serializer.FreeDynamicState(QuantizeContext, FreeArgs);
		FMemory::Free(Quantized);
		return Result;
	}

	/** An actor in World with a registered network physics component on the unit legacy types. */
	static UNetworkPhysicsComponent* SpawnComponent(UWorld& World)
	{
		AActor* Actor = World.SpawnActor<AActor>();
		UNetworkPhysicsComponent* Component = NewObject<UNetworkPhysicsComponent>(Actor);
		Component->CreateDataHistory<FNetPhysUnitLegTraits>(static_cast<UActorComponent*>(nullptr));
		Actor->AddInstanceComponent(Component);
		Component->RegisterComponent();
		return Component;
	}

	/** The component's own game thread tick, in which a server component joins the snapshot. */
	static void TickComponent(UNetworkPhysicsComponent& Component)
	{
		Component.TickComponent(0.0f, ELevelTick::LEVELTICK_All, nullptr);
	}

	/** The replicator's class and its slot members are not exported, so they are read through reflection. */
	struct FSnpReplicatorReader
	{
		explicit FSnpReplicatorReader(UWorld& World)
		{
			UClass* ReplicatorClass = FindObject<UClass>(nullptr, TEXT("/Script/Engine.NetworkPhysicsSnapshotReplicator"));
			if (ReplicatorClass == nullptr)
			{
				return;
			}
			for (TActorIterator<AActor> It(&World, ReplicatorClass); It; ++It)
			{
				Replicator = *It;
				break;
			}
			const FArrayProperty* SlotsProperty = FindFProperty<FArrayProperty>(ReplicatorClass, FName(TEXT("Slots")));
			const FArrayProperty* GenerationsProperty = FindFProperty<FArrayProperty>(ReplicatorClass, FName(TEXT("SlotGenerations")));
			if (Replicator != nullptr && SlotsProperty != nullptr && GenerationsProperty != nullptr)
			{
				Slots = SlotsProperty->ContainerPtrToValuePtr<TArray<TObjectPtr<UNetworkPhysicsComponent>>>(Replicator);
				Generations = GenerationsProperty->ContainerPtrToValuePtr<TArray<uint8>>(Replicator);
			}
		}

		bool IsValid() const
		{
			return Slots != nullptr && Generations != nullptr;
		}

		int32 NumSlots() const
		{
			return Slots ? Slots->Num() : INDEX_NONE;
		}

		int32 FindSlot(const UNetworkPhysicsComponent* Component) const
		{
			return Slots ? Slots->IndexOfByPredicate([Component](const TObjectPtr<UNetworkPhysicsComponent>& Slot) { return Slot == Component; }) : INDEX_NONE;
		}

		int32 GetGeneration(const int32 SlotIndex) const
		{
			return (Generations && Generations->IsValidIndex(SlotIndex)) ? static_cast<int32>((*Generations)[SlotIndex]) : INDEX_NONE;
		}

		AActor* Replicator = nullptr;
		const TArray<TObjectPtr<UNetworkPhysicsComponent>>* Slots = nullptr;
		const TArray<uint8>* Generations = nullptr;
	};

	/** How one end of the input relay sees the one slot of the reuse case. */
	struct FSnpRelaySlot
	{
		uint32 SlotIndex = 0;
		uint32 TypeId = 0;
		uint8 SlotGeneration = 0;
		FNetPhysUnitLegInput Layout;

		bool GetSlot(const uint32 InSlotIndex, UE::NetworkPhysics::FInputRelaySlot& OutSlot) const
		{
			if (InSlotIndex != SlotIndex)
			{
				return false;
			}
			OutSlot.SlotGeneration = SlotGeneration;
			OutSlot.TypeId = TypeId;
			OutSlot.QuantizationType = 0;
			OutSlot.Layout = &Layout;
			OutSlot.LayoutHash = UE::NetworkPhysics::GetInputRelayLayoutHash(TypeId, 0, Layout);
			return true;
		}
	};

	static constexpr int32 RelayFirstFrame = 200;
	static constexpr int32 RelayNumEntries = 2;
	static constexpr float RelayFirstValue = 3.5f;

	/** Writes the relay of one record for the slot, with the generation the slot has at the time. */
	static bool WriteRelay(const FSnpRelaySlot& Slot, FSnpWire& OutWire)
	{
		TArray<UE::NetworkPhysics::FInputRelayRecord> Records;
		UE::NetworkPhysics::FInputRelayRecord& Record = Records.AddDefaulted_GetRef();
		Record.SlotIndex = Slot.SlotIndex;
		Record.SlotGeneration = Slot.SlotGeneration;
		Record.TypeId = Slot.TypeId;
		Record.Inputs = MakeHistory<FNetPhysUnitLegInput>(RelayFirstFrame, RelayNumEntries, RelayFirstValue);
		FNetBitWriter Writer(0);
		const int32 Result = UE::NetworkPhysics::Private::SerializeInputRelayForTest(Writer, Records, [&Slot](const uint32 SlotIndex, UE::NetworkPhysics::FInputRelaySlot& OutSlot) { return Slot.GetSlot(SlotIndex, OutSlot); });
		if (Result != 0 || Writer.IsError())
		{
			return false;
		}
		OutWire.NumBits = Writer.GetNumBits();
		OutWire.Bytes = TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes()));
		return true;
	}

	struct FSnpRelayRead
	{
		int32 NumDropped = 0;
		int32 NumRecords = 0;
		bool bInputsAsWritten = false;
	};

	static FSnpRelayRead ReadRelay(const FSnpWire& Wire, const FSnpRelaySlot& Slot)
	{
		TArray<UE::NetworkPhysics::FInputRelayRecord> Records;
		FNetBitReader Reader(nullptr, Wire.Bytes.GetData(), Wire.NumBits);
		FSnpRelayRead Read;
		Read.NumDropped = UE::NetworkPhysics::Private::SerializeInputRelayForTest(Reader, Records, [&Slot](const uint32 SlotIndex, UE::NetworkPhysics::FInputRelaySlot& OutSlot) { return Slot.GetSlot(SlotIndex, OutSlot); });
		Read.NumRecords = Records.Num();
		Read.bInputsAsWritten = Records.Num() == 1 && HoldsEntries<FNetPhysUnitLegInput>(Records[0].Inputs.Get(), RelayFirstFrame, RelayNumEntries, RelayFirstValue);
		return Read;
	}

	static const TCHAR* SnapshotEnableCVar = TEXT("np2.Snapshot.Enable");
}

/** Unit.Snapshot: the limits of the network physics snapshot and the slot generation of its input relay. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSnapshotSpec, "Unit.Snapshot", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Sets the fixture up without a host, switches the snapshot on and returns the server world; null when that failed. */
	UWorld* SetUpSnapshotServerWorld();
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSnapshotSpec)

void FNetPhysUnitSnapshotSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSnapshot;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-SNP-02 A slot generation wraps after four reuses and a stale relay record matches again.ByBehaviour"), [this]()
	{
		/** Char.: pins today's behaviour, the relay carries 2 bits of generation, so a record for the first occupant is read for the fifth (RLY-12). */
		UWorld* World = SetUpSnapshotServerWorld();
		if (World == nullptr)
		{
			return;
		}
		const TUniquePtr<FSnpScopedType> Type = RegisterUnitTypes();

		UNetworkPhysicsComponent* Occupant = SpawnComponent(*World);
		TickComponent(*Occupant);
		const FSnpReplicatorReader Replicator(*World);
		const int32 SlotIndex = Replicator.FindSlot(Occupant);
		if (!Check(TEXT("Setup.Joined"), Occupant->IsInNetworkPhysicsSnapshot() && Replicator.IsValid() && SlotIndex != INDEX_NONE, TEXT("the first component joined the snapshot and the replicator's slots were found through reflection")))
		{
			return;
		}

		FSnpRelaySlot Slot;
		Slot.SlotIndex = static_cast<uint32>(SlotIndex);
		Slot.TypeId = Type->GetTypeId();
		Slot.SlotGeneration = static_cast<uint8>(Replicator.GetGeneration(SlotIndex));
		FSnpWire StaleWire;
		if (!Check(TEXT("Setup.Relay"), WriteRelay(Slot, StaleWire) && ReadRelay(StaleWire, Slot).bInputsAsWritten, TEXT("a relay record for the first occupant was written and reads back while the slot has its generation")))
		{
			return;
		}

		const int32 NumReuses = 1 << ANetworkPhysicsSnapshotReplicator::SlotGenerationBits;
		TArray<int32, TInlineAllocator<4>> GenerationAfterReuse;
		TArray<FSnpRelayRead, TInlineAllocator<4>> StaleReadAfterReuse;
		bool bReusedSameSlot = true;
		for (int32 Reuse = 0; Reuse < NumReuses; ++Reuse)
		{
			Occupant->GetOwner()->Destroy();
			Occupant = SpawnComponent(*World);
			TickComponent(*Occupant);
			bReusedSameSlot = bReusedSameSlot && Occupant->IsInNetworkPhysicsSnapshot() && Replicator.FindSlot(Occupant) == SlotIndex;
			GenerationAfterReuse.Add(Replicator.GetGeneration(SlotIndex));
			Slot.SlotGeneration = static_cast<uint8>(Replicator.GetGeneration(SlotIndex));
			StaleReadAfterReuse.Add(ReadRelay(StaleWire, Slot));
		}
		Occupant->GetOwner()->Destroy();

		Check(TEXT("U-SNP-02.1"), bReusedSameSlot && Replicator.NumSlots() == 1, FString::Printf(TEXT("each new component took the freed slot %d; the replicator has %d slots, expected 1"), SlotIndex, Replicator.NumSlots()));
		Check(TEXT("U-SNP-02.2"), GenerationAfterReuse[0] == 1 && GenerationAfterReuse[1] == 2 && GenerationAfterReuse[2] == 3 && GenerationAfterReuse[3] == 0, FString::Printf(TEXT("the slot generation after reuse 1 to 4 is %d, %d, %d, %d, expected 1, 2, 3, 0"), GenerationAfterReuse[0], GenerationAfterReuse[1], GenerationAfterReuse[2], GenerationAfterReuse[3]));
		Check(TEXT("U-SNP-02.3"), StaleReadAfterReuse[0].NumDropped == 1 && StaleReadAfterReuse[1].NumDropped == 1 && StaleReadAfterReuse[2].NumDropped == 1, FString::Printf(TEXT("the first occupant's record is dropped %d, %d, %d times after reuse 1, 2, 3, expected once each"), StaleReadAfterReuse[0].NumDropped, StaleReadAfterReuse[1].NumDropped, StaleReadAfterReuse[2].NumDropped));
		Check(TEXT("U-SNP-02.4"), StaleReadAfterReuse[3].NumDropped == 0 && StaleReadAfterReuse[3].NumRecords == 1 && StaleReadAfterReuse[3].bInputsAsWritten, FString::Printf(TEXT("after the fourth reuse the first occupant's record is dropped %d times and read as %d record for the fifth occupant, today 0 and 1"), StaleReadAfterReuse[3].NumDropped, StaleReadAfterReuse[3].NumRecords));
	});

	Case(TEXT("U-SNP-03 The 65th component stays out of the snapshot.ByBehaviour"), [this]()
	{
		UWorld* World = SetUpSnapshotServerWorld();
		if (World == nullptr)
		{
			return;
		}
		const TUniquePtr<FSnpScopedType> Type = RegisterUnitTypes();

		const int32 MaxSlots = ANetworkPhysicsSnapshotReplicator::MaxSlots;
		TArray<UNetworkPhysicsComponent*> Components;
		for (int32 Index = 0; Index < MaxSlots + 1; ++Index)
		{
			Components.Add(SpawnComponent(*World));
			TickComponent(*Components.Last());
		}
		int32 NumJoined = 0;
		for (int32 Index = 0; Index < MaxSlots; ++Index)
		{
			NumJoined += Components[Index]->IsInNetworkPhysicsSnapshot() ? 1 : 0;
		}
		Check(TEXT("U-SNP-03.1"), NumJoined == MaxSlots, FString::Printf(TEXT("%d of the first %d components joined the snapshot"), NumJoined, MaxSlots));
		Check(TEXT("U-SNP-03.2"), !Components[MaxSlots]->IsInNetworkPhysicsSnapshot(), FString::Printf(TEXT("component %d is in the snapshot: %d, expected 0"), MaxSlots + 1, Components[MaxSlots]->IsInNetworkPhysicsSnapshot() ? 1 : 0));

		TickComponent(*Components[MaxSlots]);
		const FSnpReplicatorReader Replicator(*World);
		Check(TEXT("U-SNP-03.3"), Replicator.IsValid() && Replicator.NumSlots() == MaxSlots && !Components[MaxSlots]->IsInNetworkPhysicsSnapshot(), FString::Printf(TEXT("after one more tick of component %d the replicator has %d slots, expected %d, and the component is still out"), MaxSlots + 1, Replicator.NumSlots(), MaxSlots));

		for (int32 Index = 0; Index < Components.Num(); ++Index)
		{
			Components[Index]->GetOwner()->Destroy();
		}
	});

	Case(TEXT("U-SNP-03 A write above the size limit logs an error and writes nothing"), [this]()
	{
		AddExpectedMessagePlain(TEXT("Failed to write a network physics snapshot of"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);

		const TUniquePtr<FSnpScopedType> Type = RegisterBlobTypes();
		const int32 NumEntries = NetworkPhysicsComponentConstants::MaxNumberOfElementsToNetwork - 1;

		FNetworkPhysicsSnapshot Small;
		Small.Payload = new UE::NetworkPhysics::FSnapshotPayload();
		UE::NetworkPhysics::FSnapshotRecord& SmallRecord = Small.Payload->Records.AddDefaulted_GetRef();
		SmallRecord.TypeId = Type->GetTypeId();
		SmallRecord.State = MakeBlobHistory(100, 1);
		const FSnpSerializerWrite SmallWrite = WriteThroughSerializer(Small);
		Check(TEXT("U-SNP-03.4"), !SmallWrite.bHasError && !SmallWrite.bOverflown && SmallWrite.NumNonZeroWords > 0, FString::Printf(TEXT("a snapshot of one record with one state: error %d, overflow %d, %d words written; expected no error and data"), SmallWrite.bHasError ? 1 : 0, SmallWrite.bOverflown ? 1 : 0, SmallWrite.NumNonZeroWords));

		/** 64 records with 15 states and 15 inputs of 256 bytes each: about 3.9 million bits against a limit of 2097152. */
		FNetworkPhysicsSnapshot Large;
		Large.Payload = new UE::NetworkPhysics::FSnapshotPayload();
		for (int32 SlotIndex = 0; SlotIndex < ANetworkPhysicsSnapshotReplicator::MaxSlots; ++SlotIndex)
		{
			UE::NetworkPhysics::FSnapshotRecord& Record = Large.Payload->Records.AddDefaulted_GetRef();
			Record.SlotIndex = static_cast<uint32>(SlotIndex);
			Record.TypeId = Type->GetTypeId();
			Record.State = MakeBlobHistory(100, NumEntries);
			Record.Inputs = MakeBlobHistory(100, NumEntries);
		}
		const FSnpSerializerWrite LargeWrite = WriteThroughSerializer(Large);
		Check(TEXT("U-SNP-03.5"), LargeWrite.bHasError && LargeWrite.Error == UE::Net::GNetError_ArraySizeTooLarge, FString::Printf(TEXT("a snapshot above the size limit: error %d named %s, expected the array size error"), LargeWrite.bHasError ? 1 : 0, *LargeWrite.Error.ToString()));
		Check(TEXT("U-SNP-03.6"), LargeWrite.NumNonZeroWords == 0, FString::Printf(TEXT("the refused write left %d words of data in the stream, expected none"), LargeWrite.NumNonZeroWords));
	});

	Case(TEXT("U-SNP-03 A record of an unregistered type fails the read with a warning"), [this]()
	{
		AddExpectedMessagePlain(TEXT("has the unregistered type"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

		FSnpWire Wire;
		{
			const TUniquePtr<FSnpScopedType> Type = RegisterUnitTypes();
			const TRefCountPtr<UE::NetworkPhysics::FSnapshotPayload> Payload = new UE::NetworkPhysics::FSnapshotPayload();
			Payload->PhysicsStepsPerSecond = 30;
			UE::NetworkPhysics::FSnapshotRecord& Record = Payload->Records.AddDefaulted_GetRef();
			Record.SlotIndex = 3;
			Record.TypeId = Type->GetTypeId();
			Record.State = MakeHistory<FNetPhysUnitLegState>(100, 1, 1.5f);
			Record.Inputs = MakeHistory<FNetPhysUnitLegInput>(100, 2, 2.5f);
			const bool bWritten = WriteSnapshot(*Payload, Wire);

			const TRefCountPtr<UE::NetworkPhysics::FSnapshotPayload> ReadPayload = new UE::NetworkPhysics::FSnapshotPayload();
			bool bArchiveError = false;
			const bool bRead = bWritten && ReadSnapshot(Wire, *ReadPayload, bArchiveError);
			const bool bAsWritten = bRead && !bArchiveError && ReadPayload->Records.Num() == 1 && ReadPayload->Records[0].SlotIndex == 3 && ReadPayload->Records[0].TypeId == Type->GetTypeId()
				&& HoldsEntries<FNetPhysUnitLegState>(ReadPayload->Records[0].State.Get(), 100, 1, 1.5f) && HoldsEntries<FNetPhysUnitLegInput>(ReadPayload->Records[0].Inputs.Get(), 100, 2, 2.5f);
			Check(TEXT("U-SNP-03.7"), bAsWritten, FString::Printf(TEXT("while the type is registered the snapshot writes (%d) and reads back (%d) with its state and inputs"), bWritten ? 1 : 0, bRead ? 1 : 0));
		}

		const TRefCountPtr<UE::NetworkPhysics::FSnapshotPayload> ReadPayload = new UE::NetworkPhysics::FSnapshotPayload();
		bool bArchiveError = false;
		const bool bRead = ReadSnapshot(Wire, *ReadPayload, bArchiveError);
		Check(TEXT("U-SNP-03.8"), !bRead && bArchiveError, FString::Printf(TEXT("after the type is unregistered the read of the same stream: success %d, archive error %d; expected 0, 1"), bRead ? 1 : 0, bArchiveError ? 1 : 0));
	});
}

UWorld* FNetPhysUnitSnapshotSpec::SetUpSnapshotServerWorld()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSnapshot;

	if (!Fixture.SetUp(*this, MakeFixtureOptions(FNetPhysCaseContext())))
	{
		return nullptr;
	}
	if (!Check(TEXT("Setup.CVar"), Fixture.GetSettings().SetInt(SnapshotEnableCVar, 1), TEXT("the snapshot console variable was set")))
	{
		return nullptr;
	}
	return Fixture.GetServerWorld();
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
