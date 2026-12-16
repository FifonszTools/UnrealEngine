// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "HAL/IConsoleManager.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "NetworkAutomationTest.h"
#include "NetworkAutomationTestMacros.h"
#include "MockDataStream.h"
#include "Iris/Core/IrisLog.h"
#include "Iris/DataStream/DataStreamManager.h"
#include "Iris/DataStream/DataStreamDefinitions.h"
#include "Iris/DataStream/DataStreamManager.h"
#include "Iris/PacketControl/PacketNotification.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Tests/ReplicationSystem/ReplicationSystemServerClientTestFixture.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Iris/ReplicationSystem/NetTokenStore.h"
#include "Iris/ReplicationSystem/StringTokenStore.h"
#include "Iris/ReplicationSystem/NetTokenDataStream.h"
#include "Templates/Casts.h"

namespace UE::Net::Private
{

// These test cannot run in parallel with other code accessing data streams, like DataStreamManager and DataStreamDefinitions.
class FTestDataStream : public FNetworkAutomationTestSuiteFixture
{
public:
	FTestDataStream();

	virtual void SetUp() override;
	virtual void TearDown() override;

private:
	class UMyDataStreamDefinitions : public UDataStreamDefinitions
	{
	public:
		void FixupDefinitions() { return UDataStreamDefinitions::FixupDefinitions(); }
	};

	void StoreDataStreamDefinitions();
	void RestoreDataStreamDefinitions();
	void CreateMockDataStreamDefinition(FDataStreamDefinition& Definition, bool bValid);

protected:
	void AddMockDataStreamDefinition(bool bValid = true);
	UMockDataStream* CreateMockStream(const UMockDataStream::FFunctionCallSetup* Setup = nullptr);

	struct FMockStreamSpec
	{
		FName Name;
		bool bIndependent = false;
		FName RateGroup;
		bool bDynamic = false;
		UMockDataStream::FFunctionCallSetup Setup;
	};

	/** Mock streams registered in this order, so with consecutive stream indices. */
	TArray<UMockDataStream*> CreateMockStreams(TConstArrayView<FMockStreamSpec> Specs);

	/**
	 * One BeginWrite, WriteData and EndWrite of the manager in WriteMode at NowSeconds; the packet's record, or nullptr if it wrote nothing.
	 * RoundTripTimeSeconds is the connection's round trip time until AcknowledgeConnectionPacket has measured one.
	 */
	const FDataStreamRecord* WritePacket(EDataStreamWriteMode WriteMode, double NowSeconds, UDataStream::EWriteResult* OutWriteResult = nullptr, float RoundTripTimeSeconds = 0.0f, float PacketLossRatio = 0.0f, float ConnectionMaxBytesPerSecond = 0.0f);
	/** An acknowledgement of a connection packet that took RoundTripSeconds, smoothed into the connection's round trip time as UNetConnection does. */
	void AcknowledgeConnectionPacket(float RoundTripSeconds);
	/**
	 * Count times: the connection measures a round trip of RoundTripSeconds, then an independent packet is written RoundTripSeconds after
	 * InOutNowSeconds and InFlight is delivered. Returns the packet written last, still in flight, or nullptr if a write wrote nothing; InOutNowSeconds is its send time.
	 */
	const FDataStreamRecord* DeliverRoundTrips(const FDataStreamRecord* InFlight, double& InOutNowSeconds, float RoundTripSeconds, int32 Count);
	/**
	 * As DeliverRoundTrips, with a write every FrameSeconds instead of every round trip.
	 * RealFrameSeconds above 0 also advances the wall clock the writes report by that much a frame, for frames that take longer than the game time they advance.
	 */
	const FDataStreamRecord* DeliverFrames(const FDataStreamRecord* InFlight, double& InOutNowSeconds, float FrameSeconds, float RoundTripSeconds, int32 Count, float RealFrameSeconds = 0.0f);
	FNetSerializationContext& CreateDataStreamContext();
	void InitBitStreamReaderFromWriter();

	UDataStreamManager* DataStreamManager;
	double ConnectionSmoothedRoundTripSeconds = 0.0;
	uint32 ConnectionRoundTripSampleCount = 0U;
	/** The wall clock WritePacket reports; 0, unknown, until DeliverFrames advances it. */
	double RealTimeSeconds = 0.0;
	UMyDataStreamDefinitions* DataStreamDefinitions;
	TArray<FDataStreamDefinition>* CurrentDataStreamDefinitions;
	TArray<FDataStreamDefinition> PreviousDataStreamDefinitions;
	bool* PointerToFixupComplete;

	//
	FNetSerializationContext DataStreamContext;
	FNetBitStreamReader BitStreamReader;
	FNetBitStreamWriter BitStreamWriter;
	alignas(16) uint8 BitStreamStorage[2048];
};

FTestMessage& operator<<(FTestMessage& Ar, const UDataStream::EWriteResult WriteResult);

//

UE_NET_TEST_FIXTURE(FTestDataStream, CanCreateDataStream)
{
	constexpr bool bAddValidDefinition = true;
	AddMockDataStreamDefinition(bAddValidDefinition);

	ECreateDataStreamResult Result = DataStreamManager->CreateStream("Mock");
	UE_NET_ASSERT_EQ(unsigned(Result), unsigned(ECreateDataStreamResult::Success));
}

UE_NET_TEST_FIXTURE(FTestDataStream, CannotCreateSameDataStreamTwice)
{
	constexpr bool bAddValidDefinition = true;
	AddMockDataStreamDefinition(bAddValidDefinition);

	DataStreamManager->CreateStream("Mock");
	
	// Suppress Iris internal warning, since we're intentionally creating duplicate streams.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogIris, ELogVerbosity::Fatal);
	ECreateDataStreamResult Result = DataStreamManager->CreateStream("Mock");
	UE_NET_ASSERT_EQ(unsigned(Result), unsigned(ECreateDataStreamResult::Error_Duplicate));
}

UE_NET_TEST_FIXTURE(FTestDataStream, CannotCreateInvalidDataStream)
{
	constexpr bool bAddValidDefinition = false;

	// Suppress Iris internal error, since we're intentionally creating an invalid stream.
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogIris, ELogVerbosity::Fatal);
		AddMockDataStreamDefinition(bAddValidDefinition);
	}

	ECreateDataStreamResult Result = DataStreamManager->CreateStream("Mock");
	UE_NET_ASSERT_EQ(unsigned(Result), unsigned(ECreateDataStreamResult::Error_InvalidDefinition));
}

UE_NET_TEST_FIXTURE(FTestDataStream, DataStreamGetsWriteDataCall)
{
	UMockDataStream::FFunctionCallSetup MockSetup = {};
	MockSetup.WriteDataBitCount = 0;
	MockSetup.WriteDataReturnValue = UDataStream::EWriteResult::NoData;

	UMockDataStream* Mock = CreateMockStream(&MockSetup);

	FNetSerializationContext& Context = CreateDataStreamContext();
	const FDataStreamRecord* Record = nullptr;
	UDataStream::EWriteResult Result = DataStreamManager->WriteData(Context, Record);

	// Make sure WriteData was called.
	{
		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.WriteDataCallCount, 1U);
	}

	// Even though our data stream isn't writing any data doesn't prevent the manager itself from doing so.
	if (Result != UDataStream::EWriteResult::NoData)
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);

		// Our stream didn't write anything so should not be called.
		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.ProcessPacketDeliveryStatusCallCount, 0U);
	}
}

UE_NET_TEST_FIXTURE(FTestDataStream, DataStreamGetsProcessPacketDeliveryStatusCall)
{
	UMockDataStream* Mock = CreateMockStream();

	// Make sure the right records are supplied in the PacketDeliveryStatusCall as well

	const uint32 MagicValues[] = {0x35373931U, 0x32312D, 0x36312D};
	constexpr uint32 MagicValueCount = UE_ARRAY_COUNT(MagicValues);
	const FDataStreamRecord* Records[MagicValueCount] = {};
	for (SIZE_T It = 0, EndIt = MagicValueCount; It != EndIt; ++It)
	{
		FNetSerializationContext& Context = CreateDataStreamContext();

		UMockDataStream::FFunctionCallSetup MockSetup = {};
		MockSetup.WriteDataBitCount = 3;
		MockSetup.WriteDataReturnValue = UDataStream::EWriteResult::Ok;
		MockSetup.WriteDataRecordMagicValue = MagicValues[It];
		Mock->SetFunctionCallSetup(MockSetup);
		UDataStream::EWriteResult Result = DataStreamManager->WriteData(Context, Records[It]);
	}

	// Make sure WriteData was called.
	{
		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.WriteDataCallCount, MagicValueCount);
	}

	for (SIZE_T It = 0, EndIt = MagicValueCount; It != EndIt; ++It)
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Records[It]);
		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.ProcessPacketDeliveryStatusCallCount, uint32(It + 1));
		UE_NET_ASSERT_EQ(CallStatus.ProcessPacketDeliveryStatusMagicValue, MagicValues[It]);
	}
}

UE_NET_TEST_FIXTURE(FTestDataStream, DataStreamGetsReadDataCall)
{
	UMockDataStream::FFunctionCallSetup MockSetup = {};
	MockSetup.WriteDataBitCount = 15;
	MockSetup.WriteDataReturnValue = UDataStream::EWriteResult::Ok;
	MockSetup.ReadDataBitCount = MockSetup.WriteDataBitCount;

	UMockDataStream* Mock = CreateMockStream(&MockSetup);

	FNetSerializationContext& Context = CreateDataStreamContext();
	const FDataStreamRecord* Record = nullptr;
	DataStreamManager->WriteData(Context, Record);

	// Make sure ReadData was called and all bits have been read.
	{
		const uint32 WriterBitStreamPos = Context.GetBitStreamWriter()->GetPosBits();
		InitBitStreamReaderFromWriter();
		DataStreamManager->ReadData(Context);

		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.ReadDataCallCount, 1U);

		UE_NET_ASSERT_FALSE(Context.HasErrorOrOverflow());

		const uint32 ReaderBitStreamPos = Context.GetBitStreamReader()->GetPosBits();
		UE_NET_ASSERT_EQ(WriterBitStreamPos, ReaderBitStreamPos);
	}

	// Cleanup
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, DataStreamGetsUpdateCall)
{
	UMockDataStream::FFunctionCallSetup MockSetup = {};

	UMockDataStream* Mock = CreateMockStream(&MockSetup);

	FNetSerializationContext& Context = CreateDataStreamContext();

	UDataStream::FUpdateParameters DataStreamUpdateParams = { .UpdateType = UDataStream::EUpdateType::PreSendUpdate };
	DataStreamManager->Update(DataStreamUpdateParams);

	// Make sure Update was called
	{
		const UMockDataStream::FFunctionCallStatus& CallStatus = Mock->GetFunctionCallStatus();
		UE_NET_ASSERT_EQ(CallStatus.UpdateCallCount, 1U);		
	}
}

/** The independent stream rate settings the tests below expect, whatever the defaults are. */
class FScopedIndependentRateSettings
{
public:
	static constexpr float InitialBytesPerSecond = 4096.0f;
	static constexpr float BurstSeconds = 0.1f;

private:
	FScopedCVar<const TCHAR*> Enable{TEXT("net.Iris.DataStream.Independent.Enable"), TEXT("1"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> InitialRate{TEXT("net.Iris.DataStream.Independent.InitialBytesPerSecond"), TEXT("4096"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> MinRate{TEXT("net.Iris.DataStream.Independent.MinBytesPerSecond"), TEXT("1024"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> MaxRate{TEXT("net.Iris.DataStream.Independent.MaxBytesPerSecond"), TEXT("65536"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> Increase{TEXT("net.Iris.DataStream.Independent.IncreaseBytesPerSecondPerSecond"), TEXT("1024"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> MildDecrease{TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"), TEXT("0.75"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> SevereDecrease{TEXT("net.Iris.DataStream.Independent.SevereDecreaseFactor"), TEXT("0.5"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> SevereLossRatio{TEXT("net.Iris.DataStream.Independent.SevereLossRatio"), TEXT("0.1"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> BackgroundLossRatio{TEXT("net.Iris.DataStream.Independent.BackgroundLossRatio"), TEXT("0.05"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> SevereRoundTripInflation{TEXT("net.Iris.DataStream.Independent.SevereRoundTripInflation"), TEXT("2"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> CongestionRoundTripInflation{TEXT("net.Iris.DataStream.Independent.CongestionRoundTripInflation"), TEXT("1.25"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> MinCongestionDelay{TEXT("net.Iris.DataStream.Independent.MinCongestionDelaySeconds"), TEXT("0.02"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> FrameTimeAllowance{TEXT("net.Iris.DataStream.Independent.CongestionFrameTimeAllowance"), TEXT("0"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> RoundTripBaseline{TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"), TEXT("10"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> DelayDecreaseStep{TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0.1"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> DelaySustain{TEXT("net.Iris.DataStream.Independent.DelaySustainSeconds"), TEXT("0.5"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> LossSustain{TEXT("net.Iris.DataStream.Independent.LossSustainSeconds"), TEXT("1"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> Burst{TEXT("net.Iris.DataStream.Independent.BurstSeconds"), TEXT("0.1"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> InFlight{TEXT("net.Iris.DataStream.Independent.MaxPacketsInFlight"), TEXT("64"), "IndependentRateSettings"};
	FScopedCVar<const TCHAR*> MinWrite{TEXT("net.Iris.DataStream.Independent.MinWriteBytes"), TEXT("0"), "IndependentRateSettings"};
};

static UMockDataStream::FFunctionCallSetup MakeMockSetup(UDataStream::EWriteResult WriteResult, uint32 BitCount)
{
	UMockDataStream::FFunctionCallSetup Setup = {};
	Setup.WriteDataReturnValue = WriteResult;
	Setup.WriteDataBitCount = BitCount;
	Setup.bWriteDataFillsAvailableBits = BitCount == 0U;
	return Setup;
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamWritesInWhatTheOtherStreamsLeave)
{
	FScopedIndependentRateSettings Settings;

	constexpr uint32 SharedBits = 100U;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)},
		FMockStreamSpec{.Name = "MockShared", .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, SharedBits)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	UDataStream::EWriteResult WriteResult = UDataStream::EWriteResult::NoData;
	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Full, 1.0, &WriteResult);
	UE_NET_ASSERT_NE(Record, nullptr);

	const UMockDataStream::FFunctionCallStatus& Independent = Mocks[0]->GetFunctionCallStatus();
	const UMockDataStream::FFunctionCallStatus& Shared = Mocks[1]->GetFunctionCallStatus();
	// The shared stream, although registered after it, gets the packet first.
	UE_NET_ASSERT_GE(Shared.WriteDataBitsAvailable, Independent.WriteDataBitsAvailable + SharedBits);
	UE_NET_ASSERT_GT(Independent.WriteDataBitsWritten, 0U);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentBitsInLastPacket(), Independent.WriteDataBitsWritten);
	// The independent stream's data doesn't make the other streams' batch longer.
	UE_NET_ASSERT_EQ(unsigned(WriteResult), unsigned(UDataStream::EWriteResult::Ok));

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, StreamsAreReadInTheOrderTheyAreWritten)
{
	FScopedIndependentRateSettings Settings;

	UMockDataStream::FFunctionCallSetup IndependentSetup = MakeMockSetup(UDataStream::EWriteResult::Ok, 0U);
	IndependentSetup.bWriteDataFillsAvailableBits = false;
	IndependentSetup.bWriteDataWritesMagicValue = true;
	IndependentSetup.WriteDataRecordMagicValue = 0x1DE9E9DEU;
	UMockDataStream::FFunctionCallSetup SharedSetup = IndependentSetup;
	SharedSetup.WriteDataRecordMagicValue = 0x5AA5ED00U;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = IndependentSetup},
		FMockStreamSpec{.Name = "MockShared", .Setup = SharedSetup}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Full, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);

	InitBitStreamReaderFromWriter();
	DataStreamManager->ReadData(DataStreamContext);
	UE_NET_ASSERT_FALSE(DataStreamContext.HasErrorOrOverflow());
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().ReadDataMagicValue, IndependentSetup.WriteDataRecordMagicValue);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().ReadDataMagicValue, SharedSetup.WriteDataRecordMagicValue);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamGetsEndWriteWhenTheSharedWriteHasNoData)
{
	FScopedIndependentRateSettings Settings;

	UMockDataStream::FFunctionCallSetup SharedSetup = MakeMockSetup(UDataStream::EWriteResult::Ok, 0U);
	SharedSetup.BeginWriteReturnValue = UDataStream::EWriteResult::NoData;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockShared", .Setup = SharedSetup},
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 64U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);
	WritePacket(EDataStreamWriteMode::Full, 0.5);
	Mocks[1]->ResetFunctionCallStatus();

	// The channel calls EndWrite only after a BeginWrite that reports data.
	for (EDataStreamWriteMode WriteMode : {EDataStreamWriteMode::Full, EDataStreamWriteMode::PostTickDispatch})
	{
		UDataStream::FBeginWriteParameters Params;
		Params.WriteMode = WriteMode;
		Params.CurrentTimeSeconds = 1.0;
		UE_NET_ASSERT_EQ(DataStreamManager->BeginWrite(Params), UDataStream::EWriteResult::NoData);
	}
	const UMockDataStream::FFunctionCallStatus& Status = Mocks[1]->GetFunctionCallStatus();
	UE_NET_ASSERT_EQ(Status.BeginWriteWithDataCallCount, 2U);
	UE_NET_ASSERT_EQ(Status.EndWriteCallCount, 2U);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentPacketsStopAtTheInFlightLimitWithinOneWrite)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MaxInFlight(TEXT("net.Iris.DataStream.Independent.MaxPacketsInFlight"), TEXT("2"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 64U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	UDataStream::FBeginWriteParameters Params;
	Params.WriteMode = EDataStreamWriteMode::Independent;
	Params.CurrentTimeSeconds = 1.0;
	UE_NET_ASSERT_NE(DataStreamManager->BeginWrite(Params), UDataStream::EWriteResult::NoData);
	uint32 PacketsWritten = 0U;
	for (int32 Attempt = 0; Attempt < 5; ++Attempt)
	{
		FNetSerializationContext& Context = CreateDataStreamContext();
		const FDataStreamRecord* Record = nullptr;
		if (DataStreamManager->WriteData(Context, Record) != UDataStream::EWriteResult::NoData)
		{
			++PacketsWritten;
		}
	}
	DataStreamManager->EndWrite();
	UE_NET_ASSERT_EQ(PacketsWritten, 2U);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentSendInfo("MockIndependent")->IndependentPacketsInFlight, 2U);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentPacketHoldsOnlyIndependentStreams)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockShared", .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)},
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 64U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().WriteDataCallCount, 0U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().WriteDataCallCount, 1U);

	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_EQ(SendInfo->IndependentPacketsInFlight, 1U);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentSendInfo("MockShared"), nullptr);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_EQ(SendInfo->IndependentPacketsInFlight, 0U);
	UE_NET_ASSERT_EQ(SendInfo->PacketsDelivered, 1U);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamIsHeldToItsRate)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	// A new rate group starts with one burst of credit.
	const uint32 BurstBits = static_cast<uint32>(FScopedIndependentRateSettings::InitialBytesPerSecond * FScopedIndependentRateSettings::BurstSeconds * 8.0f);
	UDataStream::EWriteResult WriteResult = UDataStream::EWriteResult::NoData;
	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0, &WriteResult);
	UE_NET_ASSERT_NE(Record, nullptr);
	UE_NET_ASSERT_LE(Mocks[0]->GetFunctionCallStatus().WriteDataBitsWritten, BurstBits);
	UE_NET_ASSERT_GE(Mocks[0]->GetFunctionCallStatus().WriteDataBitsWritten, BurstBits - 8U);
	// Held back by its credit, so it gets no more packets now.
	UE_NET_ASSERT_EQ(unsigned(WriteResult), unsigned(UDataStream::EWriteResult::Ok));
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);

	const FDataStreamRecord* Second = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_EQ(Second, nullptr);
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().WriteDataCallCount, 1U);

	// Held back, it earns credit at a higher rate.
	const FDataStreamRecord* Later = WritePacket(EDataStreamWriteMode::Independent, 1.05);
	UE_NET_ASSERT_NE(Later, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_GT(SendInfo->BytesPerSecond, FScopedIndependentRateSettings::InitialBytesPerSecond);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Later);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamsOfARateGroupShareItsRate)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockFirst", .bIndependent = true, .RateGroup = "Group", .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)},
		FMockStreamSpec{.Name = "MockSecond", .bIndependent = true, .RateGroup = "Group", .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)},
		FMockStreamSpec{.Name = "MockOwnGroup", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 3);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);
	// The first stream of the group takes the group's credit; the stream with a group of its own has its own.
	UE_NET_ASSERT_GT(Mocks[0]->GetFunctionCallStatus().WriteDataBitsWritten, 0U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().WriteDataCallCount, 0U);
	UE_NET_ASSERT_GT(Mocks[2]->GetFunctionCallStatus().WriteDataBitsWritten, 0U);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamWritesItsSmallestUnitWhenAnyCreditIsLeft)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MinWrite(TEXT("net.Iris.DataStream.Independent.MinWriteBytes"), TEXT("256"));

	// Like a chunked stream: 200 bytes at a time or nothing.
	UMockDataStream::FFunctionCallSetup ChunkedSetup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 1600U);
	ChunkedSetup.WriteDataMinBitsAvailable = 1600U;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockFirst", .bIndependent = true, .RateGroup = "Group", .Setup = ChunkedSetup},
		FMockStreamSpec{.Name = "MockSecond", .bIndependent = true, .RateGroup = "Group", .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	if (const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0))
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}

	// The next 1/60 s refill of the 4096 B/s rate is under the first stream's 200 bytes; it writes them at once, in debt.
	const uint32 SecondCallsBefore = Mocks[1]->GetFunctionCallStatus().WriteDataCallCount;
	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0 + 1.0 / 60.0);
	UE_NET_ASSERT_NE(Record, nullptr);
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().WriteDataBitsWritten, 1600U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().WriteDataCallCount, SecondCallsBefore);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);

	// The debt is paid back before the group writes again.
	UE_NET_ASSERT_EQ(WritePacket(EDataStreamWriteMode::Independent, 1.0 + 2.0 / 60.0), nullptr);
}

UE_NET_TEST_FIXTURE(FTestDataStream, LostIndependentPacketLowersTheRate)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 64U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Record);

	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_EQ(SendInfo->PacketsLost, 1U);
	UE_NET_ASSERT_LT(SendInfo->BytesPerSecond, FScopedIndependentRateSettings::InitialBytesPerSecond);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentPacketsInFlightAreCapped)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> InFlight(TEXT("net.Iris.DataStream.Independent.MaxPacketsInFlight"), TEXT("2"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	const FDataStreamRecord* First = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	const FDataStreamRecord* Second = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	const FDataStreamRecord* Third = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(First, nullptr);
	UE_NET_ASSERT_NE(Second, nullptr);
	UE_NET_ASSERT_EQ(Third, nullptr);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, First);
	const FDataStreamRecord* AfterAck = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(AfterAck, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Second);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, AfterAck);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamSendsLikeTheOthersWhenDisabled)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> Enable(TEXT("net.Iris.DataStream.Independent.Enable"), TEXT("0"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	UE_NET_ASSERT_EQ(WritePacket(EDataStreamWriteMode::Independent, 1.0), nullptr);

	UDataStream::EWriteResult WriteResult = UDataStream::EWriteResult::NoData;
	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Full, 1.0, &WriteResult);
	UE_NET_ASSERT_NE(Record, nullptr);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentBitsInLastPacket(), 0U);
	UE_NET_ASSERT_EQ(unsigned(WriteResult), unsigned(UDataStream::EWriteResult::HasMoreData));
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, PacketOnlyIndependentStreamsWroteToIsSent)
{
	FScopedIndependentRateSettings Settings;

	// The shared stream reports data in BeginWrite, then writes nothing.
	UMockDataStream::FFunctionCallSetup SharedSetup = {};
	SharedSetup.WriteDataReturnValue = UDataStream::EWriteResult::NoData;
	constexpr uint32 IndependentBits = 40U;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockShared", .Setup = SharedSetup},
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, IndependentBits)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	UDataStream::EWriteResult WriteResult = UDataStream::EWriteResult::NoData;
	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Full, 1.0, &WriteResult);
	UE_NET_ASSERT_NE(Record, nullptr);
	UE_NET_ASSERT_NE(unsigned(WriteResult), unsigned(UDataStream::EWriteResult::NoData));
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentBitsInLastPacket(), IndependentBits);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentPacketIsReadByItsStreams)
{
	FScopedIndependentRateSettings Settings;

	UMockDataStream::FFunctionCallSetup IndependentSetup = MakeMockSetup(UDataStream::EWriteResult::Ok, 0U);
	IndependentSetup.bWriteDataFillsAvailableBits = false;
	IndependentSetup.bWriteDataWritesMagicValue = true;
	IndependentSetup.WriteDataRecordMagicValue = 0x0E1D0E1DU;
	UMockDataStream::FFunctionCallSetup SharedSetup = IndependentSetup;
	SharedSetup.WriteDataRecordMagicValue = 0x5A5A5A5AU;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockShared", .Setup = SharedSetup},
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = IndependentSetup}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);

	InitBitStreamReaderFromWriter();
	DataStreamManager->ReadData(DataStreamContext);
	UE_NET_ASSERT_FALSE(DataStreamContext.HasErrorOrOverflow());
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().ReadDataCallCount, 0U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().ReadDataCallCount, 1U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().ReadDataMagicValue, IndependentSetup.WriteDataRecordMagicValue);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Record);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentPacketsLeaveStreamStateChangesToTheOthers)
{
	FScopedIndependentRateSettings Settings;

	UMockDataStream::FFunctionCallSetup IdleSetup = {};
	IdleSetup.BeginWriteReturnValue = UDataStream::EWriteResult::NoData;
	IdleSetup.WriteDataReturnValue = UDataStream::EWriteResult::NoData;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)},
		FMockStreamSpec{.Name = "MockDynamic", .bDynamic = true, .Setup = IdleSetup}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);
	UE_NET_ASSERT_EQ(unsigned(DataStreamManager->GetStreamState("MockDynamic")), unsigned(UDataStream::EDataStreamState::PendingCreate));

	const FDataStreamRecord* IndependentRecord = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(IndependentRecord, nullptr);
	UE_NET_ASSERT_EQ(unsigned(DataStreamManager->GetStreamState("MockDynamic")), unsigned(UDataStream::EDataStreamState::PendingCreate));

	// The create request goes in the next of the other streams' packets.
	const FDataStreamRecord* StateRecord = WritePacket(EDataStreamWriteMode::Full, 1.0);
	UE_NET_ASSERT_NE(StateRecord, nullptr);
	UE_NET_ASSERT_EQ(unsigned(DataStreamManager->GetStreamState("MockDynamic")), unsigned(UDataStream::EDataStreamState::WaitOnCreateConfirmation));

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, IndependentRecord);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, StateRecord);
}

UE_NET_TEST_FIXTURE(FTestDataStream, PausedIndependentStreamDoesNotWrite)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);
	DataStreamManager->SetSendStatus("MockIndependent", EDataStreamSendStatus::Pause);

	UE_NET_ASSERT_EQ(WritePacket(EDataStreamWriteMode::Independent, 1.0), nullptr);
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().WriteDataCallCount, 0U);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentStreamWithoutCreditIsLeftOutOfSharedPackets)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockShared", .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)},
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 2);

	const FDataStreamRecord* First = WritePacket(EDataStreamWriteMode::Full, 1.0);
	const FDataStreamRecord* Second = WritePacket(EDataStreamWriteMode::Full, 1.0);
	UE_NET_ASSERT_NE(First, nullptr);
	UE_NET_ASSERT_NE(Second, nullptr);
	UE_NET_ASSERT_EQ(Mocks[0]->GetFunctionCallStatus().WriteDataCallCount, 2U);
	UE_NET_ASSERT_EQ(Mocks[1]->GetFunctionCallStatus().WriteDataCallCount, 1U);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentBitsInLastPacket(), 0U);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, First);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Second);
}

UE_NET_TEST_FIXTURE(FTestDataStream, LostAndDiscardedIndependentPacketsLeaveTheWindow)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	const FDataStreamRecord* Lost = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	const FDataStreamRecord* Discarded = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Lost, nullptr);
	UE_NET_ASSERT_NE(Discarded, nullptr);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentSendInfo("MockIndependent")->IndependentPacketsInFlight, 2U);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lost);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Discarded);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentSendInfo("MockIndependent")->IndependentPacketsInFlight, 0U);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateDropsAtMostOncePerRoundTrip)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	// Enough deliveries first that the losses below are lone ones, at a round trip of 0.05 (a rate change interval of 0.1).
	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 24);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	NowSeconds += 0.05;
	const FDataStreamRecord* First = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	const FDataStreamRecord* Second = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(First, nullptr);
	UE_NET_ASSERT_NE(Second, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, InFlight);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, First);
	const float AfterFirst = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_LT(AfterFirst, 4096.0f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Second);
	UE_NET_ASSERT_EQ(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, AfterFirst);

	const FDataStreamRecord* RoundTripLater = WritePacket(EDataStreamWriteMode::Independent, NowSeconds + 0.11);
	UE_NET_ASSERT_NE(RoundTripLater, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, RoundTripLater);
	UE_NET_ASSERT_LT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, AfterFirst);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateIgnoresTheConnectionsLossRatio)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 24);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// The connection reports 30% loss, three times SevereLossRatio, but the group's own outcomes show one loss among 25: the decrease stays near the mild 0.75.
	const FDataStreamRecord* Lost = WritePacket(EDataStreamWriteMode::Independent, NowSeconds + 0.05, nullptr, 0.0f, 0.3f);
	UE_NET_ASSERT_NE(Lost, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, InFlight);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lost);
	const float AfterLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_LE(AfterLoss, 3072.0f);
	UE_NET_ASSERT_GT(AfterLoss, (0.75f - 0.03f) * 4096.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateDropsMoreWhileTheRoundTripIsInflated)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_FALSE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);

	// Ten round trips of 0.2 keep the smoothed round trip time past twice its lowest, the 0.05 before, for longer than DelaySustainSeconds.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 10);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_TRUE(SendInfo->bCongested);
	UE_NET_ASSERT_GT(SendInfo->SmoothedRoundTripTimeSeconds, 2.0f * SendInfo->BaselineRoundTripTimeSeconds);

	const float BeforeLoss = SendInfo->BytesPerSecond;
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, InFlight);
	const float AfterLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_GE(AfterLoss, 0.5f * BeforeLoss - 1.0f);
	UE_NET_ASSERT_LE(AfterLoss, 0.5f * BeforeLoss + 1.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateDropsMildlyWhenTheRoundTripOnlyJitters)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	// Round trips of 0.05 and 0.15 in turn: the smoothed round trip time settles near 0.1, its lowest just under.
	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	for (int32 Pair = 0; Pair < 24 && InFlight; ++Pair)
	{
		InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 1);
		InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.15f, 1);
	}
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_FALSE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);

	// The loss's own small share of the window moves the factor a few hundredths past the mild 0.75, far from the severe 0.5.
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, InFlight);
	const float AfterLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_LE(AfterLoss, 3072.0f);
	UE_NET_ASSERT_GT(AfterLoss, (0.75f - 0.06f) * 4096.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateStopsRisingWhileTheRoundTripIsInflated)
{
	FScopedIndependentRateSettings Settings;
	// The rise alone; the delay decrease would move the rate down whatever the rise does.
	FScopedCVar<const TCHAR*> DelayDecreaseStep(TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, FScopedIndependentRateSettings::InitialBytesPerSecond);

	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 10);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	const float CongestedBytesPerSecond = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;

	// Past SevereRoundTripInflation the rate doesn't rise.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 4);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float InflatedBytesPerSecond = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_EQ(InflatedBytesPerSecond, CongestedBytesPerSecond);

	// Once the queue has drained and the smoothed and sustained round trip times have followed, the rate rises again.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 48);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_FALSE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, InflatedBytesPerSecond);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateBaselineFollowsALongerRoundTrip)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> RoundTripBaseline(TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"), TEXT("4"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 8);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);

	// A route that stays longer for more than the baseline window is the new baseline, not congestion.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);
	UE_NET_ASSERT_GT(SendInfo->BaselineRoundTripTimeSeconds, 0.1f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateBaselineHoldsThroughAQueueThatLosesPackets)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> RoundTripBaseline(TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"), TEXT("1"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// A link that stays saturated for longer than the baseline window: every round trip of 0.2 delivers one packet and loses another.
	const FDataStreamRecord* Lost = nullptr;
	for (int32 RoundTrip = 0; RoundTrip < 16; ++RoundTrip)
	{
		NowSeconds += 0.2;
		AcknowledgeConnectionPacket(0.2f);
		const FDataStreamRecord* NextLost = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		const FDataStreamRecord* NextDelivered = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(NextLost, nullptr);
		UE_NET_ASSERT_NE(NextDelivered, nullptr);
		if (Lost)
		{
			DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lost);
		}
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, InFlight);
		Lost = NextLost;
		InFlight = NextDelivered;
	}

	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_TRUE(SendInfo->bCongested);
	UE_NET_ASSERT_LT(SendInfo->BaselineRoundTripTimeSeconds, 0.1f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, Lost);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateBaselineStartsOverAfterAGapInMeasurements)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> RoundTripBaseline(TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"), TEXT("1"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// The route got longer while the group wrote nothing for longer than the baseline window.
	for (int32 Ack = 0; Ack < 32; ++Ack)
	{
		AcknowledgeConnectionPacket(0.2f);
	}
	NowSeconds += 2.0;
	const FDataStreamRecord* AfterGap = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(AfterGap, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);
	UE_NET_ASSERT_GT(SendInfo->BaselineRoundTripTimeSeconds, 0.1f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, AfterGap);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateTakesARoundTripRiseOfLongFramesForFrameTime)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> FrameTimeAllowance(TEXT("net.Iris.DataStream.Independent.CongestionFrameTimeAllowance"), TEXT("2"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 64);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// Frames of 0.25: every acknowledgement waits a frame, so the round trip triples with no queue on the route.
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.25f, 0.25f, 6);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_GT(SendInfo->SmoothedRoundTripTimeSeconds, 3.0f * SendInfo->BaselineRoundTripTimeSeconds);
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);

	// Few outcomes fit the window at this frame rate, so the loss's own share takes the factor past the mild 0.75, but the round trip doesn't make it severe.
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, InFlight);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.6f * 4096.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateSeesAQueueBehindShortFrames)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> FrameTimeAllowance(TEXT("net.Iris.DataStream.Independent.CongestionFrameTimeAllowance"), TEXT("2"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 64);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.2f, 80);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateStepsTowardItsFloorWhileTheRoundTripIsInflatedWithoutLoss)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> DelayDecreaseStep(TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0.5"));
	constexpr float FloorBytesPerSecond = 1024.0f;
	constexpr float StepShare = 0.5f;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.1f, 32);
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 4096);

	// About 1.6 times the baseline, sustained: a severity near half, so each round trip closes about a quarter of the gap to the floor, not half.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.16f, 24);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	const float PartialGapBefore = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - FloorBytesPerSecond;
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.16f, 4);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float PartialGapShare = (DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - FloorBytesPerSecond) / PartialGapBefore;
	UE_NET_ASSERT_GT(PartialGapShare, 0.2f);
	UE_NET_ASSERT_LT(PartialGapShare, 0.6f);

	// Four times the baseline, sustained: past SevereRoundTripInflation, each round trip closes the whole share.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.4f, 8);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float SevereGapBefore = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - FloorBytesPerSecond;
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.4f, 2);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float SevereGapShare = (DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - FloorBytesPerSecond) / SevereGapBefore;
	UE_NET_ASSERT_GT(SevereGapShare, (1.0f - StepShare) * (1.0f - StepShare) - 0.02f);
	UE_NET_ASSERT_LT(SevereGapShare, 0.35f);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, FloorBytesPerSecond);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateIgnoresARoundTripRiseShorterThanTheSustainWindow)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> DelayDecreaseStep(TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0.5"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 100);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// A hitch: a tenth of a second of acknowledgements that took four times as long.
	float HighestSmoothed = 0.0f;
	for (int32 Frame = 0; Frame < 5; ++Frame)
	{
		InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.2f, 1);
		UE_NET_ASSERT_NE(InFlight, nullptr);
		HighestSmoothed = FMath::Max(HighestSmoothed, DataStreamManager->GetIndependentSendInfo("MockIndependent")->SmoothedRoundTripTimeSeconds);
		UE_NET_ASSERT_FALSE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	}
	UE_NET_ASSERT_GT(HighestSmoothed, 2.0f * DataStreamManager->GetIndependentSendInfo("MockIndependent")->BaselineRoundTripTimeSeconds);

	for (int32 Frame = 0; Frame < 30; ++Frame)
	{
		InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 1);
		UE_NET_ASSERT_NE(InFlight, nullptr);
		UE_NET_ASSERT_FALSE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 4096);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateCountsARoundTripRiseThatLastsTheSustainWindow)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> DelayDecreaseStep(TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0.5"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 100);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.2f, 60);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_TRUE(SendInfo->bCongested);
	UE_NET_ASSERT_LT(SendInfo->BytesPerSecond, 4096.0f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateCountsASustainedRiseBeforeTheBaselineFollowsIt)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> RoundTripBaseline(TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"), TEXT("4"));
	FScopedCVar<const TCHAR*> DelaySustain(TEXT("net.Iris.DataStream.Independent.DelaySustainSeconds"), TEXT("3"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 100);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	bool bWasCongested = false;
	for (int32 Frame = 0; Frame < 400 && !bWasCongested; ++Frame)
	{
		InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.2f, 1);
		UE_NET_ASSERT_NE(InFlight, nullptr);
		bWasCongested = DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested;
	}
	UE_NET_ASSERT_TRUE(bWasCongested);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateCutsHardOnlyOnceLossIsSustained)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MildDecrease(TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"), TEXT("1"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Packet = 0; Packet < 20; ++Packet, NowSeconds += 0.05)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}
	const FDataStreamRecord* Isolated = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(Isolated, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Isolated);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.9f * 4096.0f);

	// One packet in four lost for two seconds: a link that can't carry the rate.
	for (int32 Packet = 0; Packet < 40; ++Packet)
	{
		NowSeconds += 0.05;
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus((Packet % 4 == 3) ? EPacketDeliveryStatus::Lost : EPacketDeliveryStatus::Delivered, Record);
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 1024);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateGivesALossAmongTooFewOutcomesTheMildDecrease)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	// The group's first outcome is a loss: one lost of one says too little to judge the loss rate by.
	const FDataStreamRecord* First = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(First, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, First);
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 3072);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateKeepsLossesThatArriveBeforeTheFramesWriteAfterAGap)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	TArray<const FDataStreamRecord*> InFlight;
	for (int32 Packet = 0; Packet < 20; ++Packet)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		InFlight.Add(Record);
	}

	// A frame after a longer gap than LossSustainSeconds, in the order a tick runs: the delivery statuses first, then the frame's first write.
	NowSeconds += 1.5;
	DataStreamManager->SetDeliveryTime(NowSeconds);
	for (int32 Index = 0; Index < InFlight.Num(); ++Index)
	{
		DataStreamManager->ProcessPacketDeliveryStatus((Index % 2 == 0) ? EPacketDeliveryStatus::Lost : EPacketDeliveryStatus::Delivered, InFlight[Index]);
	}
	const float AfterLosses = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_LT(AfterLosses, 4096.0f);

	const FDataStreamRecord* Probe = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(Probe, nullptr);
	UE_NET_ASSERT_LE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, AfterLosses);

	// The next frame's loss still sees the ten losses of twenty: the severe decrease, not a lone loss's mild one.
	NowSeconds += 0.15;
	DataStreamManager->SetDeliveryTime(NowSeconds);
	const float BeforeProbeLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Probe);
	UE_NET_ASSERT_LE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.55f * BeforeProbeLoss);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateGivesSteadyBackgroundLossTheMildDecrease)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MildDecrease(TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"), TEXT("0.97"));
	FScopedCVar<const TCHAR*> MinRate(TEXT("net.Iris.DataStream.Independent.MinBytesPerSecond"), TEXT("16"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	// A second of one packet in fifty lost, over a thousand outcomes: a lossy route, under BackgroundLossRatio.
	double NowSeconds = 1.0;
	int32 PacketIndex = 0;
	for (int32 Frame = 0; Frame < 50; ++Frame)
	{
		NowSeconds += 0.02;
		for (int32 Write = 0; Write < 20; ++Write, ++PacketIndex)
		{
			const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
			UE_NET_ASSERT_NE(Record, nullptr);
			DataStreamManager->ProcessPacketDeliveryStatus((PacketIndex % 50 == 49) ? EPacketDeliveryStatus::Lost : EPacketDeliveryStatus::Delivered, Record);
		}
	}

	NowSeconds += 0.15;
	const FDataStreamRecord* Probe = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(Probe, nullptr);
	const float BeforeProbeLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Probe);
	UE_NET_ASSERT_GE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.97f * BeforeProbeLoss - 1.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateCutsHardOnAHeavyLossBurst)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MildDecrease(TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"), TEXT("1"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Packet = 0; Packet < 20; ++Packet, NowSeconds += 0.05)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}

	// Two packets in three lost within 0.3 s and none before: a burst, not a lone loss.
	for (int32 Packet = 0; Packet < 15; ++Packet, NowSeconds += 0.02)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus((Packet % 3 == 0) ? EPacketDeliveryStatus::Delivered : EPacketDeliveryStatus::Lost, Record);
	}
	UE_NET_ASSERT_LT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 2048.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateForgetsLossOlderThanTheWindow)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MildDecrease(TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"), TEXT("1"));
	FScopedCVar<const TCHAR*> MinRate(TEXT("net.Iris.DataStream.Independent.MinBytesPerSecond"), TEXT("16"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Packet = 0; Packet < 20; ++Packet, NowSeconds += 0.05)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus((Packet % 4 == 3) ? EPacketDeliveryStatus::Lost : EPacketDeliveryStatus::Delivered, Record);
	}
	UE_NET_ASSERT_LT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 4096.0f);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 32.0f);

	// More than the window of deliveries only, then a lone loss: the earlier loss no longer counts.
	for (int32 Packet = 0; Packet < 24; ++Packet, NowSeconds += 0.05)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}
	const float Before = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	const FDataStreamRecord* Lone = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(Lone, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lone);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.9f * Before);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateGivesALossAmongManyDeliveriesTheMildDecrease)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Packet = 0; Packet < 20; ++Packet, NowSeconds += 0.05)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}
	const FDataStreamRecord* Lost = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	UE_NET_ASSERT_NE(Lost, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lost);
	// One loss among 21 outcomes bounds the loss ratio under 1%: within a few hundredths of the mild 0.75.
	const float AfterLoss = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	UE_NET_ASSERT_LE(AfterLoss, 3072.0f);
	UE_NET_ASSERT_GT(AfterLoss, (0.75f - 0.03f) * 4096.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateKeepsRisingAlongsideTheDelayDecreaseUnderSlightInflation)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.1f, 32);

	// About 1.3 times the baseline: congested, but at a low severity whose rise outweighs its step toward the floor.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.135f, 16);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	const float InflatedStart = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.135f, 8);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, InflatedStart);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateRisesSlowerWhileTheRoundTripIsMildlyInflated)
{
	FScopedIndependentRateSettings Settings;
	// The rise alone; the delay decrease that runs alongside it has its own test.
	FScopedCVar<const TCHAR*> DelayDecreaseStep(TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"), TEXT("0"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.1f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float PlainStart = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.1f, 8);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float PlainRisePerSecond = (DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - PlainStart) / (8.0f * 0.1f);

	// 1.6 times the baseline, between CongestionRoundTripInflation and SevereRoundTripInflation, for longer than DelaySustainSeconds.
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.16f, 24);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	UE_NET_ASSERT_TRUE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->bCongested);
	const float InflatedStart = DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond;
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.16f, 8);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const float InflatedRisePerSecond = (DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond - InflatedStart) / (8.0f * 0.16f);

	UE_NET_ASSERT_GT(InflatedRisePerSecond, 0.0f);
	UE_NET_ASSERT_LT(InflatedRisePerSecond, 0.8f * PlainRisePerSecond);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateTakesARoundTripRiseOfLongWallClockFramesForFrameTime)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> FrameTimeAllowance(TEXT("net.Iris.DataStream.Independent.CongestionFrameTimeAllowance"), TEXT("2"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.05f, 64, 0.02f);
	UE_NET_ASSERT_NE(InFlight, nullptr);

	// Frames that advance the game clock as before but take 0.25 on the wall clock the round trip is measured on, for longer than the sustain window.
	InFlight = DeliverFrames(InFlight, NowSeconds, 0.02f, 0.25f, 80, 0.25f);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_GT(SendInfo->SmoothedRoundTripTimeSeconds, 3.0f * SendInfo->BaselineRoundTripTimeSeconds);
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);

	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, InFlight);
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 0.6f * 4096.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateStaysAboveItsFloor)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Loss = 0; Loss < 20; ++Loss, NowSeconds += 0.5)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Record);
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 1024);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateFloorStaysUnderAConnectionRateLimitBelowIt)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MaxRate(TEXT("net.Iris.DataStream.Independent.MaxBytesPerSecond"), TEXT("0"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	constexpr float ConnectionMaxBytesPerSecond = 512.0f;
	double NowSeconds = 1.0;
	for (int32 Loss = 0; Loss < 4; ++Loss, NowSeconds += 0.5)
	{
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds, nullptr, 0.0f, 0.0f, ConnectionMaxBytesPerSecond);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Record);
		UE_NET_ASSERT_LE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, ConnectionMaxBytesPerSecond);
	}
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateStaysUnderItsCeiling)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MaxRate(TEXT("net.Iris.DataStream.Independent.MaxBytesPerSecond"), TEXT("6000"));
	FScopedCVar<const TCHAR*> Increase(TEXT("net.Iris.DataStream.Independent.IncreaseBytesPerSecondPerSecond"), TEXT("100000"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	for (int32 Tick = 0; Tick < 10; ++Tick, NowSeconds += 0.1)
	{
		if (const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds))
		{
			DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
		}
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 6000);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateCeilingIsTheConnectionRateLimit)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> MaxRate(TEXT("net.Iris.DataStream.Independent.MaxBytesPerSecond"), TEXT("0"));
	FScopedCVar<const TCHAR*> Increase(TEXT("net.Iris.DataStream.Independent.IncreaseBytesPerSecondPerSecond"), TEXT("100000"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	constexpr float ConnectionMaxBytesPerSecond = 6000.0f;
	double NowSeconds = 1.0;
	for (int32 Tick = 0; Tick < 10; ++Tick, NowSeconds += 0.1)
	{
		if (const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds, nullptr, 0.0f, 0.0f, ConnectionMaxBytesPerSecond))
		{
			DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
		}
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 6000);

	// A lower limit later, such as a lowered MaxClientRate, lowers the rate with it.
	if (const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds, nullptr, 0.0f, 0.0f, 5000.0f))
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 5000);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentRateDoesNotRiseRightAfterALoss)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	const FDataStreamRecord* Lost = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Lost, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Lost, Lost);
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 3072);

	// Held back again, but too soon after the loss to raise the rate.
	if (const FDataStreamRecord* Soon = WritePacket(EDataStreamWriteMode::Independent, 1.05))
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Soon);
	}
	UE_NET_ASSERT_EQ(static_cast<int32>(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond), 3072);

	if (const FDataStreamRecord* Later = WritePacket(EDataStreamWriteMode::Independent, 1.2))
	{
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Later);
	}
	UE_NET_ASSERT_GT(DataStreamManager->GetIndependentSendInfo("MockIndependent")->BytesPerSecond, 3072.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IdleIndependentStreamSavesAtMostOneBurstOfCredit)
{
	FScopedIndependentRateSettings Settings;

	UMockDataStream::FFunctionCallSetup IdleSetup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U);
	IdleSetup.BeginWriteReturnValue = UDataStream::EWriteResult::NoData;
	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = IdleSetup}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	WritePacket(EDataStreamWriteMode::Independent, 1.0);
	WritePacket(EDataStreamWriteMode::Independent, 10.0);
	const uint32 BurstBytes = static_cast<uint32>(FScopedIndependentRateSettings::InitialBytesPerSecond * FScopedIndependentRateSettings::BurstSeconds);
	UE_NET_ASSERT_LE(DataStreamManager->GetIndependentSendInfo("MockIndependent")->CreditBytes, BurstBytes);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentSendInfoReportsNoSeverityWithoutCongestionOrLoss)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);
	UE_NET_ASSERT_EQ(SendInfo->DelaySeverity, 0.0f);
	UE_NET_ASSERT_EQ(SendInfo->LossSeverity, 0.0f);
	UE_NET_ASSERT_FALSE(SendInfo->bHeldBack);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentSendInfoReportsDelaySeverityAloneWhileTheRoundTripIsInflated)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> SevereRoundTripInflation(TEXT("net.Iris.DataStream.Independent.SevereRoundTripInflation"), TEXT("4"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.2f, 10);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_TRUE(SendInfo->bCongested);
	UE_NET_ASSERT_GT(SendInfo->DelaySeverity, 0.0f);
	UE_NET_ASSERT_LT(SendInfo->DelaySeverity, 1.0f);
	UE_NET_ASSERT_EQ(SendInfo->LossSeverity, 0.0f);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Discard, InFlight);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentSendInfoReportsLossSeverityAloneWhileLossIsSustained)
{
	FScopedIndependentRateSettings Settings;
	FScopedCVar<const TCHAR*> SevereLossRatio(TEXT("net.Iris.DataStream.Independent.SevereLossRatio"), TEXT("0.5"));

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::Ok, 8U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	double NowSeconds = 1.0;
	const FDataStreamRecord* InFlight = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
	InFlight = DeliverRoundTrips(InFlight, NowSeconds, 0.05f, 32);
	UE_NET_ASSERT_NE(InFlight, nullptr);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, InFlight);

	// One packet in four lost for two seconds, the round trip unchanged.
	for (int32 Packet = 0; Packet < 40; ++Packet)
	{
		NowSeconds += 0.05;
		const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, NowSeconds);
		UE_NET_ASSERT_NE(Record, nullptr);
		DataStreamManager->ProcessPacketDeliveryStatus((Packet % 4 == 3) ? EPacketDeliveryStatus::Lost : EPacketDeliveryStatus::Delivered, Record);
	}
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_GT(SendInfo->BaselineRoundTripTimeSeconds, 0.0f);
	UE_NET_ASSERT_FALSE(SendInfo->bCongested);
	UE_NET_ASSERT_EQ(SendInfo->DelaySeverity, 0.0f);
	UE_NET_ASSERT_GT(SendInfo->LossSeverity, 0.0f);
	UE_NET_ASSERT_LT(SendInfo->LossSeverity, 1.0f);
}

UE_NET_TEST_FIXTURE(FTestDataStream, IndependentSendInfoReportsAGroupHeldBackByItsCredit)
{
	FScopedIndependentRateSettings Settings;

	const TArray<UMockDataStream*> Mocks = CreateMockStreams({
		FMockStreamSpec{.Name = "MockIndependent", .bIndependent = true, .Setup = MakeMockSetup(UDataStream::EWriteResult::HasMoreData, 0U)}});
	UE_NET_ASSERT_EQ(Mocks.Num(), 1);

	const FDataStreamRecord* Record = WritePacket(EDataStreamWriteMode::Independent, 1.0);
	UE_NET_ASSERT_NE(Record, nullptr);
	const FDataStreamIndependentSendInfo* SendInfo = DataStreamManager->GetIndependentSendInfo("MockIndependent");
	UE_NET_ASSERT_NE(SendInfo, nullptr);
	UE_NET_ASSERT_TRUE(SendInfo->bHeldBack);
	DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, Record);
}

// FTestDataStream implementation
FTestDataStream::FTestDataStream()
: FNetworkAutomationTestSuiteFixture()
, DataStreamManager(nullptr)
, DataStreamDefinitions(nullptr)
, CurrentDataStreamDefinitions(nullptr)
, DataStreamContext(&BitStreamReader, &BitStreamWriter)
{
}

void FTestDataStream::SetUp()
{
	UDataStreamManager::FInitParameters InitParams;
	InitParams.PacketWindowSize = 256;
	DataStreamManager = NewObject<UDataStreamManager>();
	DataStreamManager->Init(InitParams);
	StoreDataStreamDefinitions();
}

void FTestDataStream::TearDown()
{
	RestoreDataStreamDefinitions();
	DataStreamManager->Deinit();
	DataStreamManager->MarkAsGarbage();
	DataStreamManager = nullptr;
}

void FTestDataStream::StoreDataStreamDefinitions()
{
	DataStreamDefinitions = static_cast<UMyDataStreamDefinitions*>(GetMutableDefault<UDataStreamDefinitions>());
	check(DataStreamDefinitions != nullptr);
	CurrentDataStreamDefinitions = &DataStreamDefinitions->ReadWriteDataStreamDefinitions();
	PointerToFixupComplete = &DataStreamDefinitions->ReadWriteFixupComplete();

	PreviousDataStreamDefinitions.Empty();
	Swap(*CurrentDataStreamDefinitions, PreviousDataStreamDefinitions);
	*PointerToFixupComplete = false;
}

void FTestDataStream::RestoreDataStreamDefinitions()
{
	Swap(*CurrentDataStreamDefinitions, PreviousDataStreamDefinitions);
	*PointerToFixupComplete = false;
}

void FTestDataStream::CreateMockDataStreamDefinition(FDataStreamDefinition& Definition, bool bValid)
{
	Definition.DataStreamName = FName("Mock");
	Definition.ClassName = bValid ? FName("/Script/ReplicationSystemTestPlugin.MockDataStream") : FName();
	Definition.Class = nullptr;
	Definition.DefaultSendStatus = EDataStreamSendStatus::Send;
	Definition.bAutoCreate = false;
}

void FTestDataStream::AddMockDataStreamDefinition(bool bValid)
{
	FDataStreamDefinition Definition = {};
	CreateMockDataStreamDefinition(Definition, bValid);
	CurrentDataStreamDefinitions->Add(Definition);
	DataStreamDefinitions->FixupDefinitions();
}

UMockDataStream* FTestDataStream::CreateMockStream(const UMockDataStream::FFunctionCallSetup* Setup)
{
	AddMockDataStreamDefinition(true);
	DataStreamManager->CreateStream("Mock");
	UMockDataStream* Stream = StaticCast<UMockDataStream*>(DataStreamManager->GetStream("Mock"));
	if (Stream != nullptr && Setup != nullptr)
	{
		Stream->SetFunctionCallSetup(*Setup);
	}

	return Stream;
}

TArray<UMockDataStream*> FTestDataStream::CreateMockStreams(TConstArrayView<FMockStreamSpec> Specs)
{
	for (const FMockStreamSpec& Spec : Specs)
	{
		FDataStreamDefinition Definition = {};
		CreateMockDataStreamDefinition(Definition, true);
		Definition.DataStreamName = Spec.Name;
		Definition.bIndependentBandwidth = Spec.bIndependent;
		Definition.IndependentRateGroup = Spec.RateGroup;
		Definition.bDynamicCreate = Spec.bDynamic;
		CurrentDataStreamDefinitions->Add(Definition);
	}
	DataStreamDefinitions->FixupDefinitions();

	TArray<UMockDataStream*> Mocks;
	for (const FMockStreamSpec& Spec : Specs)
	{
		DataStreamManager->CreateStream(Spec.Name);
		UMockDataStream* Mock = StaticCast<UMockDataStream*>(DataStreamManager->GetStream(Spec.Name));
		if (Mock == nullptr)
		{
			return {};
		}
		Mock->SetFunctionCallSetup(Spec.Setup);
		Mocks.Add(Mock);
	}
	return Mocks;
}

const FDataStreamRecord* FTestDataStream::WritePacket(EDataStreamWriteMode WriteMode, double NowSeconds, UDataStream::EWriteResult* OutWriteResult, float RoundTripTimeSeconds, float PacketLossRatio, float ConnectionMaxBytesPerSecond)
{
	UDataStream::FBeginWriteParameters Params;
	Params.WriteMode = WriteMode;
	Params.CurrentTimeSeconds = NowSeconds;
	Params.RealTimeSeconds = RealTimeSeconds;
	Params.RoundTripTimeSeconds = ConnectionRoundTripSampleCount > 0U ? static_cast<float>(ConnectionSmoothedRoundTripSeconds) : RoundTripTimeSeconds;
	Params.RoundTripSampleCount = ConnectionRoundTripSampleCount;
	Params.PacketLossRatio = PacketLossRatio;
	Params.ConnectionMaxBytesPerSecond = ConnectionMaxBytesPerSecond;
	const FDataStreamRecord* Record = nullptr;
	UDataStream::EWriteResult WriteResult = UDataStream::EWriteResult::NoData;
	if (DataStreamManager->BeginWrite(Params) != UDataStream::EWriteResult::NoData)
	{
		FNetSerializationContext& Context = CreateDataStreamContext();
		WriteResult = DataStreamManager->WriteData(Context, Record);
		if (WriteResult == UDataStream::EWriteResult::NoData)
		{
			Record = nullptr;
		}
	}
	DataStreamManager->EndWrite();
	if (OutWriteResult)
	{
		*OutWriteResult = WriteResult;
	}
	return Record;
}

void FTestDataStream::AcknowledgeConnectionPacket(float RoundTripSeconds)
{
	ConnectionSmoothedRoundTripSeconds = ConnectionRoundTripSampleCount == 0U ? RoundTripSeconds : ConnectionSmoothedRoundTripSeconds + (RoundTripSeconds - ConnectionSmoothedRoundTripSeconds) * 0.125;
	++ConnectionRoundTripSampleCount;
}

const FDataStreamRecord* FTestDataStream::DeliverRoundTrips(const FDataStreamRecord* InFlight, double& InOutNowSeconds, float RoundTripSeconds, int32 Count)
{
	return DeliverFrames(InFlight, InOutNowSeconds, RoundTripSeconds, RoundTripSeconds, Count);
}

const FDataStreamRecord* FTestDataStream::DeliverFrames(const FDataStreamRecord* InFlight, double& InOutNowSeconds, float FrameSeconds, float RoundTripSeconds, int32 Count, float RealFrameSeconds)
{
	for (int32 Frame = 0; Frame < Count && InFlight; ++Frame)
	{
		InOutNowSeconds += FrameSeconds;
		if (RealFrameSeconds > 0.0f)
		{
			RealTimeSeconds = (RealTimeSeconds > 0.0 ? RealTimeSeconds : InOutNowSeconds) + RealFrameSeconds;
		}
		AcknowledgeConnectionPacket(RoundTripSeconds);
		const FDataStreamRecord* Next = WritePacket(EDataStreamWriteMode::Independent, InOutNowSeconds);
		DataStreamManager->ProcessPacketDeliveryStatus(EPacketDeliveryStatus::Delivered, InFlight);
		InFlight = Next;
	}
	return InFlight;
}

FNetSerializationContext& FTestDataStream::CreateDataStreamContext()
{
	BitStreamWriter.InitBytes(BitStreamStorage, sizeof(BitStreamStorage));
	// Reset reader
	BitStreamReader.InitBits(BitStreamStorage, 0U);

	return DataStreamContext;
}

void FTestDataStream::InitBitStreamReaderFromWriter()
{
	BitStreamWriter.CommitWrites();
	BitStreamReader.InitBits(BitStreamStorage, BitStreamWriter.GetPosBits());
}

FTestMessage& operator<<(FTestMessage& TestMessage, const UDataStream::EWriteResult WriteResult)
{
	switch (WriteResult)
	{
	case UDataStream::EWriteResult::NoData:
		return TestMessage << TEXT("");
	case UDataStream::EWriteResult::Ok:
		return TestMessage << TEXT("Ok");
	case UDataStream::EWriteResult::HasMoreData:
		return TestMessage << TEXT("HasMoreData");
	default:
		check(false);
		return TestMessage << TEXT("");
	}
}

class FTestDynamicCreateDataStreamFixture : public FReplicationSystemServerClientTestFixture
{
protected:
	virtual void SetUp() override
	{
		FReplicationSystemServerClientTestFixture::SetUp();

		// We can overrida what we want as long as we do it before any connections are created.
		DataStreamUtil.SetUp();

		// Add a dynamic DataStream
		{
			FDataStreamTestUtil::FAddDataStreamDefinitionParams Params;
			Params.bDynamicCreate = true;
			DataStreamUtil.AddDataStreamDefinition(TEXT("DynamicNetToken"), TEXT("/Script/IrisCore.NetTokenDataStream"), Params);	
		}

		{
			DataStreamUtil.AddDataStreamDefinition(TEXT("Replication"), TEXT("/Script/IrisCore.ReplicationDataStream"));
		}

		DataStreamUtil.FixupDefinitions();

		// Add a client
		Client = CreateClient();

		// Cache some data
		// Server
		{
			FNetTokenStore* TokenStore = Server->GetReplicationSystem()->GetNetTokenStore();
			ServerStringTokenStore = TokenStore->GetDataStore<FStringTokenStore>();
			ServerRemoteNetTokenStoreState = TokenStore->GetRemoteNetTokenStoreState(Client->ConnectionIdOnServer);
		}

		// Client
		{
			FNetTokenStore* TokenStore = Client->GetReplicationSystem()->GetNetTokenStore();
			ClientStringTokenStore = TokenStore->GetDataStore<FStringTokenStore>();
			ClientRemoteNetTokenStoreState = TokenStore->GetRemoteNetTokenStoreState(Client->LocalConnectionId);
		}
	}

	FNetToken CreateAndExportTokenToClient(const FString& TokenString)
	{
		const FNetToken Token = ServerStringTokenStore->GetOrCreateToken(TokenString);
		UNetTokenDataStream* NetTokenDataStream = Cast<UNetTokenDataStream>(Server->GetReplicationSystem()->GetDataStream(Client->ConnectionIdOnServer, DataStreamName));

		if (NetTokenDataStream)
		{
			NetTokenDataStream->AddNetTokenForExplicitExport(Token);
		}

		return Token;
	}

	FNetToken CreateAndExportTokenToServer(const FString& TokenString)
	{
		const FNetToken Token = ClientStringTokenStore->GetOrCreateToken(TokenString);
		UNetTokenDataStream* NetTokenDataStream = Cast<UNetTokenDataStream>(Client->GetReplicationSystem()->GetDataStream(Client->LocalConnectionId, DataStreamName));

		if (NetTokenDataStream)
		{
			NetTokenDataStream->AddNetTokenForExplicitExport(Token);
		}

		return Token;
	}

	UDataStream::EDataStreamState GetDataStreamStateOnServer() const
	{
		return Server->GetConnectionInfo(Client->ConnectionIdOnServer).DataStreamManager->GetStreamState(DataStreamName);
	}

	UDataStream::EDataStreamState GetDataStreamStateOnClient() const
	{
		return Client->GetConnectionInfo(Client->LocalConnectionId).DataStreamManager->GetStreamState(DataStreamName);
	}

	void RoundTrip()
	{
		Server->UpdateAndSend({Client}, true);
		Client->UpdateAndSend(Server, true);
	}
	const FName DataStreamName = "DynamicNetToken";

	FReplicationSystemTestClient* Client = nullptr;

	FStringTokenStore* ServerStringTokenStore = nullptr;
	FStringTokenStore* ClientStringTokenStore = nullptr;

	const FNetTokenStoreState* ClientRemoteNetTokenStoreState = nullptr;
	const FNetTokenStoreState* ServerRemoteNetTokenStoreState = nullptr;

	UDataStreamManager* ServerDataStreamManager = nullptr;
	UDataStreamManager* ClientDataStreamManager = nullptr;

	FDataStreamTestUtil DataStreamUtil;
};

// Basic functionality test
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Verify that we cannot find DataStream
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->GetDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		// It should not exist as it is a dynamic DataStream
		UE_NET_ASSERT_EQ(ServerNetTokenStream, nullptr);
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);		
	}

	// Open dynamic stream, and verify that it now exists on server
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		// Should now exist on server
		UE_NET_ASSERT_NE(ServerNetTokenStream, nullptr);
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingCreate);

		// But not on client
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	}

	// Roundtrip
	RoundTrip();

	// Now we expect it to be created on client as well.
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->GetDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		// Server state should now be UDataStream::EDataStreamState::Open
		UE_NET_ASSERT_NE(ServerNetTokenStream, nullptr);
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);

		// Should now exist on client and be in the WaitOnCreateConfirmation
		UE_NET_ASSERT_NE(ClientNetTokenStream, nullptr);
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::WaitOnCreateConfirmation);
	}

	// Send some data to client on the now open stream
	FNetToken ServerHelloToken = CreateAndExportTokenToClient(TEXT("Hello"));
	
	// Roundtrip
	RoundTrip();

	// We should be able to resolve this on client now.
	{
		// Client state should now be open as well
		UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Open);

		const TCHAR* RcvdTokenString = ClientStringTokenStore->ResolveToken(ServerHelloToken, ClientRemoteNetTokenStoreState);
		UE_NET_ASSERT_NE(RcvdTokenString, nullptr);
	}

	// Send some data from client
	FNetToken ClientHelloToken = CreateAndExportTokenToServer(TEXT("HelloFromClient"));
	
	// Roundtrip
	RoundTrip();

	// We should be able to resolve this on server now.
	{
		const TCHAR* RcvdTokenString = ServerStringTokenStore->ResolveToken(ClientHelloToken, ServerRemoteNetTokenStoreState);
		UE_NET_ASSERT_NE(RcvdTokenString, nullptr);
	}

	// Close from server
	ServerReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Double roundtrip and we should be done
	RoundTrip();
	RoundTrip();

	// Verify that we cannot find DataStream as it should be closed
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->GetDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		// It should not exist as it is a dynamic DataStream
		UE_NET_ASSERT_EQ(ServerNetTokenStream, nullptr);
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	}
}

// Verify that stream gets created even if we drop create request
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_DropPendingCreateFromServer)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Open dynamic stream, and verify that it now exists on server but not on client
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		UE_NET_ASSERT_NE(ServerNetTokenStream, nullptr);
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	}

	// Drop PendingCreate
	Server->UpdateAndSend({Client}, false);

	// DataStream should not exist on client
	{
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	}

	// Send again
	Server->UpdateAndSend({Client}, true);

	// Should now be created on client
	{
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);
		UE_NET_ASSERT_NE(ClientNetTokenStream, nullptr);
	}
}

// Verify that stream gets to open even if we drop create request/confirmation from remote
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_DropPendingCreateFromClient)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Open it, and verify that it now exists on server
	{
		UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);

		// Should now be valid on server
		UE_NET_ASSERT_NE(ServerNetTokenStream, nullptr);
		// But not on client
		UE_NET_ASSERT_EQ(ClientNetTokenStream, nullptr);
	}

	// Deliver PendingCreate from server
	Server->UpdateAndSend({Client}, true);

	// Client should have created it.
	{
		UDataStream* ClientNetTokenStream = ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName);
		UE_NET_ASSERT_NE(ClientNetTokenStream, nullptr);
	}

	// Drop PendingCreate from client
	Client->UpdateAndSend(Server, false);
	
	// Server state should be WaitForCreateConfirmation
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::WaitOnCreateConfirmation);

	// Client state should be PendingCreate
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::PendingCreate);

	// Send and deliver to server
	Client->UpdateAndSend(Server, true);

	// Server state should now be open
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);

	// Send and deliver to client
	Server->UpdateAndSend({Client}, true);

	// Client state should now also be open
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Open);
}

// Verify that stream can be closed from client
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_RequestCloseFromClient)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);

	RoundTrip();
	RoundTrip();

	// Verify that stream is open on both sides
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Open);

	// Request close from client
	ClientReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Verify that stream is open on server but pending close on client
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::PendingClose);

	// Send and deliver to server
	Client->UpdateAndSend(Server, true);
	
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::WaitOnCloseConfirmation);

	// Double roundtrip and we should be done
	RoundTrip();
	RoundTrip();

	// Verify that stream is invalidated
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);	
}

// Verify that stream can be closed from client
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_RequestCloseOnStreamFromClient)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);

	RoundTrip();
	RoundTrip();

	// Verify that stream is open on both sides
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Open);

	// Request close from client
	UNetTokenDataStream* ClientNetTokenStream = Cast<UNetTokenDataStream>(ClientReplicationSystem->GetDataStream(Client->LocalConnectionId, DataStreamName));
	ClientNetTokenStream->RequestClose();

	// Verify that stream state
	UE_NET_ASSERT_TRUE(ServerNetTokenStream->GetState() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(ClientNetTokenStream->GetState() == UDataStream::EDataStreamState::PendingClose);

	// Send and deliver to server
	Client->UpdateAndSend(Server, true);
	
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::WaitOnCloseConfirmation);

	// Double roundtrip and we should be done
	RoundTrip();
	RoundTrip();

	// Verify that stream is invalidated
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);	
}

// Verify that stream can be closed from client even if we drop request
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_RequestCloseFromClientIsResentIfDropped)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);

	RoundTrip();
	RoundTrip();

	// Verify that stream is open on both sides
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Open);

	// Request close from client
	ClientReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Verify expected stream state
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::PendingClose);

	// Drop send to server
	Client->UpdateAndSend(Server, false);
	
	// Verify expected stream state
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Open);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::PendingClose);

	// Send and deliver data
	Client->UpdateAndSend(Server, true);

	// Verify expected stream state
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::WaitOnCloseConfirmation);

	// Double roundtrip and we should be done
	RoundTrip();
	RoundTrip();

	// Verify that stream is invalidated
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);	
}

// Verify that stream gets properly closed when changing state with create data in flight
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_CloseWhileWaitingForCreateConfirmation)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Open Stream
	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Put data in flight containing create
	Server->NetUpdate();
	Server->SendTo(Client);
	Server->PostSendUpdate();

	// Server state should be WaitForCreateConfirmation
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::WaitOnCreateConfirmation);

	// Request close on server
	ServerReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Server state should be PendingClose
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);

	// Put data in flight containing close?
	Server->NetUpdate();
	Server->SendTo(Client);
	Server->PostSendUpdate();

	// Deliver packet with create
	Server->DeliverTo(Client, true);

	// Deliver packet with close
	Server->DeliverTo(Client, true);

	// Double roundtrip and we should be done
	RoundTrip();
	RoundTrip();

	// Verify that stream is invalidated
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);
}

// Verify that stream gets properly closed when changing state with create data in flight
UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStream_CloseBeforeFirstSend)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Open Stream
	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);
	// Close Stream
	ServerReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Run a few updates and make sure stream is propertly closed.
	RoundTrip();
	RoundTrip();

	// Verify that stream is invalidated
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);
}

UE_NET_TEST_FIXTURE(FTestDynamicCreateDataStreamFixture, TestDynamicDataStreamCloseRespectsHasAcknowledgedAllReliableData)
{
	UReplicationSystem* ServerReplicationSystem = Server->ReplicationSystem;
	UReplicationSystem* ClientReplicationSystem = Client->ReplicationSystem;

	// Open dynamic stream, and verify that it now exists on server
	UDataStream* ServerNetTokenStream = ServerReplicationSystem->OpenDataStream(Client->ConnectionIdOnServer, DataStreamName);

	// Roundtrip
	RoundTrip();

	// Put some data in flight in separate packets
	FNetToken ServerHelloToken = CreateAndExportTokenToClient(TEXT("Hello"));
	Server->NetUpdate();
	Server->SendTo(Client, TEXT("Hello"));
	Server->PostSendUpdate();

	FNetToken ServerHello2Token = CreateAndExportTokenToClient(TEXT("Hello2"));
	Server->NetUpdate();
	Server->SendTo(Client, TEXT("Hello2"));
	Server->PostSendUpdate();

	FNetToken ServerHello3Token = CreateAndExportTokenToClient(TEXT("Hello3"));
	Server->NetUpdate();
	Server->SendTo(Client, TEXT("Hello3"));
	Server->PostSendUpdate();
	
	// Close from server
	ServerReplicationSystem->CloseDataStream(Client->ConnectionIdOnServer, DataStreamName);
	Server->NetUpdate();
	Server->SendTo(Client, TEXT("Close"));
	Server->PostSendUpdate();

	// We expect the stream to be PendingClose as we still have important data in flight
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);

	// Drop a few packets
	Server->DeliverTo(Client, false);
	Server->DeliverTo(Client, false);
	Server->DeliverTo(Client, false);

	// Deliver PendingClose
	Server->DeliverTo(Client, true);

	// Acknowledge pending close
	Client->UpdateAndSend(Server, true);

	// We expect the stream to be PendingClose as we still have important data in flight
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::PendingClose);

	// Deliver PendingClose
	Server->UpdateAndSend({Client}, true);

	// Acknowledge pending close
	Client->UpdateAndSend(Server, true);

	// Deliver PendingClose
	RoundTrip();

	// Validate that the tokens are resolvable on the client
	UE_NET_ASSERT_NE(ClientStringTokenStore->ResolveToken(ServerHelloToken, ClientRemoteNetTokenStoreState), nullptr);
	UE_NET_ASSERT_NE(ClientStringTokenStore->ResolveToken(ServerHello2Token, ClientRemoteNetTokenStoreState), nullptr);
	UE_NET_ASSERT_NE(ClientStringTokenStore->ResolveToken(ServerHello3Token, ClientRemoteNetTokenStoreState), nullptr);

	// And streams are destroyed on both server and client	
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnServer() == UDataStream::EDataStreamState::Invalid);
	UE_NET_ASSERT_TRUE(GetDataStreamStateOnClient() == UDataStream::EDataStreamState::Invalid);
}








}
