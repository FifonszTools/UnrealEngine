// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VersePredictsDataStreams.h"

#include "Engine/NetConnection.h"
#include "EngineLogs.h"
#include "Iris/PacketControl/PacketNotification.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Iris/Serialization/NetBitStreamReader.h"
#include "Iris/Serialization/NetBitStreamWriter.h"
#include "Iris/Serialization/NetErrorContext.h"
#include "Iris/Serialization/NetSerializationContext.h"
#include "Net/Core/Trace/NetTrace.h"
#include "VerseNativeCVars.h"
#include "VersePredictsTransport.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VersePredictsDataStreams)

UNetConnection* UE::VersePredicts::GetDataStreamNetConnection(const UDataStream::FInitParameters& Params)
{
	UReplicationSystem* ReplicationSystem = UE::Net::GetReplicationSystem(Params.ReplicationSystemId);
	return ReplicationSystem ? Cast<UNetConnection>(ReplicationSystem->GetConnectionUserData(Params.ConnectionId)) : nullptr;
}

void UVersePredictsDefinitionsDataStream::Init(const UDataStream::FInitParameters& Params)
{
	Super::Init(Params);

	const uint32 MaxPayloadBytes = static_cast<uint32>(FMath::Max(Verse::GPredictsDefinitionsMaxEnqueuedBytes, 0));
	UReplicationSystem* ReplicationSystem = UE::Net::GetReplicationSystem(Params.ReplicationSystemId);
	bIsServer = ReplicationSystem && ReplicationSystem->IsServer();
	if (bIsServer)
	{
		SetMaxEnqueuedPayloadBytes(MaxPayloadBytes);
		// The server only sends on this stream: a client's first chunk puts it in error before anything is reserved.
		SetMaxUndispatchedPayloadBytes(0);
	}
	else
	{
		SetMaxUndispatchedPayloadBytes(MaxPayloadBytes);
	}
}

void UVersePredictsDefinitionsDataStream::Update(const FUpdateParameters& Params)
{
	if (Params.UpdateType == EUpdateType::PreSendUpdate)
	{
		DispatchReceivedDefinitions();
	}
}

UDataStream::EWriteResult UVersePredictsDefinitionsDataStream::BeginWrite(const FBeginWriteParameters& Params)
{
	return bAbandoned ? EWriteResult::NoData : Super::BeginWrite(Params);
}

UDataStream::EWriteResult UVersePredictsDefinitionsDataStream::WriteData(UE::Net::FNetSerializationContext& Context, FDataStreamRecord const*& OutRecord)
{
	if (bAbandoned)
	{
		OutRecord = nullptr;
		return EWriteResult::NoData;
	}
	return Super::WriteData(Context, OutRecord);
}

bool UVersePredictsDefinitionsDataStream::HasAcknowledgedAllReliableData() const
{
	return bAbandoned || Super::HasAcknowledgedAllReliableData();
}

void UVersePredictsDefinitionsDataStream::ReadData(UE::Net::FNetSerializationContext& Context)
{
	UE_NET_TRACE_SCOPE(VersePredictsDefinitions, *Context.GetBitStreamReader(), Context.GetTraceCollector(), ENetTraceVerbosity::Trace);

	// The server only sends on this stream: what a client sends fails the packet's read, which closes the connection, before any of it is parsed.
	if (bIsServer)
	{
		if (UNetConnection* NetConnection = UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters()))
		{
			UE_LOGF(LogNet, Error, "<predicts> definitions stream on %ls received data from the client; closing the connection", *NetConnection->Describe());
		}
		Context.SetError(UE::Net::GNetError_InvalidValue);
		return;
	}
	Super::ReadData(Context);
	if (Context.HasErrorOrOverflow())
	{
		return;
	}
	DispatchReceivedDefinitions();
}

void UVersePredictsDefinitionsDataStream::DispatchReceivedDefinitions()
{
	if (GetNumReceivedPayloadsPendingDispatch() > 0)
	{
		UNetConnection* NetConnection = UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters());
		DispatchReceivedPayloads([NetConnection](TConstArrayView64<uint8> Payload)
		{
			if (NetConnection)
			{
				UE::VersePredicts::ClientReceiveDefinitions(*NetConnection, Payload);
			}
		});
	}

	if (HasError())
	{
		// The definitions are reliable state: without them nothing later can be read, so the connection goes, not just the stream.
		if (UNetConnection* NetConnection = UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters()))
		{
			UE_LOGF(LogNet, Error, "<predicts> definitions stream on %ls failed; closing the connection", *NetConnection->Describe());
			UE::VersePredicts::CloseConnection(*NetConnection, EPredictsConnectionCloseReason::DefinitionsStreamError);
		}
		RequestClose();
	}
}

void UVersePredictsFieldDataStream::Init(const UDataStream::FInitParameters& Params)
{
	Super::Init(Params);

	UReplicationSystem* ReplicationSystem = UE::Net::GetReplicationSystem(Params.ReplicationSystemId);
	bIsServer = ReplicationSystem && ReplicationSystem->IsServer();
}

UDataStream::EWriteResult UVersePredictsFieldDataStream::BeginWrite(const FBeginWriteParameters& Params)
{
	PacketsWrittenThisBatch = 0U;
	MaxPacketsThisBatch = Params.MaxPackets;
	bWritesThisBatch = Params.WriteMode == UE::Net::EDataStreamWriteMode::Full || Params.WriteMode == UE::Net::EDataStreamWriteMode::Independent;

	UNetConnection* NetConnection = bIsServer ? UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters()) : nullptr;
	const bool bHasData = NetConnection && bWritesThisBatch && UE::VersePredicts::ServerHasFieldData(*NetConnection);
	return bHasData ? EWriteResult::HasMoreData : EWriteResult::NoData;
}

UDataStream::EWriteResult UVersePredictsFieldDataStream::WriteData(UE::Net::FNetSerializationContext& Context, FDataStreamRecord const*& OutRecord)
{
	OutRecord = nullptr;
	UNetConnection* NetConnection = bIsServer ? UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters()) : nullptr;
	UE::Net::FNetBitStreamWriter* Writer = Context.GetBitStreamWriter();
	const bool bReachedPacketLimit = MaxPacketsThisBatch != 0U && PacketsWrittenThisBatch >= MaxPacketsThisBatch;
	if (!NetConnection || !bWritesThisBatch || bReachedPacketLimit || Writer->GetBitsLeft() <= PacketByteCountBits)
	{
		return EWriteResult::NoData;
	}

	UE_NET_TRACE_SCOPE(VersePredictsFields, *Writer, Context.GetTraceCollector(), ENetTraceVerbosity::Trace);

	// Records the lane writes are in flight from here on, so the budget must leave room for all of them.
	const int32 MaxBytes = FMath::Min<int32>((Writer->GetBitsLeft() - PacketByteCountBits) / 8U, (1 << PacketByteCountBits) - 1);
	const int32 NumSections = UE::VersePredicts::ServerWriteFieldPacket(*NetConnection, MaxBytes, PacketBytes);
	if (NumSections == 0)
	{
		return EWriteResult::NoData;
	}

	PacketWords.SetNumZeroed(FMath::DivideAndRoundUp(PacketBytes.Num(), static_cast<int32>(sizeof(uint32))), EAllowShrinking::No);
	FMemory::Memcpy(PacketWords.GetData(), PacketBytes.GetData(), PacketBytes.Num());
	Writer->WriteBits(static_cast<uint32>(PacketBytes.Num()), PacketByteCountBits);
	Writer->WriteBitStream(PacketWords.GetData(), 0U, static_cast<uint32>(PacketBytes.Num()) * 8U);
	check(!Writer->IsOverflown());

	UPTRINT& OutSectionCount = *reinterpret_cast<UPTRINT*>(&OutRecord);
	OutSectionCount = static_cast<UPTRINT>(NumSections);

	++PacketsWrittenThisBatch;
	const bool bMayWriteMore = MaxPacketsThisBatch == 0U || PacketsWrittenThisBatch < MaxPacketsThisBatch;
	return (bMayWriteMore && UE::VersePredicts::ServerHasFieldData(*NetConnection)) ? EWriteResult::HasMoreData : EWriteResult::Ok;
}

void UVersePredictsFieldDataStream::ReadData(UE::Net::FNetSerializationContext& Context)
{
	UE::Net::FNetBitStreamReader* Reader = Context.GetBitStreamReader();
	UE_NET_TRACE_SCOPE(VersePredictsFields, *Reader, Context.GetTraceCollector(), ENetTraceVerbosity::Trace);

	const uint32 NumBytes = Reader->ReadBits(PacketByteCountBits);
	PacketWords.SetNumZeroed(FMath::DivideAndRoundUp(NumBytes, static_cast<uint32>(sizeof(uint32))), EAllowShrinking::No);
	Reader->ReadBitStream(PacketWords.GetData(), NumBytes * 8U);
	if (Reader->IsOverflown())
	{
		Context.SetError(UE::Net::GNetError_BitStreamOverflow);
		return;
	}

	UNetConnection* NetConnection = UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters());
	if (bIsServer)
	{
		// The server only sends on this stream.
		if (NetConnection)
		{
			UE_LOGF(LogNet, Error, "<predicts> field stream on %ls received data from the client; closing the connection", *NetConnection->Describe());
			UE::VersePredicts::CloseConnection(*NetConnection, EPredictsConnectionCloseReason::UnexpectedClientData);
		}
		return;
	}
	if (NetConnection)
	{
		UE::VersePredicts::ClientReceiveFields(*NetConnection, TConstArrayView<uint8>(reinterpret_cast<const uint8*>(PacketWords.GetData()), NumBytes), ClientFieldBuffers);
	}
}

void UVersePredictsFieldDataStream::ProcessPacketDeliveryStatus(UE::Net::EPacketDeliveryStatus Status, FDataStreamRecord const* Record)
{
	const int32 SectionCount = static_cast<int32>(reinterpret_cast<UPTRINT>(Record));
	UNetConnection* NetConnection = UE::VersePredicts::GetDataStreamNetConnection(GetInitParameters());
	if (NetConnection && SectionCount > 0)
	{
		UE::VersePredicts::ServerOnFieldPacketDelivery(*NetConnection, SectionCount, Status == UE::Net::EPacketDeliveryStatus::Lost);
	}
}

bool UVersePredictsFieldDataStream::HasAcknowledgedAllReliableData() const
{
	return true;
}
