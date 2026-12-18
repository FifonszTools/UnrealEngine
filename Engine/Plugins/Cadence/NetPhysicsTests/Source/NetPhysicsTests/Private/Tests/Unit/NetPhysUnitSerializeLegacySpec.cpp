// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "GameFramework/Actor.h"
#include "Math/NumericLimits.h"
#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/AutomationTest.h"
#include "NetPhysTestHost.h"
#include "NetPhysTestPawn.h"
#include "NetPhysTestSettings.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitLegTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "PhysicsEngine/PhysicsSettings.h"
#include "RewindData.h"
#include "Serialization/BitReader.h"
#include "Templates/UniquePtr.h"
#include "UObject/Class.h"
#include "UObject/CoreNet.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy
{
	struct FLegEntry
	{
		int32 LocalFrame = 0;
		int32 ServerFrame = 0;
		float Value = 0.0f;
	};

	struct FLegWire
	{
		TArray<uint8> Bytes;
		int64 NumBits = 0;
		bool bError = false;
	};

	static FLegWire TakeWire(FNetBitWriter& Writer)
	{
		FLegWire Wire;
		Wire.NumBits = Writer.GetNumBits();
		Wire.bError = Writer.IsError();
		if (!Wire.bError)
		{
			Wire.Bytes = TArray<uint8>(Writer.GetData(), static_cast<int32>(Writer.GetNumBytes()));
		}
		return Wire;
	}

	/** The bits of a packed unsigned integer: one byte per started 7 bits of value. */
	static int32 NumPackedBits(uint32 Value)
	{
		int32 NumBytes = 1;
		while (Value >= 128)
		{
			Value >>= 7;
			++NumBytes;
		}
		return NumBytes * 8;
	}

	template<typename DataType>
	static DataType MakeData(const FLegEntry& Entry)
	{
		DataType Data;
		Data.LocalFrame = Entry.LocalFrame;
		Data.ServerFrame = Entry.ServerFrame;
		Data.Value = Entry.Value;
		return Data;
	}

	template<typename DataType>
	static TUniquePtr<Chaos::FBaseRewindHistory> MakeHistory(const int32 Size, TConstArrayView<FLegEntry> Entries)
	{
		TUniquePtr<TNetRewindHistory<DataType, /*bLegacyData*/ true>> History = MakeUnique<TNetRewindHistory<DataType, /*bLegacyData*/ true>>(Size);
		for (const FLegEntry& Entry : Entries)
		{
			const DataType Data = MakeData<DataType>(Entry);
			History->RecordData(Entry.LocalFrame, &Data);
		}
		return History;
	}

	/** The entries of a history in slot order, which after a load is the order they were written in. */
	template<typename DataType>
	static TArray<FLegEntry> ReadEntries(const Chaos::FBaseRewindHistory* History)
	{
		TArray<FLegEntry> Entries;
		if (History != nullptr)
		{
			const Chaos::TDataRewindHistory<DataType>* TypedHistory = static_cast<const Chaos::TDataRewindHistory<DataType>*>(History);
			for (const DataType& Data : TypedHistory->GetDataHistoryConst())
			{
				Entries.Add({ Data.LocalFrame, Data.ServerFrame, Data.Value });
			}
		}
		return Entries;
	}

	static TArray<FLegEntry> MakeConsecutiveEntries(const int32 FirstFrame, const int32 NumEntries, const float FirstValue = 0.5f)
	{
		TArray<FLegEntry> Entries;
		for (int32 Index = 0; Index < NumEntries; ++Index)
		{
			Entries.Add({ FirstFrame + Index, FirstFrame + Index, FirstValue + static_cast<float>(Index) });
		}
		return Entries;
	}

	/** A load stamps the local frame with the server frame, so a loaded entry equals a sent one when the server frame and the value do. */
	static bool AreEntriesAsSent(TConstArrayView<FLegEntry> Loaded, TConstArrayView<FLegEntry> Sent)
	{
		if (Loaded.Num() != Sent.Num())
		{
			return false;
		}
		for (int32 Index = 0; Index < Loaded.Num(); ++Index)
		{
			if (Loaded[Index].ServerFrame != Sent[Index].ServerFrame || Loaded[Index].LocalFrame != Sent[Index].ServerFrame || Loaded[Index].Value != Sent[Index].Value)
			{
				return false;
			}
		}
		return true;
	}

	static FString DescribeEntries(TConstArrayView<FLegEntry> Entries)
	{
		FString Text = FString::Printf(TEXT("%d entries"), Entries.Num());
		for (int32 Index = 0; Index < Entries.Num() && Index < 4; ++Index)
		{
			Text += FString::Printf(TEXT(" (local %d server %d value %g)"), Entries[Index].LocalFrame, Entries[Index].ServerFrame, Entries[Index].Value);
		}
		return Text;
	}

	static FLegWire SaveHistory(Chaos::FBaseRewindHistory& History)
	{
		FNetBitWriter Writer(0);
		History.NetSerialize(Writer, nullptr, nullptr);
		return TakeWire(Writer);
	}

	struct FLegHistoryLoad
	{
		TArray<FLegEntry> Entries;
		int64 BitsLeft = 0;
		int32 LatestFrame = INDEX_NONE;
		bool bError = false;
	};

	/** Loads into an empty history, as a receiver that creates its history for the message does. */
	template<typename DataType>
	static FLegHistoryLoad LoadHistory(const FLegWire& Wire)
	{
		TUniquePtr<Chaos::FBaseRewindHistory> History = MakeHistory<DataType>(0, TConstArrayView<FLegEntry>());
		FNetBitReader Reader(nullptr, Wire.Bytes.GetData(), Wire.NumBits);
		History->NetSerialize(Reader, nullptr, nullptr);
		FLegHistoryLoad Load;
		Load.Entries = ReadEntries<DataType>(History.Get());
		Load.BitsLeft = Reader.GetBitsLeft();
		Load.LatestFrame = History->GetLatestFrame();
		Load.bError = Reader.IsError();
		return Load;
	}

	/** A proxy of one of the engine's proxy structs, made and destroyed through its script struct because the structs export no functions. */
	class FLegProxy
	{
	public:
		explicit FLegProxy(UScriptStruct* InStruct)
			: Struct(InStruct)
			, Scope(InStruct)
		{
		}

		FNetworkPhysicsRewindDataProxy& Get()
		{
			return *reinterpret_cast<FNetworkPhysicsRewindDataProxy*>(Scope.GetStructMemory());
		}

		/** The ring index a delta source proxy carries; null for the other proxies. */
		uint32* FindIndex()
		{
			const FUInt32Property* Property = FindFProperty<FUInt32Property>(Struct, FName(TEXT("Index")));
			return Property ? Property->ContainerPtrToValuePtr<uint32>(Scope.GetStructMemory()) : nullptr;
		}

		bool NetSerialize(FArchive& Ar, UPackageMap* Map)
		{
			bool bOutSuccess = true;
			Struct->GetCppStructOps()->NetSerialize(Ar, Map, bOutSuccess, Scope.GetStructMemory());
			return bOutSuccess;
		}

	private:
		UScriptStruct* Struct = nullptr;
		FStructOnScope Scope;
	};

	/** What differs between the input and the state side of a component: the proxies, the reflected members and the data type. */
	struct FLegChannel
	{
		UScriptStruct* DataProxyStruct = nullptr;
		UScriptStruct* SourceProxyStruct = nullptr;
		const TCHAR* SourcePropertyName = nullptr;
		const TCHAR* SourceRepNotifyName = nullptr;
		const TCHAR* AcknowledgeFunctionName = nullptr;
		TUniquePtr<Chaos::FBaseRewindHistory> (*MakeHistory)(int32 Size, TConstArrayView<FLegEntry> Entries) = nullptr;
		TArray<FLegEntry> (*ReadEntries)(const Chaos::FBaseRewindHistory* History) = nullptr;
	};

	static FLegChannel GetInputChannel()
	{
		FLegChannel Channel;
		Channel.DataProxyStruct = FNetworkPhysicsRewindDataOwnerInputProxy::StaticStruct();
		Channel.SourceProxyStruct = FNetworkPhysicsRewindDataDeltaSourceInputProxy::StaticStruct();
		Channel.SourcePropertyName = TEXT("ReplicatedDeltaSourceInput");
		Channel.SourceRepNotifyName = TEXT("OnRep_SetReplicatedDeltaSourceInput");
		Channel.AcknowledgeFunctionName = TEXT("ServerReceiveDeltaSourceInputFrame");
		Channel.MakeHistory = &MakeHistory<FNetPhysUnitLegInput>;
		Channel.ReadEntries = &ReadEntries<FNetPhysUnitLegInput>;
		return Channel;
	}

	static FLegChannel GetStateChannel()
	{
		FLegChannel Channel;
		Channel.DataProxyStruct = FNetworkPhysicsRewindDataStateProxy::StaticStruct();
		Channel.SourceProxyStruct = FNetworkPhysicsRewindDataDeltaSourceStateProxy::StaticStruct();
		Channel.SourcePropertyName = TEXT("ReplicatedDeltaSourceState");
		Channel.SourceRepNotifyName = TEXT("OnRep_SetReplicatedDeltaSourceState");
		Channel.AcknowledgeFunctionName = TEXT("ServerReceiveDeltaSourceStateFrame");
		Channel.MakeHistory = &MakeHistory<FNetPhysUnitLegState>;
		Channel.ReadEntries = &ReadEntries<FNetPhysUnitLegState>;
		return Channel;
	}

	/** A standalone game world with one actor. A component made on the actor is not registered, so nothing ticks, simulates or replicates. */
	struct FLegWorld
	{
		FLegWorld()
		{
			World = UWorld::CreateWorld(EWorldType::Game, /*bInformEngineOfWorld*/ false, FName(TEXT("NetPhysUnitLegWorld")));
			FWorldContext& WorldContext = GEngine->CreateNewWorldContext(EWorldType::Game);
			WorldContext.SetCurrentWorld(World);
			Actor = World->SpawnActor<AActor>();
		}

		~FLegWorld()
		{
			World->DestroyWorld(/*bInformEngineOfWorld*/ false);
			GEngine->DestroyWorldContext(World);
		}

		FLegWorld(const FLegWorld&) = delete;
		FLegWorld& operator=(const FLegWorld&) = delete;

		UNetworkPhysicsComponent* MakeComponent(const bool bRegisterLegacyData = true)
		{
			UNetworkPhysicsComponent* Component = NewObject<UNetworkPhysicsComponent>(Actor);
			if (bRegisterLegacyData)
			{
				Component->CreateDataHistory<FNetPhysUnitLegTraits>(static_cast<UActorComponent*>(nullptr));
			}
			return Component;
		}

		UWorld* World = nullptr;
		AActor* Actor = nullptr;
	};

	/** Saves a proxy of ProxyStruct that holds Entries for Owner. Index is the ring index of a delta source proxy. */
	static FLegWire SaveProxy(UScriptStruct* ProxyStruct, const FLegChannel& Channel, UNetworkPhysicsComponent* Owner, TConstArrayView<FLegEntry> Entries, UPackageMap* Map = nullptr, const uint32 Index = 0)
	{
		FLegProxy Proxy(ProxyStruct);
		Proxy.Get().Owner = Owner;
		Proxy.Get().History = Channel.MakeHistory(Entries.Num(), Entries);
		if (uint32* ProxyIndex = Proxy.FindIndex())
		{
			*ProxyIndex = Index;
		}
		FNetBitWriter Writer(Map, 0);
		const bool bSuccess = Proxy.NetSerialize(Writer, Map);
		FLegWire Wire = TakeWire(Writer);
		Wire.bError = Wire.bError || !bSuccess;
		return Wire;
	}

	struct FLegProxyLoad
	{
		TArray<FLegEntry> Entries;
		UNetworkPhysicsComponent* Owner = nullptr;
		int64 BitsLeft = 0;
		uint32 Index = 0;
		bool bSuccess = false;
		bool bArchiveError = false;
		bool bDeltaSerializationIssue = false;
		bool bHasHistory = false;
	};

	/** Loads Wire into a new proxy of ProxyStruct. NumPaddingBits stand for the data that follows the proxy in a bunch. */
	static FLegProxyLoad LoadProxy(UScriptStruct* ProxyStruct, const FLegChannel& Channel, UNetworkPhysicsComponent* Owner, const bool bWithHistory, const FLegWire& Wire, UPackageMap* Map = nullptr, const int32 NumPaddingBits = 0)
	{
		FLegProxy Proxy(ProxyStruct);
		Proxy.Get().Owner = Owner;
		if (bWithHistory)
		{
			Proxy.Get().History = Channel.MakeHistory(0, TConstArrayView<FLegEntry>());
		}
		TArray<uint8> Bytes = Wire.Bytes;
		Bytes.AddZeroed(NumPaddingBits / 8 + 1);
		FNetBitReader Reader(Map, Bytes.GetData(), Wire.NumBits + NumPaddingBits);

		FLegProxyLoad Load;
		Load.bSuccess = Proxy.NetSerialize(Reader, Map);
		Load.bArchiveError = Reader.IsError();
		Load.BitsLeft = Reader.GetBitsLeft() - NumPaddingBits;
		Load.bDeltaSerializationIssue = Proxy.Get().bDeltaSerializationIssue;
		Load.bHasHistory = Proxy.Get().History.IsValid();
		Load.Owner = Proxy.Get().Owner;
		Load.Entries = Channel.ReadEntries(Proxy.Get().History.Get());
		if (const uint32* ProxyIndex = Proxy.FindIndex())
		{
			Load.Index = *ProxyIndex;
		}
		return Load;
	}

	/** The delta source index a property proxy stream names for its first entry; INDEX_NONE when that entry does not use the stateful delta. */
	static int32 ReadStatefulIndex(const FLegWire& Wire)
	{
		FBitReader Reader(Wire.Bytes.GetData(), Wire.NumBits);
		bool bHasData = false;
		Reader.SerializeBits(&bHasData, 1);
		bool bOneEntry = false;
		Reader.SerializeBits(&bOneEntry, 1);
		if (!bOneEntry)
		{
			uint32 NumEntries = 0;
			Reader.SerializeBits(&NumEntries, 4);
		}
		bool bUsesStatefulDelta = false;
		Reader.SerializeBits(&bUsesStatefulDelta, 1);
		if (!bHasData || !bUsesStatefulDelta)
		{
			return INDEX_NONE;
		}
		uint32 Index = 0;
		Reader.SerializeBits(&Index, 2);
		return static_cast<int32>(Index);
	}

	/** A one-entry input proxy stream written by hand in the sender's format: the entry deltas against Source, which the stream names by Index. */
	static FLegWire CraftStatefulStream(const uint32 Index, const FLegEntry& Source, const FLegEntry& Entry)
	{
		FNetBitWriter Writer(0);
		bool bHasData = true;
		Writer.SerializeBits(&bHasData, 1);
		bool bOneEntry = true;
		Writer.SerializeBits(&bOneEntry, 1);
		bool bUsesStatefulDelta = true;
		Writer.SerializeBits(&bUsesStatefulDelta, 1);
		uint32 IndexBits = Index;
		Writer.SerializeBits(&IndexBits, 2);
		FNetPhysUnitLegInput SourceData = MakeData<FNetPhysUnitLegInput>(Source);
		FNetPhysUnitLegInput EntryData = MakeData<FNetPhysUnitLegInput>(Entry);
		EntryData.SetDeltaSourceData(&SourceData);
		bool bOutSuccess = true;
		EntryData.NetSerialize(Writer, nullptr, bOutSuccess);
		return TakeWire(Writer);
	}

	/** Delivers a delta source the way property replication does: the stream is loaded into the component's replicated member and its RepNotify is called. */
	static bool ReceiveDeltaSource(UNetworkPhysicsComponent* Component, const FLegChannel& Channel, const uint32 Index, const FLegEntry& Source)
	{
		const FLegWire Wire = SaveProxy(Channel.SourceProxyStruct, Channel, Component, MakeArrayView(&Source, 1), nullptr, Index);
		const FStructProperty* Property = FindFProperty<FStructProperty>(UNetworkPhysicsComponent::StaticClass(), FName(Channel.SourcePropertyName));
		UFunction* RepNotify = Component->FindFunction(FName(Channel.SourceRepNotifyName));
		if (Wire.bError || Property == nullptr || RepNotify == nullptr)
		{
			return false;
		}
		FNetBitReader Reader(nullptr, Wire.Bytes.GetData(), Wire.NumBits);
		bool bOutSuccess = true;
		Property->Struct->GetCppStructOps()->NetSerialize(Reader, nullptr, bOutSuccess, Property->ContainerPtrToValuePtr<void>(Component));
		if (!bOutSuccess || Reader.IsError())
		{
			return false;
		}
		Component->ProcessEvent(RepNotify, nullptr);
		return true;
	}

	/** Calls the server's acknowledgment handler through its reflected function, as the owning client's reliable call arrives. */
	static bool AcknowledgeDeltaSource(UNetworkPhysicsComponent* Component, const FLegChannel& Channel, const uint32 Index, const int32 Frame)
	{
		struct FAcknowledgeParams
		{
			uint32 Index = 0;
			int32 Frame = 0;
		};
		UFunction* Function = Component->FindFunction(FName(Channel.AcknowledgeFunctionName));
		if (Function == nullptr || Function->ParmsSize != sizeof(FAcknowledgeParams))
		{
			return false;
		}
		FAcknowledgeParams Params;
		Params.Index = Index;
		Params.Frame = Frame;
		Component->ProcessEvent(Function, &Params);
		return true;
	}

	/** The source index the component's next data proxy names: what its acknowledged index is, seen on the wire. */
	static int32 GetAcknowledgedIndexOnWire(UNetworkPhysicsComponent* Component, const FLegChannel& Channel)
	{
		const FLegEntry Probe = { 900, 900, 0.25f };
		return ReadStatefulIndex(SaveProxy(Channel.DataProxyStruct, Channel, Component, MakeArrayView(&Probe, 1)));
	}

	static const TCHAR* DeltaSourceSyncTimeCVar = TEXT("np2.Resim.StatefulDeltaSerialization.TimeToSyncStatefulDeltaSource");

	/** The network physics component of the one test pawn of a world. */
	static UNetworkPhysicsComponent* FindPawnComponent(UWorld* World)
	{
		TActorIterator<ANetPhysTestPawn> It(World);
		return It ? It->FindComponentByClass<UNetworkPhysicsComponent>() : nullptr;
	}

	/** A replicated proxy member of a component; the members are protected, so they are reached through reflection. */
	static const FNetworkPhysicsRewindDataProxy* FindProxyMember(const UNetworkPhysicsComponent* Component, const TCHAR* PropertyName)
	{
		const FStructProperty* Property = Component ? FindFProperty<FStructProperty>(UNetworkPhysicsComponent::StaticClass(), FName(PropertyName)) : nullptr;
		return Property ? Property->ContainerPtrToValuePtr<FNetworkPhysicsRewindDataProxy>(Component) : nullptr;
	}

	/** The ring index member of a component's delta source proxy. */
	static const uint32* FindSourceIndexMember(const UNetworkPhysicsComponent* Component, const TCHAR* PropertyName)
	{
		const FStructProperty* Property = Component ? FindFProperty<FStructProperty>(UNetworkPhysicsComponent::StaticClass(), FName(PropertyName)) : nullptr;
		const FUInt32Property* IndexProperty = Property ? FindFProperty<FUInt32Property>(Property->Struct, FName(TEXT("Index"))) : nullptr;
		return IndexProperty ? IndexProperty->ContainerPtrToValuePtr<uint32>(Property->ContainerPtrToValuePtr<void>(Component)) : nullptr;
	}

	/** The delta source syncs seen on one side of a component: each change of the ring index, with the real time of the tick it happened in. */
	struct FLegSyncLog
	{
		void Sample(const uint32 Index, const double RealTimeSeconds)
		{
			if (bHasSample && Index != LastIndex)
			{
				NumOutOfSequence += Index == (LastIndex + 1) % static_cast<uint32>(NetworkPhysicsComponentConstants::DeltaSourceBufferSize) ? 0 : 1;
				if (NumSyncs > 0)
				{
					ShortestInterval = FMath::Min(ShortestInterval, RealTimeSeconds - LastSyncSeconds);
					LongestInterval = FMath::Max(LongestInterval, RealTimeSeconds - LastSyncSeconds);
				}
				LastSyncSeconds = RealTimeSeconds;
				++NumSyncs;
			}
			LastIndex = Index;
			bHasSample = true;
		}

		double ShortestInterval = TNumericLimits<double>::Max();
		double LongestInterval = 0.0;
		double LastSyncSeconds = 0.0;
		uint32 LastIndex = 0;
		int32 NumSyncs = 0;
		int32 NumOutOfSequence = 0;
		bool bHasSample = false;
	};

	struct FLegSample
	{
		int32 ServerFrame = 0;
		float Value = 0.0f;
	};

	static float GetPawnValue(const FNetPhysTestPawnState& State)
	{
		return State.Charge;
	}

	static float GetPawnValue(const FNetPhysTestPawnInput& Input)
	{
		return Input.Move.X;
	}

	/** Appends the stamped entries a proxy's history holds: the charge of a state, the move along X of an input. */
	template<typename DataType>
	static void AppendPawnEntries(const FNetworkPhysicsRewindDataProxy* Proxy, TArray<FLegSample>& OutSamples)
	{
		if (Proxy == nullptr || !Proxy->History.IsValid())
		{
			return;
		}
		const Chaos::TDataRewindHistory<DataType>* History = static_cast<const Chaos::TDataRewindHistory<DataType>*>(Proxy->History.Get());
		for (const DataType& Data : History->GetDataHistoryConst())
		{
			if (Data.ServerFrame > 0)
			{
				OutSamples.Add({ Data.ServerFrame, GetPawnValue(Data) });
			}
		}
	}

	/** How the entries one end received compare with what the sending end held for the same server frames. */
	struct FLegComparison
	{
		int32 NumFramesCompared = 0;
		int32 NumDifferent = 0;
		int32 NumDistinctValues = 0;
	};

	static FLegComparison CompareSamples(const TArray<FLegSample>& Received, const TArray<FLegSample>& Sent)
	{
		TMap<int32, float> SentByFrame;
		for (const FLegSample& Sample : Sent)
		{
			SentByFrame.Add(Sample.ServerFrame, Sample.Value);
		}
		TSet<int32> FramesCompared;
		TSet<float> Values;
		FLegComparison Comparison;
		for (const FLegSample& Sample : Received)
		{
			if (const float* SentValue = SentByFrame.Find(Sample.ServerFrame))
			{
				FramesCompared.Add(Sample.ServerFrame);
				Values.Add(Sample.Value);
				Comparison.NumDifferent += *SentValue != Sample.Value ? 1 : 0;
			}
		}
		Comparison.NumFramesCompared = FramesCompared.Num();
		Comparison.NumDistinctValues = Values.Num();
		return Comparison;
	}

	static const TCHAR* StatefulDeltaCVar = TEXT("np2.Resim.StatefulDeltaSerialization.Enable");
	static const TCHAR* DefaultForDeltaSourceCVar = TEXT("np2.Resim.StatefulDeltaSerialization.UseDefaultForDeltaSourceReplication");
}

/** Unit.Serialize.Legacy: the wire format of legacy histories, of the proxies that carry them and of the stateful delta sources. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSerializeLegacySpec, "Unit.Serialize.Legacy", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Saves NumEntries consecutive frames, loads them into an empty history and checks the bit count and the entries. */
	void CheckHistoryRoundTrip(const TCHAR* BitsId, const TCHAR* EntriesId, int32 NumEntries);
	/** Round trip of one property proxy type between two components that both registered legacy data. */
	void CheckPropertyProxyRoundTrip(const TCHAR* Id, UScriptStruct* ProxyStruct, bool bStateSide, UNetworkPhysicsComponent* Sender, UNetworkPhysicsComponent* Receiver);
	/** Round trip of one RPC proxy type: the receiver gets its owner from the stream. */
	void CheckRpcProxyRoundTrip(const TCHAR* Id, UScriptStruct* ProxyStruct, bool bStateSide, UNetworkPhysicsComponent* Sender, UNetworkPhysicsComponent* Receiver);
	/** Declares the lines one handled ensure logs: its report comes line by line, and each line is a message of its own. */
	void ExpectEnsure(const TCHAR* ConditionLine, const TCHAR* MessageLine);
	/** Sets the fixture up with the actor host and one pawn the first client owns and controls; a sync time above 0 replaces the delta source sync interval. */
	bool SetUpPawnFixture(float DeltaSourceSyncSeconds, UE::NetPhysics::Tests::FNetPhysBodyId& OutPawn);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSerializeLegacySpec)

void FNetPhysUnitSerializeLegacySpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy;

	AfterEach([this]()
	{
		Fixture.TearDown();
	});

	Case(TEXT("U-SER-01 History round trip with 1, 2 and 15 entries and frame deltas"), [this]()
	{
		CheckHistoryRoundTrip(TEXT("U-SER-01.1"), TEXT("U-SER-01.2"), 1);
		CheckHistoryRoundTrip(TEXT("U-SER-01.3"), TEXT("U-SER-01.4"), 2);
		CheckHistoryRoundTrip(TEXT("U-SER-01.5"), TEXT("U-SER-01.6"), 15);

		/** Server frame deltas of +1, +4 and -2 between consecutive entries: one bit, and twice a sign bit with a packed byte. */
		const FLegEntry Entries[] = { { 100, 200, 1.0f }, { 101, 201, 2.0f }, { 102, 205, 3.0f }, { 103, 203, 4.0f } };
		TUniquePtr<Chaos::FBaseRewindHistory> Source = MakeHistory<FNetPhysUnitLegInput>(4, Entries);
		const FLegWire Wire = SaveHistory(*Source);
		const int32 ExpectedBits = 5 + (NumPackedBits(201) + 32) + (1 + 33) + (2 + NumPackedBits(4) + 33) + (2 + NumPackedBits(2) + 33);
		LogValue(TEXT("FrameDeltaBits"), static_cast<double>(Wire.NumBits));
		Check(TEXT("U-SER-01.7"), !Wire.bError && Wire.NumBits == ExpectedBits, FString::Printf(TEXT("four entries with server frame deltas +1, +4, -2 wrote %lld bits, expected %d"), Wire.NumBits, ExpectedBits));

		const FLegHistoryLoad Load = LoadHistory<FNetPhysUnitLegInput>(Wire);
		Check(TEXT("U-SER-01.8"), !Load.bError && Load.BitsLeft == 0 && AreEntriesAsSent(Load.Entries, Entries), FString::Printf(TEXT("the load gave %s with %lld bits left, sent server frames 200, 201, 205, 203"), *DescribeEntries(Load.Entries), Load.BitsLeft));
		Check(TEXT("U-SER-01.9"), Load.LatestFrame == 205, FString::Printf(TEXT("the latest frame after the load is %d, expected the highest loaded frame 205"), Load.LatestFrame));

		int32 NumEntriesWithDeltaSource = 0;
		const Chaos::TDataRewindHistory<FNetPhysUnitLegInput>* TypedSource = static_cast<const Chaos::TDataRewindHistory<FNetPhysUnitLegInput>*>(Source.Get());
		for (const FNetPhysUnitLegInput& Data : TypedSource->GetDataHistoryConst())
		{
			NumEntriesWithDeltaSource += (Data.DeltaSourceData != nullptr || Data.bIsUsingDeltaSerialization) ? 1 : 0;
		}
		Check(TEXT("U-SER-01.10"), NumEntriesWithDeltaSource == 0, FString::Printf(TEXT("%d entries still point at a delta source after the save, expected none"), NumEntriesWithDeltaSource));
	});

	Case(TEXT("U-SER-02 History round trip with 16 entries"), [this]()
	{
		const int32 NumEntries = NetworkPhysicsComponentConstants::MaxNumberOfElementsToNetwork;
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, NumEntries);
		TUniquePtr<Chaos::FBaseRewindHistory> Source = MakeHistory<FNetPhysUnitLegInput>(NumEntries, Entries);
		const FLegWire Wire = SaveHistory(*Source);
		Check(TEXT("U-SER-02.1"), !Wire.bError, FString::Printf(TEXT("the save of %d entries set no archive error (%lld bits written)"), NumEntries, Wire.NumBits));

		const FLegHistoryLoad Load = LoadHistory<FNetPhysUnitLegInput>(Wire);
		LogValue(TEXT("LoadedEntries"), Load.Entries.Num());
		LogValue(TEXT("BitsLeft"), static_cast<double>(Load.BitsLeft));
		Check(TEXT("U-SER-02.2"), Load.Entries.Num() == NumEntries, FString::Printf(TEXT("the load gave %d entries, expected %d"), Load.Entries.Num(), NumEntries));
		Check(TEXT("U-SER-02.3"), AreEntriesAsSent(Load.Entries, Entries), FString::Printf(TEXT("the load gave %s, sent %s"), *DescribeEntries(Load.Entries), *DescribeEntries(Entries)));
		Check(TEXT("U-SER-02.4"), !Load.bError && Load.BitsLeft == 0, FString::Printf(TEXT("the load left %lld of %lld bits unread"), Load.BitsLeft, Wire.NumBits));
	});

	Case(TEXT("U-SER-03 A count above the limit sets the archive error"), [this]()
	{
		AddExpectedMessagePlain(TEXT("TNetRewindHistory: serialized array of size"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 2);

		const int32 Limit = UPhysicsSettings::Get()->GetPhysicsHistoryCount() * 4;
		LogValue(TEXT("Limit"), Limit);
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 2);
		TUniquePtr<Chaos::FBaseRewindHistory> AboveLimit = MakeHistory<FNetPhysUnitLegInput>(Limit + 1, Entries);
		const FLegWire AboveLimitWire = SaveHistory(*AboveLimit);
		Check(TEXT("U-SER-03.1"), AboveLimitWire.bError, FString::Printf(TEXT("the save of a history of %d slots, one above the limit %d, set the archive error"), Limit + 1, Limit));
		Check(TEXT("U-SER-03.2"), AboveLimitWire.NumBits == 5, FString::Printf(TEXT("the refused save wrote %lld bits, expected the 5 bits of the count field and no entry"), AboveLimitWire.NumBits));

		TUniquePtr<Chaos::FBaseRewindHistory> Empty = MakeHistory<FNetPhysUnitLegInput>(0, TConstArrayView<FLegEntry>());
		const FLegWire EmptyWire = SaveHistory(*Empty);
		Check(TEXT("U-SER-03.3"), EmptyWire.bError, TEXT("the save of a history of 0 slots set the archive error"));
	});

	Case(TEXT("U-SER-03 A struct without a native NetSerialize logs an error and writes no entry"), [this]()
	{
		AddExpectedMessagePlain(TEXT("called on data struct NetPhysUnitLegPlain without a native NetSerialize"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 2);

		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 2);
		TUniquePtr<Chaos::FBaseRewindHistory> Source = MakeHistory<FNetPhysUnitLegPlain>(2, Entries);
		const FLegWire Wire = SaveHistory(*Source);
		LogValue(TEXT("ArchiveErrorWithoutNativeNetSerialize"), Wire.bError ? 1.0 : 0.0);
		Check(TEXT("U-SER-03.4"), Wire.NumBits == 5, FString::Printf(TEXT("the save of two entries wrote %lld bits, expected the 5 bits of the count field and no entry"), Wire.NumBits));
	});

	Case(TEXT("U-SER-04 Property proxies round trip with an owner on both ends"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		CheckPropertyProxyRoundTrip(TEXT("U-SER-04.1"), FNetworkPhysicsRewindDataOwnerInputProxy::StaticStruct(), /*bStateSide*/ false, Sender, Receiver);
		CheckPropertyProxyRoundTrip(TEXT("U-SER-04.2"), FNetworkPhysicsRewindDataRemoteInputProxy::StaticStruct(), /*bStateSide*/ false, Sender, Receiver);
		CheckPropertyProxyRoundTrip(TEXT("U-SER-04.3"), FNetworkPhysicsRewindDataStateProxy::StaticStruct(), /*bStateSide*/ true, Sender, Receiver);
		CheckPropertyProxyRoundTrip(TEXT("U-SER-04.4"), FNetworkPhysicsRewindDataDeltaSourceInputProxy::StaticStruct(), /*bStateSide*/ false, Sender, Receiver);
		CheckPropertyProxyRoundTrip(TEXT("U-SER-04.5"), FNetworkPhysicsRewindDataDeltaSourceStateProxy::StaticStruct(), /*bStateSide*/ true, Sender, Receiver);

		/** Entry 0 names its delta source: a flag bit, the 2-bit index, the frame against the source's frame 0 and the value against its 0. */
		const FLegChannel Channel = GetInputChannel();
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);
		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, Entries);
		const int32 ExpectedBits = 1 + 5 + (1 + 2 + 2 + NumPackedBits(100) + 33) + 2 * (1 + 1 + 33);
		Check(TEXT("U-SER-04.6"), !Wire.bError && Wire.NumBits == ExpectedBits, FString::Printf(TEXT("an owner input proxy with three entries wrote %lld bits, expected %d"), Wire.NumBits, ExpectedBits));
	});

	Case(TEXT("U-SER-04 Property proxy round trip with a null owner"), [this]()
	{
		const FLegChannel Channel = GetInputChannel();
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);
		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, nullptr, Entries);
		const int32 ExpectedBits = 1 + 5 + (NumPackedBits(101) + 32) + 2 * (1 + 33);
		Check(TEXT("U-SER-04.7"), !Wire.bError && Wire.NumBits == ExpectedBits, FString::Printf(TEXT("a proxy without an owner wrote %lld bits, expected %d: no delta flag bit per entry"), Wire.NumBits, ExpectedBits));

		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, nullptr, /*bWithHistory*/ true, Wire);
		Check(TEXT("U-SER-04.8"), Load.bSuccess && !Load.bArchiveError && Load.BitsLeft == 0 && AreEntriesAsSent(Load.Entries, Entries), FString::Printf(TEXT("a proxy that has a history and no owner loaded %s with %lld bits left"), *DescribeEntries(Load.Entries), Load.BitsLeft));
	});

	Case(TEXT("U-SER-04 RPC proxies carry the owner reference"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		CheckRpcProxyRoundTrip(TEXT("U-SER-04.9"), FNetworkPhysicsRewindDataInputProxy::StaticStruct(), /*bStateSide*/ false, Sender, Receiver);
		CheckRpcProxyRoundTrip(TEXT("U-SER-04.10"), FNetworkPhysicsRewindDataImportantInputProxy::StaticStruct(), /*bStateSide*/ false, Sender, Receiver);
		CheckRpcProxyRoundTrip(TEXT("U-SER-04.11"), FNetworkPhysicsRewindDataImportantStateProxy::StaticStruct(), /*bStateSide*/ true, Sender, Receiver);

		const FLegChannel Channel = GetInputChannel();
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);
		const TStrongObjectPtr<UNetPhysUnitLegPackageMap> SenderMap(NewObject<UNetPhysUnitLegPackageMap>());
		const FLegWire RpcWire = SaveProxy(FNetworkPhysicsRewindDataInputProxy::StaticStruct(), Channel, Sender, Entries, SenderMap.Get());
		const FLegWire PropertyWire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, Entries);
		Check(TEXT("U-SER-04.12"), !RpcWire.bError && RpcWire.NumBits == PropertyWire.NumBits + 1, FString::Printf(TEXT("the RPC proxy wrote %lld bits and the property proxy %lld: the owner reference, one bit in this package map, comes on top"), RpcWire.NumBits, PropertyWire.NumBits));
	});

	Case(TEXT("U-SER-04 A load without an owner fails cleanly"), [this]()
	{
		ExpectEnsure(TEXT("Ensure condition failed: Owner "), TEXT("FNetRewindDataBase::NetSerialize: owner is null"));

		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);

		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, nullptr, Entries);
		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, nullptr, /*bWithHistory*/ false, Wire);
		Check(TEXT("U-SER-04.13"), !Load.bSuccess && Load.bArchiveError && !Load.bHasHistory, FString::Printf(TEXT("a proxy with neither owner nor history: success %d, archive error %d, history %d; expected 0, 1, 0"), Load.bSuccess ? 1 : 0, Load.bArchiveError ? 1 : 0, Load.bHasHistory ? 1 : 0));

		/** The reference resolves to an object that is no network physics component, as a forged or stale reference can. */
		const TStrongObjectPtr<UNetPhysUnitLegPackageMap> SenderMap(NewObject<UNetPhysUnitLegPackageMap>());
		const TStrongObjectPtr<UNetPhysUnitLegPackageMap> ReceiverMap(NewObject<UNetPhysUnitLegPackageMap>());
		ReceiverMap->Object = World.Actor;
		const FLegWire RpcWire = SaveProxy(FNetworkPhysicsRewindDataInputProxy::StaticStruct(), Channel, Sender, Entries, SenderMap.Get());
		const FLegProxyLoad RpcLoad = LoadProxy(FNetworkPhysicsRewindDataInputProxy::StaticStruct(), Channel, nullptr, /*bWithHistory*/ false, RpcWire, ReceiverMap.Get());
		Check(TEXT("U-SER-04.14"), !RpcLoad.bSuccess && RpcLoad.bArchiveError && !RpcLoad.bHasHistory && RpcLoad.Owner == nullptr, FString::Printf(TEXT("an RPC proxy whose owner reference is an actor: success %d, archive error %d, history %d, owner %s; expected 0, 1, 0, None"), RpcLoad.bSuccess ? 1 : 0, RpcLoad.bArchiveError ? 1 : 0, RpcLoad.bHasHistory ? 1 : 0, *GetNameSafe(RpcLoad.Owner)));
	});

	Case(TEXT("U-SER-04 A load for an owner without legacy data fails cleanly"), [this]()
	{
		ExpectEnsure(TEXT("Ensure condition failed: History.IsValid() "), TEXT("FNetRewindDataBase::NetSerialize: failed to create history"));

		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Unregistered = World.MakeComponent(/*bRegisterLegacyData*/ false);
		const FLegChannel Channel = GetInputChannel();
		const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);
		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, Entries);
		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, Unregistered, /*bWithHistory*/ false, Wire);
		Check(TEXT("U-SER-04.15"), !Load.bSuccess && Load.bArchiveError && !Load.bHasHistory && !Load.bDeltaSerializationIssue, FString::Printf(TEXT("a proxy whose owner registered no legacy data: success %d, archive error %d, history %d, delta issue %d; expected 0, 1, 0, 0"), Load.bSuccess ? 1 : 0, Load.bArchiveError ? 1 : 0, Load.bHasHistory ? 1 : 0, Load.bDeltaSerializationIssue ? 1 : 0));
	});

	Case(TEXT("U-SER-05 Stateful delta decodes with source index 0, 1 and 2"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();

		const uint32 Indices[] = { 1, 2, 0 };
		const TCHAR* WireIds[] = { TEXT("U-SER-05.1"), TEXT("U-SER-05.3"), TEXT("U-SER-05.5") };
		const TCHAR* DecodeIds[] = { TEXT("U-SER-05.2"), TEXT("U-SER-05.4"), TEXT("U-SER-05.6") };
		for (int32 Step = 0; Step < UE_ARRAY_COUNT(Indices); ++Step)
		{
			const uint32 Index = Indices[Step];
			const FLegEntry Source = { 310 + Step, 310 + Step, 7.0f + static_cast<float>(Step) };
			const bool bReceived = ReceiveDeltaSource(Sender, Channel, Index, Source) && ReceiveDeltaSource(Receiver, Channel, Index, Source);
			if (!Check(TEXT("Setup.DeltaSource"), bReceived, FString::Printf(TEXT("both components received the delta source of index %u"), Index)))
			{
				return;
			}

			/** One frame after the source with the source's value: against the right source the entry costs two bits. */
			const FLegEntry Entry = { Source.LocalFrame + 1, Source.ServerFrame + 1, Source.Value };
			const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, MakeArrayView(&Entry, 1));
			const int32 IndexOnWire = ReadStatefulIndex(Wire);
			Check(WireIds[Step], !Wire.bError && IndexOnWire == static_cast<int32>(Index) && Wire.NumBits == 7, FString::Printf(TEXT("after the source of index %u the sender's stream names index %d in %lld bits, expected index %u in 7 bits"), Index, IndexOnWire, Wire.NumBits, Index));

			const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire);
			Check(DecodeIds[Step], Load.bSuccess && !Load.bArchiveError && !Load.bDeltaSerializationIssue && Load.BitsLeft == 0 && AreEntriesAsSent(Load.Entries, MakeArrayView(&Entry, 1)), FString::Printf(TEXT("the receiver decoded %s against its source of index %u, sent server frame %d value %g"), *DescribeEntries(Load.Entries), Index, Entry.ServerFrame, Entry.Value));
		}
	});

	Case(TEXT("U-SER-05 A stream that names the default source decodes against default data"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		bool bReceived = true;
		for (uint32 Index = 0; Index < NetworkPhysicsComponentConstants::DeltaSourceBufferSize; ++Index)
		{
			const FLegEntry Source = { 310 + static_cast<int32>(Index), 310 + static_cast<int32>(Index), 7.0f + static_cast<float>(Index) };
			bReceived = bReceived && ReceiveDeltaSource(Receiver, Channel, Index, Source);
		}
		if (!Check(TEXT("Setup.DeltaSource"), bReceived, TEXT("the receiver holds a received delta source in every ring slot")))
		{
			return;
		}

		/** Index 3 is what a sender writes when it used default data; no public path makes a sender do it, so the stream is written by hand. */
		const FLegEntry Entry = { 500, 500, 2.5f };
		const FLegWire Wire = CraftStatefulStream(NetworkPhysicsComponentConstants::DeltaSourceBufferSize, FLegEntry(), Entry);
		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire);
		Check(TEXT("U-SER-05.7"), Load.bSuccess && !Load.bArchiveError && !Load.bDeltaSerializationIssue && Load.BitsLeft == 0 && AreEntriesAsSent(Load.Entries, MakeArrayView(&Entry, 1)), FString::Printf(TEXT("the receiver decoded %s from a stream that names source index 3, sent server frame 500 value 2.5"), *DescribeEntries(Load.Entries)));
	});

	Case(TEXT("U-SER-05.Missing A receiver without the sender's delta source sets the issue flag"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		const FLegEntry Source = { 310, 310, 7.0f };
		if (!Check(TEXT("Setup.DeltaSource"), ReceiveDeltaSource(Sender, Channel, 1, Source), TEXT("the sender received the delta source of index 1")))
		{
			return;
		}

		const FLegEntry Entry = { 311, 311, 7.0f };
		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, MakeArrayView(&Entry, 1));
		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire);
		const int32 DecodedFrame = Load.Entries.Num() > 0 ? Load.Entries[0].ServerFrame : INDEX_NONE;
		const float DecodedValue = Load.Entries.Num() > 0 ? Load.Entries[0].Value : 0.0f;
		LogValue(TEXT("DecodedServerFrame"), DecodedFrame);
		LogValue(TEXT("DecodedValue"), DecodedValue);
		LogValue(TEXT("IssueFlag"), Load.bDeltaSerializationIssue ? 1.0 : 0.0);
		Check(TEXT("U-SER-05.Missing.1"), Load.bDeltaSerializationIssue, FString::Printf(TEXT("the receiver never got the source of index 1 that the sender deltas against: issue flag %d, decoded server frame %d value %g, sent server frame %d value %g"), Load.bDeltaSerializationIssue ? 1 : 0, DecodedFrame, DecodedValue, Entry.ServerFrame, Entry.Value));
	});

	Case(TEXT("U-SER-05.Mismatch A receiver with the stateful delta off decodes a sender that has it on without a flag"), [this]()
	{
		/** Char.: pins today's behaviour, the receiver reads the index bits, attaches no source and reads entry 0 as a full entry. */
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		const FLegEntry Source = { 310, 310, 7.0f };
		if (!Check(TEXT("Setup.DeltaSource"), ReceiveDeltaSource(Sender, Channel, 1, Source) && ReceiveDeltaSource(Receiver, Channel, 1, Source), TEXT("both components received the delta source of index 1")))
		{
			return;
		}

		const FLegEntry Entries[] = { { 311, 311, 7.0f }, { 312, 312, 9.5f }, { 313, 313, 10.5f } };
		const FLegWire Wire = SaveProxy(Channel.DataProxyStruct, Channel, Sender, Entries);

		FScopedNetPhysicsSettings Settings;
		if (!Check(TEXT("Setup.CVar"), Settings.SetInt(StatefulDeltaCVar, 0), TEXT("the stateful delta console variable was set")))
		{
			return;
		}
		const FLegProxyLoad Load = LoadProxy(Channel.DataProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire, nullptr, /*NumPaddingBits*/ 256);
		Settings.RestoreAll();

		const int32 DecodedFrame = Load.Entries.Num() > 0 ? Load.Entries[0].ServerFrame : INDEX_NONE;
		LogValue(TEXT("DecodedServerFrame"), DecodedFrame);
		LogValue(TEXT("DecodedEntries"), Load.Entries.Num());
		Check(TEXT("U-SER-05.Mismatch.1"), !Load.bDeltaSerializationIssue, TEXT("the receiver set no issue flag"));
		Check(TEXT("U-SER-05.Mismatch.2"), Load.bSuccess && !Load.bArchiveError, TEXT("the load reported success and no archive error"));
		Check(TEXT("U-SER-05.Mismatch.3"), Load.Entries.Num() == 3 && DecodedFrame != Entries[0].ServerFrame, FString::Printf(TEXT("the receiver decoded %s, sent %s: entry 0 is another frame than the one sent"), *DescribeEntries(Load.Entries), *DescribeEntries(Entries)));
	});

	Case(TEXT("U-SER-06 The delta source proxy writes its index in 2 bits and the entry against default data"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Sender = World.MakeComponent();
		UNetworkPhysicsComponent* Receiver = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		const FLegEntry Source = { 310, 310, 7.0f };

		const FLegWire Wire = SaveProxy(Channel.SourceProxyStruct, Channel, Sender, MakeArrayView(&Source, 1), nullptr, /*Index*/ 2);
		const int32 ExpectedBits = 2 + 1 + 1 + (1 + 2 + 2 + NumPackedBits(310) + 33);
		Check(TEXT("U-SER-06.1"), !Wire.bError && Wire.NumBits == ExpectedBits, FString::Printf(TEXT("the delta source proxy wrote %lld bits, expected %d: index, entry against default data"), Wire.NumBits, ExpectedBits));
		const FLegProxyLoad Load = LoadProxy(Channel.SourceProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire);
		Check(TEXT("U-SER-06.2"), Load.bSuccess && !Load.bArchiveError && Load.BitsLeft == 0 && Load.Index == 2 && AreEntriesAsSent(Load.Entries, MakeArrayView(&Source, 1)), FString::Printf(TEXT("the load gave index %u and %s, sent index 2 and server frame 310 value 7"), Load.Index, *DescribeEntries(Load.Entries)));

		FScopedNetPhysicsSettings Settings;
		if (!Check(TEXT("Setup.CVar"), Settings.SetInt(DefaultForDeltaSourceCVar, 0), TEXT("the default-for-delta-source console variable was set")))
		{
			return;
		}
		const FLegWire FullWire = SaveProxy(Channel.SourceProxyStruct, Channel, Sender, MakeArrayView(&Source, 1), nullptr, /*Index*/ 2);
		const FLegProxyLoad FullLoad = LoadProxy(Channel.SourceProxyStruct, Channel, Receiver, /*bWithHistory*/ false, FullWire);
		Settings.RestoreAll();
		const int32 ExpectedFullBits = 2 + 1 + 1 + (1 + NumPackedBits(311) + 32);
		Check(TEXT("U-SER-06.3"), !FullWire.bError && FullWire.NumBits == ExpectedFullBits, FString::Printf(TEXT("with the default source switched off the proxy wrote %lld bits, expected %d: index, entry in full"), FullWire.NumBits, ExpectedFullBits));
		Check(TEXT("U-SER-06.4"), FullLoad.bSuccess && !FullLoad.bArchiveError && FullLoad.BitsLeft == 0 && FullLoad.Index == 2 && AreEntriesAsSent(FullLoad.Entries, MakeArrayView(&Source, 1)), FString::Printf(TEXT("the load of the full form gave index %u and %s"), FullLoad.Index, *DescribeEntries(FullLoad.Entries)));
	});

	Case(TEXT("U-SER-06 A received delta source lands in the ring slot of its index and becomes the acknowledged one"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Component = World.MakeComponent();
		const FLegChannel Channel = GetInputChannel();
		const FLegEntry FirstSource = { 310, 310, 7.0f };
		const FLegEntry SecondSource = { 320, 320, 8.0f };
		const FLegEntry FirstEntry = { 311, 311, 7.0f };
		const FLegEntry SecondEntry = { 321, 321, 8.0f };

		if (!Check(TEXT("Setup.DeltaSource"), ReceiveDeltaSource(Component, Channel, 1, FirstSource), TEXT("the component received the delta source of index 1")))
		{
			return;
		}
		const FLegWire FirstWire = SaveProxy(Channel.DataProxyStruct, Channel, Component, MakeArrayView(&FirstEntry, 1));
		Check(TEXT("U-SER-06.5"), ReadStatefulIndex(FirstWire) == 1 && FirstWire.NumBits == 7, FString::Printf(TEXT("after the source of index 1 the stream names index %d in %lld bits, expected index 1 in 7 bits"), ReadStatefulIndex(FirstWire), FirstWire.NumBits));

		if (!Check(TEXT("Setup.DeltaSource"), ReceiveDeltaSource(Component, Channel, 2, SecondSource), TEXT("the component received the delta source of index 2")))
		{
			return;
		}
		const FLegWire SecondWire = SaveProxy(Channel.DataProxyStruct, Channel, Component, MakeArrayView(&SecondEntry, 1));
		Check(TEXT("U-SER-06.6"), ReadStatefulIndex(SecondWire) == 2 && SecondWire.NumBits == 7, FString::Printf(TEXT("after the source of index 2 the stream names index %d in %lld bits, expected index 2 in 7 bits"), ReadStatefulIndex(SecondWire), SecondWire.NumBits));

		/** The hand-written stream is the sender's own format: it is bit-identical with what the component wrote while index 1 was acknowledged. */
		const FLegWire CraftedWire = CraftStatefulStream(1, FirstSource, FirstEntry);
		Check(TEXT("U-SER-06.7"), CraftedWire.NumBits == FirstWire.NumBits && CraftedWire.Bytes == FirstWire.Bytes, FString::Printf(TEXT("the hand-written stream has %lld bits and the component's %lld, expected the same bits"), CraftedWire.NumBits, FirstWire.NumBits));

		const FLegProxyLoad FirstLoad = LoadProxy(Channel.DataProxyStruct, Channel, Component, /*bWithHistory*/ false, CraftedWire);
		Check(TEXT("U-SER-06.8"), FirstLoad.bSuccess && !FirstLoad.bDeltaSerializationIssue && AreEntriesAsSent(FirstLoad.Entries, MakeArrayView(&FirstEntry, 1)), FString::Printf(TEXT("a stream that names index 1 decoded %s while index 2 is the acknowledged one, sent server frame 311 value 7"), *DescribeEntries(FirstLoad.Entries)));

		const FLegEntry DefaultEntry = { 500, 500, 2.5f };
		const FLegProxyLoad DefaultLoad = LoadProxy(Channel.DataProxyStruct, Channel, Component, /*bWithHistory*/ false, CraftStatefulStream(0, FLegEntry(), DefaultEntry));
		Check(TEXT("U-SER-06.9"), DefaultLoad.bSuccess && !DefaultLoad.bDeltaSerializationIssue && AreEntriesAsSent(DefaultLoad.Entries, MakeArrayView(&DefaultEntry, 1)), FString::Printf(TEXT("a stream that names index 0, which received no source, decoded %s against the default data the slot starts with"), *DescribeEntries(DefaultLoad.Entries)));
	});

	Case(TEXT("U-SER-06 The acknowledgment moves only on a matching frame and ignores an index outside the ring"), [this]()
	{
		FLegWorld World;
		UNetworkPhysicsComponent* Component = World.MakeComponent();
		const FLegChannel Channels[] = { GetInputChannel(), GetStateChannel() };
		const TCHAR* WrongFrameIds[] = { TEXT("U-SER-06.10"), TEXT("U-SER-06.13") };
		const TCHAR* MatchingFrameIds[] = { TEXT("U-SER-06.11"), TEXT("U-SER-06.14") };
		const TCHAR* OutOfRangeIds[] = { TEXT("U-SER-06.12"), TEXT("U-SER-06.15") };
		for (int32 Side = 0; Side < UE_ARRAY_COUNT(Channels); ++Side)
		{
			const FLegChannel& Channel = Channels[Side];
			const FLegEntry FirstSource = { 310, 310, 7.0f };
			const FLegEntry SecondSource = { 320, 320, 8.0f };
			const bool bReceived = ReceiveDeltaSource(Component, Channel, 1, FirstSource) && ReceiveDeltaSource(Component, Channel, 2, SecondSource);
			if (!Check(TEXT("Setup.DeltaSource"), bReceived && GetAcknowledgedIndexOnWire(Component, Channel) == 2, TEXT("the component holds the sources of index 1 and 2 and names index 2")))
			{
				return;
			}

			bool bCalled = AcknowledgeDeltaSource(Component, Channel, 1, 999);
			Check(WrongFrameIds[Side], bCalled && GetAcknowledgedIndexOnWire(Component, Channel) == 2, FString::Printf(TEXT("after an acknowledgment of index 1 with frame 999, which slot 1 does not hold, the stream names index %d, expected 2"), GetAcknowledgedIndexOnWire(Component, Channel)));

			bCalled = AcknowledgeDeltaSource(Component, Channel, 1, FirstSource.ServerFrame);
			Check(MatchingFrameIds[Side], bCalled && GetAcknowledgedIndexOnWire(Component, Channel) == 1, FString::Printf(TEXT("after an acknowledgment of index 1 with the frame 310 that slot 1 holds, the stream names index %d, expected 1"), GetAcknowledgedIndexOnWire(Component, Channel)));

			bCalled = AcknowledgeDeltaSource(Component, Channel, NetworkPhysicsComponentConstants::DeltaSourceBufferSize, SecondSource.ServerFrame) && AcknowledgeDeltaSource(Component, Channel, 1000, 0);
			Check(OutOfRangeIds[Side], bCalled && GetAcknowledgedIndexOnWire(Component, Channel) == 1, FString::Printf(TEXT("after acknowledgments of index 3 and 1000 the stream names index %d, expected 1"), GetAcknowledgedIndexOnWire(Component, Channel)));
		}
	});

	Case(TEXT("U-SER-06 The ring index of a frame is its remainder by the ring size"), [this]()
	{
		const int32 Frames[] = { 0, 1, 2, 3, 4, 5, 311, -1, -2, -4 };
		const int32 ExpectedIndices[] = { 0, 1, 2, 0, 1, 2, 2, 1, 2, 1 };
		int32 NumWrong = 0;
		FString Measured;
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Frames); ++Index)
		{
			const int32 RingIndex = UNetworkPhysicsComponent::GetDeltaSourceIndexForFrame(Frames[Index]);
			NumWrong += RingIndex != ExpectedIndices[Index] ? 1 : 0;
			Measured += FString::Printf(TEXT(" %d->%d"), Frames[Index], RingIndex);
		}
		Check(TEXT("U-SER-06.16"), NumWrong == 0, FString::Printf(TEXT("%d of the frames map to another ring index than the absolute remainder by 3:%s"), NumWrong, *Measured));
	});

	Case(TEXT("U-SER-04 The proxies carry the same entries through the Iris replication of a pawn.ByBehaviour"), [this]()
	{
		FNetPhysBodyId Pawn;
		if (!SetUpPawnFixture(/*DeltaSourceSyncSeconds*/ 0.0f, Pawn))
		{
			return;
		}
		const UNetworkPhysicsComponent* Server = FindPawnComponent(Fixture.GetServerWorld());
		const UNetworkPhysicsComponent* Owner = FindPawnComponent(Fixture.GetClientWorld(0));
		const UNetworkPhysicsComponent* Observer = FindPawnComponent(Fixture.GetClientWorld(1));
		if (!Check(TEXT("Setup.Components"), Server != nullptr && Owner != nullptr && Observer != nullptr, TEXT("the pawn's network physics component was found in the three worlds")))
		{
			return;
		}

		/** The move changes twice, so the inputs and the charge the states carry take several values. */
		const float Moves[] = { 1.0f, -0.5f, 0.25f };
		TArray<FLegSample> ServerStates;
		TArray<FLegSample> ServerRemoteInputs;
		TArray<FLegSample> OwnerSentInputs;
		TArray<FLegSample> OwnerStates;
		TArray<FLegSample> ObserverStates;
		TArray<FLegSample> ObserverRemoteInputs;
		for (int32 MoveIndex = 0; MoveIndex < UE_ARRAY_COUNT(Moves); ++MoveIndex)
		{
			Fixture.GetHost().SetPawnMoveInput(Pawn, FVector2D(Moves[MoveIndex], 0.0));
			for (int32 Frame = 0; Frame < 30; ++Frame)
			{
				Fixture.TickFrames(1);
				AppendPawnEntries<FNetPhysTestPawnState>(FindProxyMember(Server, TEXT("ReplicatedStates")), ServerStates);
				AppendPawnEntries<FNetPhysTestPawnInput>(FindProxyMember(Server, TEXT("ReplicatedRemoteInputs")), ServerRemoteInputs);
				AppendPawnEntries<FNetPhysTestPawnInput>(FindProxyMember(Owner, TEXT("ReplicateClientInputs")), OwnerSentInputs);
				AppendPawnEntries<FNetPhysTestPawnState>(FindProxyMember(Owner, TEXT("ReplicatedStates")), OwnerStates);
				AppendPawnEntries<FNetPhysTestPawnState>(FindProxyMember(Observer, TEXT("ReplicatedStates")), ObserverStates);
				AppendPawnEntries<FNetPhysTestPawnInput>(FindProxyMember(Observer, TEXT("ReplicatedRemoteInputs")), ObserverRemoteInputs);
			}
		}

		const int32 MinFrames = 30;
		const FLegComparison OwnerStateTrip = CompareSamples(OwnerStates, ServerStates);
		const FLegComparison ObserverStateTrip = CompareSamples(ObserverStates, ServerStates);
		LogValue(TEXT("OwnerStateFrames"), OwnerStateTrip.NumFramesCompared);
		LogValue(TEXT("ObserverStateFrames"), ObserverStateTrip.NumFramesCompared);
		Check(TEXT("U-SER-04.16"), OwnerStateTrip.NumDifferent == 0 && ObserverStateTrip.NumDifferent == 0 && OwnerStateTrip.NumFramesCompared >= MinFrames && ObserverStateTrip.NumFramesCompared >= MinFrames && OwnerStateTrip.NumDistinctValues >= 2, FString::Printf(TEXT("state property proxy: the owner holds %d differing entries over %d frames with %d values, the observer %d over %d; expected none over at least %d frames with several values"), OwnerStateTrip.NumDifferent, OwnerStateTrip.NumFramesCompared, OwnerStateTrip.NumDistinctValues, ObserverStateTrip.NumDifferent, ObserverStateTrip.NumFramesCompared, MinFrames));

		const FLegComparison RemoteInputTrip = CompareSamples(ObserverRemoteInputs, ServerRemoteInputs);
		LogValue(TEXT("RemoteInputFrames"), RemoteInputTrip.NumFramesCompared);
		Check(TEXT("U-SER-04.17"), RemoteInputTrip.NumDifferent == 0 && RemoteInputTrip.NumFramesCompared >= MinFrames && RemoteInputTrip.NumDistinctValues >= 2, FString::Printf(TEXT("remote input property proxy: the observer holds %d differing entries over %d frames with %d values; expected none over at least %d frames with several values"), RemoteInputTrip.NumDifferent, RemoteInputTrip.NumFramesCompared, RemoteInputTrip.NumDistinctValues, MinFrames));

		const FLegComparison InputRpcTrip = CompareSamples(ServerRemoteInputs, OwnerSentInputs);
		LogValue(TEXT("InputRpcFrames"), InputRpcTrip.NumFramesCompared);
		Check(TEXT("U-SER-04.18"), InputRpcTrip.NumDifferent == 0 && InputRpcTrip.NumFramesCompared >= MinFrames && InputRpcTrip.NumDistinctValues >= 2, FString::Printf(TEXT("input RPC proxy: the server holds %d entries that differ from what the owner sent over %d frames with %d values; expected none over at least %d frames with several values"), InputRpcTrip.NumDifferent, InputRpcTrip.NumFramesCompared, InputRpcTrip.NumDistinctValues, MinFrames));
	});

	Case(TEXT("U-SER-06 The server syncs a delta source once per interval and steps the ring index.ByBehaviour"), [this]()
	{
		const float SyncSeconds = 0.5f;
		FNetPhysBodyId Pawn;
		if (!SetUpPawnFixture(SyncSeconds, Pawn))
		{
			return;
		}
		UWorld* ServerWorld = Fixture.GetServerWorld();
		const UNetworkPhysicsComponent* Server = FindPawnComponent(ServerWorld);
		const uint32* SourceIndices[] = { FindSourceIndexMember(Server, TEXT("ReplicatedDeltaSourceInput")), FindSourceIndexMember(Server, TEXT("ReplicatedDeltaSourceState")) };
		if (!Check(TEXT("Setup.Components"), SourceIndices[0] != nullptr && SourceIndices[1] != nullptr, TEXT("the delta source proxies of the server's component were found through reflection")))
		{
			return;
		}
		CA_ASSUME(SourceIndices[0] != nullptr && SourceIndices[1] != nullptr);

		Fixture.GetHost().SetPawnMoveInput(Pawn, FVector2D(1.0, 0.0));
		FLegSyncLog SyncLogs[2];
		const int32 NumFrames = 150;
		for (int32 Frame = 0; Frame < NumFrames; ++Frame)
		{
			Fixture.TickFrames(1);
			const double RealTimeSeconds = ServerWorld->GetRealTimeSeconds();
			SyncLogs[0].Sample(*SourceIndices[0], RealTimeSeconds);
			SyncLogs[1].Sample(*SourceIndices[1], RealTimeSeconds);
		}

		const double FrameSeconds = Fixture.GetFrameSeconds(FNetPhysFixture::ServerWorldIndex);
		const TCHAR* SideNames[] = { TEXT("input"), TEXT("state") };
		const TCHAR* ShortestIds[] = { TEXT("U-SER-06.17"), TEXT("U-SER-06.20") };
		const TCHAR* LongestIds[] = { TEXT("U-SER-06.18"), TEXT("U-SER-06.21") };
		const TCHAR* SequenceIds[] = { TEXT("U-SER-06.19"), TEXT("U-SER-06.22") };
		for (int32 Side = 0; Side < UE_ARRAY_COUNT(SyncLogs); ++Side)
		{
			const FLegSyncLog& SyncLog = SyncLogs[Side];
			LogValue(Side == 0 ? TEXT("InputSyncs") : TEXT("StateSyncs"), SyncLog.NumSyncs);
			LogValue(Side == 0 ? TEXT("InputShortestInterval") : TEXT("StateShortestInterval"), SyncLog.ShortestInterval);
			LogValue(Side == 0 ? TEXT("InputLongestInterval") : TEXT("StateLongestInterval"), SyncLog.LongestInterval);
			Check(ShortestIds[Side], SyncLog.NumSyncs >= 3 && SyncLog.ShortestInterval > SyncSeconds - 1.0e-3, FString::Printf(TEXT("%s: %d syncs in %d frames, the shortest %.4f s apart; expected at least 3 and none closer than the interval %.2f s"), SideNames[Side], SyncLog.NumSyncs, NumFrames, SyncLog.ShortestInterval, SyncSeconds));
			Check(LongestIds[Side], SyncLog.LongestInterval <= SyncSeconds + 2.0 * FrameSeconds, FString::Printf(TEXT("%s: the longest gap between two syncs is %.4f s; expected a sync within two frames of %.4f s after the interval %.2f s while data flows every frame"), SideNames[Side], SyncLog.LongestInterval, FrameSeconds, SyncSeconds));
			Check(SequenceIds[Side], SyncLog.NumOutOfSequence == 0, FString::Printf(TEXT("%s: %d of %d syncs did not step the ring index to the next of 0, 1, 2"), SideNames[Side], SyncLog.NumOutOfSequence, SyncLog.NumSyncs));
		}
	});
}

void FNetPhysUnitSerializeLegacySpec::CheckHistoryRoundTrip(const TCHAR* BitsId, const TCHAR* EntriesId, const int32 NumEntries)
{
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy;

	const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, NumEntries);
	TUniquePtr<Chaos::FBaseRewindHistory> Source = MakeHistory<FNetPhysUnitLegInput>(NumEntries, Entries);
	const FLegWire Wire = SaveHistory(*Source);

	/** One bit for a single entry, else that bit and a 4-bit count; entry 0 in full; a later entry is one frame bit and the value against the entry before. */
	const int32 ExpectedBits = (NumEntries == 1 ? 1 : 5) + (NumPackedBits(101) + 32) + (NumEntries - 1) * (1 + 33);
	Check(BitsId, !Wire.bError && Wire.NumBits == ExpectedBits, FString::Printf(TEXT("a history of %d entries wrote %lld bits, expected %d"), NumEntries, Wire.NumBits, ExpectedBits));

	const FLegHistoryLoad Load = LoadHistory<FNetPhysUnitLegInput>(Wire);
	Check(EntriesId, !Load.bError && Load.BitsLeft == 0 && AreEntriesAsSent(Load.Entries, Entries), FString::Printf(TEXT("the load of %d entries gave %s with %lld bits left"), NumEntries, *DescribeEntries(Load.Entries), Load.BitsLeft));
}

void FNetPhysUnitSerializeLegacySpec::CheckPropertyProxyRoundTrip(const TCHAR* Id, UScriptStruct* ProxyStruct, const bool bStateSide, UNetworkPhysicsComponent* Sender, UNetworkPhysicsComponent* Receiver)
{
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy;

	const FLegChannel Channel = bStateSide ? GetStateChannel() : GetInputChannel();
	const bool bIsDeltaSource = ProxyStruct == Channel.SourceProxyStruct;
	const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, bIsDeltaSource ? 1 : 3);
	const uint32 Index = bIsDeltaSource ? 2 : 0;
	const FLegWire Wire = SaveProxy(ProxyStruct, Channel, Sender, Entries, nullptr, Index);
	const FLegProxyLoad Load = LoadProxy(ProxyStruct, Channel, Receiver, /*bWithHistory*/ false, Wire);
	const bool bEqual = !Wire.bError && Load.bSuccess && !Load.bArchiveError && !Load.bDeltaSerializationIssue && Load.BitsLeft == 0 && Load.Owner == Receiver && Load.Index == Index && AreEntriesAsSent(Load.Entries, Entries);
	Check(Id, bEqual, FString::Printf(TEXT("%s: save error %d, load success %d, archive error %d, %lld bits left, index %u, %s; sent index %u, %s"), *ProxyStruct->GetName(), Wire.bError ? 1 : 0, Load.bSuccess ? 1 : 0, Load.bArchiveError ? 1 : 0, Load.BitsLeft, Load.Index, *DescribeEntries(Load.Entries), Index, *DescribeEntries(Entries)));
}

void FNetPhysUnitSerializeLegacySpec::CheckRpcProxyRoundTrip(const TCHAR* Id, UScriptStruct* ProxyStruct, const bool bStateSide, UNetworkPhysicsComponent* Sender, UNetworkPhysicsComponent* Receiver)
{
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy;

	const FLegChannel Channel = bStateSide ? GetStateChannel() : GetInputChannel();
	const TArray<FLegEntry> Entries = MakeConsecutiveEntries(100, 3);
	const TStrongObjectPtr<UNetPhysUnitLegPackageMap> SenderMap(NewObject<UNetPhysUnitLegPackageMap>());
	const TStrongObjectPtr<UNetPhysUnitLegPackageMap> ReceiverMap(NewObject<UNetPhysUnitLegPackageMap>());
	ReceiverMap->Object = Receiver;
	const FLegWire Wire = SaveProxy(ProxyStruct, Channel, Sender, Entries, SenderMap.Get());
	const FLegProxyLoad Load = LoadProxy(ProxyStruct, Channel, nullptr, /*bWithHistory*/ false, Wire, ReceiverMap.Get());
	const bool bEqual = !Wire.bError && Load.bSuccess && !Load.bArchiveError && !Load.bDeltaSerializationIssue && Load.BitsLeft == 0 && Load.Owner == Receiver && AreEntriesAsSent(Load.Entries, Entries);
	Check(Id, bEqual, FString::Printf(TEXT("%s: save error %d, load success %d, archive error %d, %lld bits left, owner %s, %s; sent %s for the receiver's component"), *ProxyStruct->GetName(), Wire.bError ? 1 : 0, Load.bSuccess ? 1 : 0, Load.bArchiveError ? 1 : 0, Load.BitsLeft, Load.Owner == Receiver ? TEXT("the receiver's component") : TEXT("another object or none"), *DescribeEntries(Load.Entries), *DescribeEntries(Entries)));
}

bool FNetPhysUnitSerializeLegacySpec::SetUpPawnFixture(const float DeltaSourceSyncSeconds, UE::NetPhysics::Tests::FNetPhysBodyId& OutPawn)
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeLegacy;

	FNetPhysCaseContext Context;
	Context.Host = GetActorHostName();
	FNetPhysFixtureOptions Options = MakeFixtureOptions(Context);
	if (DeltaSourceSyncSeconds > 0.0f)
	{
		Options.CVars.Add({ FString(DeltaSourceSyncTimeCVar), FString::SanitizeFloat(DeltaSourceSyncSeconds) });
	}
	if (!Fixture.SetUp(*this, Options))
	{
		return false;
	}
	IHost& Host = Fixture.GetHost();
	Host.SpawnFloor(0.0f);
	OutPawn = Host.SpawnPawn(FVector(0.0, 0.0, Host.GetBodyHalfHeight() + 1.0), /*OwnerClient*/ 0);
	if (!Fixture.TickUntilSynced() || !Fixture.TickUntilBodiesReplicated())
	{
		return false;
	}
	const FNetPhysBodyId Pawn = OutPawn;
	const bool bControlled = Fixture.TickUntil([this, Pawn]() { return Fixture.GetHost().IsPawnControlledByOwner(Pawn); }, 120);
	return Check(TEXT("Setup.Pawn"), bControlled, TEXT("the owner controls the pawn locally within 120 engine frames"));
}

void FNetPhysUnitSerializeLegacySpec::ExpectEnsure(const TCHAR* ConditionLine, const TCHAR* MessageLine)
{
	AddExpectedMessagePlain(TEXT("Script Stack (0 frames)"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("=== Handled ensure: ==="), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	/** At least once: the line is logged again with the whole report when a crash report is made for the ensure. */
	AddExpectedMessagePlain(ConditionLine, ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(MessageLine, ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT("[Callstack]"), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 0);
	AddExpectedMessagePlain(TEXT("Stack: "), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Contains, 1);
	AddExpectedMessagePlain(TEXT(""), ELogVerbosity::Error, EAutomationExpectedMessageFlags::Exact, 2);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
