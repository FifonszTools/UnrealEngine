// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Audio/Encoders/AudioEncoderLibOpus.h"

THIRD_PARTY_INCLUDES_START
#include "opus.h"
THIRD_PARTY_INCLUDES_END

namespace UE::OpusCodecs::Private
{
	// RFC 6716 3.2.1: no Opus packet needs more than 1275 bytes per frame; leave room for the largest frame duration.
	constexpr int32 MaxPacketBytes = 4000;
}

FAudioEncoderLibOpus::~FAudioEncoderLibOpus()
{
	Close();
}

bool FAudioEncoderLibOpus::IsOpen() const
{
	return bOpen;
}

FAVResult FAudioEncoderLibOpus::Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance)
{
	Close();
	FAVResult Result = TAudioEncoder::Open(NewDevice, NewInstance);
	if (Result.IsNotSuccess())
	{
		return Result;
	}
	bOpen = true;
	return EAVResult::Success;
}

void FAudioEncoderLibOpus::Close()
{
	if (Encoder != nullptr)
	{
		opus_encoder_destroy(Encoder);
		Encoder = nullptr;
	}
	Pending.Reset();
	Packets.Empty();
	LastTimestamp = 0;
	bHasPendingLookahead = false;
	bOpen = false;
}

FAVResult FAudioEncoderLibOpus::ApplyConfig()
{
	if (!IsOpen())
	{
		return FAVResult(EAVResult::ErrorInvalidState, TEXT("Encoder not open"), TEXT("libopus"));
	}

	FAudioEncoderConfigLibOpus const& PendingConfig = GetPendingConfig();
	if (Encoder == nullptr || AppliedConfig != PendingConfig)
	{
		const int32 SampleRate = PendingConfig.Samplerate;
		if (SampleRate != 8000 && SampleRate != 12000 && SampleRate != 16000 && SampleRate != 24000 && SampleRate != 48000)
		{
			return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("Opus does not support %d Hz"), SampleRate), TEXT("libopus"));
		}
		if (PendingConfig.NumChannels < 1 || PendingConfig.NumChannels > 2)
		{
			return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("this encoder takes 1 or 2 channels, not %d"), PendingConfig.NumChannels), TEXT("libopus"));
		}
		const int32 DurationTenthsMs = PendingConfig.FrameDurationTenthsMs;
		if (DurationTenthsMs != 25 && DurationTenthsMs != 50 && DurationTenthsMs != 100 && DurationTenthsMs != 200 && DurationTenthsMs != 400 && DurationTenthsMs != 600)
		{
			return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("Opus does not support frame duration %d tenths of a ms"), DurationTenthsMs), TEXT("libopus"));
		}
		const int32 CandidateFrameSize = static_cast<int32>(static_cast<int64>(SampleRate) * DurationTenthsMs / 10000);
		if (CandidateFrameSize <= 0)
		{
			return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("Opus frame size is invalid for %d Hz and %d tenths of a ms"), SampleRate, DurationTenthsMs), TEXT("libopus"));
		}
		const bool bNeedsRecreate = Encoder == nullptr
			|| AppliedConfig.Samplerate != SampleRate
			|| AppliedConfig.NumChannels != PendingConfig.NumChannels;
		if (bNeedsRecreate)
		{
			if (Encoder != nullptr)
			{
				FAVResult FlushResult = EncodeBufferedFrames(LastTimestamp, true);
				if (FlushResult.IsNotSuccess())
				{
					return FlushResult;
				}
				opus_encoder_destroy(Encoder);
				Encoder = nullptr;
				Pending.Reset();
				bHasPendingLookahead = false;
			}
			int32 Error = OPUS_OK;
			Encoder = opus_encoder_create(SampleRate, PendingConfig.NumChannels, OPUS_APPLICATION_AUDIO, &Error);
			if (Error != OPUS_OK || Encoder == nullptr)
			{
				Encoder = nullptr;
				return FAVResult(EAVResult::ErrorCreating, FString::Printf(TEXT("opus_encoder_create failed: %hs"), opus_strerror(Error)), TEXT("libopus"), Error);
			}
		}
		const int32 BitrateError = opus_encoder_ctl(Encoder, OPUS_SET_BITRATE(PendingConfig.Bitrate));
		if (BitrateError != OPUS_OK)
		{
			if (bNeedsRecreate)
			{
				opus_encoder_destroy(Encoder);
				Encoder = nullptr;
			}
			return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("OPUS_SET_BITRATE(%d) failed: %hs"), PendingConfig.Bitrate, opus_strerror(BitrateError)), TEXT("libopus"), BitrateError);
		}
		opus_encoder_ctl(Encoder, OPUS_SET_VBR(PendingConfig.bVBR ? 1 : 0));
		opus_encoder_ctl(Encoder, OPUS_SET_COMPLEXITY(FMath::Clamp(PendingConfig.Complexity, 0, 10)));
		FrameSize = CandidateFrameSize;
	}
	return TAudioEncoder::ApplyConfig();
}

FAVResult FAudioEncoderLibOpus::SendFrame(TSharedPtr<FAudioResourceCPU> const& Resource, uint32 Timestamp)
{
	FAVResult Result = ApplyConfig();
	if (Result.IsNotSuccess())
	{
		return Result;
	}
	if (!Resource.IsValid())
	{
		return EncodeBufferedFrames(bHasPendingLookahead ? LastTimestamp : Timestamp, true);
	}
	const int32 NumSamples = static_cast<int32>(Resource->GetDescriptor().NumSamples);
	if (NumSamples > 0)
	{
		if (!Resource->GetRaw().IsValid())
		{
			return FAVResult(EAVResult::ErrorInvalidState, TEXT("Audio resource has no raw buffer"), TEXT("libopus"));
		}
		Pending.Append(Resource->GetRaw().Get(), NumSamples);
		LastTimestamp = Timestamp;
		bHasPendingLookahead = true;
	}
	return EncodeBufferedFrames(Timestamp, false);
}

FAVResult FAudioEncoderLibOpus::EncodeBufferedFrames(uint32 Timestamp, bool bFlush)
{
	const int32 NumChannels = AppliedConfig.NumChannels;
	const int32 SamplesPerFrame = FrameSize * NumChannels;
	if (bFlush)
	{
		if (bHasPendingLookahead)
		{
			opus_int32 Lookahead = 0;
			if (opus_encoder_ctl(Encoder, OPUS_GET_LOOKAHEAD(&Lookahead)) == OPUS_OK && Lookahead > 0)
			{
				Pending.AddZeroed(Lookahead * NumChannels);
			}
			bHasPendingLookahead = false;
		}
		if (Pending.Num() % SamplesPerFrame != 0)
		{
			Pending.AddZeroed(SamplesPerFrame - Pending.Num() % SamplesPerFrame);
		}
	}
	int32 Consumed = 0;
	Scratch.SetNumUninitialized(UE::OpusCodecs::Private::MaxPacketBytes);
	while (Pending.Num() - Consumed >= SamplesPerFrame)
	{
		const opus_int32 Bytes = opus_encode_float(Encoder, Pending.GetData() + Consumed, FrameSize, Scratch.GetData(), Scratch.Num());
		Consumed += SamplesPerFrame;
		if (Bytes < 0)
		{
			Pending.RemoveAt(0, Consumed, EAllowShrinking::No);
			return FAVResult(EAVResult::Error, FString::Printf(TEXT("opus_encode_float failed: %hs"), opus_strerror(Bytes)), TEXT("libopus"), Bytes);
		}
		TSharedPtr<uint8> Data = MakeShareable(new uint8[Bytes], [](uint8* Pointer) { delete[] Pointer; });
		FMemory::Memcpy(Data.Get(), Scratch.GetData(), Bytes);
		Packets.Enqueue(FAudioPacket(Data, static_cast<uint64>(Bytes), Timestamp, PacketIndex++));
	}
	Pending.RemoveAt(0, Consumed, EAllowShrinking::No);
	return EAVResult::Success;
}

FAVResult FAudioEncoderLibOpus::ReceivePacket(FAudioPacket& OutPacket)
{
	if (!IsOpen())
	{
		return FAVResult(EAVResult::ErrorInvalidState, TEXT("Encoder not open"), TEXT("libopus"));
	}
	return Packets.Dequeue(OutPacket) ? FAVResult(EAVResult::Success) : FAVResult(EAVResult::PendingInput);
}
