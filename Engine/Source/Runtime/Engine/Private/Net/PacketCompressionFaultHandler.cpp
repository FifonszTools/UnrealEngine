// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Net/PacketCompressionFaultHandler.h"

#include "Net/Core/Connection/NetConnectionFaultRecoveryBase.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(PacketCompressionFaultHandler)

const TCHAR* LexToString(EPacketCompressionNetResult Enum)
{
	switch (Enum)
	{
	case EPacketCompressionNetResult::Unknown:		return TEXT("Unknown");
	case EPacketCompressionNetResult::Success:		return TEXT("Success");
	case EPacketCompressionNetResult::DecodeFailed:	return TEXT("DecodeFailed");
	default:										break;
	}

	return TEXT("Invalid");
}

void FPacketCompressionFaultHandler::InitFaultRecovery(UE::Net::FNetConnectionFaultRecoveryBase* InFaultRecovery)
{
	using namespace UE::Net;

	if (FaultRecovery == nullptr)
	{
		FaultRecovery = InFaultRecovery;

		if (FaultRecovery != nullptr && CounterIndex == INDEX_NONE)
		{
			FaultRecovery->GetFaultManager().AddResultHandlerPtr(this);
			CounterIndex = FaultRecovery->AddNewCounter();
			FaultRecovery->RegisterCounterCategory(ENetFaultCounterCategory::NetworkCorruption, CounterIndex);
		}
	}
}

UE::Net::EHandleNetResult FPacketCompressionFaultHandler::HandleNetResult(UE::Net::FNetResult&& InResult)
{
	using namespace UE::Net;

	const TNetResult<EPacketCompressionNetResult>* CastedResult = Cast<EPacketCompressionNetResult>(&InResult);

	if (CastedResult == nullptr || CastedResult->GetResult() != EPacketCompressionNetResult::DecodeFailed || CounterIndex == INDEX_NONE)
	{
		return EHandleNetResult::NotHandled;
	}

	FEscalationCounter CounterIncrement;

	CounterIncrement.Counter++;
	FaultRecovery->GetFrameCounter(CounterIndex).AccumulateCounter(CounterIncrement);

	return FaultRecovery->NotifyHandledFault(MoveTemp(InResult));
}
