// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Templates/RefCounting.h"
#include "Containers/Queue.h"

THIRD_PARTY_INCLUDES_START
#include "Windows/AllowWindowsPlatformTypes.h"
#include <mftransform.h>
#include "Windows/HideWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_END

#include "Audio/AudioEncoder.h"
#include "Audio/Encoders/Configs/AudioEncoderConfigWMF.h"
#include "Audio/Resources/AudioResourceCPU.h"

class FAudioEncoderWMF : public TAudioEncoder<FAudioResourceCPU, FAudioEncoderConfigWMF>
{
private:
	TRefCountPtr<IMFTransform> Encoder = nullptr;
	MFT_INPUT_STREAM_INFO InputStreamInfo;
	MFT_OUTPUT_STREAM_INFO OutputStreamInfo;

	uint64 FrameCount = 0;

	TQueue<FAudioPacket> Packets;

public:
	uint8 bOpen : 1;
	
	FAudioEncoderWMF() = default;
	WMFCODECS_API virtual ~FAudioEncoderWMF() override;

	WMFCODECS_API virtual bool IsOpen() const override;
	WMFCODECS_API virtual FAVResult Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance) override;
	WMFCODECS_API virtual void Close() override;
	virtual FString GetBackendName() const override { return TEXT("WMF"); }

	WMFCODECS_API bool IsInitialized() const;

	WMFCODECS_API virtual FAVResult ApplyConfig() override;
	
	WMFCODECS_API virtual FAVResult SendFrame(TSharedPtr<FAudioResourceCPU> const& Resource, uint32 Timestamp) override;

	WMFCODECS_API virtual FAVResult ReceivePacket(FAudioPacket& OutPacket) override;
};
