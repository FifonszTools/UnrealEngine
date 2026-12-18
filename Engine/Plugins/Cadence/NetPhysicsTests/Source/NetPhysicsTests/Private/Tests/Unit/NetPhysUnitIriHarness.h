// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/IDelegateInstance.h"
#include "HAL/UnrealMemory.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "Misc/CoreDelegates.h"
#include "Misc/EnumClassFlags.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * Drives one Iris NetSerializer by hand, without a replication system: quantize, write to a bit buffer, read it back
 * and dequantize, with the bit count of every write and the net error of every read.
 */
namespace UE::NetPhysics::Tests::Private::UnitIri
{

/** Bits of the Iris packed form of an unsigned 32 bit value: a 2 bit byte count and the value in whole bytes. */
inline uint32 PackedUint32Bits(uint32 Value)
{
	const uint32 NumBytes = Value > 0xFFFFFFu ? 4u : (Value > 0xFFFFu ? 3u : (Value > 0xFFu ? 2u : 1u));
	return 2u + 8u * NumBytes;
}

/** A bit buffer with a writer, a reader and the serialization context the serializers are called with. */
class FIrisWire
{
public:
	FIrisWire()
	{
		Words.SetNumZeroed(NumWords);
		/** The context allocates through a private IrisCore object whose allocation functions never read it, so zeroed storage stands in for it. */
		InternalContextStandIn = FMemory::MallocZeroed(InternalContextStandInSize, 16);
		Reader.Emplace();
		NewContext();
	}

	~FIrisWire()
	{
		Context.Reset();
		FMemory::Free(InternalContextStandIn);
	}

	FIrisWire(const FIrisWire&) = delete;
	FIrisWire& operator=(const FIrisWire&) = delete;

	/** A context keeps its first error, so a scenario that expects an error starts from a new one. */
	void NewContext()
	{
		Context.Emplace(&Reader.GetValue(), &Writer);
		Context->SetInternalContext(static_cast<UE::Net::Private::FInternalNetSerializationContext*>(InternalContextStandIn));
	}

	UE::Net::FNetSerializationContext& GetContext()
	{
		return *Context;
	}

	UE::Net::FNetBitStreamWriter& BeginWrite()
	{
		FMemory::Memzero(Words.GetData(), NumWords * sizeof(uint32));
		Writer.InitBytes(Words.GetData(), NumWords * sizeof(uint32));
		return Writer;
	}

	/** Returns the number of bits written since BeginWrite. */
	uint32 EndWrite()
	{
		Writer.CommitWrites();
		NumBitsWritten = Writer.GetPosBits();
		return NumBitsWritten;
	}

	/** A reader stays overflown once a read failed, so every read starts from a new one in the same place. */
	UE::Net::FNetBitStreamReader& BeginRead()
	{
		Reader.Emplace();
		Reader->InitBits(Words.GetData(), NumBitsWritten);
		return *Reader;
	}

	bool HasError() const
	{
		return Context->HasErrorOrOverflow() || Writer.IsOverflown();
	}

	FName GetError() const
	{
		return Context->GetError();
	}

	uint32 GetNumBitsRead() const
	{
		return Reader->GetPosBits();
	}

	uint32 GetNumBitsWritten() const
	{
		return NumBitsWritten;
	}

private:
	static constexpr int32 NumWords = 32 * 1024;
	static constexpr SIZE_T InternalContextStandInSize = 1024;

	TArray<uint32> Words;
	UE::Net::FNetBitStreamWriter Writer;
	TOptional<UE::Net::FNetBitStreamReader> Reader;
	TOptional<UE::Net::FNetSerializationContext> Context;
	void* InternalContextStandIn = nullptr;
	uint32 NumBitsWritten = 0;
};

/** The quantized state of one serializer, zeroed as Iris hands it out and freed through the serializer. */
class FIrisQuantized
{
public:
	FIrisQuantized(const UE::Net::FNetSerializer& InSerializer, FIrisWire& InWire)
		: Serializer(InSerializer)
		, Wire(InWire)
	{
		const SIZE_T Size = FMath::Max<SIZE_T>(Serializer.QuantizedTypeSize, 16);
		Memory = FMemory::MallocZeroed(Size, FMath::Max<uint32>(Serializer.QuantizedTypeAlignment, 16u));
	}

	~FIrisQuantized()
	{
		if (EnumHasAnyFlags(Serializer.Traits, UE::Net::ENetSerializerTraits::IsForwardingSerializer | UE::Net::ENetSerializerTraits::HasDynamicState))
		{
			/** Freeing must not depend on the error a case provoked on the shared context. */
			UE::Net::FNetSerializationContext FreeContext;
			FreeContext.SetInternalContext(Wire.GetContext().GetInternalContext());
			UE::Net::FNetFreeDynamicStateArgs Args;
			Args.NetSerializerConfig = Serializer.DefaultConfig;
			Args.Source = Get();
			Serializer.FreeDynamicState(FreeContext, Args);
		}
		FMemory::Free(Memory);
	}

	FIrisQuantized(const FIrisQuantized&) = delete;
	FIrisQuantized& operator=(const FIrisQuantized&) = delete;

	UE::Net::NetSerializerValuePointer Get() const
	{
		return UE::Net::NetSerializerValuePointer(Memory);
	}

	void Quantize(const void* Source)
	{
		UE::Net::FNetQuantizeArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Source = UE::Net::NetSerializerValuePointer(Source);
		Args.Target = Get();
		Serializer.Quantize(Wire.GetContext(), Args);
	}

	void Dequantize(void* Target) const
	{
		UE::Net::FNetDequantizeArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Source = Get();
		Args.Target = UE::Net::NetSerializerValuePointer(Target);
		Serializer.Dequantize(Wire.GetContext(), Args);
	}

	/** Writes the full form into the wire's buffer from its start and returns the bits written. */
	uint32 Serialize() const
	{
		Wire.BeginWrite();
		UE::Net::FNetSerializeArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Source = Get();
		Serializer.Serialize(Wire.GetContext(), Args);
		return Wire.EndWrite();
	}

	/** Writes the delta form against Prev into the wire's buffer from its start and returns the bits written. */
	uint32 SerializeDelta(const FIrisQuantized& Prev) const
	{
		Wire.BeginWrite();
		UE::Net::FNetSerializeDeltaArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Source = Get();
		Args.Prev = Prev.Get();
		Serializer.SerializeDelta(Wire.GetContext(), Args);
		return Wire.EndWrite();
	}

	/** Reads the full form from the start of what the wire holds. */
	void Deserialize()
	{
		Wire.BeginRead();
		UE::Net::FNetDeserializeArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Target = Get();
		Serializer.Deserialize(Wire.GetContext(), Args);
	}

	/** Reads the delta form against Prev from the start of what the wire holds. */
	void DeserializeDelta(const FIrisQuantized& Prev)
	{
		Wire.BeginRead();
		UE::Net::FNetDeserializeDeltaArgs Args;
		Args.NetSerializerConfig = Serializer.DefaultConfig;
		Args.Target = Get();
		Args.Prev = Prev.Get();
		Serializer.DeserializeDelta(Wire.GetContext(), Args);
	}

private:
	const UE::Net::FNetSerializer& Serializer;
	FIrisWire& Wire;
	void* Memory = nullptr;
};

/** Source value to source value through the full form. Returns the bits on the wire. */
template <typename SourceType>
uint32 RoundTripFull(const UE::Net::FNetSerializer& Serializer, FIrisWire& Wire, const SourceType& Source, SourceType& OutTarget)
{
	FIrisQuantized Sent(Serializer, Wire);
	Sent.Quantize(&Source);
	const uint32 NumBits = Sent.Serialize();
	FIrisQuantized Received(Serializer, Wire);
	Received.Deserialize();
	Received.Dequantize(&OutTarget);
	return NumBits;
}

/** Source value to source value through the delta form against Baseline, which both ends hold. Returns the bits on the wire. */
template <typename SourceType>
uint32 RoundTripDelta(const UE::Net::FNetSerializer& Serializer, FIrisWire& Wire, const SourceType& Baseline, const SourceType& Source, SourceType& OutTarget)
{
	FIrisQuantized Prev(Serializer, Wire);
	Prev.Quantize(&Baseline);
	FIrisQuantized Sent(Serializer, Wire);
	Sent.Quantize(&Source);
	const uint32 NumBits = Sent.SerializeDelta(Prev);
	FIrisQuantized Received(Serializer, Wire);
	Received.DeserializeDelta(Prev);
	Received.Dequantize(&OutTarget);
	return NumBits;
}

/** Counts the ensures whose message contains Text while it lives; the delegate holds the count by value. */
class FScopedEnsureCount
{
public:
	explicit FScopedEnsureCount(const TCHAR* Text)
		: Count(MakeShared<int32>(0))
	{
		Handle = FCoreDelegates::OnEnsureFailed.AddLambda([CountRef = Count, Wanted = FString(Text)](const ANSICHAR*, const ANSICHAR*, int32, const TCHAR* Msg, const TCHAR*)
		{
			if (Msg != nullptr && FCString::Strstr(Msg, *Wanted) != nullptr)
			{
				++(*CountRef);
			}
		});
	}

	~FScopedEnsureCount()
	{
		FCoreDelegates::OnEnsureFailed.Remove(Handle);
	}

	FScopedEnsureCount(const FScopedEnsureCount&) = delete;
	FScopedEnsureCount& operator=(const FScopedEnsureCount&) = delete;

	int32 Num() const
	{
		return *Count;
	}

private:
	const TSharedRef<int32> Count;
	FDelegateHandle Handle;
};

} // namespace UE::NetPhysics::Tests::Private::UnitIri

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
