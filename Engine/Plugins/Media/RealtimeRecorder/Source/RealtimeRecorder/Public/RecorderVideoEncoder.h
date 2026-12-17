// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Math/IntPoint.h"
#include "RealtimeRecorderTypes.h"
#include "Templates/SharedPointer.h"

#define UE_API REALTIMERECORDER_API

class IPixelCaptureOutputFrame;

namespace UE::RealtimeRecorder
{
	/** The pixel layout the recording supplies to the encoder. */
	enum class EEncoderInput : uint8
	{
		/** An 8-bit BGRA RHI texture, encoded on the GPU. */
		RHITexture,
		/** 8-bit I420 in CPU memory, after a GPU readback. */
		CpuI420,
	};

	/** Parameters used to open a video encoder via CreateVideoEncoder. */
	struct FVideoEncoderSettings
	{
		/** Video codec to encode with. */
#if UE_BUILD_SHIPPING
		EVideoCodec Codec = EVideoCodec::VP9;
#else
		EVideoCodec Codec = EVideoCodec::H264;
#endif
		/** Encoded frame dimensions in pixels (must be even). */
		FIntPoint Size = FIntPoint::ZeroValue;
		/** Target frame rate in frames per second. */
		int32 FrameRate = 30;
		/** Target bitrate in kbps. */
		int32 BitrateKbps = 12000;
		/** Keyframes the encoder inserts on its own, in frames; the recording also forces one where a sink asks. */
		int32 KeyframeInterval = 60;
	};

	/** Encodes on the recording's encode thread. Opened on the game thread. */
	class IVideoEncoder
	{
	public:
		virtual ~IVideoEncoder() = default;

		/** Pixel buffer layout this encoder expects in Encode(). */
		virtual EEncoderInput GetInput() const = 0;

		/** Video codec this encoder outputs. */
		virtual EVideoCodec GetCodec() const = 0;

		/** The implementation that encodes, e.g. "NVENC" or "libvpx". */
		virtual FString GetBackendName() const = 0;

		/**
		 * Encodes Frame (of the type GetInput names) and appends the packets it produced, with Packet.Frame copied from
		 * FrameRecord. Returns false with OutError if the encoder refused the frame.
		 */
		virtual bool Encode(const IPixelCaptureOutputFrame& Frame, const FFrameRecord& FrameRecord, bool bForceKeyframe,
			TArray<FEncodedVideoPacket>& OutPackets, FString& OutError) = 0;

		/** Drains any delayed packets still buffered inside an asynchronous encoder on stop. Encode thread. */
		virtual bool Flush(TArray<FEncodedVideoPacket>& OutPackets, FString& OutError)
		{
			return true;
		}

		/**
		 * Game thread, once, when the recording begins to stop: the encoder will be torn down shortly. A hardware encoder
		 * holding one of a limited number of sessions lets an encoder opening meanwhile wait for it instead of failing.
		 */
		virtual void BeginClosing()
		{
		}
	};

	/** Why CreateVideoEncoder returned null, for callers that act on the reason rather than the message. */
	enum class EVideoEncoderOpenFailure : uint8
	{
		/** No encoder open failure occurred. */
		None,
		/** H.264 was asked for and no hardware encoder could open: none on this device, or no free session. VP9 may still work. */
		NoHardwareH264,
		/** Anything else: invalid size, every encoder disabled, or the requested CPU codec could not open. */
		Other,
	};

	/**
	 * Creates and opens an encoder. Settings.Codec picks the codec; when no backend for it can open (for H.264: no
	 * hardware encoder, or no free session) the result is null, OutError says why and OutFailure (if given) classifies it.
	 */
	[[nodiscard]] UE_API TSharedPtr<IVideoEncoder, ESPMode::ThreadSafe> CreateVideoEncoder(const FVideoEncoderSettings& Settings, FString& OutError,
		EVideoEncoderOpenFailure* OutFailure = nullptr);

	/**
	 * Whether a platform H.264 encoder (NVENC, AMF, VideoToolbox) takes this RHI's textures on the hardware device. AVCodecs'
	 * RHI wrapper is registered for every RHI, so only the encoders of the platform resource it wraps tell. False also tells
	 * a caller that an Unavailable start is for want of hardware rather than an exhausted session limit.
	 */
	[[nodiscard]] UE_API bool HasHardwareH264Encoder();
}

#undef UE_API
