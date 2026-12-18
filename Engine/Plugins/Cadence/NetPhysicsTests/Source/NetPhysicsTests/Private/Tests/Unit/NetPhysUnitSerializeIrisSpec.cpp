// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Iris/ReplicationState/ReplicationStateDescriptor.h"
#include "Iris/ReplicationState/ReplicationStateDescriptorBuilder.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetErrorContext.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Iris/Serialization/PackedIntNetSerializers.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/AutomationTest.h"
#include "Misc/Crc.h"
#include "NetPhysTestSpec.h"
#include "NetPhysUnitIriHarness.h"
#include "NetPhysUnitIriTypes.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "Physics/NetworkPhysicsComponentNetSerializers.h"
#include "StructUtils/InstancedStruct.h"
#include "Templates/RefCounting.h"
#include "UObject/Class.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"
#include "UObject/UnrealType.h"

#include <initializer_list>

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

namespace UE::NetPhysics::Tests::Private::UnitSerializeIris
{
	using namespace UE::NetPhysics::Tests::Private::UnitIri;

	/** An ensure reports once per process, so a later run in the same editor relies on what the first run saw. */
	static bool bDataCountEnsureSeen = false;
	static bool bActionCountEnsureSeen = false;
	static bool bActionTypeEnsureSeen = false;
	static bool bHashCollisionEnsureSeen = false;

	static const UE::Net::FNetSerializer& PayloadSerializer()
	{
		return UE_NET_GET_SERIALIZER(UE::Net::FNetworkPhysicsPayloadNetSerializer);
	}

	static const UE::Net::FNetSerializer& ActionPayloadSerializer()
	{
		return UE_NET_GET_SERIALIZER(UE::Net::FNetworkPhysicsActionPayloadNetSerializer);
	}

	static const UE::Net::FNetSerializer& DataCollectionSerializer()
	{
		return UE_NET_GET_SERIALIZER(UE::Net::FNetworkPhysicsDataCollectionNetSerializer);
	}

	static const UE::Net::FNetSerializer& ActionCollectionSerializer()
	{
		return UE_NET_GET_SERIALIZER(UE::Net::FNetworkPhysicsActionCollectionNetSerializer);
	}

	/** The hash a collection writes for a struct type. */
	static uint32 TypeHashOf(const UScriptStruct* Struct)
	{
		return FCrc::StrCrc32(*Struct->GetPathName());
	}

	static void AddPayloadA(FNetworkPhysicsDataCollection& Collection, int32 ServerFrame, int32 Counter, float Axis)
	{
		FNetPhysUnitIriPayloadA& Data = Collection.DataArray.AddDefaulted_GetRef().InitializeAs<FNetPhysUnitIriPayloadA>();
		Data.ServerFrame = ServerFrame;
		Data.Counter = Counter;
		Data.Axis = Axis;
	}

	static void AddPayloadB(FNetworkPhysicsDataCollection& Collection, int32 ServerFrame, int32 Counter, float Axis)
	{
		FNetPhysUnitIriPayloadB& Data = Collection.DataArray.AddDefaulted_GetRef().InitializeAs<FNetPhysUnitIriPayloadB>();
		Data.ServerFrame = ServerFrame;
		Data.Counter = Counter;
		Data.Axis = Axis;
	}

	/** Num elements of type A on consecutive frames from FirstFrame, with fields that differ per element. */
	static FNetworkPhysicsDataCollection MakeDataA(int32 FirstFrame, int32 Num)
	{
		FNetworkPhysicsDataCollection Collection;
		for (int32 Index = 0; Index < Num; ++Index)
		{
			AddPayloadA(Collection, FirstFrame + Index, 100 + Index, 0.25f * static_cast<float>(Index));
		}
		return Collection;
	}

	static void AddActionA(FNetworkPhysicsActionCollection& Collection, int32 ServerFrame, uint32 SourceId, uint16 ActionId, int32 Amount)
	{
		FNetPhysUnitIriActionA& Action = Collection.DataArray.AddDefaulted_GetRef().InitializeAs<FNetPhysUnitIriActionA>();
		Action.ServerFrame = ServerFrame;
		Action.SourceId = SourceId;
		Action.ActionId = ActionId;
		Action.Amount = Amount;
	}

	static void AddActionB(FNetworkPhysicsActionCollection& Collection, int32 ServerFrame, uint32 SourceId, uint16 ActionId, float Strength)
	{
		FNetPhysUnitIriActionB& Action = Collection.DataArray.AddDefaulted_GetRef().InitializeAs<FNetPhysUnitIriActionB>();
		Action.ServerFrame = ServerFrame;
		Action.SourceId = SourceId;
		Action.ActionId = ActionId;
		Action.Strength = Strength;
	}

	/** Num actions of type A on consecutive frames from FirstFrame. */
	static FNetworkPhysicsActionCollection MakeActionsA(int32 FirstFrame, int32 Num)
	{
		FNetworkPhysicsActionCollection Collection;
		for (int32 Index = 0; Index < Num; ++Index)
		{
			AddActionA(Collection, FirstFrame + Index, 0x1000u + static_cast<uint32>(Index), static_cast<uint16>(1 + Index), 10 * Index);
		}
		return Collection;
	}

	/** Empty when the first NumToCompare elements agree in type, frame and reflected fields and Actual holds exactly NumToCompare; else the first difference. */
	static FString DescribeDifference(const FNetworkPhysicsDataCollection& Expected, const FNetworkPhysicsDataCollection& Actual, int32 NumToCompare)
	{
		if (Actual.DataArray.Num() != NumToCompare)
		{
			return FString::Printf(TEXT("%d elements, expected %d"), Actual.DataArray.Num(), NumToCompare);
		}
		for (int32 Index = 0; Index < NumToCompare; ++Index)
		{
			const TInstancedStruct<FNetworkPhysicsPayload>& Want = Expected.DataArray[Index];
			const TInstancedStruct<FNetworkPhysicsPayload>& Got = Actual.DataArray[Index];
			if (Want.IsValid() != Got.IsValid())
			{
				return FString::Printf(TEXT("element %d valid=%d, expected %d"), Index, Got.IsValid() ? 1 : 0, Want.IsValid() ? 1 : 0);
			}
			if (!Want.IsValid())
			{
				continue;
			}
			if (Want.GetScriptStruct() != Got.GetScriptStruct())
			{
				return FString::Printf(TEXT("element %d is a %s, expected %s"), Index, *GetNameSafe(Got.GetScriptStruct()), *GetNameSafe(Want.GetScriptStruct()));
			}
			if (Want.Get().ServerFrame != Got.Get().ServerFrame)
			{
				return FString::Printf(TEXT("element %d has ServerFrame %d, expected %d"), Index, Got.Get().ServerFrame, Want.Get().ServerFrame);
			}
			const FNetPhysUnitIriPayloadA* WantA = Want.GetPtr<FNetPhysUnitIriPayloadA>();
			const FNetPhysUnitIriPayloadA* GotA = Got.GetPtr<FNetPhysUnitIriPayloadA>();
			if (WantA != nullptr && GotA != nullptr && (WantA->Counter != GotA->Counter || WantA->Axis != GotA->Axis))
			{
				return FString::Printf(TEXT("element %d has Counter %d Axis %f, expected Counter %d Axis %f"), Index, GotA->Counter, GotA->Axis, WantA->Counter, WantA->Axis);
			}
			const FNetPhysUnitIriPayloadB* WantB = Want.GetPtr<FNetPhysUnitIriPayloadB>();
			const FNetPhysUnitIriPayloadB* GotB = Got.GetPtr<FNetPhysUnitIriPayloadB>();
			if (WantB != nullptr && GotB != nullptr && (WantB->Counter != GotB->Counter || WantB->Axis != GotB->Axis))
			{
				return FString::Printf(TEXT("element %d has Counter %d Axis %f, expected Counter %d Axis %f"), Index, GotB->Counter, GotB->Axis, WantB->Counter, WantB->Axis);
			}
		}
		return FString();
	}

	static FString DescribeDifference(const FNetworkPhysicsDataCollection& Expected, const FNetworkPhysicsDataCollection& Actual)
	{
		return DescribeDifference(Expected, Actual, Expected.DataArray.Num());
	}

	/** Empty when the first NumToCompare actions agree in type, frame, ids and reflected fields and Actual holds exactly NumToCompare; else the first difference. */
	static FString DescribeDifference(const FNetworkPhysicsActionCollection& Expected, const FNetworkPhysicsActionCollection& Actual, int32 NumToCompare)
	{
		if (Actual.DataArray.Num() != NumToCompare)
		{
			return FString::Printf(TEXT("%d elements, expected %d"), Actual.DataArray.Num(), NumToCompare);
		}
		for (int32 Index = 0; Index < NumToCompare; ++Index)
		{
			const TInstancedStruct<FNetworkPhysicsActionPayload>& Want = Expected.DataArray[Index];
			const TInstancedStruct<FNetworkPhysicsActionPayload>& Got = Actual.DataArray[Index];
			if (Want.IsValid() != Got.IsValid())
			{
				return FString::Printf(TEXT("element %d valid=%d, expected %d"), Index, Got.IsValid() ? 1 : 0, Want.IsValid() ? 1 : 0);
			}
			if (!Want.IsValid())
			{
				continue;
			}
			if (Want.GetScriptStruct() != Got.GetScriptStruct())
			{
				return FString::Printf(TEXT("element %d is a %s, expected %s"), Index, *GetNameSafe(Got.GetScriptStruct()), *GetNameSafe(Want.GetScriptStruct()));
			}
			const FNetworkPhysicsActionPayload& WantBase = Want.Get();
			const FNetworkPhysicsActionPayload& GotBase = Got.Get();
			if (WantBase.ServerFrame != GotBase.ServerFrame || WantBase.SourceId != GotBase.SourceId || WantBase.ActionId != GotBase.ActionId)
			{
				return FString::Printf(TEXT("element %d has ServerFrame %d SourceId %u ActionId %u, expected %d %u %u"), Index, GotBase.ServerFrame, GotBase.SourceId, static_cast<uint32>(GotBase.ActionId), WantBase.ServerFrame, WantBase.SourceId, static_cast<uint32>(WantBase.ActionId));
			}
			const FNetPhysUnitIriActionA* WantA = Want.GetPtr<FNetPhysUnitIriActionA>();
			const FNetPhysUnitIriActionA* GotA = Got.GetPtr<FNetPhysUnitIriActionA>();
			if (WantA != nullptr && GotA != nullptr && WantA->Amount != GotA->Amount)
			{
				return FString::Printf(TEXT("element %d has Amount %d, expected %d"), Index, GotA->Amount, WantA->Amount);
			}
			const FNetPhysUnitIriActionB* WantB = Want.GetPtr<FNetPhysUnitIriActionB>();
			const FNetPhysUnitIriActionB* GotB = Got.GetPtr<FNetPhysUnitIriActionB>();
			if (WantB != nullptr && GotB != nullptr && WantB->Strength != GotB->Strength)
			{
				return FString::Printf(TEXT("element %d has Strength %f, expected %f"), Index, GotB->Strength, WantB->Strength);
			}
		}
		return FString();
	}

	static FString DescribeDifference(const FNetworkPhysicsActionCollection& Expected, const FNetworkPhysicsActionCollection& Actual)
	{
		return DescribeDifference(Expected, Actual, Expected.DataArray.Num());
	}

	/** Writes Value in the packed form the collections use for a count, into a write the caller began. */
	static void WritePackedUint32(FIrisWire& Wire, uint32 Value)
	{
		const UE::Net::FNetSerializer& Packed = UE_NET_GET_SERIALIZER(UE::Net::FPackedUint32NetSerializer);
		UE::Net::FNetSerializeArgs Args;
		Args.NetSerializerConfig = Packed.DefaultConfig;
		Args.Source = UE::Net::NetSerializerValuePointer(&Value);
		Packed.Serialize(Wire.GetContext(), Args);
	}

	/** Leaves the wire holding the head of a full-form collection: the count, then the has-type bit and the type hash. */
	static void WriteFullHead(FIrisWire& Wire, uint32 Count, uint32 TypeHash)
	{
		UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
		WritePackedUint32(Wire, Count);
		Writer.WriteBool(true);
		Writer.WriteBits(TypeHash, 32u);
		Wire.EndWrite();
	}

	/** Leaves the wire holding only a count in the full form. */
	static void WriteFullCount(FIrisWire& Wire, uint32 Count)
	{
		Wire.BeginWrite();
		WritePackedUint32(Wire, Count);
		Wire.EndWrite();
	}

	/** Leaves the wire holding only a changed count in the delta form. */
	static void WriteDeltaCount(FIrisWire& Wire, uint32 Count)
	{
		UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
		Writer.WriteBool(false);
		WritePackedUint32(Wire, Count);
		Wire.EndWrite();
	}

	/** Puts NewHash in place of the type hash of the full-form collection the wire holds, which has Count elements. */
	static void ReplaceFullTypeHash(FIrisWire& Wire, uint32 Count, uint32 NewHash)
	{
		const uint32 NumBits = Wire.GetNumBitsWritten();
		TArray<uint32> Bits;
		{
			UE::Net::FNetBitStreamReader& Reader = Wire.BeginRead();
			for (uint32 BitIndex = 0; BitIndex < NumBits; ++BitIndex)
			{
				Bits.Add(Reader.ReadBits(1u));
			}
		}
		const uint32 HashOffset = PackedUint32Bits(Count) + 1u;
		UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
		for (uint32 BitIndex = 0; BitIndex < NumBits; ++BitIndex)
		{
			if (BitIndex == HashOffset)
			{
				Writer.WriteBits(NewHash, 32u);
			}
			if (BitIndex < HashOffset || BitIndex >= HashOffset + 32u)
			{
				Writer.WriteBits(Bits[static_cast<int32>(BitIndex)], 1u);
			}
		}
		Wire.EndWrite();
	}

	/** Reads what the wire holds as a full-form collection with a new context and returns the net error, NAME_None when there is none. */
	static FName ReadFullForError(const UE::Net::FNetSerializer& Serializer, FIrisWire& Wire)
	{
		Wire.NewContext();
		FIrisQuantized Received(Serializer, Wire);
		Received.Deserialize();
		const FName Error = Wire.GetContext().HasError() ? Wire.GetError() : FName();
		Wire.NewContext();
		return Error;
	}

	/** Reads what the wire holds as a delta-form collection against an empty baseline with a new context and returns the net error. */
	static FName ReadDeltaForError(const UE::Net::FNetSerializer& Serializer, FIrisWire& Wire)
	{
		Wire.NewContext();
		FIrisQuantized Baseline(Serializer, Wire);
		FIrisQuantized Received(Serializer, Wire);
		Received.DeserializeDelta(Baseline);
		const FName Error = Wire.GetContext().HasError() ? Wire.GetError() : FName();
		Wire.NewContext();
		return Error;
	}

	/** The struct name candidate number Index: twelve letters that spread 48 bits of a scrambled index, since numbered names differ in too few bits to share a hash. */
	static FString MakeCandidateStructName(int32 Index)
	{
		uint64 Bits = (static_cast<uint64>(Index) + 1u) * 0x9E3779B97F4A7C15ull;
		FString Name(TEXT("NetPhysUnitIriCollide"));
		for (int32 Letter = 0; Letter < 12; ++Letter)
		{
			Name.AppendChar(static_cast<TCHAR>(TEXT('A') + ((Bits >> 60) & 0xFu)));
			Bits <<= 4;
		}
		return Name;
	}

	/** Two different struct names whose paths in the transient package have one type hash, found by trying the candidates in order. */
	static bool FindCollidingStructNames(FString& OutFirst, FString& OutSecond)
	{
		const int32 MaxTries = 2000000;
		const FString PathPrefix = GetTransientPackage()->GetPathName() + TEXT(".");
		TMap<uint32, int32> IndexByHash;
		IndexByHash.Reserve(1 << 17);
		for (int32 Index = 0; Index < MaxTries; ++Index)
		{
			const FString Name = MakeCandidateStructName(Index);
			const uint32 Hash = FCrc::StrCrc32(*(PathPrefix + Name));
			if (const int32* EarlierIndex = IndexByHash.Find(Hash))
			{
				const FString EarlierName = MakeCandidateStructName(*EarlierIndex);
				if (EarlierName != Name)
				{
					OutFirst = EarlierName;
					OutSecond = Name;
					return true;
				}
			}
			IndexByHash.Add(Hash, Index);
		}
		return false;
	}

	/** A payload struct made at run time under Name; it stays for the process, because the serializer keeps the pointer of a type it has sent. */
	static UScriptStruct* FindOrCreatePayloadStruct(const FString& Name)
	{
		UScriptStruct* Struct = FindObject<UScriptStruct>(GetTransientPackage(), *Name);
		if (Struct == nullptr)
		{
			Struct = NewObject<UScriptStruct>(GetTransientPackage(), FName(*Name), RF_Transient);
			Struct->SetSuperStruct(FNetworkPhysicsPayload::StaticStruct());
			Struct->Bind();
			Struct->StaticLink(true);
			Struct->AddToRoot();
		}
		return Struct;
	}

	/** One element of the run-time payload type Struct on ServerFrame. */
	static void AddPayloadOfStruct(FNetworkPhysicsDataCollection& Collection, const UScriptStruct* Struct, int32 ServerFrame)
	{
		TInstancedStruct<FNetworkPhysicsPayload>& Element = Collection.DataArray.AddDefaulted_GetRef();
		Element.InitializeAsScriptStruct(Struct);
		Element.GetMutablePtr<FNetworkPhysicsPayload>()->ServerFrame = ServerFrame;
	}

	/** The index of the member of Struct's replication descriptor that Serializer handles, INDEX_NONE when none does. */
	static int32 FindMemberUsingSerializer(const UScriptStruct* Struct, const UE::Net::FNetSerializer& Serializer)
	{
		const TRefCountPtr<const UE::Net::FReplicationStateDescriptor> Descriptor = UE::Net::FReplicationStateDescriptorBuilder::CreateDescriptorForStruct(Struct);
		if (!Descriptor.IsValid())
		{
			return INDEX_NONE;
		}
		for (int32 MemberIndex = 0; MemberIndex < static_cast<int32>(Descriptor->MemberCount); ++MemberIndex)
		{
			if (Descriptor->MemberSerializerDescriptors[MemberIndex].Serializer == &Serializer)
			{
				return MemberIndex;
			}
		}
		return INDEX_NONE;
	}
}

/** Unit.Serialize.Iris: the payload and collection NetSerializers, driven by hand through quantize, write, read and dequantize. */
BEGIN_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSerializeIrisSpec, "Unit.Serialize.Iris", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	/** Declares every log line of the ensures with these messages, however often: an ensure reports once per process and writes its call stack as errors. */
	void ExpectEnsures(std::initializer_list<const TCHAR*> OwnWordings);
END_DEFINE_NETPHYSICS_SPEC(FNetPhysUnitSerializeIrisSpec)

void FNetPhysUnitSerializeIrisSpec::Define()
{
	using namespace UE::NetPhysics::Tests;
	using namespace UE::NetPhysics::Tests::Private::UnitSerializeIris;

	Case(TEXT("U-IRI-01 Payload frame and action header encoding"), [this]()
	{
		FIrisWire Wire;

		const int32 Frames[] = { INDEX_NONE, 0, 1, 254, 255, 65534, 65535, 16777214, 16777215, MAX_int32 };
		int32 NumFullMismatches = 0;
		int32 NumFullBitMismatches = 0;
		FString FirstFullMismatch;
		for (const int32 Frame : Frames)
		{
			FNetworkPhysicsPayload Source;
			Source.ServerFrame = Frame;
			FNetworkPhysicsPayload Target;
			Target.ServerFrame = 123456;
			const uint32 NumBits = RoundTripFull(PayloadSerializer(), Wire, Source, Target);
			const uint32 ExpectedBits = PackedUint32Bits(static_cast<uint32>(static_cast<int64>(Frame) + 1));
			if (Target.ServerFrame != Frame || NumBits != ExpectedBits)
			{
				NumFullMismatches += (Target.ServerFrame != Frame) ? 1 : 0;
				NumFullBitMismatches += (NumBits != ExpectedBits) ? 1 : 0;
				if (FirstFullMismatch.IsEmpty())
				{
					FirstFullMismatch = FString::Printf(TEXT("frame %d came back as %d in %u bits, expected %u bits"), Frame, Target.ServerFrame, NumBits, ExpectedBits);
				}
			}
		}
		Check(TEXT("U-IRI-01.1"), NumFullMismatches == 0 && !Wire.HasError(), FString::Printf(TEXT("every ServerFrame survives the full form; %d of %d did not (%s)"), NumFullMismatches, static_cast<int32>(UE_ARRAY_COUNT(Frames)), *FirstFullMismatch));
		Check(TEXT("U-IRI-01.2"), NumFullBitMismatches == 0, FString::Printf(TEXT("the full form is the packed form of ServerFrame + 1; %d of %d bit counts differ (%s)"), NumFullBitMismatches, static_cast<int32>(UE_ARRAY_COUNT(Frames)), *FirstFullMismatch));

		struct FDeltaPair
		{
			int32 Prev;
			int32 Value;
		};
		const FDeltaPair Pairs[] = { { 100, 101 }, { INDEX_NONE, 0 }, { 100, 100 }, { 100, 105 }, { 100, 97 }, { 0, 70000 }, { 70000, 0 }, { 5, INDEX_NONE } };
		int32 NumDeltaMismatches = 0;
		int32 NumConsecutiveBitMismatches = 0;
		int32 NumOtherBitMismatches = 0;
		FString FirstDeltaMismatch;
		for (const FDeltaPair& Pair : Pairs)
		{
			FNetworkPhysicsPayload Baseline;
			Baseline.ServerFrame = Pair.Prev;
			FNetworkPhysicsPayload Source;
			Source.ServerFrame = Pair.Value;
			FNetworkPhysicsPayload Target;
			Target.ServerFrame = 123456;
			const uint32 NumBits = RoundTripDelta(PayloadSerializer(), Wire, Baseline, Source, Target);
			const int64 Delta = static_cast<int64>(Pair.Value) - static_cast<int64>(Pair.Prev);
			const bool bConsecutive = Delta == 1;
			const uint32 ExpectedBits = bConsecutive ? 1u : 2u + PackedUint32Bits(static_cast<uint32>(FMath::Abs(Delta)));
			const bool bValueOk = Target.ServerFrame == Pair.Value;
			const bool bBitsOk = NumBits == ExpectedBits;
			NumDeltaMismatches += bValueOk ? 0 : 1;
			NumConsecutiveBitMismatches += (bConsecutive && !bBitsOk) ? 1 : 0;
			NumOtherBitMismatches += (!bConsecutive && !bBitsOk) ? 1 : 0;
			if ((!bValueOk || !bBitsOk) && FirstDeltaMismatch.IsEmpty())
			{
				FirstDeltaMismatch = FString::Printf(TEXT("frame %d against %d came back as %d in %u bits, expected %u bits"), Pair.Value, Pair.Prev, Target.ServerFrame, NumBits, ExpectedBits);
			}
		}
		Check(TEXT("U-IRI-01.3"), NumDeltaMismatches == 0 && !Wire.HasError(), FString::Printf(TEXT("every ServerFrame survives the delta form; %d of %d did not (%s)"), NumDeltaMismatches, static_cast<int32>(UE_ARRAY_COUNT(Pairs)), *FirstDeltaMismatch));
		Check(TEXT("U-IRI-01.4"), NumConsecutiveBitMismatches == 0, FString::Printf(TEXT("a frame one past the previous costs 1 bit; %d pairs differ (%s)"), NumConsecutiveBitMismatches, *FirstDeltaMismatch));
		Check(TEXT("U-IRI-01.5"), NumOtherBitMismatches == 0, FString::Printf(TEXT("any other frame costs the not-consecutive bit, a sign bit and the packed absolute delta; %d pairs differ (%s)"), NumOtherBitMismatches, *FirstDeltaMismatch));

		{
			FNetworkPhysicsPayload Source;
			Source.ServerFrame = 900;
			Source.LocalFrame = 11;
			FNetworkPhysicsPayload Target;
			Target.LocalFrame = 77;
			Target.bDataAltered = true;
			Target.bReceivedData = true;
			Target.bImportant = true;
			RoundTripFull(PayloadSerializer(), Wire, Source, Target);
			Check(TEXT("U-IRI-01.6"), Target.ServerFrame == 900 && Target.LocalFrame == 77 && Target.bDataAltered && Target.bReceivedData && Target.bImportant, FString::Printf(TEXT("only ServerFrame is written into the receiver's payload: ServerFrame %d (sent 900), LocalFrame %d (was 77), altered %d received %d important %d (were set)"), Target.ServerFrame, Target.LocalFrame, Target.bDataAltered ? 1 : 0, Target.bReceivedData ? 1 : 0, Target.bImportant ? 1 : 0));
		}

		{
			FNetworkPhysicsActionPayload Source;
			Source.ServerFrame = 500;
			Source.SourceId = 0xDEADBEEFu;
			Source.ActionId = 0x8001u;
			FNetworkPhysicsActionPayload Target;
			const uint32 NumBits = RoundTripFull(ActionPayloadSerializer(), Wire, Source, Target);
			FNetworkPhysicsActionPayload DefaultSource;
			FNetworkPhysicsActionPayload DefaultTarget;
			DefaultTarget.ServerFrame = 3;
			DefaultTarget.SourceId = 3u;
			DefaultTarget.ActionId = 3u;
			const uint32 NumDefaultBits = RoundTripFull(ActionPayloadSerializer(), Wire, DefaultSource, DefaultTarget);
			LogValue(TEXT("ActionFullBits"), NumBits);
			LogValue(TEXT("ActionDefaultFullBits"), NumDefaultBits);
			Check(TEXT("U-IRI-01.7"), Target.ServerFrame == 500 && Target.SourceId == 0xDEADBEEFu && Target.ActionId == 0x8001u && DefaultTarget.ServerFrame == INDEX_NONE && DefaultTarget.SourceId == 0u && DefaultTarget.ActionId == 0u && !Wire.HasError(), FString::Printf(TEXT("an action header survives the full form: frame %d SourceId %08x ActionId %04x (sent 500 deadbeef 8001), defaults came back as %d %u %u"), Target.ServerFrame, Target.SourceId, static_cast<uint32>(Target.ActionId), DefaultTarget.ServerFrame, DefaultTarget.SourceId, static_cast<uint32>(DefaultTarget.ActionId)));
			Check(TEXT("U-IRI-01.8"), NumBits == PackedUint32Bits(501u) + 48u && NumDefaultBits == PackedUint32Bits(0u) + 48u, FString::Printf(TEXT("the full action header is the packed frame, 32 bits of SourceId and 16 bits of ActionId: %u bits (expected %u), defaults %u bits (expected %u)"), NumBits, PackedUint32Bits(501u) + 48u, NumDefaultBits, PackedUint32Bits(0u) + 48u));
		}

		{
			FNetworkPhysicsActionPayload Baseline;
			Baseline.ServerFrame = 500;
			Baseline.SourceId = 0x11112222u;
			Baseline.ActionId = 0x0042u;

			FNetworkPhysicsActionPayload NextFrame = Baseline;
			NextFrame.ServerFrame = 501;
			FNetworkPhysicsActionPayload NewSource = NextFrame;
			NewSource.SourceId = 0x33334444u;
			FNetworkPhysicsActionPayload NewAction = NextFrame;
			NewAction.ActionId = 0x8042u;
			FNetworkPhysicsActionPayload SameFrame = Baseline;

			FNetworkPhysicsActionPayload NextFrameTarget;
			FNetworkPhysicsActionPayload NewSourceTarget;
			FNetworkPhysicsActionPayload NewActionTarget;
			FNetworkPhysicsActionPayload SameFrameTarget;
			const uint32 NextFrameBits = RoundTripDelta(ActionPayloadSerializer(), Wire, Baseline, NextFrame, NextFrameTarget);
			const uint32 NewSourceBits = RoundTripDelta(ActionPayloadSerializer(), Wire, Baseline, NewSource, NewSourceTarget);
			const uint32 NewActionBits = RoundTripDelta(ActionPayloadSerializer(), Wire, Baseline, NewAction, NewActionTarget);
			const uint32 SameFrameBits = RoundTripDelta(ActionPayloadSerializer(), Wire, Baseline, SameFrame, SameFrameTarget);
			const bool bValuesOk = NextFrameTarget.ServerFrame == 501 && NextFrameTarget.SourceId == Baseline.SourceId && NextFrameTarget.ActionId == Baseline.ActionId
				&& NewSourceTarget.ServerFrame == 501 && NewSourceTarget.SourceId == 0x33334444u && NewSourceTarget.ActionId == Baseline.ActionId
				&& NewActionTarget.ServerFrame == 501 && NewActionTarget.SourceId == Baseline.SourceId && NewActionTarget.ActionId == 0x8042u
				&& SameFrameTarget.ServerFrame == 500 && SameFrameTarget.SourceId == Baseline.SourceId && SameFrameTarget.ActionId == Baseline.ActionId;
			Check(TEXT("U-IRI-01.9"), bValuesOk && !Wire.HasError(), FString::Printf(TEXT("an action header survives the delta form: next frame %d %08x %04x, new source %d %08x %04x, new action id %d %08x %04x, same frame %d %08x %04x"),
				NextFrameTarget.ServerFrame, NextFrameTarget.SourceId, static_cast<uint32>(NextFrameTarget.ActionId), NewSourceTarget.ServerFrame, NewSourceTarget.SourceId, static_cast<uint32>(NewSourceTarget.ActionId),
				NewActionTarget.ServerFrame, NewActionTarget.SourceId, static_cast<uint32>(NewActionTarget.ActionId), SameFrameTarget.ServerFrame, SameFrameTarget.SourceId, static_cast<uint32>(SameFrameTarget.ActionId)));
			Check(TEXT("U-IRI-01.10"), NextFrameBits == 3u && NewSourceBits == 35u && NewActionBits == 19u && SameFrameBits == 4u + PackedUint32Bits(0u), FString::Printf(TEXT("the delta action header is the frame delta, then SourceId and ActionId each behind a changed bit: next frame %u bits (expected 3), new source %u (35), new action id %u (19), same frame %u (%u)"), NextFrameBits, NewSourceBits, NewActionBits, SameFrameBits, 4u + PackedUint32Bits(0u)));
		}
	});

	Case(TEXT("U-IRI-02 Collection full form, delta form, type change and empty"), [this]()
	{
		FIrisWire Wire;

		{
			const FNetworkPhysicsDataCollection Source = MakeDataA(10, 3);
			FNetworkPhysicsDataCollection Target;
			const uint32 NumBits = RoundTripFull(DataCollectionSerializer(), Wire, Source, Target);
			LogValue(TEXT("DataFullBits3"), NumBits);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.1"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("three payloads survive the full form (%s)"), *Difference));
		}

		{
			FNetworkPhysicsDataCollection Source;
			AddPayloadA(Source, 20, 1, 1.5f);
			Source.DataArray.AddDefaulted();
			AddPayloadA(Source, 22, 3, 3.5f);
			FNetworkPhysicsDataCollection Target;
			RoundTripFull(DataCollectionSerializer(), Wire, Source, Target);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.2"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("an empty slot between two payloads survives the full form as an empty slot (%s)"), *Difference));
		}

		{
			FNetworkPhysicsDataCollection Source;
			FNetworkPhysicsDataCollection Target = MakeDataA(1, 2);
			const uint32 NumBits = RoundTripFull(DataCollectionSerializer(), Wire, Source, Target);
			Check(TEXT("U-IRI-02.3"), Target.DataArray.Num() == 0 && NumBits == PackedUint32Bits(0u) && !Wire.HasError(), FString::Printf(TEXT("an empty collection is its count alone and empties the receiver: %d elements, %u bits (expected %u)"), Target.DataArray.Num(), NumBits, PackedUint32Bits(0u)));
		}

		{
			const FNetworkPhysicsDataCollection Baseline = MakeDataA(10, 3);
			const FNetworkPhysicsDataCollection Source = MakeDataA(13, 3);
			FNetworkPhysicsDataCollection Target;
			const uint32 NumBits = RoundTripDelta(DataCollectionSerializer(), Wire, Baseline, Source, Target);
			LogValue(TEXT("DataDeltaBits3"), NumBits);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.4"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("three payloads survive the delta form against a baseline of three of the same type (%s)"), *Difference));
		}

		{
			const FNetworkPhysicsDataCollection Baseline = MakeDataA(10, 3);
			const FNetworkPhysicsDataCollection Longer = MakeDataA(13, 5);
			const FNetworkPhysicsDataCollection Shorter = MakeDataA(13, 1);
			FNetworkPhysicsDataCollection LongerTarget;
			FNetworkPhysicsDataCollection ShorterTarget;
			RoundTripDelta(DataCollectionSerializer(), Wire, Baseline, Longer, LongerTarget);
			RoundTripDelta(DataCollectionSerializer(), Wire, Baseline, Shorter, ShorterTarget);
			const FString LongerDifference = DescribeDifference(Longer, LongerTarget);
			const FString ShorterDifference = DescribeDifference(Shorter, ShorterTarget);
			Check(TEXT("U-IRI-02.5"), LongerDifference.IsEmpty() && ShorterDifference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("a collection survives the delta form against a baseline of another size: five against three (%s), one against three (%s)"), *LongerDifference, *ShorterDifference));
		}

		{
			const FNetworkPhysicsDataCollection Baseline = MakeDataA(10, 2);
			FNetworkPhysicsDataCollection Source;
			AddPayloadB(Source, 12, 7, 0.5f);
			AddPayloadB(Source, 13, 8, 0.75f);
			FNetworkPhysicsDataCollection Target;
			RoundTripDelta(DataCollectionSerializer(), Wire, Baseline, Source, Target);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.6"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("a collection of another type than its baseline survives the delta form (%s)"), *Difference));
		}

		{
			const FNetworkPhysicsDataCollection Filled = MakeDataA(10, 3);
			FNetworkPhysicsDataCollection Empty;
			FNetworkPhysicsDataCollection ToEmptyTarget = MakeDataA(1, 2);
			FNetworkPhysicsDataCollection FromEmptyTarget;
			const uint32 ToEmptyBits = RoundTripDelta(DataCollectionSerializer(), Wire, Filled, Empty, ToEmptyTarget);
			RoundTripDelta(DataCollectionSerializer(), Wire, Empty, Filled, FromEmptyTarget);
			const FString Difference = DescribeDifference(Filled, FromEmptyTarget);
			Check(TEXT("U-IRI-02.7"), ToEmptyTarget.DataArray.Num() == 0 && ToEmptyBits == 1u + PackedUint32Bits(0u) && Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("the delta form carries a collection to empty (%d elements, %u bits, expected %u) and from an empty baseline (%s)"), ToEmptyTarget.DataArray.Num(), ToEmptyBits, 1u + PackedUint32Bits(0u), *Difference));
		}

		{
			FNetworkPhysicsActionCollection Source;
			AddActionA(Source, 30, 0x10u, 1u, 5);
			AddActionA(Source, 31, 0x10u, 2u, 6);
			AddActionB(Source, 31, 0x20u, 0x8003u, 0.5f);
			AddActionA(Source, 40, 0x30u, 4u, 7);
			FNetworkPhysicsActionCollection Target;
			const uint32 NumBits = RoundTripFull(ActionCollectionSerializer(), Wire, Source, Target);
			LogValue(TEXT("ActionFullBits4"), NumBits);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.8"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("four actions of two types survive the full form (%s)"), *Difference));
		}

		{
			const FNetworkPhysicsActionCollection Baseline = MakeActionsA(30, 2);
			FNetworkPhysicsActionCollection Mixed;
			AddActionA(Mixed, 32, 0x10u, 3u, 5);
			AddActionB(Mixed, 33, 0x20u, 4u, 1.25f);
			AddActionA(Mixed, 34, 0x10u, 5u, 6);
			FNetworkPhysicsActionCollection MixedTarget;
			RoundTripDelta(ActionCollectionSerializer(), Wire, Baseline, Mixed, MixedTarget);
			const FString MixedDifference = DescribeDifference(Mixed, MixedTarget);

			FNetworkPhysicsActionCollection OtherTypeBaseline;
			AddActionB(OtherTypeBaseline, 30, 0x20u, 1u, 2.0f);
			const FNetworkPhysicsActionCollection Source = MakeActionsA(31, 2);
			FNetworkPhysicsActionCollection Target;
			RoundTripDelta(ActionCollectionSerializer(), Wire, OtherTypeBaseline, Source, Target);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-02.9"), MixedDifference.IsEmpty() && Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("actions survive the delta form: two types against a baseline of one type (%s), one type against a baseline of another (%s)"), *MixedDifference, *Difference));
		}

		{
			const FNetworkPhysicsActionCollection Filled = MakeActionsA(30, 2);
			FNetworkPhysicsActionCollection Empty;
			FNetworkPhysicsActionCollection FullTarget = MakeActionsA(1, 2);
			FNetworkPhysicsActionCollection DeltaTarget = MakeActionsA(1, 2);
			const uint32 FullBits = RoundTripFull(ActionCollectionSerializer(), Wire, Empty, FullTarget);
			const uint32 DeltaBits = RoundTripDelta(ActionCollectionSerializer(), Wire, Filled, Empty, DeltaTarget);
			Check(TEXT("U-IRI-02.10"), FullTarget.DataArray.Num() == 0 && DeltaTarget.DataArray.Num() == 0 && FullBits == PackedUint32Bits(0u) && DeltaBits == 1u + PackedUint32Bits(0u) && !Wire.HasError(), FString::Printf(TEXT("an empty action collection empties the receiver in both forms: %d and %d elements, %u and %u bits (expected %u and %u)"), FullTarget.DataArray.Num(), DeltaTarget.DataArray.Num(), FullBits, DeltaBits, PackedUint32Bits(0u), 1u + PackedUint32Bits(0u)));
		}
	});

	Case(TEXT("U-IRI-03 Element count limit of 256"), [this]()
	{
		ExpectEnsures({ TEXT("FNetworkPhysicsDataCollection has 257 elements and only the first 256 are sent"), TEXT("FNetworkPhysicsActionCollection has 257 elements and only the first 256 are sent") });
		FIrisWire Wire;
		const int32 Limit = NetworkPhysicsComponentConstants::MaxNumberOfElementsInCollection;

		{
			const FScopedEnsureCount Ensures(TEXT("FNetworkPhysicsDataCollection has"));
			const FNetworkPhysicsDataCollection AtLimit = MakeDataA(1000, Limit);
			FNetworkPhysicsDataCollection AtLimitTarget;
			RoundTripFull(DataCollectionSerializer(), Wire, AtLimit, AtLimitTarget);
			const FString AtLimitDifference = DescribeDifference(AtLimit, AtLimitTarget);
			Check(TEXT("U-IRI-03.1"), AtLimitDifference.IsEmpty() && Ensures.Num() == 0 && !Wire.HasError(), FString::Printf(TEXT("%d payloads are sent and received whole, without an ensure (%s; %d ensures)"), Limit, *AtLimitDifference, Ensures.Num()));

			const FNetworkPhysicsDataCollection OverLimit = MakeDataA(1000, Limit + 1);
			FNetworkPhysicsDataCollection OverLimitTarget;
			RoundTripFull(DataCollectionSerializer(), Wire, OverLimit, OverLimitTarget);
			const FString OverLimitDifference = DescribeDifference(OverLimit, OverLimitTarget, Limit);
			Check(TEXT("U-IRI-03.2"), OverLimitDifference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("of %d payloads the first %d arrive and the tail is dropped (%s)"), Limit + 1, Limit, *OverLimitDifference));
			bDataCountEnsureSeen |= Ensures.Num() > 0;
			Check(TEXT("U-IRI-03.3"), bDataCountEnsureSeen, FString::Printf(TEXT("sending %d payloads raises the ensure that names the dropped tail (%d seen in this run)"), Limit + 1, Ensures.Num()));
		}

		{
			const FScopedEnsureCount Ensures(TEXT("FNetworkPhysicsActionCollection has"));
			const FNetworkPhysicsActionCollection AtLimit = MakeActionsA(1000, Limit);
			FNetworkPhysicsActionCollection AtLimitTarget;
			RoundTripFull(ActionCollectionSerializer(), Wire, AtLimit, AtLimitTarget);
			const FString AtLimitDifference = DescribeDifference(AtLimit, AtLimitTarget);
			Check(TEXT("U-IRI-03.4"), AtLimitDifference.IsEmpty() && Ensures.Num() == 0 && !Wire.HasError(), FString::Printf(TEXT("%d actions are sent and received whole, without an ensure (%s; %d ensures)"), Limit, *AtLimitDifference, Ensures.Num()));

			const FNetworkPhysicsActionCollection OverLimit = MakeActionsA(1000, Limit + 1);
			FNetworkPhysicsActionCollection OverLimitTarget;
			RoundTripFull(ActionCollectionSerializer(), Wire, OverLimit, OverLimitTarget);
			const FString OverLimitDifference = DescribeDifference(OverLimit, OverLimitTarget, Limit);
			Check(TEXT("U-IRI-03.5"), OverLimitDifference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("of %d actions the first %d arrive and the tail is dropped (%s)"), Limit + 1, Limit, *OverLimitDifference));
			bActionCountEnsureSeen |= Ensures.Num() > 0;
			Check(TEXT("U-IRI-03.6"), bActionCountEnsureSeen, FString::Printf(TEXT("sending %d actions raises the ensure that names the dropped tail (%d seen in this run)"), Limit + 1, Ensures.Num()));
		}

		{
			const uint32 ForgedCount = static_cast<uint32>(Limit) + 1u;
			WriteFullCount(Wire, ForgedCount);
			const FName DataFullError = ReadFullForError(DataCollectionSerializer(), Wire);
			const FName ActionFullError = ReadFullForError(ActionCollectionSerializer(), Wire);
			WriteDeltaCount(Wire, ForgedCount);
			const FName DataDeltaError = ReadDeltaForError(DataCollectionSerializer(), Wire);
			const FName ActionDeltaError = ReadDeltaForError(ActionCollectionSerializer(), Wire);
			Check(TEXT("U-IRI-03.7"), DataFullError == UE::Net::GNetError_ArraySizeTooLarge && DataDeltaError == UE::Net::GNetError_ArraySizeTooLarge, FString::Printf(TEXT("a data collection read with count %u is rejected with %s: full form gave %s, delta form gave %s"), ForgedCount, *UE::Net::GNetError_ArraySizeTooLarge.ToString(), *DataFullError.ToString(), *DataDeltaError.ToString()));
			Check(TEXT("U-IRI-03.8"), ActionFullError == UE::Net::GNetError_ArraySizeTooLarge && ActionDeltaError == UE::Net::GNetError_ArraySizeTooLarge, FString::Printf(TEXT("an action collection read with count %u is rejected with %s: full form gave %s, delta form gave %s"), ForgedCount, *UE::Net::GNetError_ArraySizeTooLarge.ToString(), *ActionFullError.ToString(), *ActionDeltaError.ToString()));

			WriteFullCount(Wire, MAX_uint32);
			const FName DataHugeError = ReadFullForError(DataCollectionSerializer(), Wire);
			const FName ActionHugeError = ReadFullForError(ActionCollectionSerializer(), Wire);
			Check(TEXT("U-IRI-03.9"), DataHugeError == UE::Net::GNetError_ArraySizeTooLarge && ActionHugeError == UE::Net::GNetError_ArraySizeTooLarge, FString::Printf(TEXT("a read with the largest count is rejected with %s: data gave %s, actions gave %s"), *UE::Net::GNetError_ArraySizeTooLarge.ToString(), *DataHugeError.ToString(), *ActionHugeError.ToString()));
		}
	});

	Case(TEXT("U-IRI-04 Unknown, foreign and late type hashes"), [this]()
	{
		ExpectEnsures({ TEXT("Invalid action struct type") });
		FIrisWire Wire;
		const uint32 UnknownHash = FCrc::StrCrc32(TEXT("/Script/NetPhysicsTests.NetPhysUnitIriNoSuchStruct"));

		WriteFullHead(Wire, 1u, UnknownHash);
		const FName UnknownFullError = ReadFullForError(DataCollectionSerializer(), Wire);
		{
			UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
			Writer.WriteBool(false);
			WritePackedUint32(Wire, 1u);
			Writer.WriteBool(true);
			Writer.WriteBool(true);
			Writer.WriteBits(UnknownHash, 32u);
			Wire.EndWrite();
		}
		const FName UnknownDeltaError = ReadDeltaForError(DataCollectionSerializer(), Wire);
		Check(TEXT("U-IRI-04.1"), UnknownFullError == UE::Net::GNetError_InvalidValue && UnknownDeltaError == UE::Net::GNetError_InvalidValue, FString::Printf(TEXT("a data collection with a type hash no struct has is rejected with %s: full form gave %s, delta form gave %s"), *UE::Net::GNetError_InvalidValue.ToString(), *UnknownFullError.ToString(), *UnknownDeltaError.ToString()));

		WriteFullHead(Wire, 1u, TypeHashOf(FNetPhysUnitIriNotAPayload::StaticStruct()));
		const FName NotAPayloadError = ReadFullForError(DataCollectionSerializer(), Wire);
		Check(TEXT("U-IRI-04.2"), NotAPayloadError == UE::Net::GNetError_InvalidValue, FString::Printf(TEXT("a data collection naming a struct that is no payload is rejected with %s: gave %s"), *UE::Net::GNetError_InvalidValue.ToString(), *NotAPayloadError.ToString()));

		WriteFullHead(Wire, 1u, TypeHashOf(FNetPhysUnitIriActionA::StaticStruct()));
		const FName ActionInDataError = ReadFullForError(DataCollectionSerializer(), Wire);
		Check(TEXT("U-IRI-04.3"), ActionInDataError == UE::Net::GNetError_InvalidValue, FString::Printf(TEXT("a data collection naming an action type is rejected with %s: gave %s"), *UE::Net::GNetError_InvalidValue.ToString(), *ActionInDataError.ToString()));

		{
			const FScopedEnsureCount Ensures(TEXT("Invalid action struct type"));
			{
				UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
				WritePackedUint32(Wire, 1u);
				Writer.WriteBool(true);
				Writer.WriteBits(UnknownHash, 32u);
				Writer.WriteBool(true);
				Writer.WriteBool(true);
				Wire.EndWrite();
			}
			const FName UnknownActionError = ReadFullForError(ActionCollectionSerializer(), Wire);
			bActionTypeEnsureSeen |= Ensures.Num() > 0;
			Check(TEXT("U-IRI-04.4"), UnknownActionError == UE::Net::GNetError_InvalidValue && bActionTypeEnsureSeen, FString::Printf(TEXT("an action whose type hash no struct has is rejected with %s and an ensure: gave %s, %d ensures in this run"), *UE::Net::GNetError_InvalidValue.ToString(), *UnknownActionError.ToString(), Ensures.Num()));
		}

		{
			UE::Net::FNetBitStreamWriter& Writer = Wire.BeginWrite();
			WritePackedUint32(Wire, 1u);
			Writer.WriteBool(true);
			Writer.WriteBits(TypeHashOf(FNetPhysUnitIriActionA::StaticStruct()), 32u);
			Writer.WriteBool(true);
			Writer.WriteBool(false);
			Writer.WriteBits(TypeHashOf(FNetPhysUnitIriPayloadA::StaticStruct()), 32u);
			Wire.EndWrite();
		}
		const FName DataInActionError = ReadFullForError(ActionCollectionSerializer(), Wire);
		Check(TEXT("U-IRI-04.5"), DataInActionError == UE::Net::GNetError_InvalidValue, FString::Printf(TEXT("an action element naming a data payload type is rejected with %s: gave %s"), *UE::Net::GNetError_InvalidValue.ToString(), *DataInActionError.ToString()));

		/** The reads above missed once on each collection's hash table, so both have run their one scan of the loaded structs by now. */
		{
			FNetworkPhysicsDataCollection Twin;
			AddPayloadB(Twin, 60, 0, 0.0f);
			FIrisQuantized Sent(DataCollectionSerializer(), Wire);
			Sent.Quantize(&Twin);
			Sent.Serialize();
		}
		FNetworkPhysicsDataCollection TwinAsIs;
		{
			FIrisQuantized Received(DataCollectionSerializer(), Wire);
			Received.Deserialize();
			Received.Dequantize(&TwinAsIs);
		}
		const bool bTwinDecodes = TwinAsIs.DataArray.Num() == 1 && TwinAsIs.DataArray[0].GetScriptStruct() == FNetPhysUnitIriPayloadB::StaticStruct();

		ReplaceFullTypeHash(Wire, 1u, TypeHashOf(FNetPhysUnitIriPayloadNeverSent::StaticStruct()));
		FNetworkPhysicsDataCollection AsNeverSent;
		{
			FIrisQuantized Received(DataCollectionSerializer(), Wire);
			Received.Deserialize();
			Received.Dequantize(&AsNeverSent);
		}
		const bool bScanKnowsNeverSent = !Wire.GetContext().HasError() && AsNeverSent.DataArray.Num() == 1 && AsNeverSent.DataArray[0].GetScriptStruct() == FNetPhysUnitIriPayloadNeverSent::StaticStruct();
		Wire.NewContext();

		UScriptStruct* LateStruct = NewObject<UScriptStruct>(GetTransientPackage(), MakeUniqueObjectName(GetTransientPackage(), UScriptStruct::StaticClass(), TEXT("NetPhysUnitIriLatePayload")), RF_Transient);
		LateStruct->SetSuperStruct(FNetworkPhysicsPayload::StaticStruct());
		LateStruct->Bind();
		LateStruct->StaticLink(true);
		const bool bLateIsPayload = LateStruct->IsChildOf(FNetworkPhysicsPayload::StaticStruct());

		ReplaceFullTypeHash(Wire, 1u, TypeHashOf(LateStruct));
		const FName LateError = ReadFullForError(DataCollectionSerializer(), Wire);
		LateStruct->MarkAsGarbage();
		/** Char.: the hash table is filled by one scan, so a payload struct that appears after it is unknown to a receiver. */
		Check(TEXT("U-IRI-04.6"), bTwinDecodes && bScanKnowsNeverSent && bLateIsPayload && LateError == UE::Net::GNetError_InvalidValue, FString::Printf(TEXT("a payload struct created after the scan is not found by its hash: the stream decodes under its own type (%d) and under a loaded type nobody sent (%d), the new struct derives from the payload base (%d), and under its hash the read gave %s"), bTwinDecodes ? 1 : 0, bScanKnowsNeverSent ? 1 : 0, bLateIsPayload ? 1 : 0, *LateError.ToString()));
	});

	Case(TEXT("U-IRI-04 Type hash collision"), [this]()
	{
		ExpectEnsures({ TEXT("CRC32 hash collision between") });
		FString FirstName;
		FString SecondName;
		if (!Check(TEXT("U-IRI-04.7"), FindCollidingStructNames(FirstName, SecondName), TEXT("two struct path names with one type hash exist among the names tried")))
		{
			return;
		}
		const UScriptStruct* FirstStruct = FindOrCreatePayloadStruct(FirstName);
		const UScriptStruct* SecondStruct = FindOrCreatePayloadStruct(SecondName);
		if (!Check(TEXT("U-IRI-04.8"), FirstStruct != SecondStruct && TypeHashOf(FirstStruct) == TypeHashOf(SecondStruct), FString::Printf(TEXT("%s and %s are two payload structs with one type hash: %08x and %08x"), *FirstStruct->GetPathName(), *SecondStruct->GetPathName(), TypeHashOf(FirstStruct), TypeHashOf(SecondStruct))))
		{
			return;
		}

		FIrisWire Wire;
		const FScopedEnsureCount Ensures(TEXT("CRC32 hash collision between"));
		FNetworkPhysicsDataCollection OfFirst;
		AddPayloadOfStruct(OfFirst, FirstStruct, 70);
		FNetworkPhysicsDataCollection OfSecond;
		AddPayloadOfStruct(OfSecond, SecondStruct, 71);
		FNetworkPhysicsDataCollection FirstTarget;
		FNetworkPhysicsDataCollection SecondTarget;
		RoundTripFull(DataCollectionSerializer(), Wire, OfFirst, FirstTarget);
		RoundTripFull(DataCollectionSerializer(), Wire, OfSecond, SecondTarget);
		bHashCollisionEnsureSeen |= Ensures.Num() > 0;
		const UScriptStruct* FirstArrivedAs = FirstTarget.DataArray.IsValidIndex(0) ? FirstTarget.DataArray[0].GetScriptStruct() : nullptr;
		const UScriptStruct* SecondArrivedAs = SecondTarget.DataArray.IsValidIndex(0) ? SecondTarget.DataArray[0].GetScriptStruct() : nullptr;
		/** Char.: the first type to be sent keeps the hash; the second is sent under the same hash and arrives as the first, with an ensure on the sender only. */
		Check(TEXT("U-IRI-04.9"), bHashCollisionEnsureSeen, FString::Printf(TEXT("sending a second type with the hash of a known one raises the collision ensure (%d seen in this run)"), Ensures.Num()));
		Check(TEXT("U-IRI-04.10"), !Wire.GetContext().HasError() && FirstArrivedAs == FirstStruct && SecondArrivedAs == FirstStruct, FString::Printf(TEXT("without a net error (%s) the first type arrives as itself (%s) and the second type arrives as the first: got %s, expected %s"), *Wire.GetError().ToString(), *GetNameSafe(FirstArrivedAs), *GetNameSafe(SecondArrivedAs), *GetNameSafe(FirstStruct)));
	});

	Case(TEXT("U-IRI-05 Mixed element types in a data collection"), [this]()
	{
		FIrisWire Wire;
		FNetworkPhysicsDataCollection Source;
		AddPayloadA(Source, 30, 1, 0.5f);
		AddPayloadB(Source, 31, 2, 1.5f);
		FNetworkPhysicsDataCollection Target;
		RoundTripFull(DataCollectionSerializer(), Wire, Source, Target);
		const bool bNetError = Wire.GetContext().HasError();
		const UScriptStruct* SecondType = Target.DataArray.IsValidIndex(1) ? Target.DataArray[1].GetScriptStruct() : nullptr;
		const int32 SecondFrame = (Target.DataArray.IsValidIndex(1) && Target.DataArray[1].IsValid()) ? Target.DataArray[1].Get().ServerFrame : MIN_int32;
		LogValue(TEXT("SecondElementFrame"), SecondFrame);
		/** Char.: a collection of two types is sent without a net error; the receiver decodes every element as the first one's type. */
		Check(TEXT("U-IRI-05.1"), !bNetError, FString::Printf(TEXT("a data collection holding two payload types is sent and read without a net error (error %s)"), *Wire.GetError().ToString()));
		Check(TEXT("U-IRI-05.2"), Target.DataArray.Num() == 2 && SecondType == FNetPhysUnitIriPayloadA::StaticStruct(), FString::Printf(TEXT("the second element, sent as %s, arrives as the first element's type %s: got %s"), *FNetPhysUnitIriPayloadB::StaticStruct()->GetName(), *FNetPhysUnitIriPayloadA::StaticStruct()->GetName(), *GetNameSafe(SecondType)));
		/** Char.: the sender deltas the second element against zero, the receiver against the first element, so frame 31 arrives as 30 + 32. */
		Check(TEXT("U-IRI-05.3"), SecondFrame == 62, FString::Printf(TEXT("the second element's ServerFrame, sent as 31, arrives as 62: got %d"), SecondFrame));
	});

	Case(TEXT("U-IRI-06 Derived struct fields on the wire"), [this]()
	{
		FIrisWire Wire;

		{
			FNetworkPhysicsDataCollection Source;
			AddPayloadA(Source, 40, 7, 0.625f);
			AddPayloadA(Source, INDEX_NONE, -9, -1024.5f);
			for (int32 Index = 0; Index < 2; ++Index)
			{
				FNetPhysUnitIriPayloadA& Data = Source.DataArray[Index].GetMutable<FNetPhysUnitIriPayloadA>();
				Data.PlainMember = 99;
				Data.LocalFrame = 1234;
				Data.bDataAltered = true;
				Data.bReceivedData = true;
				Data.bImportant = true;
			}
			FNetworkPhysicsDataCollection Target;
			RoundTripFull(DataCollectionSerializer(), Wire, Source, Target);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-06.1"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("the frame and the reflected fields of a derived payload arrive as sent (%s)"), *Difference));

			const FNetPhysUnitIriPayloadA* Received = Target.DataArray.IsValidIndex(0) ? Target.DataArray[0].GetPtr<FNetPhysUnitIriPayloadA>() : nullptr;
			FNetPhysUnitIriPayloadA Defaults;
			Check(TEXT("U-IRI-06.2"), Received != nullptr && Received->PlainMember == Defaults.PlainMember && Received->LocalFrame == Defaults.LocalFrame && !Received->bDataAltered && !Received->bReceivedData && !Received->bImportant, Received != nullptr
				? FString::Printf(TEXT("plain members do not travel, a new element keeps its defaults: PlainMember %d (sent 99), LocalFrame %d (sent 1234), altered %d received %d important %d (sent set)"), Received->PlainMember, Received->LocalFrame, Received->bDataAltered ? 1 : 0, Received->bReceivedData ? 1 : 0, Received->bImportant ? 1 : 0)
				: FString(TEXT("plain members do not travel: no element of the sent type arrived")));

			FNetworkPhysicsDataCollection Reused;
			AddPayloadA(Reused, 1, 1, 1.0f);
			Reused.DataArray[0].GetMutable<FNetPhysUnitIriPayloadA>().PlainMember = 55;
			Reused.DataArray[0].GetMutable<FNetPhysUnitIriPayloadA>().LocalFrame = 66;
			FNetworkPhysicsDataCollection OneElement;
			AddPayloadA(OneElement, 40, 7, 0.625f);
			OneElement.DataArray[0].GetMutable<FNetPhysUnitIriPayloadA>().PlainMember = 99;
			RoundTripFull(DataCollectionSerializer(), Wire, OneElement, Reused);
			const FNetPhysUnitIriPayloadA* ReusedElement = Reused.DataArray.IsValidIndex(0) ? Reused.DataArray[0].GetPtr<FNetPhysUnitIriPayloadA>() : nullptr;
			Check(TEXT("U-IRI-06.3"), ReusedElement != nullptr && ReusedElement->ServerFrame == 40 && ReusedElement->Counter == 7 && ReusedElement->PlainMember == 55 && ReusedElement->LocalFrame == 66, ReusedElement != nullptr
				? FString::Printf(TEXT("a receiver element of the same type takes the reflected fields and keeps its own plain members: ServerFrame %d (sent 40), Counter %d (sent 7), PlainMember %d (was 55), LocalFrame %d (was 66)"), ReusedElement->ServerFrame, ReusedElement->Counter, ReusedElement->PlainMember, ReusedElement->LocalFrame)
				: FString(TEXT("a receiver element of the same type takes the reflected fields: no element of the sent type arrived")));
		}

		{
			const int32 FrameMember = FindMemberUsingSerializer(FNetPhysUnitIriPayloadA::StaticStruct(), PayloadSerializer());
			LogValue(TEXT("PayloadBaseMemberIndex"), FrameMember);
			Check(TEXT("U-IRI-06.4"), FrameMember != INDEX_NONE, FString::Printf(TEXT("the replication descriptor of a derived payload sends the inherited frame through the payload base serializer (member index %d)"), FrameMember));

			FNetworkPhysicsDataCollection Consecutive;
			AddPayloadA(Consecutive, 40, 7, 0.625f);
			AddPayloadA(Consecutive, 41, 7, 0.625f);
			FNetworkPhysicsDataCollection Gap;
			AddPayloadA(Gap, 40, 7, 0.625f);
			AddPayloadA(Gap, 43, 7, 0.625f);
			FNetworkPhysicsDataCollection ConsecutiveTarget;
			FNetworkPhysicsDataCollection GapTarget;
			const uint32 ConsecutiveBits = RoundTripFull(DataCollectionSerializer(), Wire, Consecutive, ConsecutiveTarget);
			const uint32 GapBits = RoundTripFull(DataCollectionSerializer(), Wire, Gap, GapTarget);
			LogValue(TEXT("ConsecutiveFramesBits"), ConsecutiveBits);
			LogValue(TEXT("GapFramesBits"), GapBits);
			Check(TEXT("U-IRI-06.5"), GapBits - ConsecutiveBits == 1u + PackedUint32Bits(3u), FString::Printf(TEXT("the inherited frame of the second element costs 1 bit when consecutive and a sign bit plus the packed delta more when not: %u bits against %u, difference %d (expected %u)"), ConsecutiveBits, GapBits, static_cast<int32>(GapBits) - static_cast<int32>(ConsecutiveBits), 1u + PackedUint32Bits(3u)));
		}

		{
			FNetworkPhysicsActionCollection Source;
			AddActionA(Source, 50, 0xABCD1234u, 0x8123u, 5);
			Source.DataArray[0].GetMutable<FNetPhysUnitIriActionA>().PlainMember = 99;
			FNetworkPhysicsActionCollection Target;
			RoundTripFull(ActionCollectionSerializer(), Wire, Source, Target);
			const FString Difference = DescribeDifference(Source, Target);
			Check(TEXT("U-IRI-06.6"), Difference.IsEmpty() && !Wire.HasError(), FString::Printf(TEXT("the frame, the ids and the reflected field of a derived action arrive as sent (%s)"), *Difference));
			const FNetPhysUnitIriActionA* Received = Target.DataArray.IsValidIndex(0) ? Target.DataArray[0].GetPtr<FNetPhysUnitIriActionA>() : nullptr;
			Check(TEXT("U-IRI-06.7"), Received != nullptr && Received->PlainMember == 0, FString::Printf(TEXT("the plain member of a derived action does not travel: PlainMember %d (sent 99)"), Received != nullptr ? Received->PlainMember : MIN_int32));

			const int32 HeaderMember = FindMemberUsingSerializer(FNetPhysUnitIriActionA::StaticStruct(), ActionPayloadSerializer());
			LogValue(TEXT("ActionBaseMemberIndex"), HeaderMember);
			Check(TEXT("U-IRI-06.8"), HeaderMember != INDEX_NONE, FString::Printf(TEXT("the replication descriptor of a derived action sends the inherited frame and ids through the action base serializer (member index %d)"), HeaderMember));
		}
	});

	Case(TEXT("U-IRI-07 Collection structs on the generic property path"), [this]()
	{
		/** Char.: what the generic replication system is given for a collection; whether it replicates one needs a connection and is no unit case. */
		const UScriptStruct* DataStruct = FNetworkPhysicsDataCollection::StaticStruct();
		const UScriptStruct* ActionStruct = FNetworkPhysicsActionCollection::StaticStruct();
		const EStructFlags NativeNetFlags = EStructFlags(STRUCT_NetSerializeNative | STRUCT_NetDeltaSerializeNative);
		Check(TEXT("U-IRI-07.1"), (DataStruct->StructFlags & NativeNetFlags) == 0 && (ActionStruct->StructFlags & NativeNetFlags) == 0, FString::Printf(TEXT("neither collection struct has a native NetSerialize or NetDeltaSerialize, so the generic system serializes their properties: flags %08x and %08x"), static_cast<uint32>(DataStruct->StructFlags), static_cast<uint32>(ActionStruct->StructFlags)));

		const FArrayProperty* DataArray = FindFProperty<FArrayProperty>(DataStruct, FName(TEXT("DataArray")));
		const FArrayProperty* ActionArray = FindFProperty<FArrayProperty>(ActionStruct, FName(TEXT("DataArray")));
		const FStructProperty* DataInner = DataArray != nullptr ? CastField<FStructProperty>(DataArray->Inner) : nullptr;
		const FStructProperty* ActionInner = ActionArray != nullptr ? CastField<FStructProperty>(ActionArray->Inner) : nullptr;
		const bool bInnerIsInstancedStruct = DataInner != nullptr && ActionInner != nullptr && DataInner->Struct == FInstancedStruct::StaticStruct() && ActionInner->Struct == FInstancedStruct::StaticStruct();
		const bool bInstancedStructIsNative = (FInstancedStruct::StaticStruct()->StructFlags & STRUCT_NetSerializeNative) != 0;
		Check(TEXT("U-IRI-07.2"), bInnerIsInstancedStruct && bInstancedStructIsNative, FString::Printf(TEXT("the one property of each collection is an array of instanced structs, which have a native NetSerialize: instanced struct elements %d, native %d"), bInnerIsInstancedStruct ? 1 : 0, bInstancedStructIsNative ? 1 : 0));

		const bool bPayloadsAreNative = (FNetworkPhysicsPayload::StaticStruct()->StructFlags & STRUCT_NetSerializeNative) != 0 || (FNetworkPhysicsActionPayload::StaticStruct()->StructFlags & STRUCT_NetSerializeNative) != 0;
		Check(TEXT("U-IRI-07.3"), !bPayloadsAreNative && FInstancedStruct::NetSerializeScriptStructDelegate.IsBound(), FString::Printf(TEXT("the payload bases have no native NetSerialize, so an element's content goes through the engine's struct delegate: payload native %d, delegate bound %d"), bPayloadsAreNative ? 1 : 0, FInstancedStruct::NetSerializeScriptStructDelegate.IsBound() ? 1 : 0));
	});
}

void FNetPhysUnitSerializeIrisSpec::ExpectEnsures(std::initializer_list<const TCHAR*> OwnWordings)
{
	for (const TCHAR* OwnWording : OwnWordings)
	{
		AddExpectedErrorPlain(OwnWording, EAutomationExpectedErrorFlags::Contains, -1);
	}
	AddExpectedErrorPlain(TEXT("Ensure condition failed"), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedErrorPlain(TEXT("=== Handled ensure: ==="), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedErrorPlain(TEXT("Stack: "), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedErrorPlain(TEXT("[Callstack]"), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedErrorPlain(TEXT("Script Stack ("), EAutomationExpectedErrorFlags::Contains, -1);
	AddExpectedError(TEXT("^LogOutputDevice: $"), EAutomationExpectedErrorFlags::Contains, -1);
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
