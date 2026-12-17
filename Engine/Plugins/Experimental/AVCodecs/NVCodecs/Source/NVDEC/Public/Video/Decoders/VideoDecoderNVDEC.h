// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Video/VideoDecoder.h"
#include "Video/VideoResource.h"

#include "Containers/Queue.h"
#include "Templates/Function.h"

#include "Video/Resources/VideoResourceCUDA.h"

#if AVCODECS_USE_D3D
#include "Video/Resources/D3D/VideoResourceD3D.h"
#endif

#include "NVDEC.h"
#include "Video/Decoders/Configs/VideoDecoderConfigNVDEC.h"

#define UE_API NVDEC_API

/**
 * The core of the NVDEC decoder logic. Decoders for each resource type inherit from this class and from their TVideoDecoder,
 * and copy each mapped frame into their resource.
 */
class FDecoderNVDEC
{
public:
	FDecoderNVDEC() = default;
	virtual ~FDecoderNVDEC() = default;

	UE_API bool IsInitialized() const;

	UE_API bool GetCapability(CUVIDDECODECAPS& CapsToQuery) const;

	UE_API int HandleVideoSequence(CUVIDEOFORMAT *VideoFormat);
	UE_API int HandlePictureDecode(CUVIDPICPARAMS *PicParams);
	UE_API int HandlePictureDisplay(CUVIDPARSERDISPINFO *DispInfo);

protected:
	bool bIsOpen = false;
	CUvideodecoder Decoder = nullptr;
	CUvideoparser Parser = nullptr;
	CUvideoctxlock CtxLock;

	struct FFrame
	{
		int32 SurfaceIndex;
		uint32 Width;
		uint32 Height;
		cudaVideoSurfaceFormat SurfaceFormat;

		CUVIDPROCPARAMS MapParams;
	};

	int32 FramesCount = 0;
	TQueue<FFrame> Frames;

	// Latched from the sequence header (CUVIDEOFORMAT.video_signal_description.matrix_coefficients)
	// and applied to every decoded frame's descriptor in ReceiveMappedFrame.
	EVideoColorMatrix StreamColorMatrix = EVideoColorMatrix::Unknown;

	// Implemented by the decoder through its TVideoDecoder.
	virtual bool IsOpen() const = 0;
	virtual TSharedPtr<FAVDevice> const& GetDevice() const = 0;
	virtual FAVResult ApplyConfig() = 0;
	virtual FVideoDecoderConfigNVDEC const& GetAppliedConfig() const = 0;
	virtual FVideoDecoderConfigNVDEC& EditPendingConfig() const = 0;

	/** Creates the parser and the context lock. Call after TVideoDecoder::Open. */
	UE_API FAVResult OpenParser(cudaVideoCodec CodecType);

	/** Destroys the decoder, the parser and the context lock. */
	UE_API void CloseDecoder();

	/** Creates or reconfigures the NVDEC decoder for PendingConfig. Call before TVideoDecoder::ApplyConfig. */
	UE_API FAVResult ApplyDecoderConfig(FVideoDecoderConfigNVDEC const& PendingConfig);

	UE_API FAVResult ParsePacket(FVideoPacket const& Packet);

	/**
	 * Maps the next decoded frame, passes it to CopyFrame, and unmaps it. CopyFrame gets the descriptor of the frame and the
	 * mapped surface, and must finish with the surface before it returns. Returns PendingInput when no frame is ready.
	 */
	UE_API FAVResult ReceiveMappedFrame(TFunctionRef<FAVResult(FVideoDescriptor const& Descriptor, CUdeviceptr Surface, uint32 Pitch)> CopyFrame);
};

/**
 * An AVCodecs VideoDecoder that writes into a FVideoResourceCUDA.
 */
class FVideoDecoderNVDEC : public TVideoDecoder<FVideoResourceCUDA, FVideoDecoderConfigNVDEC>, public FDecoderNVDEC
{
public:
	using APIType = FNVDEC;

	FVideoDecoderNVDEC() = default;
	UE_API virtual ~FVideoDecoderNVDEC() override;

	// Begin TVideoDecoder interface
	UE_API virtual bool IsOpen() const override;
	UE_API virtual FAVResult Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance) override;
	UE_API virtual void Close() override;
	UE_API virtual FAVResult ApplyConfig() override;
	UE_API virtual FAVResult SendPacket(FVideoPacket const& Packet) override;
	UE_API virtual FAVResult ReceiveFrame(TResolvableVideoResource<FVideoResourceCUDA>& InOutResource) override;
	UE_API virtual TSharedPtr<FAVDevice> const& GetDevice() const override;
	// End TVideoDecoder interface

	// Begin FDecoderNVDEC interface
	UE_API virtual FVideoDecoderConfigNVDEC const& GetAppliedConfig() const override;
	UE_API virtual FVideoDecoderConfigNVDEC& EditPendingConfig() const override;
	// End FDecoderNVDEC interface
};

#if AVCODECS_USE_D3D
/**
 * An AVCodecs VideoDecoder that writes into a FVideoResourceD3D11. CUDA cannot import a D3D11 texture as external memory,
 * because it then puts the bytes in the wrong places, so each frame goes into the texture through CUDA graphics interop.
 */
class FVideoDecoderNVDECD3D11 : public TVideoDecoder<FVideoResourceD3D11, FVideoDecoderConfigNVDEC>, public FDecoderNVDEC
{
public:
	using APIType = FNVDEC;

	FVideoDecoderNVDECD3D11() = default;
	UE_API virtual ~FVideoDecoderNVDECD3D11() override;

	// Begin TVideoDecoder interface
	UE_API virtual bool IsOpen() const override;
	UE_API virtual FAVResult Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance) override;
	UE_API virtual void Close() override;
	UE_API virtual FAVResult ApplyConfig() override;
	UE_API virtual FAVResult SendPacket(FVideoPacket const& Packet) override;
	UE_API virtual FAVResult ReceiveFrame(TResolvableVideoResource<FVideoResourceD3D11>& InOutResource) override;
	UE_API virtual TSharedPtr<FAVDevice> const& GetDevice() const override;
	// End TVideoDecoder interface

	// Begin FDecoderNVDEC interface
	UE_API virtual FVideoDecoderConfigNVDEC const& GetAppliedConfig() const override;
	UE_API virtual FVideoDecoderConfigNVDEC& EditPendingConfig() const override;
	// End FDecoderNVDEC interface

private:
	FAVResult CopyToTexture(FVideoResourceD3D11 const& Resource, FVideoDescriptor const& FrameDescriptor, CUdeviceptr Surface, uint32 Pitch);
	void UnregisterTexture();

	/**
	 * CUDA maps a texture through the immediate context of its device. The RHI thread uses the immediate context of the engine's
	 * device without a lock, so the decoder opens each texture on this device instead, as FVideoEncoderNVENCD3D11 does.
	 */
	TRefCountPtr<ID3D11Device> D3D11Device;

	/** The decoder writes into the same few textures, so it keeps the last one registered instead of registering every frame. */
	HANDLE RegisteredHandle = nullptr;
	TRefCountPtr<ID3D11Texture2D> RegisteredTexture;
	CUgraphicsResource GraphicsResource = nullptr;
};
#endif

namespace Internal
{
    int HandleVideoSequenceCallback(void *UserData, CUVIDEOFORMAT *VideoFormat);
	int HandlePictureDecodeCallback(void *UserData, CUVIDPICPARAMS *PicParams);
	int HandlePictureDisplayCallback(void *UserData, CUVIDPARSERDISPINFO *DispInfo);
}

#undef UE_API
