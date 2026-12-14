// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TestByteStringNetSerializers.h"
#include "Tests/ReplicationSystem/NetBlob/NetBlobTestFixture.h"
#include "Tests/Serialization/TestNetSerializerFixture.h"
#include "Iris/Core/IrisLog.h"
#include "Iris/ReplicationSystem/ReplicationFragmentUtil.h"
#include "Iris/ReplicationState/PropertyNetSerializerInfoRegistry.h"
#include "Iris/ReplicationState/ReplicationStateDescriptor.h"
#include "Iris/ReplicationState/ReplicationStateDescriptorBuilder.h"
#include "Iris/Serialization/InternalNetSerializers.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamUtil.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetErrorContext.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/Serialization/StringNetSerializers.h"
#include "UObject/AnsiStrProperty.h"
#include "UObject/Utf8StrProperty.h"
#include "UObject/VerseStringProperty.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Net/UnrealNetwork.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TestByteStringNetSerializers)

UTestByteStringNetSerializers_TestObject::UTestByteStringNetSerializers_TestObject()
: UReplicatedTestObject()
{
}

void UTestByteStringNetSerializers_TestObject::GetLifetimeReplicatedProps(TArray<class FLifetimeProperty>& OutLifetimeProps) const
{
	FDoRepLifetimeParams Params;
	Params.bIsPushBased = false;

	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, String, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, StringArray, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, Utf8String, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, AnsiString, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, Struct, Params);
	DOREPLIFETIME_WITH_PARAMS_FAST(UTestByteStringNetSerializers_TestObject, Counter, Params);
}

void UTestByteStringNetSerializers_TestObject::RegisterReplicationFragments(UE::Net::FFragmentRegistrationContext& Context, UE::Net::EFragmentRegistrationFlags RegistrationFlags)
{
	UE::Net::FReplicationFragmentUtil::CreateAndRegisterFragmentsForObject(this, Context, RegistrationFlags);
}

namespace UE::Net::Private
{

template<typename StringType>
struct TByteStringTestTraits;

template<>
struct TByteStringTestTraits<FUtf8String>
{
	typedef FUtf8StringNetSerializerConfig ConfigType;

	static const FNetSerializer& GetSerializer()
	{
		return UE_NET_GET_SERIALIZER(FUtf8StringNetSerializer);
	}

	static FUtf8String MakeString(const char* Bytes, int32 ByteCount)
	{
		return FUtf8String::ConstructFromPtrSize(reinterpret_cast<const UTF8CHAR*>(Bytes), ByteCount);
	}
};

template<>
struct TByteStringTestTraits<FAnsiString>
{
	typedef FAnsiStringNetSerializerConfig ConfigType;

	static const FNetSerializer& GetSerializer()
	{
		return UE_NET_GET_SERIALIZER(FAnsiStringNetSerializer);
	}

	static FAnsiString MakeString(const char* Bytes, int32 ByteCount)
	{
		return FAnsiString::ConstructFromPtrSize(reinterpret_cast<const ANSICHAR*>(Bytes), ByteCount);
	}
};

template<>
struct TByteStringTestTraits<Verse::FNativeString>
{
	typedef FVerseStringNetSerializerConfig ConfigType;

	static const FNetSerializer& GetSerializer()
	{
		return UE_NET_GET_SERIALIZER(FVerseStringNetSerializer);
	}

	static Verse::FNativeString MakeString(const char* Bytes, int32 ByteCount)
	{
		return Verse::FNativeString(FUtf8String::ConstructFromPtrSize(reinterpret_cast<const UTF8CHAR*>(Bytes), ByteCount));
	}
};

template<typename StringType>
static StringType MakeByteString(const char* Bytes, int32 ByteCount)
{
	return TByteStringTestTraits<StringType>::MakeString(Bytes, ByteCount);
}

template<typename StringType>
static StringType MakeByteString(const char* Bytes)
{
	return MakeByteString<StringType>(Bytes, FCStringAnsi::Strlen(Bytes));
}

template<typename StringType>
static StringType MakeRepeatedByteString(const char* Unit, int32 Count)
{
	const int32 UnitByteCount = FCStringAnsi::Strlen(Unit);
	TArray<char> Bytes;
	Bytes.Reserve(UnitByteCount * Count);
	for (int32 It = 0; It < Count; ++It)
	{
		Bytes.Append(Unit, UnitByteCount);
	}
	return MakeByteString<StringType>(Bytes.GetData(), Bytes.Num());
}

/** Byte compare. FUtf8String and FAnsiString compare without case in operator==. */
template<typename StringType>
static bool HasSameBytes(const StringType& Value, const char* Bytes, int32 ByteCount)
{
	return (Value.Len() == ByteCount) && ((ByteCount == 0) || (FMemory::Memcmp(GetData(Value), Bytes, ByteCount) == 0));
}

template<typename StringType>
static bool HasSameBytes(const StringType& Value0, const StringType& Value1)
{
	return HasSameBytes(Value0, reinterpret_cast<const char*>(GetData(Value1)), Value1.Len());
}

template<typename StringType>
static FString ToHex(const StringType& Value)
{
	FString Hex;
	const uint8* Data = reinterpret_cast<const uint8*>(GetData(Value));
	for (int32 It = 0; It < Value.Len(); ++It)
	{
		Hex += FString::Printf(TEXT("%02X "), Data[It]);
	}
	return Hex;
}

static uint32 GetPackedUint32BitCount(uint32 Value)
{
	alignas(16) uint8 Buffer[16] = {};
	FNetBitStreamWriter CountWriter;
	CountWriter.InitBytes(Buffer, sizeof(Buffer));
	WritePackedUint32(&CountWriter, Value);
	CountWriter.CommitWrites();
	return CountWriter.GetPosBits();
}

/** Cases shared by the UTF-8, ANSI and Verse string serializers. */
template<typename StringType>
class TTestByteStringNetSerializer : public FTestNetSerializerFixture
{
public:
	typedef TByteStringTestTraits<StringType> Traits;

	TTestByteStringNetSerializer() : FTestNetSerializerFixture(Traits::GetSerializer()) {}

protected:
	struct FRoundTripResult
	{
		StringType Value;
		FName QuantizeError;
		FName DeserializeError;
		FName DequantizeError;
		uint32 BitCount = 0;
	};

	FRoundTripResult RoundTrip(const StringType& Source);
	bool QuantizeValue(const StringType& Source, uint8* QuantizedState);
	void FreeValue(uint8* QuantizedState);

	void RunRoundTrip();
	void RunBitCount();
	void RunIsEqual();
	void RunCloneDynamicState();
	void RunSerializeDelta();
	void RunValidateLimit();
	void RunLimit();
	void RunOverLimitKeepsState();
	void RunEmbeddedNull();
	void RunBytesAreNotValidated();
	void RunDeserializeRejectsBadByteCount();

	typename Traits::ConfigType SerializerConfig;
	TArray<uint8> LargeBitStreamBuffer;
};

template<typename StringType>
typename TTestByteStringNetSerializer<StringType>::FRoundTripResult TTestByteStringNetSerializer<StringType>::RoundTrip(const StringType& Source)
{
	FRoundTripResult Result;
	LargeBitStreamBuffer.Reset();
	LargeBitStreamBuffer.SetNumZeroed(128 * 1024);
	alignas(16) uint8 QuantizedState[2][64] = {};

	FNetBitStreamWriter LocalWriter;
	FNetBitStreamReader LocalReader;
	LocalWriter.InitBytes(LargeBitStreamBuffer.GetData(), LargeBitStreamBuffer.Num());
	FNetSerializationContext LocalContext(&LocalReader, &LocalWriter);

	FNetQuantizeArgs QuantizeArgs = {};
	QuantizeArgs.Version = 0;
	QuantizeArgs.NetSerializerConfig = &SerializerConfig;
	QuantizeArgs.Source = NetSerializerValuePointer(&Source);
	QuantizeArgs.Target = NetSerializerValuePointer(QuantizedState[0]);
	Serializer.Quantize(LocalContext, QuantizeArgs);
	Result.QuantizeError = LocalContext.GetError();

	if (!LocalContext.HasError())
	{
		FNetSerializeArgs SerializeArgs = {};
		SerializeArgs.Version = 0;
		SerializeArgs.NetSerializerConfig = &SerializerConfig;
		SerializeArgs.Source = NetSerializerValuePointer(QuantizedState[0]);
		Serializer.Serialize(LocalContext, SerializeArgs);
		LocalWriter.CommitWrites();
		Result.BitCount = LocalWriter.GetPosBits();

		FNetBitStreamReader ReceiveReader;
		ReceiveReader.InitBits(LargeBitStreamBuffer.GetData(), LocalWriter.GetPosBits());
		FNetSerializationContext ReceiveContext(&ReceiveReader, &LocalWriter);

		FNetDeserializeArgs DeserializeArgs = {};
		DeserializeArgs.Version = 0;
		DeserializeArgs.NetSerializerConfig = &SerializerConfig;
		DeserializeArgs.Target = NetSerializerValuePointer(QuantizedState[1]);
		Serializer.Deserialize(ReceiveContext, DeserializeArgs);
		Result.DeserializeError = ReceiveContext.GetError();

		if (!ReceiveContext.HasError())
		{
			StringType Target;
			FNetDequantizeArgs DequantizeArgs = {};
			DequantizeArgs.Version = 0;
			DequantizeArgs.NetSerializerConfig = &SerializerConfig;
			DequantizeArgs.Source = NetSerializerValuePointer(QuantizedState[1]);
			DequantizeArgs.Target = NetSerializerValuePointer(&Target);
			Serializer.Dequantize(ReceiveContext, DequantizeArgs);
			Result.DequantizeError = ReceiveContext.GetError();
			Result.Value = MoveTemp(Target);
		}
	}

	FNetFreeDynamicStateArgs FreeArgs = {};
	FreeArgs.Version = 0;
	FreeArgs.NetSerializerConfig = &SerializerConfig;
	for (uint8* State : {QuantizedState[0], QuantizedState[1]})
	{
		FreeArgs.Source = NetSerializerValuePointer(State);
		Serializer.FreeDynamicState(LocalContext, FreeArgs);
	}

	return Result;
}

template<typename StringType>
bool TTestByteStringNetSerializer<StringType>::QuantizeValue(const StringType& Source, uint8* QuantizedState)
{
	FNetQuantizeArgs QuantizeArgs = {};
	QuantizeArgs.Version = 0;
	QuantizeArgs.NetSerializerConfig = &SerializerConfig;
	QuantizeArgs.Source = NetSerializerValuePointer(&Source);
	QuantizeArgs.Target = NetSerializerValuePointer(QuantizedState);
	Serializer.Quantize(Context, QuantizeArgs);
	return !Context.HasError();
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::FreeValue(uint8* QuantizedState)
{
	FNetFreeDynamicStateArgs FreeArgs = {};
	FreeArgs.Version = 0;
	FreeArgs.NetSerializerConfig = &SerializerConfig;
	FreeArgs.Source = NetSerializerValuePointer(QuantizedState);
	Serializer.FreeDynamicState(Context, FreeArgs);
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunRoundTrip()
{
	const StringType Values[] =
	{
		MakeByteString<StringType>(""),
		MakeByteString<StringType>("Just a regular ASCII string"),
		MakeByteString<StringType>("\xc3\xa9t\xc3\xa9"),
		MakeByteString<StringType>("\xe2\x82\xac 10"),
		MakeByteString<StringType>("\xf0\x9f\x98\x86\xf0\x9f\x80\x9c"),
		MakeRepeatedByteString<StringType>("0123456789", 1000),
		MakeRepeatedByteString<StringType>("\xc3\xa9", 5000),
	};

	for (const StringType& Value : Values)
	{
		const FRoundTripResult Result = RoundTrip(Value);
		UE_NET_ASSERT_TRUE_MSG((Result.QuantizeError.IsNone() && Result.DeserializeError.IsNone() && Result.DequantizeError.IsNone()), FString::Printf(TEXT("Round trip of a string of %d bytes reported an error."), Value.Len()));
		UE_NET_ASSERT_TRUE_MSG(HasSameBytes(Result.Value, Value), FString::Printf(TEXT("Round trip of a string of %d bytes returned %d bytes."), Value.Len(), Result.Value.Len()));
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunBitCount()
{
	constexpr int32 ByteCount = 100;
	const uint32 HeaderBitCount = 1U + GetPackedUint32BitCount(ByteCount);

	const FRoundTripResult SevenBitResult = RoundTrip(MakeRepeatedByteString<StringType>("a", ByteCount));
	UE_NET_ASSERT_TRUE(SevenBitResult.QuantizeError.IsNone());
	UE_NET_ASSERT_EQ(SevenBitResult.BitCount, HeaderBitCount + 7U * ByteCount);

	// One byte with the high bit set sends the whole string as 8-bit bytes.
	TArray<char> Bytes;
	Bytes.Init('a', ByteCount);
	Bytes.Last() = '\xe9';
	const StringType OneHighByte = MakeByteString<StringType>(Bytes.GetData(), Bytes.Num());
	const FRoundTripResult EightBitResult = RoundTrip(OneHighByte);
	UE_NET_ASSERT_TRUE(EightBitResult.QuantizeError.IsNone());
	UE_NET_ASSERT_EQ(EightBitResult.BitCount, HeaderBitCount + 8U * ByteCount);
	UE_NET_ASSERT_TRUE(HasSameBytes(EightBitResult.Value, OneHighByte));
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunIsEqual()
{
	const StringType Lower = MakeByteString<StringType>("byte string \xc3\xa9");
	const StringType LowerCopy = MakeByteString<StringType>("byte string \xc3\xa9");
	const StringType Upper = MakeByteString<StringType>("Byte String \xc3\xa9");
	const StringType NullThenB = MakeByteString<StringType>("a\0b", 3);
	const StringType NullThenC = MakeByteString<StringType>("a\0c", 3);
	for (const bool bQuantize : {true, false})
	{
		UE_NET_ASSERT_TRUE(TestIsEqual(SerializerConfig, NetSerializerValuePointer(&Lower), NetSerializerValuePointer(&LowerCopy), true, bQuantize));
		UE_NET_ASSERT_TRUE(TestIsEqual(SerializerConfig, NetSerializerValuePointer(&Lower), NetSerializerValuePointer(&Upper), false, bQuantize));
		UE_NET_ASSERT_TRUE(TestIsEqual(SerializerConfig, NetSerializerValuePointer(&NullThenB), NetSerializerValuePointer(&NullThenC), false, bQuantize));
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunCloneDynamicState()
{
	const StringType Values[] = {MakeByteString<StringType>(""), MakeByteString<StringType>("ascii"), MakeByteString<StringType>("\xe2\x82\xac")};
	for (const StringType& Value : Values)
	{
		UE_NET_ASSERT_TRUE(TestCloneDynamicState(SerializerConfig, NetSerializerValuePointer(&Value)));
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunSerializeDelta()
{
	const StringType Previous = MakeByteString<StringType>("previous value");
	const StringType Changed = MakeByteString<StringType>("changed value \xe2\x82\xac");
	UE_NET_ASSERT_TRUE(TestSerializeDelta(SerializerConfig, NetSerializerValuePointer(&Changed), NetSerializerValuePointer(&Previous)));
	UE_NET_ASSERT_TRUE(TestSerializeDelta(SerializerConfig, NetSerializerValuePointer(&Previous), NetSerializerValuePointer(&Previous)));

	alignas(16) uint8 QuantizedState[2][64] = {};
	UE_NET_ASSERT_TRUE(QuantizeValue(Previous, QuantizedState[0]));
	UE_NET_ASSERT_TRUE(QuantizeValue(Previous, QuantizedState[1]));
	ON_SCOPE_EXIT
	{
		FreeValue(QuantizedState[0]);
		FreeValue(QuantizedState[1]);
	};

	Writer.InitBytes(BitStreamBuffer, sizeof(BitStreamBuffer));
	FNetSerializeDeltaArgs SerializeDeltaArgs = {};
	SerializeDeltaArgs.Version = 0;
	SerializeDeltaArgs.NetSerializerConfig = &SerializerConfig;
	SerializeDeltaArgs.Source = NetSerializerValuePointer(QuantizedState[0]);
	SerializeDeltaArgs.Prev = NetSerializerValuePointer(QuantizedState[1]);
	Serializer.SerializeDelta(Context, SerializeDeltaArgs);
	Writer.CommitWrites();
	UE_NET_ASSERT_EQ(Writer.GetPosBits(), 1U);
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunValidateLimit()
{
	for (const char* Unit : {"a", "\xe9"})
	{
		const StringType AtLimit = MakeRepeatedByteString<StringType>(Unit, 65534);
		const StringType OverLimit = MakeRepeatedByteString<StringType>(Unit, 65535);
		UE_NET_ASSERT_TRUE(TestValidate(SerializerConfig, NetSerializerValuePointer(&AtLimit), true));
		UE_NET_ASSERT_TRUE(TestValidate(SerializerConfig, NetSerializerValuePointer(&OverLimit), false));
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunLimit()
{
	for (const char* Unit : {"a", "\xe9"})
	{
		const StringType Longest = MakeRepeatedByteString<StringType>(Unit, 65534);
		const FRoundTripResult LongestResult = RoundTrip(Longest);
		UE_NET_ASSERT_TRUE(LongestResult.QuantizeError.IsNone());
		UE_NET_ASSERT_TRUE(LongestResult.DeserializeError.IsNone());
		UE_NET_ASSERT_TRUE(HasSameBytes(LongestResult.Value, Longest));

		const StringType OneMore = MakeRepeatedByteString<StringType>(Unit, 65535);
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIris, ELogVerbosity::Error);
		const FRoundTripResult OneMoreResult = RoundTrip(OneMore);
		UE_NET_ASSERT_TRUE(OneMoreResult.QuantizeError == GNetError_ArraySizeTooLarge);
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunOverLimitKeepsState()
{
	alignas(16) uint8 QuantizedState[2][64] = {};
	alignas(16) const uint8 ZeroedState[64] = {};
	ON_SCOPE_EXIT
	{
		FreeValue(QuantizedState[0]);
		FreeValue(QuantizedState[1]);
	};

	UE_NET_ASSERT_TRUE(QuantizeValue(MakeByteString<StringType>("before"), QuantizedState[0]));
	alignas(16) uint8 StateBefore[64];
	FMemory::Memcpy(StateBefore, QuantizedState[0], sizeof(StateBefore));

	const StringType OverLimit = MakeRepeatedByteString<StringType>("\xe9", 65535);
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIris, ELogVerbosity::Error);
		UE_NET_ASSERT_FALSE(QuantizeValue(OverLimit, QuantizedState[0]));
		UE_NET_ASSERT_FALSE(QuantizeValue(OverLimit, QuantizedState[1]));
	}

	UE_NET_ASSERT_TRUE(Context.GetError() == GNetError_ArraySizeTooLarge);
	UE_NET_ASSERT_EQ(FMemory::Memcmp(QuantizedState[0], StateBefore, sizeof(StateBefore)), 0);
	UE_NET_ASSERT_EQ(FMemory::Memcmp(QuantizedState[1], ZeroedState, sizeof(ZeroedState)), 0);
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunEmbeddedNull()
{
	const char SevenBitInner[] = {'a', '\0', 'b'};
	const char SevenBitTrailing[] = {'a', 'b', '\0'};
	const char EightBitInner[] = {'\xc3', '\xa9', '\0', 'b'};
	const char EightBitTrailing[] = {'\xc3', '\xa9', 'b', '\0'};
	const TPair<const char*, int32> Inputs[] = {{SevenBitInner, 3}, {SevenBitTrailing, 3}, {EightBitInner, 4}, {EightBitTrailing, 4}};
	for (const TPair<const char*, int32>& Input : Inputs)
	{
		const StringType Value = MakeByteString<StringType>(Input.Key, Input.Value);
		UE_NET_ASSERT_EQ(Value.Len(), Input.Value);
		const FRoundTripResult Result = RoundTrip(Value);
		UE_NET_ASSERT_TRUE((Result.QuantizeError.IsNone() && Result.DeserializeError.IsNone() && Result.DequantizeError.IsNone()));
		UE_NET_ASSERT_TRUE_MSG(HasSameBytes(Result.Value, Input.Key, Input.Value), FString::Printf(TEXT("Sent %s, received %s"), *ToHex(Value), *ToHex(Result.Value)));
	}
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunBytesAreNotValidated()
{
	// None of these is valid UTF-8. They must arrive unchanged.
	const char HighBytes[] = {'\xff', '\xfe'};
	const char CutOff[] = {'a', '\xe2', '\x82'};
	const char Overlong[] = {'\xc0', '\x80'};
	const TPair<const char*, int32> Inputs[] = {{HighBytes, 2}, {CutOff, 3}, {Overlong, 2}};
	for (const TPair<const char*, int32>& Input : Inputs)
	{
		const StringType Value = MakeByteString<StringType>(Input.Key, Input.Value);
		const FRoundTripResult Result = RoundTrip(Value);
		UE_NET_ASSERT_TRUE((Result.QuantizeError.IsNone() && Result.DeserializeError.IsNone() && Result.DequantizeError.IsNone()));
		UE_NET_ASSERT_TRUE_MSG(HasSameBytes(Result.Value, Input.Key, Input.Value), FString::Printf(TEXT("Sent %s, received %s"), *ToHex(Value), *ToHex(Result.Value)));
	}

	const char FirstBytes[] = {'x', '\xff'};
	const char SecondBytes[] = {'x', '\xfe'};
	const StringType First = MakeByteString<StringType>(FirstBytes, 2);
	const StringType Second = MakeByteString<StringType>(SecondBytes, 2);
	UE_NET_ASSERT_TRUE(TestIsEqual(SerializerConfig, NetSerializerValuePointer(&First), NetSerializerValuePointer(&Second), false, false));
	UE_NET_ASSERT_TRUE(TestIsEqual(SerializerConfig, NetSerializerValuePointer(&First), NetSerializerValuePointer(&Second), false, true));
}

template<typename StringType>
void TTestByteStringNetSerializer<StringType>::RunDeserializeRejectsBadByteCount()
{
	const TPair<uint32, uint32> Cases[] = {{0U, 65535U}, {1U, 65535U}, {0U, 0xFFFFFFFFU}, {1U, 0U}};
	for (const TPair<uint32, uint32>& Case : Cases)
	{
		const uint32 bIsEightBit = Case.Key;
		const uint32 ByteCount = Case.Value;

		Writer.InitBytes(BitStreamBuffer, sizeof(BitStreamBuffer));
		Writer.WriteBits(bIsEightBit, 1U);
		WritePackedUint32(&Writer, ByteCount);
		Writer.CommitWrites();
		UE_NET_ASSERT_FALSE(Writer.IsOverflown());

		// A reader per case: InitBits() doesn't clear the overflow that raising the error sets.
		FNetBitStreamReader CaseReader;
		CaseReader.InitBits(BitStreamBuffer, Writer.GetPosBits());
		FNetSerializationContext CaseContext(&CaseReader, &Writer);

		FNetDeserializeArgs DeserializeArgs = {};
		DeserializeArgs.Version = 0;
		DeserializeArgs.NetSerializerConfig = &SerializerConfig;
		DeserializeArgs.Target = NetSerializerValuePointer(QuantizedBuffer[1]);
		Serializer.Deserialize(CaseContext, DeserializeArgs);

		UE_NET_ASSERT_TRUE_MSG(CaseContext.GetError() == GNetError_ArraySizeTooLarge, FString::Printf(TEXT("Expected an 8-bit flag of %u with a byte count of %u to be rejected."), bIsEightBit, ByteCount));
	}
}

class FTestUtf8StringNetSerializer : public TTestByteStringNetSerializer<FUtf8String>
{
};

class FTestAnsiStringNetSerializer : public TTestByteStringNetSerializer<FAnsiString>
{
};

class FTestVerseStringNetSerializer : public TTestByteStringNetSerializer<Verse::FNativeString>
{
};

#define UE_NET_IMPLEMENT_BYTE_STRING_TESTS(FixtureName) \
	UE_NET_TEST_FIXTURE(FixtureName, TestRoundTrip) { RunRoundTrip(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestBitCount) { RunBitCount(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestIsEqual) { RunIsEqual(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestCloneDynamicState) { RunCloneDynamicState(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestSerializeDelta) { RunSerializeDelta(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestValidateLimit) { RunValidateLimit(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestLimit) { RunLimit(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestOverLimitKeepsState) { RunOverLimitKeepsState(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestEmbeddedNull) { RunEmbeddedNull(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestBytesAreNotValidated) { RunBytesAreNotValidated(); } \
	UE_NET_TEST_FIXTURE(FixtureName, TestDeserializeRejectsBadByteCount) { RunDeserializeRejectsBadByteCount(); }

UE_NET_IMPLEMENT_BYTE_STRING_TESTS(FTestUtf8StringNetSerializer)
UE_NET_IMPLEMENT_BYTE_STRING_TESTS(FTestAnsiStringNetSerializer)
UE_NET_IMPLEMENT_BYTE_STRING_TESTS(FTestVerseStringNetSerializer)

#undef UE_NET_IMPLEMENT_BYTE_STRING_TESTS

class FTestByteStringNetSerializersReplicationFixture : public FNetBlobTestFixture
{
protected:
	virtual void SetUp() override
	{
		// The tests run with the native Verse serializer whatever the process started with, unless they turn it off.
		NativeVerseStringNetSerializer.Emplace(UseNativeVerseStringNetSerializerName, true, "ByteStringNetSerializersFixture");

		const FNetBlobHandlerDefinition NetBlobHandlerDefinitions[] =
		{
			{TEXT("PartialNetObjectAttachmentHandler"),},
			{TEXT("NetObjectBlobHandler"),},
		};
		AddNetBlobHandlerDefinitions(NetBlobHandlerDefinitions, UE_ARRAY_COUNT(NetBlobHandlerDefinitions));
		FNetBlobTestFixture::SetUp();
	}

	virtual void TearDown() override
	{
		FNetBlobTestFixture::TearDown();
		NativeVerseStringNetSerializer.Reset();
	}

	/** Turn it off for a scope before the descriptors are built: a class gets its descriptors when its first object is created. */
	static constexpr const TCHAR* UseNativeVerseStringNetSerializerName = TEXT("net.Iris.UseNativeVerseStringNetSerializer");

	static const FProperty* FindVerseStringProperty()
	{
		return UTestByteStringNetSerializers_TestObject::StaticClass()->FindPropertyByName(TEXT("String"));
	}

	/** The serializer of the descriptor member built from the named property, or nullptr if no member has that property. */
	static const FNetSerializer* FindMemberSerializer(const FReplicationStateDescriptor& Descriptor, const TCHAR* PropertyName)
	{
		for (uint32 MemberIt = 0; MemberIt < Descriptor.MemberCount; ++MemberIt)
		{
			const FProperty* Property = Descriptor.MemberProperties[MemberIt];
			if (Property != nullptr && Property->GetFName() == FName(PropertyName))
			{
				return Descriptor.MemberSerializerDescriptors[MemberIt].Serializer;
			}
		}
		return nullptr;
	}

	static const FNetSerializer* FindMemberSerializer(const FReplicationStateDescriptorBuilder::FResult& Descriptors, const TCHAR* PropertyName)
	{
		for (const TRefCountPtr<const FReplicationStateDescriptor>& Descriptor : Descriptors)
		{
			if (const FNetSerializer* MemberSerializer = FindMemberSerializer(*Descriptor, PropertyName))
			{
				return MemberSerializer;
			}
		}
		return nullptr;
	}

	static bool HasSameStrings(const UTestByteStringNetSerializers_TestObject* Object0, const UTestByteStringNetSerializers_TestObject* Object1)
	{
		return (Object0->String == Object1->String) && HasSameBytes(Object0->Utf8String, Object1->Utf8String) && HasSameBytes(Object0->AnsiString, Object1->AnsiString);
	}

	/** A state larger than a packet is split over several sends, so send until the client has the server's strings or the send limit is reached. */
	UTestByteStringNetSerializers_TestObject* SendUntilStringsArrive(const UTestByteStringNetSerializers_TestObject* ServerObject, FReplicationSystemTestClient* Client, TArrayView<FReplicationSystemTestClient* const> SendClients)
	{
		constexpr int32 MaxSendCount = 64;
		for (int32 SendIt = 0; SendIt < MaxSendCount; ++SendIt)
		{
			Server->UpdateAndSend(SendClients);
			UTestByteStringNetSerializers_TestObject* ClientObject = Client->GetObjectAs<UTestByteStringNetSerializers_TestObject>(ServerObject->NetRefHandle);
			if (ClientObject != nullptr && HasSameStrings(ClientObject, ServerObject))
			{
				return ClientObject;
			}
		}
		return Client->GetObjectAs<UTestByteStringNetSerializers_TestObject>(ServerObject->NetRefHandle);
	}

private:
	TOptional<FScopedCVar<bool>> NativeVerseStringNetSerializer;
};

UE_NET_TEST_FIXTURE(FTestByteStringNetSerializersReplicationFixture, TestRegistration)
{
	const UClass* TestClass = UTestByteStringNetSerializers_TestObject::StaticClass();
	const FProperty* VerseProperty = FindVerseStringProperty();
	const FProperty* Utf8Property = TestClass->FindPropertyByName(TEXT("Utf8String"));
	const FProperty* AnsiProperty = TestClass->FindPropertyByName(TEXT("AnsiString"));
	UE_NET_ASSERT_NE(VerseProperty, nullptr);
	UE_NET_ASSERT_NE(Utf8Property, nullptr);
	UE_NET_ASSERT_NE(AnsiProperty, nullptr);
	UE_NET_ASSERT_TRUE(VerseProperty->IsA<FVerseStringProperty>());
	UE_NET_ASSERT_TRUE(Utf8Property->IsA<FUtf8StrProperty>());
	UE_NET_ASSERT_TRUE(AnsiProperty->IsA<FAnsiStrProperty>());

	const TPair<const FProperty*, const FNetSerializer*> Expected[] =
	{
		{VerseProperty, &UE_NET_GET_SERIALIZER(FVerseStringNetSerializer)},
		{Utf8Property, &UE_NET_GET_SERIALIZER(FUtf8StringNetSerializer)},
		{AnsiProperty, &UE_NET_GET_SERIALIZER(FAnsiStringNetSerializer)},
	};
	for (const TPair<const FProperty*, const FNetSerializer*>& Entry : Expected)
	{
		const FPropertyNetSerializerInfo* Info = FPropertyNetSerializerInfoRegistry::FindSerializerInfo(Entry.Key);
		UE_NET_ASSERT_NE(Info, nullptr);
		UE_NET_ASSERT_EQ(Info->GetNetSerializer(Entry.Key), Entry.Value);
	}

	FScopedCVar<bool> NativeVerseStringNetSerializerOff(UseNativeVerseStringNetSerializerName, false);
	const FPropertyNetSerializerInfo* VerseInfoWhenOff = FPropertyNetSerializerInfoRegistry::FindSerializerInfo(VerseProperty);
	UE_NET_ASSERT_NE(VerseInfoWhenOff, nullptr);
	UE_NET_ASSERT_EQ(VerseInfoWhenOff->GetNetSerializer(VerseProperty), &UE_NET_GET_SERIALIZER(FLastResortPropertyNetSerializer));
	UE_NET_ASSERT_EQ(FPropertyNetSerializerInfoRegistry::FindSerializerInfo(Utf8Property)->GetNetSerializer(Utf8Property), &UE_NET_GET_SERIALIZER(FUtf8StringNetSerializer));
	UE_NET_ASSERT_EQ(FPropertyNetSerializerInfoRegistry::FindSerializerInfo(AnsiProperty)->GetNetSerializer(AnsiProperty), &UE_NET_GET_SERIALIZER(FAnsiStringNetSerializer));
}

UE_NET_TEST_FIXTURE(FTestByteStringNetSerializersReplicationFixture, TestStructDescriptor)
{
	for (const bool bUseNativeVerseStringNetSerializer : {true, false})
	{
		FScopedCVar<bool> NativeVerseStringNetSerializerSetting(UseNativeVerseStringNetSerializerName, bUseNativeVerseStringNetSerializer);

		const TRefCountPtr<const FReplicationStateDescriptor> Descriptor = FReplicationStateDescriptorBuilder::CreateDescriptorForStruct(FTestByteStringNetSerializers_Struct::StaticStruct());
		UE_NET_ASSERT_TRUE(Descriptor.IsValid());

		const FNetSerializer* ExpectedVerseSerializer = bUseNativeVerseStringNetSerializer ? &UE_NET_GET_SERIALIZER(FVerseStringNetSerializer) : &UE_NET_GET_SERIALIZER(FLastResortPropertyNetSerializer);
		UE_NET_ASSERT_EQ(FindMemberSerializer(*Descriptor, TEXT("String")), ExpectedVerseSerializer);
		UE_NET_ASSERT_EQ(FindMemberSerializer(*Descriptor, TEXT("Utf8String")), &UE_NET_GET_SERIALIZER(FUtf8StringNetSerializer));
		UE_NET_ASSERT_EQ(FindMemberSerializer(*Descriptor, TEXT("AnsiString")), &UE_NET_GET_SERIALIZER(FAnsiStringNetSerializer));
	}
}

UE_NET_TEST_FIXTURE(FTestByteStringNetSerializersReplicationFixture, TestReplicatedProperty)
{
	FReplicationSystemTestClient* Client = CreateClient();
	UTestByteStringNetSerializers_TestObject* ServerObject = Server->CreateObject<UTestByteStringNetSerializers_TestObject>();

	// Over the 65535 bits the last resort serializer allows, so these arrive only through the native serializers.
	const Verse::FNativeString LongString = MakeRepeatedByteString<Verse::FNativeString>("0123456789", 1000);
	ServerObject->String = LongString;
	ServerObject->Utf8String = MakeRepeatedByteString<FUtf8String>("\xc3\xa9", 5000);
	ServerObject->AnsiString = MakeRepeatedByteString<FAnsiString>("\xe9", 10000);

	ServerObject->StringArray = {MakeByteString<Verse::FNativeString>("first"), MakeByteString<Verse::FNativeString>("\xe2\x82\xac"), MakeByteString<Verse::FNativeString>("")};
	ServerObject->Struct.String = MakeByteString<Verse::FNativeString>("in a struct");
	ServerObject->Struct.OptionalString = MakeByteString<Verse::FNativeString>("in an option");
	ServerObject->Struct.Utf8String = MakeByteString<FUtf8String>("utf-8 \xe2\x82\xac in a struct");
	ServerObject->Struct.AnsiString = MakeByteString<FAnsiString>("ansi \xe9 in a struct");

	UTestByteStringNetSerializers_TestObject* ClientObject = SendUntilStringsArrive(ServerObject, Client, {Client});
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_EQ(ClientObject->String.Len(), 10000);
	UE_NET_ASSERT_TRUE(HasSameStrings(ClientObject, ServerObject));
	UE_NET_ASSERT_TRUE(ClientObject->StringArray == ServerObject->StringArray);
	UE_NET_ASSERT_TRUE(ClientObject->Struct.String == ServerObject->Struct.String);
	UE_NET_ASSERT_TRUE(ClientObject->Struct.OptionalString == ServerObject->Struct.OptionalString);
	UE_NET_ASSERT_TRUE(HasSameBytes(ClientObject->Struct.Utf8String, ServerObject->Struct.Utf8String));
	UE_NET_ASSERT_TRUE(HasSameBytes(ClientObject->Struct.AnsiString, ServerObject->Struct.AnsiString));

	ServerObject->String = MakeByteString<Verse::FNativeString>("changed");
	ServerObject->Utf8String = MakeByteString<FUtf8String>("CHANGED");
	ServerObject->AnsiString = MakeByteString<FAnsiString>("Changed");
	ServerObject->StringArray.Add(MakeByteString<Verse::FNativeString>("grown"));
	ServerObject->Struct.OptionalString.Reset();
	Server->UpdateAndSend({Client});

	UE_NET_ASSERT_TRUE(HasSameStrings(ClientObject, ServerObject));
	UE_NET_ASSERT_EQ(ClientObject->StringArray.Num(), 4);
	UE_NET_ASSERT_TRUE(ClientObject->StringArray == ServerObject->StringArray);
	UE_NET_ASSERT_FALSE(ClientObject->Struct.OptionalString.IsSet());

	// A change of case only must be sent too.
	ServerObject->Utf8String = MakeByteString<FUtf8String>("changed");
	ServerObject->AnsiString = MakeByteString<FAnsiString>("changed");
	Server->UpdateAndSend({Client});
	UE_NET_ASSERT_TRUE(HasSameStrings(ClientObject, ServerObject));

	ServerObject->String = LongString;
	FReplicationSystemTestClient* LateClient = CreateClient();
	UTestByteStringNetSerializers_TestObject* LateClientObject = SendUntilStringsArrive(ServerObject, LateClient, {Client, LateClient});
	UE_NET_ASSERT_NE(LateClientObject, nullptr);
	UE_NET_ASSERT_EQ(LateClientObject->String.Len(), 10000);
	UE_NET_ASSERT_TRUE(HasSameStrings(LateClientObject, ServerObject));
	UE_NET_ASSERT_TRUE(LateClientObject->StringArray == ServerObject->StringArray);
}

UE_NET_TEST_FIXTURE(FTestByteStringNetSerializersReplicationFixture, TestReplicatedPropertyOverLimit)
{
	FReplicationSystemTestClient* Client = CreateClient();
	UTestByteStringNetSerializers_TestObject* ServerObjects[] = {Server->CreateObject<UTestByteStringNetSerializers_TestObject>(), Server->CreateObject<UTestByteStringNetSerializers_TestObject>()};
	for (UTestByteStringNetSerializers_TestObject* ServerObject : ServerObjects)
	{
		ServerObject->String = MakeByteString<Verse::FNativeString>("before");
		ServerObject->Utf8String = MakeByteString<FUtf8String>("before");
	}
	Server->UpdateAndSend({Client});

	UTestByteStringNetSerializers_TestObject* ClientObjects[2] = {};
	for (int32 ObjectIt = 0; ObjectIt < 2; ++ObjectIt)
	{
		ClientObjects[ObjectIt] = Client->GetObjectAs<UTestByteStringNetSerializers_TestObject>(ServerObjects[ObjectIt]->NetRefHandle);
		UE_NET_ASSERT_NE(ClientObjects[ObjectIt], nullptr);
	}

	// Two objects over the limit in one send, so the second is quantized after the first left an error in the shared context.
	ServerObjects[0]->String = MakeRepeatedByteString<Verse::FNativeString>("a", 65535);
	ServerObjects[1]->Utf8String = MakeRepeatedByteString<FUtf8String>("a", 65535);
	for (UTestByteStringNetSerializers_TestObject* ServerObject : ServerObjects)
	{
		++ServerObject->Counter;
	}
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIris, ELogVerbosity::Error);
		Server->UpdateAndSend({Client});
	}

	// Like FString: the server sends nothing for the field and clients keep the previous value. The rest of the object still arrives.
	for (int32 ObjectIt = 0; ObjectIt < 2; ++ObjectIt)
	{
		UE_NET_ASSERT_EQ(ClientObjects[ObjectIt]->Counter, 1);
	}
	UE_NET_ASSERT_TRUE(ClientObjects[0]->String == MakeByteString<Verse::FNativeString>("before"));
	UE_NET_ASSERT_TRUE(HasSameBytes(ClientObjects[1]->Utf8String, MakeByteString<FUtf8String>("before")));

	ServerObjects[0]->String = MakeByteString<Verse::FNativeString>("after");
	ServerObjects[1]->Utf8String = MakeByteString<FUtf8String>("after");
	Server->UpdateAndSend({Client});
	UE_NET_ASSERT_TRUE(ClientObjects[0]->String == ServerObjects[0]->String);
	UE_NET_ASSERT_TRUE(HasSameBytes(ClientObjects[1]->Utf8String, ServerObjects[1]->Utf8String));
}

UE_NET_TEST_FIXTURE(FTestByteStringNetSerializersReplicationFixture, TestReplicatedPropertyWithNativeVerseStringNetSerializerOff)
{
	FScopedCVar<bool> NativeVerseStringNetSerializerOff(UseNativeVerseStringNetSerializerName, false);

	FReplicationStateDescriptorBuilder::FResult Descriptors;
	FReplicationStateDescriptorBuilder::CreateDescriptorsForClass(Descriptors, UTestByteStringNetSerializers_TestObject::StaticClass());
	UE_NET_ASSERT_EQ(FindMemberSerializer(Descriptors, TEXT("String")), &UE_NET_GET_SERIALIZER(FLastResortPropertyNetSerializer));
	UE_NET_ASSERT_EQ(FindMemberSerializer(Descriptors, TEXT("Utf8String")), &UE_NET_GET_SERIALIZER(FUtf8StringNetSerializer));

	FReplicationSystemTestClient* Client = CreateClient();
	UTestByteStringNetSerializers_TestObject* ServerObject = Server->CreateObject<UTestByteStringNetSerializers_TestObject>();
	ServerObject->String = MakeByteString<Verse::FNativeString>("short \xe2\x82\xac");
	Server->UpdateAndSend({Client});

	UTestByteStringNetSerializers_TestObject* ClientObject = Client->GetObjectAs<UTestByteStringNetSerializers_TestObject>(ServerObject->NetRefHandle);
	UE_NET_ASSERT_NE(ClientObject, nullptr);
	UE_NET_ASSERT_TRUE(ClientObject->String == ServerObject->String);
}

}
