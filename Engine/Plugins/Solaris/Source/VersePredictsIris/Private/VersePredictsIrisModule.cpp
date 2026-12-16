// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Engine/NetConnection.h"
#include "Engine/NetDriver.h"
#include "HAL/IConsoleManager.h"
#include "Iris/ReplicationSystem/ReplicationSystem.h"
#include "Modules/ModuleManager.h"
#include "VersePredictsDataStreams.h"
#include "VersePredictsTransport.h"

DEFINE_LOG_CATEGORY_STATIC(LogVersePredictsIris, Log, All);

namespace UE::VersePredicts::Private
{
	static UReplicationSystem* GetConnectionReplicationSystem(UNetConnection& Connection, uint32& OutConnectionId)
	{
		UNetDriver* Driver = Connection.GetDriver();
		UReplicationSystem* ReplicationSystem = Driver ? Driver->GetReplicationSystem() : nullptr;
		OutConnectionId = Connection.GetConnectionHandle().GetParentConnectionId();
		return ReplicationSystem;
	}

	class FIrisStreamTransport final : public IVersePredictsStreamTransport
	{
	public:
		virtual bool ServerOpenStreams(UNetConnection& Connection) override
		{
			uint32 ConnectionId = 0;
			UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId);
			if (!ReplicationSystem
				|| !ReplicationSystem->IsKnownDataStreamDefinition(DefinitionsDataStreamName)
				|| !ReplicationSystem->IsKnownDataStreamDefinition(FieldsDataStreamName))
			{
				return false;
			}

			UDataStream* Definitions = ReplicationSystem->GetDataStream(ConnectionId, DefinitionsDataStreamName);
			UDataStream* Fields = ReplicationSystem->GetDataStream(ConnectionId, FieldsDataStreamName);
			// Streams of a client that was cut off may still be closing; new ones open once they are gone.
			if (IsClosing(Definitions) || IsClosing(Fields))
			{
				return false;
			}
			if (!Definitions)
			{
				Definitions = ReplicationSystem->OpenDataStream(ConnectionId, DefinitionsDataStreamName);
			}
			if (!Fields)
			{
				Fields = ReplicationSystem->OpenDataStream(ConnectionId, FieldsDataStreamName);
			}
			if (Definitions && Fields)
			{
				return true;
			}
			if (Definitions)
			{
				ReplicationSystem->CloseDataStream(ConnectionId, DefinitionsDataStreamName);
			}
			if (Fields)
			{
				ReplicationSystem->CloseDataStream(ConnectionId, FieldsDataStreamName);
			}
			return false;
		}

		virtual bool ServerEnqueueDefinitions(UNetConnection& Connection, TArray64<uint8>&& Payload) override
		{
			uint32 ConnectionId = 0;
			UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId);
			UVersePredictsDefinitionsDataStream* Definitions = ReplicationSystem
				? Cast<UVersePredictsDefinitionsDataStream>(ReplicationSystem->GetDataStream(ConnectionId, DefinitionsDataStreamName))
				: nullptr;
			return Definitions && Definitions->EnqueuePayload(MakeShared<TArray64<uint8>>(MoveTemp(Payload)));
		}

		virtual void ServerCloseStreams(UNetConnection& Connection) override
		{
			uint32 ConnectionId = 0;
			if (UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId))
			{
				// A closing stream keeps sending until its reliable data is acknowledged.
				if (UVersePredictsDefinitionsDataStream* Definitions = Cast<UVersePredictsDefinitionsDataStream>(ReplicationSystem->GetDataStream(ConnectionId, DefinitionsDataStreamName)))
				{
					Definitions->AbandonQueuedPayloads();
				}
				ReplicationSystem->CloseDataStream(ConnectionId, DefinitionsDataStreamName);
				ReplicationSystem->CloseDataStream(ConnectionId, FieldsDataStreamName);
			}
		}

		virtual bool AreStreamsClosing(UNetConnection& Connection) const override
		{
			uint32 ConnectionId = 0;
			UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId);
			return ReplicationSystem
				&& (IsClosing(ReplicationSystem->GetDataStream(ConnectionId, DefinitionsDataStreamName)) || IsClosing(ReplicationSystem->GetDataStream(ConnectionId, FieldsDataStreamName)));
		}

		virtual bool ServerGetStreamsHealth(UNetConnection& Connection, FStreamsHealth& OutHealth) const override
		{
			uint32 ConnectionId = 0;
			UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId);
			const UVersePredictsDefinitionsDataStream* Definitions = ReplicationSystem
				? Cast<UVersePredictsDefinitionsDataStream>(ReplicationSystem->GetDataStream(ConnectionId, DefinitionsDataStreamName))
				: nullptr;
			if (!Definitions || Definitions->GetState() != UDataStream::EDataStreamState::Open)
			{
				return false;
			}

			OutHealth = FStreamsHealth{};
			OutHealth.DefinitionsQueuedBytes = static_cast<int64>(Definitions->GetQueuedByteCount());
			PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			if (const FDataStreamIndependentSendInfo* SendInfo = Definitions->GetIndependentSendInfo())
			{
				OutHealth.SendBytesPerSecond = SendInfo->BytesPerSecond;
				OutHealth.RoundTripSeconds = SendInfo->RoundTripTimeSeconds;
				OutHealth.PacketLossRatio = SendInfo->ConnectionPacketLossRatio;
				OutHealth.bHasCongestionVerdict = true;
				OutHealth.bCongested = SendInfo->bCongested;
				static const IConsoleVariable* MinBytesPerSecond = IConsoleManager::Get().FindConsoleVariable(TEXT("net.Iris.DataStream.Independent.MinBytesPerSecond"));
				OutHealth.MinSendBytesPerSecond = MinBytesPerSecond ? MinBytesPerSecond->GetFloat() : 0.0;
			}
			PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
			return true;
		}

		virtual void ServerGetStreamGroupSendInfos(UNetConnection& Connection, TArray<FStreamGroupSendInfo>& OutGroups) const override
		{
			uint32 ConnectionId = 0;
			UReplicationSystem* ReplicationSystem = GetConnectionReplicationSystem(Connection, ConnectionId);
			if (!ReplicationSystem)
			{
				return;
			}

			PRAGMA_DISABLE_EXPERIMENTAL_WARNINGS
			const FName StreamNames[] = { DefinitionsDataStreamName, FieldsDataStreamName };
			TArray<const FDataStreamIndependentSendInfo*, TInlineAllocator<UE_ARRAY_COUNT(StreamNames)>> SeenGroups;
			for (int32 StreamIndex = 0; StreamIndex < UE_ARRAY_COUNT(StreamNames); ++StreamIndex)
			{
				const UDataStream* Stream = ReplicationSystem->GetDataStream(ConnectionId, StreamNames[StreamIndex]);
				const FDataStreamIndependentSendInfo* SendInfo = (Stream && Stream->GetState() == UDataStream::EDataStreamState::Open) ? Stream->GetIndependentSendInfo() : nullptr;
				if (!SendInfo || SeenGroups.Contains(SendInfo))
				{
					continue;
				}
				SeenGroups.Add(SendInfo);

				FStreamGroupSendInfo& Group = OutGroups.AddDefaulted_GetRef();
				Group.StreamGroup = StreamIndex;
				Group.BytesPerSecond = SendInfo->BytesPerSecond;
				Group.CreditBytes = SendInfo->CreditBytes;
				Group.PacketsDelivered = SendInfo->PacketsDelivered;
				Group.PacketsLost = SendInfo->PacketsLost;
				Group.IndependentPacketsInFlight = SendInfo->IndependentPacketsInFlight;
				Group.RoundTripTimeSeconds = SendInfo->RoundTripTimeSeconds;
				Group.ConnectionPacketLossRatio = SendInfo->ConnectionPacketLossRatio;
				Group.SmoothedRoundTripTimeSeconds = SendInfo->SmoothedRoundTripTimeSeconds;
				Group.BaselineRoundTripTimeSeconds = SendInfo->BaselineRoundTripTimeSeconds;
				Group.bCongested = SendInfo->bCongested;
				Group.DelaySeverity = SendInfo->DelaySeverity;
				Group.LossSeverity = SendInfo->LossSeverity;
				Group.bHeldBack = SendInfo->bHeldBack;
			}
			PRAGMA_ENABLE_EXPERIMENTAL_WARNINGS
		}

	private:
		static bool IsClosing(const UDataStream* Stream)
		{
			const UDataStream::EDataStreamState State = Stream ? Stream->GetState() : UDataStream::EDataStreamState::Invalid;
			return State == UDataStream::EDataStreamState::PendingClose || State == UDataStream::EDataStreamState::WaitOnCloseConfirmation;
		}
	};
}

class FVersePredictsIrisModule final : public IModuleInterface
{
public:
	virtual void StartupModule() override
	{
		IModularFeatures::Get().RegisterModularFeature(IVersePredictsStreamTransport::GetModularFeatureName(), &Transport);
	}

	virtual void ShutdownModule() override
	{
		IModularFeatures::Get().UnregisterModularFeature(IVersePredictsStreamTransport::GetModularFeatureName(), &Transport);
	}

private:
	UE::VersePredicts::Private::FIrisStreamTransport Transport;
};

IMPLEMENT_MODULE(FVersePredictsIrisModule, VersePredictsIris)
