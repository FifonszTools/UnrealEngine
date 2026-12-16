// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "GpuScopeNames.h"

#include "CborReader.h"
#include "CborTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/CString.h"
#include "Serialization/MemoryReader.h"

namespace TraceAnalysisCore
{

namespace
{

constexpr int32 MaxDisplayNameLength = 1024;

// Timers whose payload changes almost every frame, or more often. Their scopes are shown by the timer name alone.
const TCHAR* const GpuTimerNameOnlyScopes[] = { TEXT("Frame"), TEXT("MaterialDrawEvent"), TEXT("BitonicSortGPU") };

bool IsTimerNameOnlyScope(const TCHAR* TimerName)
{
	for (const TCHAR* Name : GpuTimerNameOnlyScopes)
	{
		if (FCString::Strcmp(TimerName, Name) == 0)
		{
			return true;
		}
	}
	return false;
}

enum class ECborRead : uint8
{
	Value,
	End,
	Unsupported
};

// A payload and the reader of its values
struct FCborPayloadReader
{
	explicit FCborPayloadReader(TConstArrayView<uint8> InPayload)
		: Payload(InPayload)
		, Archive(InPayload)
		, Reader(&Archive, ECborEndianness::StandardCompliant)
	{
	}

	TConstArrayView<uint8> Payload;
	FMemoryReaderView Archive;
	FCborReader Reader;
};

// True when the next value is a string that says it is longer than the rest of the payload. The reader allocates the
// length a string gives before it reads the string, so such a string is not given to the reader.
bool IsNextStringPastEnd(TConstArrayView<uint8> Payload, int64 Offset)
{
	if (Offset < 0 || Offset >= Payload.Num())
	{
		return false;
	}
	const uint8 Head = Payload[Offset];
	const ECborCode MajorType = static_cast<ECborCode>(Head & (7 << 5));
	const uint8 LengthCode = Head & 0x1F;
	if ((MajorType != ECborCode::ByteString && MajorType != ECborCode::TextString)
		|| LengthCode > static_cast<uint8>(ECborCode::Value_8Bytes))
	{
		return false; // not a string, or a string with no length of its own
	}

	int64 NumLeft = Payload.Num() - Offset - 1;
	uint64 Length = LengthCode;
	if (LengthCode >= static_cast<uint8>(ECborCode::Value_1Byte))
	{
		// The length is in the next 1, 2, 4 or 8 bytes, the high byte first.
		const int32 NumLengthBytes = 1 << (LengthCode - static_cast<uint8>(ECborCode::Value_1Byte));
		if (NumLengthBytes > NumLeft)
		{
			return true;
		}
		Length = 0;
		for (int32 Index = 0; Index < NumLengthBytes; ++Index)
		{
			Length = (Length << 8) | Payload[Offset + 1 + Index];
		}
		NumLeft -= NumLengthBytes;
	}
	return Length > static_cast<uint64>(NumLeft);
}

bool IsCborInteger(const FCborContext& Value)
{
	return Value.MajorType() == ECborCode::Int || Value.MajorType() == ECborCode::Uint;
}

bool IsCborFloat(const FCborContext& Value)
{
	return Value.RawCode() == (ECborCode::Prim | ECborCode::Value_4Bytes);
}

bool IsCborDouble(const FCborContext& Value)
{
	return Value.RawCode() == (ECborCode::Prim | ECborCode::Value_8Bytes);
}

bool IsCborBool(const FCborContext& Value)
{
	const ECborCode Code = Value.RawCode();
	return Code == (ECborCode::Prim | ECborCode::False) || Code == (ECborCode::Prim | ECborCode::True);
}

// The text of a text string or of a byte string
FString GetCborText(const FCborContext& Value)
{
	if (Value.MajorType() == ECborCode::TextString)
	{
		return Value.AsString();
	}
	FString Text;
	Text.AppendChars(Value.AsCString(), static_cast<int32>(Value.AsLength()));
	return Text;
}

// Reads the next value of a payload: an integer, a string, a float, a double or a bool. Unsupported: an array, a map,
// another type no breadcrumb has, a value that goes past the end of the payload, or bytes that are not CBOR.
ECborRead ReadCborValue(FCborPayloadReader& PayloadReader, FCborContext& OutValue)
{
	if (IsNextStringPastEnd(PayloadReader.Payload, PayloadReader.Archive.Tell()))
	{
		return ECborRead::Unsupported;
	}
	FCborReader& Reader = PayloadReader.Reader;
	if (!Reader.ReadNext(OutValue))
	{
		return OutValue.RawCode() == ECborCode::StreamEnd ? ECborRead::End : ECborRead::Unsupported;
	}
	if (Reader.GetArchive()->IsError())
	{
		return ECborRead::Unsupported;
	}
	const bool bSupported = IsCborInteger(OutValue) || OutValue.IsString() || IsCborFloat(OutValue)
		|| IsCborDouble(OutValue) || IsCborBool(OutValue);
	return bSupported ? ECborRead::Value : ECborRead::Unsupported;
}

// The values of a payload, joined by ", ". An empty payload gives no text. False when a value cannot be read.
bool AppendJoinedValues(TConstArrayView<uint8> Payload, FString& OutText)
{
	FCborPayloadReader Reader(Payload);
	FCborContext Value;
	for (int32 Index = 0; true; ++Index)
	{
		const ECborRead Read = ReadCborValue(Reader, Value);
		if (Read != ECborRead::Value)
		{
			return Read == ECborRead::End;
		}
		if (Index > 0)
		{
			OutText += TEXT(", ");
		}
		// An integer above 999,999,999 is written in hexadecimal.
		if (Value.MajorType() == ECborCode::Uint)
		{
			const uint64 Number = Value.AsUInt();
			OutText += Number > 999'999'999ULL
				? FString::Printf(TEXT("0x%llX"), Number)
				: FString::Printf(TEXT("%llu"), Number);
		}
		else if (Value.MajorType() == ECborCode::Int)
		{
			const int64 Number = Value.AsInt();
			OutText += Number > 999'999'999LL
				? FString::Printf(TEXT("0x%llX"), uint64(Number))
				: FString::Printf(TEXT("%lld"), Number);
		}
		else if (Value.IsString())
		{
			OutText += GetCborText(Value);
		}
		else if (IsCborFloat(Value))
		{
			OutText += FString::Printf(TEXT("%f"), Value.AsFloat());
		}
		else if (IsCborDouble(Value))
		{
			OutText += FString::Printf(TEXT("%g"), Value.AsDouble());
		}
		else
		{
			OutText += Value.RawCode() == (ECborCode::Prim | ECborCode::True) ? TEXT("true") : TEXT("false");
		}
	}
}

} // namespace

bool MakeGpuScopeDisplayName(const TCHAR* TimerName, const TCHAR* Format, TConstArrayView<uint8> Payload, FString& OutName)
{
	// The analyzer names every timer, so this is only a guard.
	if (!TimerName)
	{
		TimerName = TEXT("<unknown>");
	}
	if (IsTimerNameOnlyScope(TimerName))
	{
		OutName = TimerName;
		return true;
	}

	FString Values;
	const bool bDecoded = AppendJoinedValues(Payload, Values);

	FString FormatText(Format);
	FormatText.TrimStartInline();
	if (FormatText.StartsWith(TEXT("- ")))
	{
		FormatText.RightChopInline(2);
	}
	// A format that is only one specifier ("%s") says nothing about the value.
	const bool bOnlySpecifier = FormatText.Len() == 2 && FormatText[0] == TEXT('%');

	if (!bDecoded)
	{
		OutName = TimerName;
	}
	else if (!Values.IsEmpty())
	{
		// A timer name that holds a '%' is a format: its values are the whole name.
		OutName = FCString::Strchr(TimerName, TEXT('%')) ? MoveTemp(Values) : FString::Printf(TEXT("%s - %s"), TimerName, *Values);
		if (!FormatText.IsEmpty() && !bOnlySpecifier)
		{
			OutName += FString::Printf(TEXT(" [%s]"), *FormatText);
		}
	}
	else if (!FormatText.IsEmpty())
	{
		OutName = FString::Printf(TEXT("%s - %s"), TimerName, *FormatText);
	}
	else
	{
		OutName = TimerName;
	}

	if (OutName.Len() > MaxDisplayNameLength)
	{
		OutName.LeftInline(MaxDisplayNameLength - 3);
		OutName += TEXT("...");
	}
	return bDecoded;
}

bool ReadGpuDrawValues(TConstArrayView<uint8> Payload, bool bHasLod, FString& OutMaterial, FString& OutMesh, uint32& OutInstances)
{
	FCborPayloadReader Reader(Payload);
	FCborContext Material, Mesh, Lod, Instances, Extra;
	if (ReadCborValue(Reader, Material) != ECborRead::Value || !Material.IsString()
		|| ReadCborValue(Reader, Mesh) != ECborRead::Value || !Mesh.IsString()
		|| (bHasLod && (ReadCborValue(Reader, Lod) != ECborRead::Value || !IsCborInteger(Lod)))
		|| ReadCborValue(Reader, Instances) != ECborRead::Value || !IsCborInteger(Instances)
		|| (Instances.MajorType() == ECborCode::Int && Instances.AsInt() < 0)
		|| ReadCborValue(Reader, Extra) != ECborRead::End)
	{
		return false;
	}

	OutMaterial = GetCborText(Material);
	OutMesh = GetCborText(Mesh);
	const bool bUnsigned = Instances.MajorType() == ECborCode::Uint;
	const uint64 Count = bUnsigned ? Instances.AsUInt() : static_cast<uint64>(Instances.AsInt());
	OutInstances = static_cast<uint32>(FMath::Min<uint64>(Count, MAX_uint32));
	return true;
}

} // namespace TraceAnalysisCore
