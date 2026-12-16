// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Net/Core/Connection/NetResultManager.h"
#include "PacketCompressionFaultHandler.generated.h"

namespace UE::Net
{
	class FNetConnectionFaultRecoveryBase;
}

/** Packet compression result codes for NetConnection fault handling. */
UENUM()
enum class EPacketCompressionNetResult : uint8
{
	Unknown,
	Success,

	/** Packet decoding failed while decoder state remained intact; the packet was dropped. */
	DecodeFailed,
};

DECLARE_NETRESULT_ENUM(EPacketCompressionNetResult);

const TCHAR* LexToString(EPacketCompressionNetResult Enum);

/**
 * Counts undecodable packets dropped by packet compression toward the connection's network corruption fault tracker,
 * so the connection closes only if those faults escalate.
 */
class FPacketCompressionFaultHandler final : public UE::Net::FNetResultHandler
{
public:
	void InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery);

	virtual UE::Net::EHandleNetResult HandleNetResult(UE::Net::FNetResult&& InResult) override;

private:
	UE::Net::FNetConnectionFaultRecoveryBase* FaultRecovery = nullptr;

	/** Index of this handler's fault counter inside FaultRecovery. */
	int32 CounterIndex = INDEX_NONE;
};
