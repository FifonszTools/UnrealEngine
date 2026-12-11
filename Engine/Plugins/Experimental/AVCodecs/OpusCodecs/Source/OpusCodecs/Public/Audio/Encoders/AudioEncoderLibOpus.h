// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Audio/AudioEncoder.h"
#include "Audio/Encoders/Configs/AudioEncoderConfigLibOpus.h"
#include "Audio/Resources/AudioResourceCPU.h"
#include "Containers/Array.h"
#include "Containers/Queue.h"

struct OpusEncoder;

/**
 * Opus through libopus. Takes interleaved float PCM in any amount per SendFrame and emits one packet per
 * FrameDurationTenthsMs of audio; a packet's timestamp is the timestamp of the SendFrame call that completed it.
 */
class FAudioEncoderLibOpus : public TAudioEncoder<FAudioResourceCPU, FAudioEncoderConfigLibOpus>
{
public:
	FAudioEncoderLibOpus() = default;
	virtual ~FAudioEncoderLibOpus() override;

	virtual bool IsOpen() const override;
	virtual FAVResult Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance) override;
	virtual void Close() override;
	virtual FString GetBackendName() const override { return TEXT("libopus"); }

	virtual FAVResult ApplyConfig() override;

	/** A null Resource pads the buffered remainder with silence and encodes it. */
	virtual FAVResult SendFrame(TSharedPtr<FAudioResourceCPU> const& Resource, uint32 Timestamp) override;

	virtual FAVResult ReceivePacket(FAudioPacket& OutPacket) override;

private:
	FAVResult EncodeBufferedFrames(uint32 Timestamp, bool bFlush);

	OpusEncoder* Encoder = nullptr;
	int32 FrameSize = 0;
	TArray<float> Pending;
	TArray<uint8> Scratch;
	uint64 PacketIndex = 0;
	uint32 LastTimestamp = 0;
	TQueue<FAudioPacket> Packets;
	bool bHasPendingLookahead = false;
	bool bOpen = false;
};
