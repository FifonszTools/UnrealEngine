// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Net/PacketCompressionHandlerComponent.h"

#include "AutoRTFM.h"
#include "Containers/Array.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "Containers/UnrealString.h"
#include "EngineLogs.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Optional.h"
#include "Net/Core/Connection/NetCloseResult.h"
#include "Net/Core/Connection/NetResult.h"
#include "Net/PacketCompression.h"
#include "Net/PacketCompressionCodec.h"
#include "ProfilingDebugging/CsvProfiler.h"
#include "UObject/CoreNet.h"

namespace UE::Net::PacketCompression
{
	/** Per-connection state held when the active compression mode requires this component */
	struct FPacketCompressionConnectionState
	{
		FPacketCompressionConnectionState(FPacketCompressionMode Mode, bool bIsClient, bool bRecordStats)
			: OutgoingCodec(bIsClient ? Mode.ClientToServer : Mode.ServerToClient)
			, IncomingCodec(bIsClient ? Mode.ServerToClient : Mode.ClientToServer)
			, OutgoingCodecName(LexToString(OutgoingCodec))
			, IncomingCodecName(LexToString(IncomingCodec))
			, OutgoingReservedBits(GetReservedBits(OutgoingCodec))
			, bOutgoingHistory(IsHistoryCodec(OutgoingCodec))
			, bIncomingHistory(IsHistoryCodec(IncomingCodec))
		{
			for (FPacketCompressionCodecId Codec : { OutgoingCodec, IncomingCodec })
			{
				const TOptional<FPacketCodecRegistration> Registration = FindPacketCodec(Codec);

				if (Registration.IsSet() && Registration->AddResourceUser != nullptr && !RemoveResourceUsers.Contains(Registration->RemoveResourceUser))
				{
					Registration->AddResourceUser();
					RemoveResourceUsers.Add(Registration->RemoveResourceUser);
				}
			}

			const EPacketCompressionDirection OutgoingDirection = bIsClient ? EPacketCompressionDirection::ClientToServer : EPacketCompressionDirection::ServerToClient;
			const EPacketCompressionDirection IncomingDirection = bIsClient ? EPacketCompressionDirection::ServerToClient : EPacketCompressionDirection::ClientToServer;

			Encoder = MakePacketEncoder(OutgoingCodec, OutgoingDirection, bRecordStats);
			Decoder = MakePacketDecoder(IncomingCodec, IncomingDirection, bRecordStats);

			if (bRecordStats)
			{
				Stats.Emplace();
			}
		}

		~FPacketCompressionConnectionState()
		{
			Encoder.Reset();
			Decoder.Reset();

			for (void (*RemoveResourceUser)() : RemoveResourceUsers)
			{
				RemoveResourceUser();
			}
		}

		UE_NONCOPYABLE(FPacketCompressionConnectionState);

		FPacketCompressionCodecId OutgoingCodec;
		FPacketCompressionCodecId IncomingCodec;

		/** Cached codec names for logging on hot packet paths without registry lookups */
		FString OutgoingCodecName;
		FString IncomingCodecName;

		/** Non-null only when the outgoing codec frames packets */
		TUniquePtr<IPacketEncoder> Encoder;

		/** Non-null only when the incoming codec frames packets */
		TUniquePtr<IPacketDecoder> Decoder;

		/** Populated only for game net driver connections */
		TOptional<FPacketCompressionStats> Stats;

		/** Most recent incoming packet ID processed by the connection before the current packet */
		int32 LastIncomingPacketId = INDEX_NONE;

		int32 OutgoingReservedBits = 0;

		/** Whether each direction's codec compresses against the connection's acknowledged packets */
		bool bOutgoingHistory = false;
		bool bIncomingHistory = false;

		/** Callbacks invoked after the encoder and decoder are destroyed to release this connection's codec resource references */
		TArray<void (*)(), TInlineAllocator<2>> RemoveResourceUsers;
	};

	/** Returns whether View's memory range lies completely within Buffer */
	static bool IsViewInside(TConstArrayView<uint8> View, TConstArrayView<uint8> Buffer)
	{
		const UPTRINT ViewStart = reinterpret_cast<UPTRINT>(View.GetData());
		const UPTRINT BufferStart = reinterpret_cast<UPTRINT>(Buffer.GetData());

		return ViewStart >= BufferStart && ViewStart + View.Num() <= BufferStart + Buffer.Num();
	}
}

FPacketCompressionHandlerComponent::FPacketCompressionHandlerComponent()
	: HandlerComponent(FName(ComponentName))
{
}

FPacketCompressionHandlerComponent::~FPacketCompressionHandlerComponent() = default;

FPacketCompressionHandlerComponent* FPacketCompressionHandlerComponent::Find(const PacketHandler& Handler)
{
	return static_cast<FPacketCompressionHandlerComponent*>(Handler.GetComponentByName(FName(ComponentName)).Get());
}

bool FPacketCompressionHandlerComponent::CanConfiguredChainTakeMode(FName NetDriverDefinition, UE::Net::FPacketCompressionMode Mode)
{
	using namespace UE::Net::PacketCompression;

	if (!UsesPacketCompressionResources(Mode))
	{
		return true;
	}

	if (GConfig == nullptr)
	{
		return false;
	}

	TArray<FString> Components;

	GConfig->GetArray(*FString::Printf(TEXT("%s PacketHandlerProfileConfig"), *NetDriverDefinition.GetPlainNameString()), TEXT("Components"), Components, GEngineIni);

	if (Components.Num() == 0)
	{
		GConfig->GetArray(TEXT("PacketHandlerComponents"), TEXT("Components"), Components, GEngineIni);
	}

	auto IsThisComponent = [](const FString& Entry)
		{
			// Strip spaces from the factory name while preserving spaces inside the options
			FString FactoryName;
			FString Options;

			for (int32 CharIdx = 0; CharIdx < Entry.Len(); CharIdx++)
			{
				const TCHAR CurChar = Entry[CharIdx];

				if (CurChar == TEXT('('))
				{
					for (CharIdx++; CharIdx < Entry.Len() && Entry[CharIdx] != TEXT(')'); CharIdx++)
					{
						Options.AppendChar(Entry[CharIdx]);
					}
				}
				else if (CurChar != TEXT(' '))
				{
					FactoryName.AppendChar(CurChar);
				}
			}

			int32 FactoryNameStart = INDEX_NONE;

			return FactoryName.FindChar(TEXT('.'), FactoryNameStart) && FactoryName.Mid(FactoryNameStart + 1) == TEXT("EngineHandlerComponentFactory") &&
					Options == ComponentName;
		};

	const bool bNeedsFirst = NeedsFirstPacketHandlerComponent(Mode);
	bool bFirstEntry = true;

	for (const FString& Entry : Components)
	{
		if (Entry.IsEmpty())
		{
			continue;
		}

		if (IsThisComponent(Entry))
		{
			return bFirstEntry || !bNeedsFirst;
		}

		bFirstEntry = false;
	}

	return false;
}

bool FPacketCompressionHandlerComponent::CanTakeMode(UE::Net::FPacketCompressionMode Mode) const
{
	return Handler != nullptr && (Handler->IsFirstComponent(*this) || !UE::Net::PacketCompression::NeedsFirstPacketHandlerComponent(Mode));
}

bool FPacketCompressionHandlerComponent::CanTakeAnyMode() const
{
	return Handler != nullptr && Handler->IsFirstComponent(*this);
}

bool FPacketCompressionHandlerComponent::SetPacketCompressionMode(UE::Net::FPacketCompressionMode Mode, bool bRecordStats)
{
	using namespace UE::Net::PacketCompression;

	const bool bNeedsComponent = UsesPacketCompressionResources(Mode);

	if (bNeedsComponent && !CanTakeMode(Mode))
	{
		return false;
	}

	TUniquePtr<FPacketCompressionConnectionState> NewState;

	if (!Mode.IsDefault() && (bNeedsComponent || bRecordStats))
	{
		NewState = MakeUnique<FPacketCompressionConnectionState>(Mode, Handler->Mode == UE::Handler::Mode::Client, bRecordStats);

		const bool bMissingEncoder = IsFramingCodec(NewState->OutgoingCodec) && !NewState->Encoder.IsValid();
		const bool bMissingDecoder = IsFramingCodec(NewState->IncomingCodec) && !NewState->Decoder.IsValid();

		if (bMissingEncoder || bMissingDecoder)
		{
			UE::Net::PacketCompression::Private::LogErrorOnce(FString::Printf(TEXT("Packet compression codec %s gave no %s, so the connection refuses its packet compression mode."),
																			bMissingEncoder ? *NewState->OutgoingCodecName : *NewState->IncomingCodecName, bMissingEncoder ? TEXT("encoder") : TEXT("decoder")));

			return false;
		}
	}

	ConnectionState = MoveTemp(NewState);

	if (ConnectionState.IsValid() && (ConnectionState->bOutgoingHistory || ConnectionState->bIncomingHistory))
	{
		Handler->EnablePacketNotifications();
	}

	SetActive(ConnectionState.IsValid());

	return true;
}

const UE::Net::FPacketCompressionStats* FPacketCompressionHandlerComponent::GetStats() const
{
	return ConnectionState.IsValid() ? ConnectionState->Stats.GetPtrOrNull() : nullptr;
}

void FPacketCompressionHandlerComponent::Initialize()
{
	SetActive(ConnectionState.IsValid());
	SetState(UE::Handler::Component::State::Initialized);
	Initialized();
}

void FPacketCompressionHandlerComponent::InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery)
{
	FaultHandler.InitFaultRecovery(InFaultRecovery);
}

bool FPacketCompressionHandlerComponent::IsValid() const
{
	return true;
}

void FPacketCompressionHandlerComponent::Outgoing(FBitWriter& Packet, FOutPacketTraits& Traits)
{
	using namespace UE::Net;
	using namespace UE::Net::PacketCompression;

	if (!ConnectionState.IsValid())
	{
		return;
	}

	FPacketCompressionConnectionState& CompressionState = *ConnectionState;
	const int32 PacketBits = static_cast<int32>(Packet.GetNumBits());
	const int32 PacketBytes = FMath::DivideAndRoundUp(PacketBits, 8);
	const bool bRecordStats = CompressionState.Stats.IsSet();
	int32 SendBits = PacketBits;
	bool bCompressed = false;
	bool bHistory = false;
	bool bNoStore = false;

	if (IPacketEncoder* Encoder = CompressionState.Encoder.Get())
	{
		uint8 FramedData[GetEncodeScratchBytes(MAX_PACKET_SIZE)];
		const int32 MaxFramedBits = FMath::Min(static_cast<int32>(MaxOutgoingBits) - 1, static_cast<int32>(sizeof(FramedData) * 8));
		const TConstArrayView<uint8> PacketData = MakeArrayView(Packet.GetData(), PacketBytes);
		const bool bMayStore = !AutoRTFM::IsTransactional();
		const int32 FramedBits = AutoRTFM::Open([Encoder, PacketData, PacketBits, MaxFramedBits, bMayStore, bRecordStats, &CompressionState, &FramedData, &bCompressed, &bHistory,
													&bNoStore]() -> int32
			{
				CSV_SCOPED_TIMING_STAT_EXCLUSIVE_CONDITIONAL(PacketCompressionEncode, bRecordStats);

				const int32 EncodedBits = Encoder->EncodeOutgoingPacket(PacketData, PacketBits, MaxFramedBits, bMayStore, MakeArrayView(FramedData), bCompressed, bHistory,
																		bNoStore);

				if (EncodedBits < 0 || EncodedBits > MaxFramedBits)
				{
					ensureMsgf(false, TEXT("Packet compression codec %s framed a packet in %d bits, outside the %d bits it may use."), *CompressionState.OutgoingCodecName, EncodedBits,
								MaxFramedBits);
					UE::Net::PacketCompression::Private::LogErrorOnce(FString::Printf(TEXT("Packet compression codec %s framed a packet in more bits than it may use. Dropping each such packet."),
																					*CompressionState.OutgoingCodecName));

					return INDEX_NONE;
				}

				return EncodedBits;
			});

		if (FramedBits == INDEX_NONE)
		{
			Packet.SetError();

			return;
		}

		if (FramedBits == 0)
		{
			UE_LOGF(LogNet, Error, "Packet compression (%ls) could not frame a %i bit packet. Dropping it.", *CompressionState.OutgoingCodecName, PacketBits);

			Packet.SetError();

			return;
		}

		ensureMsgf(FramedBits <= CompressionState.OutgoingReservedBits + PacketBits, TEXT("A framed packet (%d bits) exceeds what the connection reserves for its %d bits."),
					FramedBits, PacketBits);

		SendBits = FramedBits;

		// Mask trailing bits in the last byte because SerializeBits copies whole bytes and downstream components append after FramedBits
		if ((FramedBits & 7) != 0)
		{
			FramedData[FramedBits >> 3] &= static_cast<uint8>((1u << (FramedBits & 7)) - 1);
		}

		Packet.Reset();
		Packet.SerializeBits(FramedData, FramedBits);
	}

	if (bRecordStats)
	{
		FPacketCompressionStats& Stats = CompressionState.Stats.GetValue();
		const int32 WireBytes = FMath::DivideAndRoundUp(SendBits, 8);

		Stats.OutPackets++;
		Stats.OutCompressedPackets += bCompressed ? 1 : 0;
		Stats.OutRawBytes += PacketBytes;
		Stats.OutWireBytes += WireBytes;

		CSV_CUSTOM_STAT(PacketCompression, OutPackets, 1, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, OutCompressedPackets, bCompressed ? 1 : 0, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, OutRawBytes, PacketBytes, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, OutWireBytes, WireBytes, ECsvCustomStatOp::Accumulate);

		if (CompressionState.bOutgoingHistory)
		{
			Stats.OutHistoryPackets += bHistory ? 1 : 0;
			Stats.OutNoStorePackets += bNoStore ? 1 : 0;

			CSV_CUSTOM_STAT(PacketCompression, OutHistoryPackets, bHistory ? 1 : 0, ECsvCustomStatOp::Accumulate);
			CSV_CUSTOM_STAT(PacketCompression, OutNoStorePackets, bNoStore ? 1 : 0, ECsvCustomStatOp::Accumulate);
		}
	}

	Traits.bAllowCompression = false;
	Traits.bIsCompressed = bCompressed;
}

void FPacketCompressionHandlerComponent::Incoming(FIncomingPacketRef PacketRef)
{
	using namespace UE::Net;
	using namespace UE::Net::PacketCompression;

	if (!ConnectionState.IsValid())
	{
		return;
	}

	FPacketCompressionConnectionState& CompressionState = *ConnectionState;
	FBitReader& Packet = PacketRef.Packet;
	const bool bRecordStats = CompressionState.Stats.IsSet();
	const int32 WireBytes = static_cast<int32>(Packet.GetBytesLeft());
	int32 RawBytes = WireBytes;
	bool bCompressed = false;
	bool bHistory = false;

	if (IPacketDecoder* Decoder = CompressionState.Decoder.Get())
	{
		EPacketHistoryDecodeResult DecodeResult = EPacketHistoryDecodeResult::Corrupt;

		{
			CSV_SCOPED_TIMING_STAT_EXCLUSIVE_CONDITIONAL(PacketCompressionDecode, bRecordStats);

			uint8 DecodeScratch[MAX_PACKET_SIZE];
			const TConstArrayView<uint8> WirePacket = MakeArrayView(Packet.GetData(), WireBytes);
			const int32 WireBits = static_cast<int32>(Packet.GetBitsLeft());
			TConstArrayView<uint8> DecodedPacket;
			int32 DecodedBits = 0;

			DecodeResult = Decoder->DecodeIncomingPacket(CompressionState.LastIncomingPacketId, WirePacket, WireBits, MakeArrayView(DecodeScratch), DecodedPacket, DecodedBits,
															bCompressed, bHistory);

			if (DecodeResult == EPacketHistoryDecodeResult::Ok)
			{
				const int64 FrameBits = static_cast<int64>(WireBytes - DecodedPacket.Num()) * 8;

				RawBytes = DecodedPacket.Num();

				// ResetData cannot copy from Packet's own backing buffer, so uncompressed packets advance via Skip instead
				if (bCompressed && IsViewInside(DecodedPacket, MakeArrayView(DecodeScratch)) && DecodedBits >= 0 &&
					FMath::DivideAndRoundUp(DecodedBits, 8) == DecodedPacket.Num())
				{
					Packet.ResetData(DecodedPacket.GetData(), DecodedBits);
				}
				else if (!bCompressed && IsViewInside(DecodedPacket, WirePacket) &&
						ensureMsgf(DecodedPacket.GetData() + DecodedPacket.Num() == WirePacket.GetData() + WirePacket.Num(), TEXT("An uncompressed packet must end its frame.")) &&
						DecodedBits == WireBits - FrameBits)
				{
					Packet.Skip(FrameBits);
				}
				else
				{
					DecodeResult = EPacketHistoryDecodeResult::Corrupt;
				}
			}
		}

		if (DecodeResult == EPacketHistoryDecodeResult::Drop)
		{
			if (bRecordStats)
			{
				CompressionState.Stats->InHistoryDrops++;

				CSV_CUSTOM_STAT(PacketCompression, InHistoryDrops, 1, ECsvCustomStatOp::Accumulate);
			}

			Packet.Skip(Packet.GetBitsLeft());

			return;
		}

		if (DecodeResult == EPacketHistoryDecodeResult::Malformed)
		{
			Packet.SetError();
			AddToChainResultPtr(PacketRef.Traits.ExtendedError, EPacketCompressionNetResult::DecodeFailed);

			return;
		}

		if (DecodeResult != EPacketHistoryDecodeResult::Ok)
		{
			if (bRecordStats && CompressionState.bIncomingHistory)
			{
				CompressionState.Stats->InHistoryCorrupt++;

				CSV_CUSTOM_STAT(PacketCompression, InHistoryCorrupt, 1, ECsvCustomStatOp::Accumulate);
			}

			UE_LOGF(LogNet, Warning, "Received a packet which packet compression (%ls) cannot decode.", *CompressionState.IncomingCodecName);

			Packet.SetError();
			AddToChainResultPtr(PacketRef.Traits.ExtendedError, ENetCloseResult::CorruptData);
			AddToChainResultPtr(PacketRef.Traits.ExtendedError, ENetCloseResult::NotRecoverable);

			return;
		}
	}

	if (bRecordStats)
	{
		FPacketCompressionStats& Stats = CompressionState.Stats.GetValue();

		Stats.InPackets++;
		Stats.InCompressedPackets += bCompressed ? 1 : 0;
		Stats.InRawBytes += RawBytes;
		Stats.InWireBytes += WireBytes;

		CSV_CUSTOM_STAT(PacketCompression, InPackets, 1, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, InCompressedPackets, bCompressed ? 1 : 0, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, InRawBytes, RawBytes, ECsvCustomStatOp::Accumulate);
		CSV_CUSTOM_STAT(PacketCompression, InWireBytes, WireBytes, ECsvCustomStatOp::Accumulate);

		if (CompressionState.bIncomingHistory)
		{
			Stats.InHistoryPackets += bHistory ? 1 : 0;

			CSV_CUSTOM_STAT(PacketCompression, InHistoryPackets, bHistory ? 1 : 0, ECsvCustomStatOp::Accumulate);
		}
	}
}

bool FPacketCompressionHandlerComponent::SupportsParallelConnectionOutgoing() const
{
	return true;
}

int32 FPacketCompressionHandlerComponent::GetReservedPacketBits() const
{
	return ConnectionState.IsValid() ? ConnectionState->OutgoingReservedBits : 0;
}

void FPacketCompressionHandlerComponent::NotifyLastIncomingPacketId(int32 PacketId)
{
	if (ConnectionState.IsValid())
	{
		ConnectionState->LastIncomingPacketId = PacketId;
	}
}

void FPacketCompressionHandlerComponent::NotifyIncomingPacketAccepted(int32 PacketId, TConstArrayView<uint8> PacketBytes)
{
	if (ConnectionState.IsValid() && ConnectionState->Decoder.IsValid())
	{
		ConnectionState->Decoder->NotifyIncomingPacketAccepted(PacketId, PacketBytes);
	}
}

void FPacketCompressionHandlerComponent::NotifyPacketDelivery(int32 PacketId, bool bDelivered)
{
	if (ConnectionState.IsValid() && ConnectionState->Encoder.IsValid())
	{
		ConnectionState->Encoder->NotifyPacketDelivery(PacketId, bDelivered);
	}
}

const UE::Net::PacketCompression::IPacketEncoder* FPacketCompressionHandlerComponent::GetEncoder() const
{
	return ConnectionState.IsValid() ? ConnectionState->Encoder.Get() : nullptr;
}

const UE::Net::PacketCompression::IPacketDecoder* FPacketCompressionHandlerComponent::GetDecoder() const
{
	return ConnectionState.IsValid() ? ConnectionState->Decoder.Get() : nullptr;
}

int32 FPacketCompressionHandlerComponent::GetLastIncomingPacketId() const
{
	return ConnectionState.IsValid() ? ConnectionState->LastIncomingPacketId : INDEX_NONE;
}
