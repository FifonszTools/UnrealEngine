// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StringNetSerializerUtils.h"
#include "Iris/Core/IrisLog.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamUtil.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializer.h"
#include "Misc/CString.h"

namespace UE::Net
{

const FName GNetError_CorruptString("Corrupt string");

}

namespace UE::Net::Private
{

template class FStringNetSerializerUtils::TStringCodec<TCHAR>;

void FStringNetSerializerBase::Serialize(FNetSerializationContext& Context, const FNetSerializeArgs& Args)
{
	const QuantizedType& Value = *reinterpret_cast<const QuantizedType*>(Args.Source);

	FNetBitStreamWriter* Writer = Context.GetBitStreamWriter();
	Writer->WriteBits(Value.bIsEncoded, 1U);
	const uint32 ByteCount = (Value.ElementCount > 0 ? Value.ElementCount - 1U : 0U);
	WritePackedUint32(Writer, ByteCount);
	if (ByteCount > 0)
	{
		if (Value.bIsEncoded)
		{
			Writer->WriteBitStream(static_cast<uint32*>(Value.ElementStorage), 0U, ByteCount * 8U);
		}
		else
		{
			// Entire string is 7-bit ASCII
			WriteAsciiChars(Writer, static_cast<const uint8*>(Value.ElementStorage), ByteCount);
		}
	}
}

void FStringNetSerializerBase::Deserialize(FNetSerializationContext& Context, const FNetDeserializeArgs& Args)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	FNetBitStreamReader* Reader = Context.GetBitStreamReader();
	const bool bIsEncoded = Reader->ReadBool();
	const uint32 NewElementCount = ReadPackedUint32(Reader);
	// Reject MaxStringBytes too: AdjustArraySize() adds the terminator and narrows to uint16, so it would wrap to 0 and free the storage.
	if ((NewElementCount >= MaxStringBytes) | (bIsEncoded & (NewElementCount == 0)))
	{
		Context.SetError(GNetError_ArraySizeTooLarge);
		return;
	}

	Target.bIsEncoded = bIsEncoded;
	FStringNetSerializerUtils::AdjustArraySize<QuantizedType, uint8>(Context, Target, static_cast<uint16>(NewElementCount > 0 ? NewElementCount + 1 : 0));
	if (NewElementCount > 0)
	{
		uint8* TargetString = static_cast<uint8*>(Target.ElementStorage);
		if (bIsEncoded)
		{
			Reader->ReadBitStream(static_cast<uint32*>(Target.ElementStorage), NewElementCount*8U);
		}
		else
		{
			ReadAsciiChars(Reader, TargetString, NewElementCount);
		}
		// Note that we've allocated space for terminating character.
		TargetString[NewElementCount] = 0;
		if (bIsEncoded && !FStringNetSerializerUtils::TStringCodec<TCHAR>::IsValidEncoding(TargetString, NewElementCount))
		{
			Context.SetError(GNetError_CorruptString);
			return;
		}
	}
}

void FStringNetSerializerBase::CloneDynamicState(FNetSerializationContext& Context, const FNetCloneDynamicStateArgs& Args)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	FStringNetSerializerUtils::CloneDynamicState<QuantizedType, ANSICHAR>(Context, Target, Source);
}

void FStringNetSerializerBase::FreeDynamicState(FNetSerializationContext& Context, const FNetFreeDynamicStateArgs& Args)
{
	QuantizedType& Value = *reinterpret_cast<QuantizedType*>(Args.Source);
	FStringNetSerializerUtils::FreeDynamicState<QuantizedType, ANSICHAR>(Context, Value);
}

void FStringNetSerializerBase::Quantize(FNetSerializationContext& Context, const FNetQuantizeArgs& Args, const FString& Source)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	const bool bIsEncoded = !FCString::IsPureAnsi(*Source, Source.Len());
	if (bIsEncoded)
	{
		const uint32 StringLength = Source.Len() + 1U;
		constexpr uint32 MaxStringLength = MaxStringBytes/3U;
		if (StringLength > MaxStringLength)
		{
			Context.SetError(GNetError_ArraySizeTooLarge);
			return;
		}
		FStringNetSerializerUtils::AdjustArraySize<QuantizedType, uint8>(Context, Target, static_cast<uint16>(3U*StringLength));
		Target.bIsEncoded = true;

		uint32 OutDestLen = 0;
		uint8* EncodingBuffer = static_cast<uint8*>(Target.ElementStorage);
		const bool bEncodingSuccess = FStringNetSerializerUtils::TStringCodec<FString::ElementType>::Encode(EncodingBuffer, 3U*StringLength, GetData(Source), StringLength, OutDestLen);
		Target.ElementCount = static_cast<uint16>(OutDestLen);
	}
	else
	{
		const uint32 StringLength = Source.Len();
		if (StringLength + 1U > MaxStringBytes)
		{
			Context.SetError(GNetError_ArraySizeTooLarge);
			return;
		}
		FStringNetSerializerUtils::AdjustArraySize<QuantizedType, uint8>(Context, Target, static_cast<uint16>(StringLength > 0 ? StringLength + 1 : 0));
		Target.bIsEncoded = false;

		if (StringLength > 0)
		{
			const TCHAR* SourceString = GetData(Source);
			uint8* TargetString = static_cast<uint8*>(Target.ElementStorage);
			for (uint32 It = 0, EndIt = StringLength + 1; It != EndIt; ++It)
			{
				TargetString[It] = SourceString[It] & 0xFF;
			}
		}
	}
}

void FStringNetSerializerBase::Dequantize(FNetSerializationContext& Context, const FNetDequantizeArgs& Args, FString& Target)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	if (Source.bIsEncoded)
	{
		const uint32 SourceLen = Source.ElementCount;
		TArray<TCHAR, TInlineAllocator<4096U/sizeof(TCHAR)>> TempString;
		TempString.AddUninitialized(FStringNetSerializerUtils::TStringCodec<WIDECHAR>::GetSafeDecodedBufferLength(SourceLen));

		uint32 OutLength = 0;
		if (!FStringNetSerializerUtils::TStringCodec<WIDECHAR>::Decode(TempString.GetData(), TempString.Num(), static_cast<uint8*>(Source.ElementStorage), SourceLen, OutLength))
		{
			Target.Empty();
			Context.SetError(GNetError_CorruptString);
			return;
		}

		if (OutLength == 0 || TempString.GetData()[OutLength - 1] != 0)
		{
			OutLength += 1U;
		}

		Target = FString::ConstructFromPtrSize(TempString.GetData(), int32(OutLength - 1U));
	}
	else
	{
		Target = FString::ConstructFromPtrSize(static_cast<ANSICHAR*>(Source.ElementStorage), (Source.ElementCount > 0U ? Source.ElementCount - 1U : 0U));
	}
}

bool FStringNetSerializerBase::IsQuantizedEqual(FNetSerializationContext&, const FNetIsEqualArgs& Args)
{
	const QuantizedType& Value0 = *reinterpret_cast<const QuantizedType*>(Args.Source0);
	const QuantizedType& Value1 = *reinterpret_cast<const QuantizedType*>(Args.Source1);
	if ((Value0.bIsEncoded != Value1.bIsEncoded) | (Value0.ElementCount != Value1.ElementCount))
	{
		return false;
	}

	const bool bIsEqual = FMemory::Memcmp(Value0.ElementStorage, Value1.ElementStorage, Value0.ElementCount) == 0;
	return bIsEqual;
}

bool FStringNetSerializerBase::Validate(FNetSerializationContext&, const FNetValidateArgs&, const FString& Source)
{
	if (FStringNetSerializerUtils::TStringCodec<TCHAR>::GetSafeEncodedBufferLength(Source.Len() + 1U) > MaxStringBytes)
	{
		return false;
	}

	return true;
}

void FByteStringNetSerializerBase::Serialize(FNetSerializationContext& Context, const FNetSerializeArgs& Args)
{
	const QuantizedType& Value = *reinterpret_cast<const QuantizedType*>(Args.Source);

	FNetBitStreamWriter* Writer = Context.GetBitStreamWriter();
	Writer->WriteBits(Value.bIsEightBit, 1U);
	const uint32 ByteCount = (Value.ElementCount > 0 ? Value.ElementCount - 1U : 0U);
	WritePackedUint32(Writer, ByteCount);
	if (ByteCount > 0)
	{
		if (Value.bIsEightBit)
		{
			Writer->WriteBitStream(static_cast<uint32*>(Value.ElementStorage), 0U, ByteCount * 8U);
		}
		else
		{
			WriteAsciiChars(Writer, static_cast<const uint8*>(Value.ElementStorage), ByteCount);
		}
	}
}

void FByteStringNetSerializerBase::Deserialize(FNetSerializationContext& Context, const FNetDeserializeArgs& Args)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	FNetBitStreamReader* Reader = Context.GetBitStreamReader();
	const bool bIsEightBit = Reader->ReadBool();
	const uint32 ByteCount = ReadPackedUint32(Reader);
	if ((ByteCount >= MaxStringBytes) | (bIsEightBit & (ByteCount == 0)))
	{
		Context.SetError(GNetError_ArraySizeTooLarge);
		return;
	}

	Target.bIsEightBit = bIsEightBit;
	FStringNetSerializerUtils::AdjustArraySize<QuantizedType, uint8>(Context, Target, static_cast<uint16>(ByteCount > 0 ? ByteCount + 1U : 0U));
	if (ByteCount > 0)
	{
		uint8* TargetBytes = static_cast<uint8*>(Target.ElementStorage);
		if (bIsEightBit)
		{
			Reader->ReadBitStream(static_cast<uint32*>(Target.ElementStorage), ByteCount * 8U);
		}
		else
		{
			ReadAsciiChars(Reader, TargetBytes, ByteCount);
		}
		TargetBytes[ByteCount] = 0;
	}
}

void FByteStringNetSerializerBase::CloneDynamicState(FNetSerializationContext& Context, const FNetCloneDynamicStateArgs& Args)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	FStringNetSerializerUtils::CloneDynamicState<QuantizedType, uint8>(Context, Target, Source);
}

void FByteStringNetSerializerBase::FreeDynamicState(FNetSerializationContext& Context, const FNetFreeDynamicStateArgs& Args)
{
	QuantizedType& Value = *reinterpret_cast<QuantizedType*>(Args.Source);
	FStringNetSerializerUtils::FreeDynamicState<QuantizedType, uint8>(Context, Value);
}

void FByteStringNetSerializerBase::Quantize(FNetSerializationContext& Context, const FNetQuantizeArgs& Args, TConstArrayView<uint8> Source, const char* SerializerName)
{
	QuantizedType& Target = *reinterpret_cast<QuantizedType*>(Args.Target);

	// Decided from the source alone, so every over-limit string warns even when the context already holds an error.
	const uint32 ByteCount = static_cast<uint32>(Source.Num());
	if (ByteCount + 1U > MaxStringBytes)
	{
		UE_LOGF(LogIris, Warning, "%s: a string of %u bytes is too large to replicate and is not sent. The limit is %u bytes.", SerializerName, ByteCount, MaxStringBytes - 1U);
		Context.SetError(GNetError_ArraySizeTooLarge);
		return;
	}

	FStringNetSerializerUtils::AdjustArraySize<QuantizedType, uint8>(Context, Target, static_cast<uint16>(ByteCount > 0 ? ByteCount + 1U : 0U));

	uint8 CombinedBits = 0;
	if (ByteCount > 0)
	{
		uint8* TargetBytes = static_cast<uint8*>(Target.ElementStorage);
		FMemory::Memcpy(TargetBytes, Source.GetData(), ByteCount);
		TargetBytes[ByteCount] = 0;
		for (const uint8 Byte : Source)
		{
			CombinedBits |= Byte;
		}
	}
	Target.bIsEightBit = (CombinedBits & 0x80U) != 0;
}

bool FByteStringNetSerializerBase::IsQuantizedEqual(FNetSerializationContext&, const FNetIsEqualArgs& Args)
{
	const QuantizedType& Value0 = *reinterpret_cast<const QuantizedType*>(Args.Source0);
	const QuantizedType& Value1 = *reinterpret_cast<const QuantizedType*>(Args.Source1);
	if (Value0.ElementCount != Value1.ElementCount)
	{
		return false;
	}

	return FMemory::Memcmp(Value0.ElementStorage, Value1.ElementStorage, Value0.ElementCount) == 0;
}

TConstArrayView<uint8> FByteStringNetSerializerBase::GetQuantizedBytes(const FNetDequantizeArgs& Args)
{
	const QuantizedType& Source = *reinterpret_cast<const QuantizedType*>(Args.Source);
	return TConstArrayView<uint8>(static_cast<const uint8*>(Source.ElementStorage), Source.ElementCount > 0 ? Source.ElementCount - 1 : 0);
}

bool FByteStringNetSerializerBase::Validate(TConstArrayView<uint8> Source)
{
	return static_cast<uint32>(Source.Num()) + 1U <= MaxStringBytes;
}

}
