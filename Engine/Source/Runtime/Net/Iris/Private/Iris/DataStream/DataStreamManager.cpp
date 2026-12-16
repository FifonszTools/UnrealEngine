// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Iris/DataStream/DataStreamManager.h"
#include "Iris/DataStream/DataStreamDefinitions.h"
#include "Iris/DataStream/DataStreamRateController.h"
#include "Iris/Core/IrisLog.h"
#include "Net/Core/Misc/ResizableCircularQueue.h"
#include "Iris/PacketControl/PacketNotification.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Iris/ReplicationSystem/NetExports.h"
#include "Iris/Serialization/NetBitStreamUtil.h"
#include "UObject/Package.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(DataStreamManager)

#define UE_LOG_DATASTREAM_CONN(Verbosity, Format, ...)  UE_LOGF(LogIris, Verbosity, "DataStreamManager: R:%u :C%u " Format, InitParameters.ReplicationSystemId, InitParameters.ConnectionId, ##__VA_ARGS__)

// Note: independent bandwidth is an experimental feature that is still WIP.
namespace UE::Net::Private
{
	static bool bDataStreamIndependentBandwidthEnabled = true;
	static FAutoConsoleVariableRef CVarDataStreamIndependentBandwidthEnabled(
		TEXT("net.Iris.DataStream.Independent.Enable"),
		bDataStreamIndependentBandwidthEnabled,
		TEXT("Send streams with FDataStreamDefinition::bIndependentBandwidth on top of the connection's bandwidth limit, at their rate group's rate. 0 sends them like every other stream, within the limit."));

	static int32 DataStreamIndependentMaxPacketsInFlight = 64;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMaxPacketsInFlight(
		TEXT("net.Iris.DataStream.Independent.MaxPacketsInFlight"),
		DataStreamIndependentMaxPacketsInFlight,
		TEXT("Most packets of the independent streams' own that a connection may have unacknowledged, so they can't fill the packet sequence window the other streams need."));

	static float DataStreamIndependentInitialBytesPerSecond = 65536.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentInitialBytesPerSecond(
		TEXT("net.Iris.DataStream.Independent.InitialBytesPerSecond"),
		DataStreamIndependentInitialBytesPerSecond,
		TEXT("Send rate an independent stream rate group starts at, in bytes per second. Read when the group is created."));

	static float DataStreamIndependentMinBytesPerSecond = 32768.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMinBytesPerSecond(
		TEXT("net.Iris.DataStream.Independent.MinBytesPerSecond"),
		DataStreamIndependentMinBytesPerSecond,
		TEXT("Lowest send rate packet loss can bring an independent stream rate group to, in bytes per second. Read when the group is created."));

	static float DataStreamIndependentMaxBytesPerSecond = 0.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMaxBytesPerSecond(
		TEXT("net.Iris.DataStream.Independent.MaxBytesPerSecond"),
		DataStreamIndependentMaxBytesPerSecond,
		TEXT("Highest send rate of an independent stream rate group, in bytes per second. 0 uses the connection's rate limit (the net driver's MaxClientRate). Read when the group is created."));

	static float DataStreamIndependentIncreaseBytesPerSecondPerSecond = 65536.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentIncreaseBytesPerSecondPerSecond(
		TEXT("net.Iris.DataStream.Independent.IncreaseBytesPerSecondPerSecond"),
		DataStreamIndependentIncreaseBytesPerSecondPerSecond,
		TEXT("How fast an independent stream rate group's send rate rises while it has more to send than its rate allows. Read when the group is created."));

	static float DataStreamIndependentMildDecreaseFactor = 0.97f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMildDecreaseFactor(
		TEXT("net.Iris.DataStream.Independent.MildDecreaseFactor"),
		DataStreamIndependentMildDecreaseFactor,
		TEXT("An independent stream rate group's send rate is multiplied by this when one of its packets is lost while sustained loss stays within BackgroundLossRatio and the round trip isn't inflated, at most once per round trip. Read when the group is created."));

	static float DataStreamIndependentSevereDecreaseFactor = 0.5f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentSevereDecreaseFactor(
		TEXT("net.Iris.DataStream.Independent.SevereDecreaseFactor"),
		DataStreamIndependentSevereDecreaseFactor,
		TEXT("An independent stream rate group's send rate is multiplied by this on a packet loss once the sustained loss ratio reaches SevereLossRatio or the sustained round trip time reaches SevereRoundTripInflation; in between, the factor is interpolated from MildDecreaseFactor. Read when the group is created."));

	static float DataStreamIndependentSevereLossRatio = 0.2f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentSevereLossRatio(
		TEXT("net.Iris.DataStream.Independent.SevereLossRatio"),
		DataStreamIndependentSevereLossRatio,
		TEXT("Sustained packet loss ratio, 0 to 1, at which an independent stream rate group's send rate gets SevereDecreaseFactor on a loss and stops rising: the lowest loss ratio the group's own packet outcomes over LossSustainSeconds support at 95% confidence; other traffic on the connection doesn't count. Between BackgroundLossRatio and this, the decrease and the rise's slowdown grow in proportion; at or under BackgroundLossRatio, any sustained loss above the background is severe. Read when the group is created."));

	static float DataStreamIndependentBackgroundLossRatio = 0.05f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentBackgroundLossRatio(
		TEXT("net.Iris.DataStream.Independent.BackgroundLossRatio"),
		DataStreamIndependentBackgroundLossRatio,
		TEXT("Sustained packet loss ratio, 0 to 1, an independent stream rate group treats as the route's own background loss rather than a sign that its rate is too high: a lossy route such as Wi-Fi loses about as much whatever is sent. Up to it, every loss gets MildDecreaseFactor and the rise isn't slowed. Read when the group is created."));

	static float DataStreamIndependentLossSustainSeconds = 1.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentLossSustainSeconds(
		TEXT("net.Iris.DataStream.Independent.LossSustainSeconds"),
		DataStreamIndependentLossSustainSeconds,
		TEXT("How far back, in seconds whatever the frame rate, an independent stream rate group's own packet outcomes count toward its sustained loss ratio: the lowest loss ratio those outcomes support at 95% confidence, so a lone loss counts for little and many outcomes for close to their ratio; under 10 outcomes the group's own loss doesn't count. At most 10. 0 turns the sustained loss ratio off: every loss gets MildDecreaseFactor, more only with round trip inflation. Read when the group is created."));

	static float DataStreamIndependentSevereRoundTripInflation = 2.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentSevereRoundTripInflation(
		TEXT("net.Iris.DataStream.Independent.SevereRoundTripInflation"),
		DataStreamIndependentSevereRoundTripInflation,
		TEXT("The sustained round trip time, as a multiple of its recent lowest, at which the group's send rate stops rising, gets SevereDecreaseFactor on a loss, and takes the whole DelayDecreaseStep without one. Read when the group is created."));

	static float DataStreamIndependentCongestionRoundTripInflation = 1.5f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentCongestionRoundTripInflation(
		TEXT("net.Iris.DataStream.Independent.CongestionRoundTripInflation"),
		DataStreamIndependentCongestionRoundTripInflation,
		TEXT("The sustained round trip time, as a multiple of its recent lowest, at which the connection counts as congested: above it the group's send rate rises slower, moves toward its floor, and a loss lowers it by more than MildDecreaseFactor. Read when the group is created."));

	static float DataStreamIndependentDelaySustainSeconds = 0.5f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentDelaySustainSeconds(
		TEXT("net.Iris.DataStream.Independent.DelaySustainSeconds"),
		DataStreamIndependentDelaySustainSeconds,
		TEXT("How long the connection's smoothed round trip time must stay up before an independent stream rate group counts it as inflated: the sustained round trip time is its lowest over at least this long, so a ping spike or a short frame hitch doesn't move the rate; the smoothing stretches a hitch's rise, so a hitch counts once that stretch outlasts this. 0 takes the smoothed round trip time as it is. Kept to at most an eighth of RoundTripBaselineSeconds, so a sustained rise registers before the baseline follows it. Read when the group is created."));

	static float DataStreamIndependentMinCongestionDelaySeconds = 0.02f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMinCongestionDelaySeconds(
		TEXT("net.Iris.DataStream.Independent.MinCongestionDelaySeconds"),
		DataStreamIndependentMinCongestionDelaySeconds,
		TEXT("Least rise of the sustained round trip time over its recent lowest that counts as congestion, so a short round trip's jitter doesn't. Read when the group is created."));

	static float DataStreamIndependentCongestionFrameTimeAllowance = 2.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentCongestionFrameTimeAllowance(
		TEXT("net.Iris.DataStream.Independent.CongestionFrameTimeAllowance"),
		DataStreamIndependentCongestionFrameTimeAllowance,
		TEXT("Multiples of the longest recent interval between the connection's writes, on the wall clock the round trip time is measured on, that its sustained round trip time may also rise over its recent lowest without counting as congestion: an acknowledgement waits for the next frame on both ends, so long frames lengthen the round trip without any queue on the route. Read when the group is created."));

	static float DataStreamIndependentRoundTripBaselineSeconds = 10.0f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentRoundTripBaselineSeconds(
		TEXT("net.Iris.DataStream.Independent.RoundTripBaselineSeconds"),
		DataStreamIndependentRoundTripBaselineSeconds,
		TEXT("How long the connection's lowest smoothed round trip time, as an independent stream rate group sees it, stays the baseline congestion is measured against; while the group loses packets the baseline keeps its lowest. Read when the group is created."));

	static float DataStreamIndependentDelayDecreaseStep = 0.1f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentDelayDecreaseStep(
		TEXT("net.Iris.DataStream.Independent.DelayDecreaseStep"),
		DataStreamIndependentDelayDecreaseStep,
		TEXT("Share, 0 to 1, of the gap between an independent stream rate group's send rate and its floor closed once per round trip while the sustained round trip time is inflated, lost packets or not: this whole share at SevereRoundTripInflation, less below. The rate keeps rising alongside it, slowed by the same inflation. 0 leaves the rate to the losses. Read when the group is created."));

	static int32 DataStreamIndependentMinWriteBytes = 256;
	static FAutoConsoleVariableRef CVarDataStreamIndependentMinWriteBytes(
		TEXT("net.Iris.DataStream.Independent.MinWriteBytes"),
		DataStreamIndependentMinWriteBytes,
		TEXT("An independent stream may write this many bytes whenever its rate group has any credit left, putting the group's credit into debt, so a stream whose smallest write is larger than a tick's refill, such as a chunked stream's chunk, still sends at once. 0 holds every stream to the credit left."));

	static float DataStreamIndependentBurstSeconds = 0.1f;
	static FAutoConsoleVariableRef CVarDataStreamIndependentBurstSeconds(
		TEXT("net.Iris.DataStream.Independent.BurstSeconds"),
		DataStreamIndependentBurstSeconds,
		TEXT("Most send credit an independent stream rate group saves while idle, in seconds of its rate. Read when the group is created."));
}

class UDataStreamManager::FImpl
{
public:
	using EDataStreamState = UDataStream::EDataStreamState;

	enum class ECreateDataStreamFlags : uint8
	{
		// Create stream
		None,
		// Streams marked with bDynamicCreate will only be registered if this flag is set.
		RegisterIfStreamIsDynamic,
	};
	FRIEND_ENUM_CLASS_FLAGS(ECreateDataStreamFlags);

public:
	FImpl();
	~FImpl();

	void Init(const UDataStream::FInitParameters& InitParams);
	void Deinit();

	void Update(const FUpdateParameters& Params);

	EWriteResult BeginWrite(const UDataStream::FBeginWriteParameters& Params);
	UDataStream::EWriteResult WriteData(UE::Net::FNetSerializationContext& context, FDataStreamRecord const*& OutRecord);
	void EndWrite();
	void ReadData(UE::Net::FNetSerializationContext& context);
	void ProcessPacketDeliveryStatus(UE::Net::EPacketDeliveryStatus Status, FDataStreamRecord const* Record);
	bool HasAcknowledgedAllReliableData() const;
	bool HasDebugDataToSend() const;
	
	ECreateDataStreamResult CreateStream(const FName StreamName, ECreateDataStreamFlags Flags = ECreateDataStreamFlags::None);
	void CloseStream(const FName StreamName);

	const FDataStreamIndependentSendInfo* GetIndependentSendInfo(const FName StreamName) const;
	uint32 GetIndependentBitsInLastPacket() const { return IndependentBitsInLastPacket; }
	void SetDeliveryTime(double InCurrentTimeSeconds);

	const UDataStream* GetStream(const FName StreamName) const;
	UDataStream* GetStream(const FName StreamName);

	void SetSendStatus(const FName StreamName, EDataStreamSendStatus Status);
	EDataStreamSendStatus GetSendStatus(const FName StreamName) const;

	EDataStreamState GetStreamState(const FName StreamName) const;

	UE::Net::Private::FNetExports& GetNetExports();

	void AddReferencedObjects(FReferenceCollector& Collector);

private:
	struct FindStreamByName
	{
		inline FindStreamByName(FName InName) : Name(InName) {}
		
		inline bool operator()(const UDataStream* Stream) const { return Stream && Name.IsEqual(Stream->GetFName(), ENameCase::IgnoreCase, false); }
		inline bool operator()(const FDataStreamDefinition& Definition) const { return Name == Definition.DataStreamName; }

	private:
		FName Name;
	};

	struct FRecord : public FDataStreamRecord
	{
		TArray<const FDataStreamRecord*, TInlineAllocator<8>> DataStreamRecords;
		uint32 DataStreamMask;
		// What streams carried state changes in last record
		uint32 DataStreamStateMask;
		// Independent stream rate groups that wrote to the packet.
		uint32 RateGroupMask;
		// The packet held only independent streams' data.
		bool bIndependentOnly;
	};

	/** The independent streams sharing one send rate. */
	struct FRateGroup
	{
		FName Name;
		UE::Net::Private::FDataStreamRateController RateController;
		mutable FDataStreamIndependentSendInfo SendInfo;
	};

	void InitRecordStorage();
	void InitStream(UDataStream* Stream, FName StreamName);
	void InitStreams();
	void DestroyStream(uint32 StreamIndex);
	void SetStreamState(uint32 StreamIndex, EDataStreamState NewState);
	EDataStreamState GetStreamState(uint32 StreamIndex) const;
	ECreateDataStreamResult CreateStreamFromDefinition(const FDataStreamDefinition& Definition, ECreateDataStreamFlags Flags);
	ECreateDataStreamResult CreateStreamFromIndex(int32 StreamIndex);
	int32 FindOrAddRateGroup(FName GroupName);
	/** Every registered stream index, the streams that aren't independent first: the order streams are written and read in on both ends. */
	void UpdateStreamWriteOrder();
	bool IsIndependentStream(uint32 StreamIndex) const { return StreamRateGroup.IsValidIndex(StreamIndex) && StreamRateGroup[StreamIndex] != INDEX_NONE; }
	void MarkStreamStateDirty(uint32 StreamIndex);
	void HandleReceivedStreamState(UE::Net::FNetSerializationContext& Context, uint32 StreamIndex, EDataStreamState RecvdState);

private:
	static constexpr uint32 MaxStreamCount = 32U;
	static constexpr int32 MaxRateGroupCount = 32;
	static constexpr uint32 StreamCountBitCount = 5U; // Enough for 32 streams
	static constexpr uint32 StreamStateBitCount = 4U; // Enough for 16 states

	UE::Net::Private::FNetExports NetExports;

	// We can afford reserving space for a few pointers It's unlikely we will create anything close to 16 streams.
	TArray<TObjectPtr<UDataStream>> Streams;
	TArray<EDataStreamSendStatus> StreamSendStatus;
	TArray<EDataStreamState> StreamState;
	// The rate group of each independent stream, INDEX_NONE for the others.
	TArray<int32> StreamRateGroup;
	TArray<uint32> StreamWriteOrder;
	TArray<FRateGroup> RateGroups;
	UE::Net::EDataStreamWriteMode CurrentWriteMode = UE::Net::EDataStreamWriteMode::Full;
	double CurrentTimeSeconds = 0.0;
	double RealTimeSeconds = 0.0;
	float RoundTripTimeSeconds = 0.0f;
	uint32 RoundTripSampleCount = 0U;
	float PacketLossRatio = 0.0f;
	float ConnectionMaxBytesPerSecond = 0.0f;
	uint32 IndependentPacketsInFlight = 0U;
	uint32 IndependentBitsInLastPacket = 0U;
	TArray<FRecord> RecordStorage;
	TResizableCircularQueue<FRecord*> Records;
	UDataStream::FInitParameters InitParameters;
	uint32 DirtyStreamsMask = 0U;
};

static_assert((uint32)(UDataStream::EDataStreamState::Count) <= 15U, "EDataStreamState must fit in 4 bits.");

UDataStreamManager::UDataStreamManager()
{
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		Impl = MakePimpl<FImpl>();
	}
}

UDataStreamManager::~UDataStreamManager()
{
}

void UDataStreamManager::Init(const UDataStream::FInitParameters& InitParams)
{
	UDataStream::FInitParameters Params(this, InitParams);
	Impl->Init(Params);
}

void UDataStreamManager::Deinit()
{
	Impl->Deinit();
}

void UDataStreamManager::Update(const FUpdateParameters& Params)
{
	Impl->Update(Params);
}

UDataStream::EWriteResult UDataStreamManager::BeginWrite(const UDataStream::FBeginWriteParameters& Params)
{
	return Impl->BeginWrite(Params);
}

void UDataStreamManager::EndWrite()
{
	Impl->EndWrite();
}

UDataStream::EWriteResult UDataStreamManager::WriteData(UE::Net::FNetSerializationContext& Context, FDataStreamRecord const*& OutRecord)
{
	return Impl->WriteData(Context, OutRecord);
}

void UDataStreamManager::ReadData(UE::Net::FNetSerializationContext& Context)
{
	return Impl->ReadData(Context);
}

void UDataStreamManager::ProcessPacketDeliveryStatus(UE::Net::EPacketDeliveryStatus Status, FDataStreamRecord const* Record)
{
	return Impl->ProcessPacketDeliveryStatus(Status, Record);
}

bool UDataStreamManager::HasAcknowledgedAllReliableData() const
{
	return Impl->HasAcknowledgedAllReliableData();
}

bool UDataStreamManager::HasDebugDataToSend() const
{
	return Impl->HasDebugDataToSend();
}

bool UDataStreamManager::IsKnownStreamDefinition(const FName StreamName)
{
	const UDataStreamDefinitions* StreamDefinitions = GetDefault<UDataStreamDefinitions>();
	return StreamDefinitions->FindDefinition(StreamName) != nullptr;
}

ECreateDataStreamResult UDataStreamManager::CreateStream(const FName StreamName)
{
	return Impl->CreateStream(StreamName);
}

UDataStream* UDataStreamManager::GetStream(const FName StreamName)
{
	return Impl->GetStream(StreamName);
}

const UDataStream* UDataStreamManager::GetStream(const FName StreamName) const
{
	return Impl->GetStream(StreamName);
}

void UDataStreamManager::CloseStream(const FName StreamName)
{
	Impl->CloseStream(StreamName);
}

UDataStream::EDataStreamState UDataStreamManager::GetStreamState(const FName StreamName) const
{
	return Impl->GetStreamState(StreamName);
}

void UDataStreamManager::SetSendStatus(const FName StreamName, EDataStreamSendStatus Status)
{
	return Impl->SetSendStatus(StreamName, Status);
}

EDataStreamSendStatus UDataStreamManager::GetSendStatus(const FName StreamName) const
{
	return Impl->GetSendStatus(StreamName);
}

const FDataStreamIndependentSendInfo* UDataStreamManager::GetIndependentSendInfo(const FName StreamName) const
{
	return Impl->GetIndependentSendInfo(StreamName);
}

uint32 UDataStreamManager::GetIndependentBitsInLastPacket() const
{
	return Impl->GetIndependentBitsInLastPacket();
}

void UDataStreamManager::SetDeliveryTime(double CurrentTimeSeconds)
{
	Impl->SetDeliveryTime(CurrentTimeSeconds);
}

UE::Net::Private::FNetExports& UDataStreamManager::GetNetExports()
{
	return Impl->GetNetExports();
}

void UDataStreamManager::AddReferencedObjects(UObject* Object, FReferenceCollector& Collector)
{
	Super::AddReferencedObjects(Object, Collector);

	UDataStreamManager* StreamManager = CastChecked<UDataStreamManager>(Object);
	if (FImpl* Impl = StreamManager->Impl.Get())
	{
		Impl->AddReferencedObjects(Collector);
	}
}

// FImpl
UDataStreamManager::FImpl::FImpl()
{
}

UDataStreamManager::FImpl::~FImpl()
{
}

void UDataStreamManager::FImpl::Init(const UDataStreamManager::FInitParameters& InitParams)
{
	InitParameters = InitParams;
	InitParameters.NetExports = &NetExports;

	InitRecordStorage();
	InitStreams();
}

void UDataStreamManager::FImpl::Deinit()
{
	// Discard all records
	for (SIZE_T RecordIt = 0, RecordEndIt = Records.Count(); RecordIt != RecordEndIt; ++RecordIt)
	{
		const FDataStreamRecord* const Record = Records.Peek();
		ProcessPacketDeliveryStatus(UE::Net::EPacketDeliveryStatus::Discard, Record);
	}

	for (UDataStream* Stream : Streams)
	{
		if (IsValid(Stream))
		{
			Stream->Deinit();
			Stream->MarkAsGarbage();
		}
	}

	Streams.Reset();
	StreamSendStatus.Reset();
	StreamState.Reset();
	StreamRateGroup.Reset();
	StreamWriteOrder.Reset();
	RateGroups.Reset();
}

void UDataStreamManager::FImpl::Update(const FUpdateParameters& Params)
{
	for (UDataStream* Stream : Streams)
	{
		if (IsValid(Stream))
		{
			Stream->Update(Params);
		}
	}
}

void UDataStreamManager::FImpl::DestroyStream(uint32 StreamIndex)
{
	UDataStream* Stream = Streams[StreamIndex];
	if (IsValid(Stream))
	{
		Stream->Deinit();
		Stream->MarkAsGarbage();
		Streams[StreamIndex] = nullptr;
		StreamState[StreamIndex] = EDataStreamState::Invalid;
		StreamSendStatus[StreamIndex] = EDataStreamSendStatus::Pause;
	}
}

UDataStreamManager::EWriteResult UDataStreamManager::FImpl::BeginWrite(const UDataStream::FBeginWriteParameters& Params)
{
	const SIZE_T StreamCount = Streams.Num();
	if (StreamCount == 0)
	{
		return EWriteResult::NoData;
	}

	TObjectPtr<UDataStream>* StreamData = Streams.GetData();
	const EDataStreamSendStatus* SendStatusData = StreamSendStatus.GetData();

	CurrentWriteMode = Params.WriteMode;
	RoundTripTimeSeconds = Params.RoundTripTimeSeconds;
	RoundTripSampleCount = Params.RoundTripSampleCount;
	PacketLossRatio = Params.PacketLossRatio;
	ConnectionMaxBytesPerSecond = Params.ConnectionMaxBytesPerSecond;
	for (FRateGroup& RateGroup : RateGroups)
	{
		RateGroup.RateController.SetConnectionMaxBytesPerSecond(ConnectionMaxBytesPerSecond);
	}
	if (Params.CurrentTimeSeconds > 0.0)
	{
		CurrentTimeSeconds = Params.CurrentTimeSeconds;
		RealTimeSeconds = Params.RealTimeSeconds;
		for (FRateGroup& RateGroup : RateGroups)
		{
			RateGroup.RateController.Refill(CurrentTimeSeconds, RealTimeSeconds, RoundTripTimeSeconds, RoundTripSampleCount);
		}
	}

	const bool bIndependentEnabled = UE::Net::Private::bDataStreamIndependentBandwidthEnabled;
	const bool bOwnPackets = Params.WriteMode == UE::Net::EDataStreamWriteMode::Independent;
	if (bOwnPackets && (!bIndependentEnabled || IndependentPacketsInFlight >= static_cast<uint32>(FMath::Max(UE::Net::Private::DataStreamIndependentMaxPacketsInFlight, 0))))
	{
		return EWriteResult::NoData;
	}

	// Stream state changes go in the other write modes' packets.
	UDataStream::EWriteResult CombinedWriteResult = (DirtyStreamsMask == 0U || bOwnPackets) ? UDataStream::EWriteResult::NoData : UDataStream::EWriteResult::HasMoreData;
	bool bExcludedStreamBeganWrite = false;

	for (SIZE_T StreamIt = 0, StreamEndIt = StreamCount; StreamIt != StreamEndIt; ++StreamIt)
	{
		UDataStream* Stream = StreamData[StreamIt];
		const EDataStreamSendStatus SendStatus = SendStatusData[StreamIt];
		if (SendStatus == EDataStreamSendStatus::Pause)
		{
			continue;
		}

		const bool bIndependent = bIndependentEnabled && IsIndependentStream(static_cast<uint32>(StreamIt));
		if (bOwnPackets && !bIndependent)
		{
			continue;
		}

		const EWriteResult WriteResult = Stream->BeginWrite(Params);

		// An independent stream's data never makes the other streams' batch longer: it gets packets of its own instead.
		if (bIndependent)
		{
			UE::Net::Private::FDataStreamRateController& RateController = RateGroups[StreamRateGroup[static_cast<int32>(StreamIt)]].RateController;
			const bool bOutOfCredit = RateController.GetCreditBits() == 0U;
			if (bOutOfCredit && WriteResult == EWriteResult::HasMoreData)
			{
				RateController.NoteHeldBack();
			}
			if (!bOwnPackets || bOutOfCredit)
			{
				bExcludedStreamBeganWrite |= WriteResult != EWriteResult::NoData;
				continue;
			}
		}
		CombinedWriteResult = (CombinedWriteResult == EWriteResult::HasMoreData || WriteResult == EWriteResult::HasMoreData) ? EWriteResult::HasMoreData : WriteResult;
	}

	// The channel only calls EndWrite after a write it was told has data, so close the write here for a stream whose data was left out.
	if (CombinedWriteResult == EWriteResult::NoData && bExcludedStreamBeganWrite)
	{
		EndWrite();
	}

	return CombinedWriteResult;
}

void UDataStreamManager::FImpl::EndWrite()
{
	const SIZE_T StreamCount = Streams.Num();

	TObjectPtr<UDataStream>* StreamData = Streams.GetData();
	const EDataStreamSendStatus* SendStatusData = StreamSendStatus.GetData();

	const bool bOwnPackets = CurrentWriteMode == UE::Net::EDataStreamWriteMode::Independent;
	for (SIZE_T StreamIt = 0, StreamEndIt = StreamCount; StreamIt != StreamEndIt; ++StreamIt)
	{
		UDataStream* Stream = StreamData[StreamIt];
		const EDataStreamSendStatus SendStatus = SendStatusData[StreamIt];
		if (SendStatus == EDataStreamSendStatus::Pause || (bOwnPackets && !IsIndependentStream(static_cast<uint32>(StreamIt))))
		{
			continue;
		}

		Stream->EndWrite();
	}
}

UDataStreamManager::EWriteResult UDataStreamManager::FImpl::WriteData(UE::Net::FNetSerializationContext& Context, FDataStreamRecord const*& OutRecord)
{
	using namespace UE::Net;
	using namespace UE::Net::Private;

	const int32 StreamCount = Streams.Num();
	if (StreamCount <= 0)
	{
		return EWriteResult::NoData;
	}

	// Is the packet window full? Unexpected.
	if (Records.Count() == Records.AllocatedCapacity())
	{
		ensureMsgf(false, TEXT("DataStreamManager record storage is full."));
		return EWriteResult::NoData;
	}

	IndependentBitsInLastPacket = 0U;
	const bool bIndependentEnabled = UE::Net::Private::bDataStreamIndependentBandwidthEnabled;
	const bool bOwnPacket = CurrentWriteMode == UE::Net::EDataStreamWriteMode::Independent;
	if (bOwnPacket && (!bIndependentEnabled || IndependentPacketsInFlight >= static_cast<uint32>(FMath::Max(UE::Net::Private::DataStreamIndependentMaxPacketsInFlight, 0))))
	{
		return EWriteResult::NoData;
	}

	FRecord TempRecord;
	TempRecord.DataStreamRecords.SetNumZeroed(StreamCount);
	TempRecord.RateGroupMask = 0U;
	TempRecord.bIndependentOnly = bOwnPacket;
	FDataStreamRecord const** TempStreamRecords = TempRecord.DataStreamRecords.GetData();

	FNetBitStreamWriter ManagerStream = Context.GetBitStreamWriter()->CreateSubstream();
	// This will write the number of bits required for the StreamBitCount
	ManagerStream.WriteBits(0U, StreamCountBitCount);
	// Will be rewritten later to contain a bit mask for all streams that have written data.
	ManagerStream.WriteBits(0U, StreamCount);

	const bool bHasStreamsWithDirtyState = DirtyStreamsMask != 0U && !bOwnPacket;
	if (ManagerStream.WriteBool(bHasStreamsWithDirtyState))
	{
		ManagerStream.WriteBits(DirtyStreamsMask, StreamCount);
	}

	TObjectPtr<UDataStream>* StreamData = Streams.GetData();
	const EDataStreamSendStatus* SendStatusData = StreamSendStatus.GetData();

	UDataStream::EWriteResult CombinedWriteResult = bHasStreamsWithDirtyState ? UDataStream::EWriteResult::Ok : UDataStream::EWriteResult::NoData;

	// Write rare datastream state changes
	if (bHasStreamsWithDirtyState)
	{
		TArray<EDataStreamState> OldStreamState = StreamState;
		for (uint32 StreamIt = 0U, StreamEndIt = StreamCount, CurrentStreamMask = 1U; StreamIt != StreamEndIt; ++StreamIt, CurrentStreamMask += CurrentStreamMask)
		{
			if (DirtyStreamsMask & CurrentStreamMask)
			{
				const EDataStreamState State = GetStreamState(StreamIt);
				// Write state
				ManagerStream.WriteBits((uint32)State, StreamStateBitCount);
				UE_LOG_DATASTREAM_CONN(Verbose, "WriteStreamState for StreamIndex: %u, State: %ls", StreamIt, LexToString(State));
				switch (State)
				{
					case EDataStreamState::PendingCreate:
					{
						// If we would like to add more data for create, this would be the spot.
						SetStreamState(StreamIt, EDataStreamState::WaitOnCreateConfirmation);
						break;
					}
					case EDataStreamState::PendingClose:
					{
						// For now, if we have no data to flush we can go directly to WaitOnCloseConfirmation
						UDataStream* Stream = Streams[StreamIt];
						if (Stream->HasAcknowledgedAllReliableData())
						{
							SetStreamState(StreamIt, EDataStreamState::WaitOnCloseConfirmation);
						}
						break;
					}
					default:
					{
						break;
					}
				}
			}
		}
	}

	// If we can't fit our header we can't fit anything else either.
	if (ManagerStream.IsOverflown())
	{
		Context.GetBitStreamWriter()->DiscardSubstream(ManagerStream);
		return EWriteResult::NoData;
	}

	{
		// Init export record
		NetExports.InitExportRecordForPacket();

		// Setup export context for this packet
		FNetExportContext::FBatchExports CurrentPacketBatchExports;
		FNetExports::FExportScope ExportScope = NetExports.MakeExportScope(Context, CurrentPacketBatchExports);

		const bool bWriteIndependentStreams = bOwnPacket || CurrentWriteMode == UE::Net::EDataStreamWriteMode::Full;

		uint32 DataStreamMask = 0;
		for (const uint32 StreamIt : StreamWriteOrder)
		{
			if (StreamIt >= static_cast<uint32>(StreamCount))
			{
				continue;
			}
			const uint32 CurrentStreamMask = 1U << StreamIt;
			UDataStream* Stream = StreamData[StreamIt];
			const EDataStreamSendStatus SendStatus = SendStatusData[StreamIt];
			if (SendStatus == EDataStreamSendStatus::Pause)
			{
				continue;
			}

			// We only write stream data of the stream is considered is open
			const EDataStreamState State = StreamState[StreamIt];
			if (!(State == EDataStreamState::Open || State == EDataStreamState::PendingClose))
			{
				continue;
			}

			// With independent bandwidth off, an independent stream is written like the others, in the same order.
			const bool bIndependent = bIndependentEnabled && IsIndependentStream(StreamIt);
			if (bIndependent ? !bWriteIndependentStreams : bOwnPacket)
			{
				continue;
			}

			const uint32 BitsLeft = ManagerStream.GetBitsLeft();
			FRateGroup* RateGroup = bIndependent ? &RateGroups[StreamRateGroup[StreamIt]] : nullptr;
			const uint32 CreditBits = RateGroup ? RateGroup->RateController.GetCreditBits() : BitsLeft;
			if (RateGroup && CreditBits == 0U)
			{
				RateGroup->RateController.NoteHeldBack();
				continue;
			}
			// Some credit left lets a stream write at least MinWriteBytes, such as a whole chunk of a chunked stream, so it never waits
			// for credit to build up while later streams of its group spend every refill. The group's credit goes into debt for it.
			const uint32 MinWriteBits = static_cast<uint32>(FMath::Max(UE::Net::Private::DataStreamIndependentMinWriteBytes, 0)) * 8U;
			const uint32 MaxBits = FMath::Min(BitsLeft, FMath::Max(CreditBits, RateGroup ? MinWriteBits : 0U));

			FNetBitStreamWriter SubBitStream = ManagerStream.CreateSubstream(MaxBits);
			FNetSerializationContext SubContext = Context.MakeSubContext(&SubBitStream);

			const FDataStreamRecord* SubRecord = nullptr;
			const EWriteResult WriteResult = Stream->WriteData(SubContext, SubRecord);
			if (WriteResult == EWriteResult::NoData || SubContext.HasError())
			{
				checkf(SubRecord == nullptr, TEXT("DataStream '%s' provided a record despite errors or returning NoData."), ToCStr(Stream->GetFName().GetPlainNameString()));
				ManagerStream.DiscardSubstream(SubBitStream);

				if (SubContext.HasError())
				{
					Context.SetError(SubContext.GetError(), false);
					break;
				}
				else
				{
					continue;
				}
			}

			// Only update DataStreamMask if data was written. 
			if (SubBitStream.GetPosBits() > 0U)
			{
				DataStreamMask |= CurrentStreamMask;		
				TempStreamRecords[StreamIt] = SubRecord;
			}
			else
			{
				ensureMsgf(SubRecord == nullptr, TEXT("DataStream '%s' provided a record despite not writing any data."), ToCStr(Stream->GetFName().GetPlainNameString()));
			}

			const uint32 BitsWritten = SubBitStream.GetPosBits();
			ManagerStream.CommitSubstream(SubBitStream);

			if (RateGroup)
			{
				RateGroup->RateController.Spend(BitsWritten);
				IndependentBitsInLastPacket += BitsWritten;
				if (BitsWritten > 0U)
				{
					TempRecord.RateGroupMask |= 1U << StreamRateGroup[StreamIt];
				}
				const bool bHeldBackByCredit = WriteResult == EWriteResult::HasMoreData && MaxBits < BitsLeft;
				if (bHeldBackByCredit)
				{
					RateGroup->RateController.NoteHeldBack();
				}

				// Only the independent streams' own packets continue for their data.
				if (!bOwnPacket || bHeldBackByCredit)
				{
					continue;
				}
			}

			// Set CombinedWriteResult to HasMoreData if any of the result variables is HasMoreData, otherwise take the WriteResult, which will be 'Ok'.
			CombinedWriteResult = (CombinedWriteResult == EWriteResult::HasMoreData || WriteResult == EWriteResult::HasMoreData) ? EWriteResult::HasMoreData : WriteResult;
		}

		if (!(DataStreamMask || bHasStreamsWithDirtyState))
		{
			Context.GetBitStreamWriter()->DiscardSubstream(ManagerStream);
			// Technically we could also return EWriteResult::HasMoreData
			CombinedWriteResult = EWriteResult::NoData;
			IndependentBitsInLastPacket = 0U;
		}
		else
		{
			// Fixup manager header
			{
				const uint32 CurrentBitPos = ManagerStream.GetPosBits();
				ManagerStream.Seek(0);
				ManagerStream.WriteBits(StreamCount - 1U, StreamCountBitCount);
				ManagerStream.WriteBits(DataStreamMask, StreamCount);
				ManagerStream.Seek(CurrentBitPos);
				Context.GetBitStreamWriter()->CommitSubstream(ManagerStream);
			}

			// A packet with a record must be sent, also when only streams that don't decide whether the batch continues wrote to it.
			if (CombinedWriteResult == EWriteResult::NoData)
			{
				CombinedWriteResult = EWriteResult::Ok;
			}

			// Fixup and store record
			TempRecord.DataStreamMask = DataStreamMask;
			TempRecord.DataStreamStateMask = bHasStreamsWithDirtyState ? DirtyStreamsMask : 0U;
			if (bHasStreamsWithDirtyState)
			{
				DirtyStreamsMask = 0U;
			}
			if (bOwnPacket)
			{
				++IndependentPacketsInFlight;
			}

			FRecord*& Record = Records.Enqueue_GetRef();
			*Record = MoveTemp(TempRecord);

			OutRecord = Record;

			// Push exports and update export record
			NetExports.CommitExportsToRecord(ExportScope);
			NetExports.PushExportRecordForPacket();
		}
	}

	// Suppress clang analyzer false positive about Context retaining reference to ExportScope's member.
	// The FExportScope destructor restores the original ExportContext before this return.
	UE_CLANG_SUPPRESS
	return CombinedWriteResult;
}

void UDataStreamManager::FImpl::MarkStreamStateDirty(uint32 StreamIndex)
{
	DirtyStreamsMask |= 1U << StreamIndex;
}

UDataStream::EDataStreamState UDataStreamManager::FImpl::GetStreamState(uint32 StreamIndex) const
{
	return StreamState[StreamIndex];
}

void UDataStreamManager::FImpl::SetStreamState(uint32 StreamIndex, EDataStreamState NewState)
{
	const EDataStreamState CurrentState = StreamState[StreamIndex];

	switch (CurrentState)
	{
		case EDataStreamState::Invalid:
		{
			if (NewState == EDataStreamState::Invalid)
			{
				// This means that we have rejected a PendingCreate request
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::PendingCreate)
			{
				// Next write will respond with PendingCreate to confirm
				goto AcceptStateChange;
			}
		}
		break;
		
		case EDataStreamState::PendingCreate:
		{
			if (NewState == EDataStreamState::Invalid)
			{
				// Local request to close stream that has not yet been sent.
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::WaitOnCreateConfirmation)			
			{
				// We have sent PendingCreate request
				goto AcceptStateChange;
			}
		}
		break;
		
		case EDataStreamState::WaitOnCreateConfirmation:
		{
			if (NewState == EDataStreamState::PendingCreate)
			{
				// We have dropped WaitOnCreateConfirmation (or PendingCreate)
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::PendingClose)
			{
				// API call to close
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::Open)
			{
				// Received PendingCreate/Open from other side to confirm
				goto AcceptStateChange;

			}
			else if (NewState == EDataStreamState::Invalid)
			{
				// Received reject from other side.
				goto AcceptStateChange;
			}
		}
		break;

		case EDataStreamState::Open:
		{
			if (NewState == EDataStreamState::PendingClose)
			{
				// API call to close or request from other side to close
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::Open)
			{
				// Received PendingCreate/Open from other side to confirm
				// nothing should be done.
				return;
			}
		}
		break;

		case EDataStreamState::PendingClose:
		{
			if (NewState == EDataStreamState::PendingClose)
			{
				// API call to close or request from other side to close
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::WaitOnCloseConfirmation)
			{
				// We are flushed and can cleanup
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::Open)
			{
				// Received PendingCreate/Open from other side to confirm
				// nothing should be done.
				return;
			}
		}
		break;

		case EDataStreamState::WaitOnCloseConfirmation:
		{
			if (NewState == EDataStreamState::PendingClose)
			{
				// We dropped PendingClose
				goto AcceptStateChange;				
			}
			else if (NewState == EDataStreamState::WaitOnCloseConfirmation)
			{
				// Other side has confirmed close
				goto AcceptStateChange;
			}
			else if (NewState == EDataStreamState::Invalid)
			{
				// We can cleanup
				goto AcceptStateChange;
			}
		}
		break;

		default:
		break;
	};

	UE_LOG_DATASTREAM_CONN(Verbose, "SetDataStreamState Reject: for StreamIndex: %u, CurrentState: %ls, NewState: %ls", StreamIndex, LexToString(CurrentState), LexToString(NewState));
	ensure(false);
	return;

AcceptStateChange:
	UE_LOG_DATASTREAM_CONN(Verbose, "SetDataStreamState Accept: for StreamIndex: %u, CurrentState: %ls, NewState: %ls", StreamIndex, LexToString(CurrentState), LexToString(NewState));
	StreamState[StreamIndex] = NewState;
	MarkStreamStateDirty(StreamIndex);
	return;
}

void UDataStreamManager::FImpl::HandleReceivedStreamState(UE::Net::FNetSerializationContext& Context, uint32 StreamIndex, EDataStreamState RecvdState)
{
	UDataStream* DataStream = Streams[StreamIndex];
	const EDataStreamState CurrentState = GetStreamState(StreamIndex);

	auto HandleUnexpectedState = [&CurrentState, &RecvdState, &StreamIndex, &Context, this]()
	{
		UE_LOG_DATASTREAM_CONN(Error, "Received invalid DataStream State: %ls for StreamIndex: %u, while in State: %ls", LexToString(RecvdState), StreamIndex, LexToString(CurrentState));
		Context.SetError(TEXT("Invalid DataStreamState"));
		// Just for log attention
		ensure(false);
	};

	switch (RecvdState)
	{
		case EDataStreamState::PendingCreate:
		{
			// PendingCreate is received to request or confirm open/create
			if (CurrentState == EDataStreamState::Invalid)
			{
				// Create stream
				if (CreateStreamFromIndex(StreamIndex) != ECreateDataStreamResult::Success)
				{
					// If we fail, we set state as Invalid and send that to server.
					SetStreamState(StreamIndex, EDataStreamState::Invalid);
				}
			}
			else if (CurrentState == EDataStreamState::WaitOnCreateConfirmation)
			{
				// Other side have now confirmed open
				SetStreamState(StreamIndex, EDataStreamState::Open);
			}
			else
			{
				HandleUnexpectedState();
			}
		}
		break;

		case EDataStreamState::Open:
		{
			// Open is received when other side has accepted stream
			if (CurrentState == EDataStreamState::WaitOnCreateConfirmation)
			{
				// We have now completed open handshake and can send data.
				SetStreamState(StreamIndex, EDataStreamState::Open);
			}
			else if (CurrentState == EDataStreamState::Open)
			{
				// We are already open, nothing to do
			}
			else
			{
				HandleUnexpectedState();
			}
		}
		break;
		
		case EDataStreamState::PendingClose:
		{						
			if (CurrentState == EDataStreamState::PendingCreate)
			{
				// Received Pending close while we have yet to acknowledge or sent create
				SetStreamState(StreamIndex, EDataStreamState::WaitOnCreateConfirmation);
				SetStreamState(StreamIndex, EDataStreamState::PendingClose);
			} 
			else if (CurrentState == EDataStreamState::WaitOnCreateConfirmation || CurrentState == EDataStreamState::Open)
			{
				// Pending close is received when other side has started to close the connection
				// there might still be data to be flushed but no new data should be written
				SetStreamState(StreamIndex, EDataStreamState::PendingClose);
			}
			else if (CurrentState == EDataStreamState::PendingClose)
			{
				UDataStream* Stream = Streams[StreamIndex];
				if (Stream->HasAcknowledgedAllReliableData())
				{
					SetStreamState(StreamIndex, EDataStreamState::WaitOnCloseConfirmation);
				}
				else
				{
					UE_LOG_DATASTREAM_CONN(Verbose, "Flushing DataStream StreamIndex: %u in State: %ls", StreamIndex, LexToString(CurrentState));
					MarkStreamStateDirty(StreamIndex);
				}
			}
			else if (CurrentState == EDataStreamState::WaitOnCloseConfirmation)
			{
				// Trigger update of state machine as other side might still be flushing
				MarkStreamStateDirty(StreamIndex);				
			}
			else
			{
				HandleUnexpectedState();
			}
		}
		break;

		case EDataStreamState::WaitOnCloseConfirmation:
		{
			if (CurrentState == EDataStreamState::WaitOnCloseConfirmation)
			{
				SetStreamState(StreamIndex, EDataStreamState::Invalid);
				DestroyStream(StreamIndex);
			}
			else if (CurrentState == EDataStreamState::PendingClose)
			{
				if (DataStream->HasAcknowledgedAllReliableData())
				{
					SetStreamState(StreamIndex, EDataStreamState::WaitOnCloseConfirmation);
				}
				else
				{
					// Trigger update of state machine as other side might still be flushing
					UE_LOG_DATASTREAM_CONN(Verbose, "Flushing DataStream StreamIndex: %u in State: %ls", StreamIndex, LexToString(CurrentState));
					MarkStreamStateDirty(StreamIndex);
				}
			}
			else
			{
				HandleUnexpectedState();
			}
		}
		break;

		case EDataStreamState::Invalid:
		{
			// Sent when a stream is invalidated
			if (CurrentState == EDataStreamState::Invalid)
			{
				// Do nothing
			}
			else if (CurrentState == EDataStreamState::WaitOnCreateConfirmation)
			{
				// Report error and close stream
				SetStreamState(StreamIndex, EDataStreamState::PendingClose);
				SetStreamState(StreamIndex, EDataStreamState::WaitOnCloseConfirmation);

				SetStreamState(StreamIndex, EDataStreamState::Invalid);
				DestroyStream(StreamIndex);
			}
			else if (CurrentState == EDataStreamState::WaitOnCloseConfirmation)
			{
				// Ready to destroy
				SetStreamState(StreamIndex, EDataStreamState::Invalid);
				DestroyStream(StreamIndex);
			}
			else
			{
				HandleUnexpectedState();
			}
		}
		break;

		default:
			HandleUnexpectedState();
			break;
	}
}

void UDataStreamManager::FImpl::ReadData(UE::Net::FNetSerializationContext& Context)
{
	using namespace UE::Net;

	FNetBitStreamReader* Stream = Context.GetBitStreamReader();
	const uint32 StreamCount = 1U + Stream->ReadBits(StreamCountBitCount);
	const uint32 DataStreamMask = Stream->ReadBits(StreamCount);

	// Read and apply stream state changes
	const bool bHasDataStreamStateChanges = Stream->ReadBool();
	const uint32 DataStreamsWithChangedStateMask = bHasDataStreamStateChanges ? Stream->ReadBits(StreamCount) : 0U;

	if (Context.HasErrorOrOverflow())
	{
		return;
	}

	// Validate the received information
	if (StreamCount > uint32(Streams.Num()) || (DataStreamMask == 0U && !bHasDataStreamStateChanges))
	{
		Context.SetError(GNetError_BitStreamError);
		return;
	}

	TObjectPtr<UDataStream>* StreamData = Streams.GetData();

	if (bHasDataStreamStateChanges)
	{
		for (uint32 StreamIt = 0, StreamEndIt = StreamCount, Mask = 1U; StreamIt != StreamEndIt; ++StreamIt, Mask += Mask)
		{
			if (DataStreamsWithChangedStateMask & Mask)
			{
				// Read Stream state
				EDataStreamState RcvdState = (EDataStreamState)Stream->ReadBits(StreamStateBitCount);

				// If something went wrong we should stop deserializing immediately.
				if (Context.HasErrorOrOverflow())
				{
					return;
				}

				UE_LOG_DATASTREAM_CONN(Verbose, "ReadStreamState for StreamIndex: %u, State: %ls", StreamIt, LexToString(RcvdState));
				HandleReceivedStreamState(Context, StreamIt, RcvdState);
			}
		}
	}

	for (const uint32 StreamIt : StreamWriteOrder)
	{
		if (StreamIt < StreamCount && (DataStreamMask & (1U << StreamIt)))
		{
			// We should always have a DataStream here.
			UDataStream* DataStream = StreamData[StreamIt];
			if (ensure(DataStream))
			{
				DataStream->ReadData(Context);
			}
			// If something went wrong we should stop deserializing immediately.
			if (Context.HasErrorOrOverflow())
			{
				break;
			}
		}
	}
}

void UDataStreamManager::FImpl::ProcessPacketDeliveryStatus(UE::Net::EPacketDeliveryStatus Status, FDataStreamRecord const* InRecord)
{
	const FRecord* Record = Records.Peek();
	check(Record == InRecord);

	// Process delivery notifications for our NetExports
	NetExports.ProcessPacketDeliveryStatus(Status);

	if (Record->bIndependentOnly)
	{
		IndependentPacketsInFlight = IndependentPacketsInFlight > 0U ? IndependentPacketsInFlight - 1U : 0U;
	}
	for (int32 GroupIndex = 0; GroupIndex < RateGroups.Num(); ++GroupIndex)
	{
		if ((Record->RateGroupMask & (1U << GroupIndex)) == 0U)
		{
			continue;
		}
		if (Status == UE::Net::EPacketDeliveryStatus::Delivered)
		{
			RateGroups[GroupIndex].RateController.OnPacketDelivered(CurrentTimeSeconds);
		}
		else if (Status == UE::Net::EPacketDeliveryStatus::Lost)
		{
			RateGroups[GroupIndex].RateController.OnPacketLost(CurrentTimeSeconds, RoundTripTimeSeconds);
		}
	}

	// Forward the call to each DataStream that was included in the record.
	const uint32 DataStreamMask = Record->DataStreamMask;
	const uint32 DataStreamStateMask = Record->DataStreamStateMask;
	const uint32 StreamCount = Streams.Num();

	TObjectPtr<UDataStream>* StreamData = Streams.GetData();
	for (uint32 StreamIt = 0, StreamEndIt = StreamCount, Mask = 1U; StreamIt != StreamEndIt; ++StreamIt, Mask += Mask)
	{
		if (DataStreamStateMask & Mask)
		{
			// State transitions are driven explicitly, but if we drop a transition we must dirty the StreamState to trigger a write.			
			if  (Status == UE::Net::EPacketDeliveryStatus::Lost)
			{
				UE_LOG_DATASTREAM_CONN(Verbose, "ProcessPacketDeliveryStatus Handle Lost DataStream State for StreamIndex: %u CurrentState: %ls ", StreamIt, LexToString(StreamState[StreamIt]));

				// Note: As we do not store actual lost state in record, we are pessimistic for pendingcreate/close
				if (StreamState[StreamIt] == EDataStreamState::WaitOnCreateConfirmation)
				{
					SetStreamState(StreamIt, EDataStreamState::PendingCreate);
				}
				else if (StreamState[StreamIt] == EDataStreamState::WaitOnCloseConfirmation)
				{
					SetStreamState(StreamIt, EDataStreamState::PendingClose);
				}
				MarkStreamStateDirty(StreamIt);
			}
		}

		if (DataStreamMask & Mask)
		{
			UDataStream* DataStream = StreamData[StreamIt];
			// We should always have a DataStream here.
			if (ensure(DataStream))
			{
				DataStream->ProcessPacketDeliveryStatus(Status, Record->DataStreamRecords[StreamIt]);
			}
		}
	}

	Records.Pop();
}

bool UDataStreamManager::FImpl::HasDebugDataToSend() const
{
	for (TObjectPtr<const UDataStream> Stream : Streams)
	{
		if (Stream && Stream->HasDebugDataToSend())
		{
			return true;
		}
	}

	return false;
}

bool UDataStreamManager::FImpl::HasAcknowledgedAllReliableData() const
{
	for (TObjectPtr<const UDataStream> Stream : Streams)
	{
		if (Stream && !Stream->HasAcknowledgedAllReliableData())
		{
			return false;
		}
	}

	return true;
}

void UDataStreamManager::FImpl::CloseStream(const FName StreamName)
{
	// Find index
	const UDataStreamDefinitions* StreamDefinitions = GetDefault<UDataStreamDefinitions>();
	const FDataStreamDefinition* Definition = StreamDefinitions->FindDefinition(StreamName);

	if (!Definition)
	{
		UE_LOG_DATASTREAM_CONN(Warning, "UDataStreamManager::FImpl::CloseStream No DataStreamDefinition exists for name '%ls' exists.", ToCStr(StreamName.GetPlainNameString()));
		return;
	}

	if (!Definition->bDynamicCreate)
	{
		UE_LOG_DATASTREAM_CONN(Warning, "UDataStreamManager::FImpl::CloseStream cannot request DataStream'%ls' to be closed as it is not marked as bDynamicCreate.", ToCStr(StreamName.GetPlainNameString()));
		return;
	}

	if (!Streams.ContainsByPredicate(FindStreamByName(StreamName)))
	{
		UE_LOG_DATASTREAM_CONN(Warning, "UDataStreamManager::FImpl::CloseStream No DataStream with name '%ls' exists.", ToCStr(StreamName.GetPlainNameString()));
		return;
	}

	const uint32 StreamIndex = StreamDefinitions->GetStreamIndex(*Definition);
	const EDataStreamState CurrentState = GetStreamState(StreamIndex);
	switch (CurrentState)
	{
		case EDataStreamState::PendingCreate:
		{
			// If we are in PendingCreate it means that we either have not yet sent create request and can go back to invalid and release the stream
			SetStreamState(StreamIndex, EDataStreamState::Invalid);
			DestroyStream(StreamIndex);
			break;
		}
		case EDataStreamState::WaitOnCreateConfirmation:
		{
			// If we are closed while waiting for create confirmation.
			SetStreamState(StreamIndex, EDataStreamState::PendingClose);
			break;
		}
		case EDataStreamState::Open:
		{
			SetStreamState(StreamIndex, EDataStreamState::PendingClose);
			break;
		}
		default:
		{
			break;
		}
	};
}

ECreateDataStreamResult UDataStreamManager::FImpl::CreateStreamFromDefinition(const FDataStreamDefinition& Definition, ECreateDataStreamFlags Flags)
{
	if (Definition.Class == nullptr)
	{
		return ECreateDataStreamResult::Error_InvalidDefinition;
	}

	const int32 WantedStreamIndex = UDataStreamDefinitions::GetStreamIndex(Definition);
	if (WantedStreamIndex == -1)
	{
		return ECreateDataStreamResult::Error_InvalidDefinition;
	}

	// Bumping MaxStreamCount may require modifying the FRecord and WriteData/ReadData.
	if (WantedStreamIndex >= MaxStreamCount)
	{
		return ECreateDataStreamResult::Error_TooManyStreams;
	}

	// Make room
	const int32 RequiredStreamCount = WantedStreamIndex + 1;
	if (Streams.Num() < RequiredStreamCount)
	{
		Streams.SetNum(RequiredStreamCount, EAllowShrinking::No);
		StreamSendStatus.SetNumZeroed(RequiredStreamCount, EAllowShrinking::No);
		StreamState.SetNumZeroed(RequiredStreamCount, EAllowShrinking::No);
		while (StreamRateGroup.Num() < RequiredStreamCount)
		{
			StreamRateGroup.Add(INDEX_NONE);
		}
	}
	StreamRateGroup[WantedStreamIndex] = Definition.bIndependentBandwidth ? FindOrAddRateGroup(Definition.IndependentRateGroup.IsNone() ? Definition.DataStreamName : Definition.IndependentRateGroup) : INDEX_NONE;
	UpdateStreamWriteOrder();

	UDataStream* Stream = nullptr;

	bool bIsDynamic = Definition.bDynamicCreate;
	bool bShouldCreate = !bIsDynamic || !EnumHasAnyFlags(Flags, ECreateDataStreamFlags::RegisterIfStreamIsDynamic);
	if (bShouldCreate)
	{
		Stream = NewObject<UDataStream>(GetTransientPackage(), ToRawPtr(Definition.Class), MakeUniqueObjectName(nullptr, Definition.Class, Definition.DataStreamName));

		Streams[WantedStreamIndex] = Stream;
		StreamSendStatus[WantedStreamIndex] = Definition.DefaultSendStatus;

		// Auto created streams are always considered to be opened
		StreamState[WantedStreamIndex] = bIsDynamic ? EDataStreamState::PendingCreate : EDataStreamState::Open;
		if (bIsDynamic)
		{
			MarkStreamStateDirty(WantedStreamIndex);
		}
		UE_LOG_DATASTREAM_CONN(Verbose, "Created DataStream with name '%ls' with streamindex: %d State:%ls", ToCStr(Definition.DataStreamName.ToString()), WantedStreamIndex, LexToString(StreamState[WantedStreamIndex]));
	}
	else
	{
		Streams[WantedStreamIndex] = nullptr;
		StreamSendStatus[WantedStreamIndex] = EDataStreamSendStatus::Pause;
		StreamState[WantedStreamIndex] = EDataStreamState::Invalid;

		UE_LOG_DATASTREAM_CONN(Verbose, "Registered DataStream with name '%ls' with streamindex: %d State:%ls", ToCStr(Definition.DataStreamName.ToString()), WantedStreamIndex, LexToString(StreamState[WantedStreamIndex]));
	}

	// Init stream
	InitStream(Stream, Definition.DataStreamName);

	return ECreateDataStreamResult::Success;
}

ECreateDataStreamResult UDataStreamManager::FImpl::CreateStream(const FName StreamName, ECreateDataStreamFlags Flags)
{
	if (Streams.ContainsByPredicate(FindStreamByName(StreamName)))
	{
		UE_LOG_DATASTREAM_CONN(Warning, "A DataStream with name '%ls' already exists.", ToCStr(StreamName.GetPlainNameString()));
		return ECreateDataStreamResult::Error_Duplicate;
	}
	
	const UDataStreamDefinitions* StreamDefinitions = GetDefault<UDataStreamDefinitions>();
	if (const FDataStreamDefinition* Definition = StreamDefinitions->FindDefinition(StreamName))
	{
		return CreateStreamFromDefinition(*Definition, Flags);
	}

	return ECreateDataStreamResult::Error_MissingDefinition;
}

ECreateDataStreamResult UDataStreamManager::FImpl::CreateStreamFromIndex(int32 StreamIndex)
{	
	const UDataStreamDefinitions* StreamDefinitions = GetDefault<UDataStreamDefinitions>();
	if (!StreamDefinitions->bFixupComplete)
	{
		UE_LOG_DATASTREAM_CONN(Warning, "Cannot create datastream by index if DataStreamDefinitions are not FixedUp.");
		return ECreateDataStreamResult::Error_MissingDefinition;
	}

	if (const FDataStreamDefinition* Definition = StreamDefinitions->FindDefinition(StreamIndex))
	{
		return CreateStreamFromDefinition(*Definition, ECreateDataStreamFlags::None);
	}

	return ECreateDataStreamResult::Error_MissingDefinition;
}

void UDataStreamManager::FImpl::SetDeliveryTime(double InCurrentTimeSeconds)
{
	if (InCurrentTimeSeconds <= CurrentTimeSeconds)
	{
		return;
	}
	CurrentTimeSeconds = InCurrentTimeSeconds;
	// The wall clock of the last write belongs to the previous frame; a group created before the next write starts without one.
	RealTimeSeconds = 0.0;
	for (FRateGroup& RateGroup : RateGroups)
	{
		RateGroup.RateController.NoteLossFrame(CurrentTimeSeconds);
	}
}

int32 UDataStreamManager::FImpl::FindOrAddRateGroup(FName GroupName)
{
	const int32 Existing = RateGroups.IndexOfByPredicate([GroupName](const FRateGroup& RateGroup) { return RateGroup.Name == GroupName; });
	if (Existing != INDEX_NONE)
	{
		return Existing;
	}
	if (!ensureMsgf(RateGroups.Num() < MaxRateGroupCount, TEXT("Too many independent data stream rate groups; '%s' sends like the other streams."), *GroupName.ToString()))
	{
		return INDEX_NONE;
	}

	using namespace UE::Net::Private;
	FDataStreamRateControllerConfig Config;
	Config.InitialBytesPerSecond = DataStreamIndependentInitialBytesPerSecond;
	Config.MinBytesPerSecond = DataStreamIndependentMinBytesPerSecond;
	Config.MaxBytesPerSecond = DataStreamIndependentMaxBytesPerSecond;
	Config.IncreaseBytesPerSecondPerSecond = DataStreamIndependentIncreaseBytesPerSecondPerSecond;
	Config.MildDecreaseFactor = DataStreamIndependentMildDecreaseFactor;
	Config.SevereDecreaseFactor = DataStreamIndependentSevereDecreaseFactor;
	Config.SevereLossRatio = DataStreamIndependentSevereLossRatio;
	Config.SevereRoundTripInflation = DataStreamIndependentSevereRoundTripInflation;
	Config.CongestionRoundTripInflation = DataStreamIndependentCongestionRoundTripInflation;
	Config.MinCongestionDelaySeconds = DataStreamIndependentMinCongestionDelaySeconds;
	Config.CongestionFrameTimeAllowance = DataStreamIndependentCongestionFrameTimeAllowance;
	Config.RoundTripBaselineSeconds = DataStreamIndependentRoundTripBaselineSeconds;
	Config.DelayDecreaseStep = DataStreamIndependentDelayDecreaseStep;
	Config.DelaySustainSeconds = DataStreamIndependentDelaySustainSeconds;
	Config.LossSustainSeconds = DataStreamIndependentLossSustainSeconds;
	Config.BackgroundLossRatio = DataStreamIndependentBackgroundLossRatio;
	Config.BurstSeconds = DataStreamIndependentBurstSeconds;

	FRateGroup& RateGroup = RateGroups.AddDefaulted_GetRef();
	RateGroup.Name = GroupName;
	RateGroup.RateController.Init(Config);
	RateGroup.RateController.SetConnectionMaxBytesPerSecond(ConnectionMaxBytesPerSecond);
	if (CurrentTimeSeconds > 0.0)
	{
		RateGroup.RateController.Refill(CurrentTimeSeconds, RealTimeSeconds, RoundTripTimeSeconds, RoundTripSampleCount);
	}
	return RateGroups.Num() - 1;
}

void UDataStreamManager::FImpl::UpdateStreamWriteOrder()
{
	StreamWriteOrder.Reset();
	for (const bool bIndependent : {false, true})
	{
		for (int32 StreamIndex = 0; StreamIndex < StreamRateGroup.Num(); ++StreamIndex)
		{
			if (IsIndependentStream(StreamIndex) == bIndependent)
			{
				StreamWriteOrder.Add(static_cast<uint32>(StreamIndex));
			}
		}
	}
}

const FDataStreamIndependentSendInfo* UDataStreamManager::FImpl::GetIndependentSendInfo(const FName StreamName) const
{
	const int32 StreamIndex = Streams.IndexOfByPredicate(FindStreamByName(StreamName));
	if (StreamIndex == INDEX_NONE || !IsIndependentStream(StreamIndex))
	{
		return nullptr;
	}

	const FRateGroup& RateGroup = RateGroups[StreamRateGroup[StreamIndex]];
	FDataStreamIndependentSendInfo& SendInfo = RateGroup.SendInfo;
	SendInfo.BytesPerSecond = RateGroup.RateController.GetBytesPerSecond();
	SendInfo.CreditBytes = RateGroup.RateController.GetCreditBytes();
	SendInfo.PacketsDelivered = RateGroup.RateController.GetPacketsDelivered();
	SendInfo.PacketsLost = RateGroup.RateController.GetPacketsLost();
	SendInfo.IndependentPacketsInFlight = IndependentPacketsInFlight;
	SendInfo.RoundTripTimeSeconds = RoundTripTimeSeconds;
	SendInfo.ConnectionPacketLossRatio = PacketLossRatio;
	SendInfo.SmoothedRoundTripTimeSeconds = RateGroup.RateController.GetSmoothedRoundTripTimeSeconds();
	SendInfo.BaselineRoundTripTimeSeconds = RateGroup.RateController.GetBaselineRoundTripTimeSeconds();
	SendInfo.bCongested = RateGroup.RateController.IsCongested();
	SendInfo.DelaySeverity = RateGroup.RateController.GetCongestionSeverity();
	SendInfo.LossSeverity = RateGroup.RateController.GetLossSeverity();
	SendInfo.bHeldBack = RateGroup.RateController.IsHeldBack();
	return &SendInfo;
}

inline const UDataStream* UDataStreamManager::FImpl::GetStream(const FName StreamName) const
{
	const TObjectPtr<UDataStream>* Stream = Streams.FindByPredicate(FindStreamByName(StreamName));
	return Stream != nullptr ? *Stream : nullptr;
}

inline UDataStream* UDataStreamManager::FImpl::GetStream(const FName StreamName)
{
	TObjectPtr<UDataStream>* Stream = Streams.FindByPredicate(FindStreamByName(StreamName));
	return Stream != nullptr ? *Stream : nullptr;
}

void UDataStreamManager::FImpl::SetSendStatus(const FName StreamName, EDataStreamSendStatus Status)
{
	const int32 Index = Streams.IndexOfByPredicate(FindStreamByName(StreamName));
	if (Index == INDEX_NONE)
	{
		UE_LOG_DATASTREAM_CONN(Display, "Cannot set send status for DataStream '%ls' that hasn't been created.", ToCStr(StreamName.GetPlainNameString()));
		return;
	}

	StreamSendStatus[Index] = Status;
}

EDataStreamSendStatus UDataStreamManager::FImpl::GetSendStatus(const FName StreamName) const
{
	const int32 Index = Streams.IndexOfByPredicate(FindStreamByName(StreamName));
	if (Index == INDEX_NONE)
	{
		UE_LOG_DATASTREAM_CONN(Display, "Cannot retrieve send status for DataStream '%ls' that hasn't been created. Returning Pause.", ToCStr(StreamName.GetPlainNameString()));
		return EDataStreamSendStatus::Pause;
	}

	return StreamSendStatus[Index];
}

UDataStream::EDataStreamState UDataStreamManager::FImpl::GetStreamState(const FName StreamName) const
{
	const int32 Index = Streams.IndexOfByPredicate(FindStreamByName(StreamName));
	if (Index == INDEX_NONE)
	{
		return UDataStream::EDataStreamState::Invalid;
	}
	return GetStreamState(Index);
}

void UDataStreamManager::FImpl::InitRecordStorage()
{
	const uint32 PacketWindowSize = InitParameters.PacketWindowSize;
	RecordStorage.SetNum(PacketWindowSize);

	Records = TResizableCircularQueue<FRecord*>(PacketWindowSize);
	for (uint32 It = 0, EndIt = PacketWindowSize; It != EndIt; ++It)
	{
		FRecord*& Record = Records.Enqueue();
		Record = &RecordStorage[It];
	}

	// Note: The circular queue will not modify the contents of its storage for POD types.
	Records.Reset();
}

void UDataStreamManager::FImpl::InitStream(UDataStream* Stream, FName DataStreamName)
{
	if (IsValid(Stream))
	{
		UDataStream::FInitParameters StreamInitParameters(InitParameters);
		StreamInitParameters.Name = DataStreamName;

		Stream->Init(StreamInitParameters);

		// Catch if DataStream does not call Super::Init.
		ensureMsgf(Stream->GetDataStreamName() == DataStreamName, TEXT("DataStream %s did not call Super::Init"), *DataStreamName.ToString());
	}
}

void UDataStreamManager::FImpl::InitStreams()
{
	UDataStreamDefinitions* StreamDefinitions = GetMutableDefault<UDataStreamDefinitions>();
	StreamDefinitions->FixupDefinitions();

	TArray<FName> StreamsToAutoCreateOrRegister;
	StreamsToAutoCreateOrRegister.Reserve(MaxStreamCount);
	StreamDefinitions->GetStreamNamesToAutoCreateOrRegister(StreamsToAutoCreateOrRegister);

	for (const FName& StreamName : StreamsToAutoCreateOrRegister)
	{
		CreateStream(StreamName, ECreateDataStreamFlags::RegisterIfStreamIsDynamic);
	}
}

UE::Net::Private::FNetExports& UDataStreamManager::FImpl::GetNetExports()
{
	return NetExports;
}

void UDataStreamManager::FImpl::AddReferencedObjects(FReferenceCollector& Collector)
{
	Collector.AddReferencedObjects(Streams);
}
