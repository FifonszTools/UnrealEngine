// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Video/Decoders/VideoDecoderNVDEC.h"

#if AVCODECS_USE_D3D

FVideoDecoderNVDECD3D11::~FVideoDecoderNVDECD3D11()
{
	Close();
}

bool FVideoDecoderNVDECD3D11::IsOpen() const
{
	return bIsOpen;
}

FAVResult FVideoDecoderNVDECD3D11::Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance)
{
	Close();

	// The CUDA module loads only the exports that the driver has.
	if (FCUDAModule::CUDA().cuGraphicsD3D11RegisterResource == nullptr)
	{
		return FAVResult(EAVResult::ErrorUnsupported, TEXT("The CUDA driver has no cuGraphicsD3D11RegisterResource"), TEXT("NVDEC"));
	}

	TVideoDecoder::Open(NewDevice, NewInstance);

	TRefCountPtr<IDXGIDevice> DXGIDevice;
	TRefCountPtr<IDXGIAdapter> Adapter;
	HRESULT HResult = NewDevice->GetContext<FVideoContextD3D11>()->Device->QueryInterface(__uuidof(IDXGIDevice), (void**)DXGIDevice.GetInitReference());
	if (SUCCEEDED(HResult))
	{
		HResult = DXGIDevice->GetAdapter(Adapter.GetInitReference());
	}

	if (SUCCEEDED(HResult))
	{
		D3D_FEATURE_LEVEL const FeatureLevel = D3D_FEATURE_LEVEL_11_0;
		HResult = D3D11CreateDevice(Adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &FeatureLevel, 1, D3D11_SDK_VERSION, D3D11Device.GetInitReference(), nullptr, nullptr);
	}

	if (FAILED(HResult))
	{
		return FAVResult(EAVResult::ErrorCreating, TEXT("Failed to create a D3D11 device for CUDA interop"), TEXT("NVDEC"), HResult);
	}

	return OpenParser(GetPendingConfig().CodecType);
}

void FVideoDecoderNVDECD3D11::Close()
{
	UnregisterTexture();
	D3D11Device.SafeRelease();

	CloseDecoder();
}

FAVResult FVideoDecoderNVDECD3D11::ApplyConfig()
{
	if (!IsOpen())
	{
		return FAVResult(EAVResult::ErrorInvalidState, TEXT("Decoder not open"), TEXT("NVDEC"));
	}

	FAVResult const Result = ApplyDecoderConfig(GetPendingConfig());
	if (Result.IsNotSuccess())
	{
		return Result;
	}

	return TVideoDecoder::ApplyConfig();
}

FAVResult FVideoDecoderNVDECD3D11::SendPacket(FVideoPacket const& Packet)
{
	return ParsePacket(Packet);
}

FAVResult FVideoDecoderNVDECD3D11::ReceiveFrame(TResolvableVideoResource<FVideoResourceD3D11>& InOutResource)
{
	return ReceiveMappedFrame([this, &InOutResource](FVideoDescriptor const& Descriptor, CUdeviceptr Surface, uint32 Pitch) {
		if (!InOutResource.Resolve(GetDevice(), Descriptor))
		{
			return FAVResult(EAVResult::ErrorResolving, TEXT("Failed to resolve frame resource"), TEXT("NVDEC"));
		}

		return CopyToTexture(*InOutResource.Get(), Descriptor, Surface, Pitch);
	});
}

TSharedPtr<FAVDevice> const& FVideoDecoderNVDECD3D11::GetDevice() const
{
	return TVideoDecoder::GetDevice();
}

FVideoDecoderConfigNVDEC const& FVideoDecoderNVDECD3D11::GetAppliedConfig() const
{
	return TVideoDecoder::GetAppliedConfig();
}

FVideoDecoderConfigNVDEC& FVideoDecoderNVDECD3D11::EditPendingConfig() const
{
	return TVideoDecoder::EditPendingConfig();
}

FAVResult FVideoDecoderNVDECD3D11::CopyToTexture(FVideoResourceD3D11 const& Resource, FVideoDescriptor const& FrameDescriptor, CUdeviceptr Surface, uint32 Pitch)
{
	// The copy needs the layout that FVideoResourceRHI uses: one plane that is 1.5x as tall, in R8 for NV12 and in G16 for
	// P010. YUV444 needs a separate copy for each plane, which this decoder does not do.
	EVideoFormat SampleFormat = EVideoFormat::R8;
	uint32 BytesPerSample = 1;
	switch (FrameDescriptor.Format)
	{
	case EVideoFormat::NV12:
		break;
	case EVideoFormat::P010:
		SampleFormat = EVideoFormat::G16;
		BytesPerSample = 2;
		break;
	default:
		return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("D3D11 output does not support video format %d"), EnumToUnderlyingType(FrameDescriptor.Format)), TEXT("NVDEC"));
	}

	FVideoDescriptor const& TextureDescriptor = Resource.GetRawDescriptor();
	uint32 const Rows = FrameDescriptor.Height * 3 / 2;
	if (TextureDescriptor.Format != SampleFormat || TextureDescriptor.Width != FrameDescriptor.Width || TextureDescriptor.Height != Rows)
	{
		return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("D3D11 texture with format %d and size %ux%u does not fit a %ux%u frame of video format %d"),
			EnumToUnderlyingType(TextureDescriptor.Format), TextureDescriptor.Width, TextureDescriptor.Height, FrameDescriptor.Width, FrameDescriptor.Height, EnumToUnderlyingType(FrameDescriptor.Format)), TEXT("NVDEC"));
	}

	// Holding RegisteredTexture keeps its shared handle valid, so another texture cannot have the same handle.
	if (Resource.GetSharedHandle() != RegisteredHandle)
	{
		UnregisterTexture();

		HRESULT const HResult = D3D11Device->OpenSharedResource(Resource.GetSharedHandle(), __uuidof(ID3D11Texture2D), (void**)RegisteredTexture.GetInitReference());
		if (FAILED(HResult))
		{
			return FAVResult(EAVResult::ErrorMapping, TEXT("Failed to open the shared D3D11 texture"), TEXT("NVDEC"), HResult);
		}

		CUresult const Result = FCUDAModule::CUDA().cuGraphicsD3D11RegisterResource(&GraphicsResource, RegisteredTexture, CU_GRAPHICS_REGISTER_FLAGS_NONE);
		if (Result != CUDA_SUCCESS)
		{
			GraphicsResource = nullptr;
			RegisteredTexture.SafeRelease();

			return FAVResult(EAVResult::ErrorMapping, TEXT("Failed to register the D3D11 texture"), TEXT("NVDEC"), Result);
		}

		RegisteredHandle = Resource.GetSharedHandle();
	}

	CUresult Result = FCUDAModule::CUDA().cuGraphicsMapResources(1, &GraphicsResource, nullptr);
	if (Result != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::ErrorMapping, TEXT("Failed to map the D3D11 texture"), TEXT("NVDEC"), Result);
	}

	CUDA_MEMCPY2D CopyParams = {};
	CopyParams.srcMemoryType = CU_MEMORYTYPE_DEVICE;
	CopyParams.srcDevice = Surface;
	CopyParams.srcPitch = Pitch;
	CopyParams.dstMemoryType = CU_MEMORYTYPE_ARRAY;
	CopyParams.WidthInBytes = FrameDescriptor.Width * BytesPerSample;
	CopyParams.Height = Rows;

	Result = FCUDAModule::CUDA().cuGraphicsSubResourceGetMappedArray(&CopyParams.dstArray, GraphicsResource, 0, 0);
	if (Result == CUDA_SUCCESS)
	{
		Result = FCUDAModule::CUDA().cuMemcpy2D(&CopyParams);
	}

	CUresult const UnmapResult = FCUDAModule::CUDA().cuGraphicsUnmapResources(1, &GraphicsResource, nullptr);
	if (Result != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::Error, TEXT("Failed to copy the frame to the D3D11 texture"), TEXT("NVDEC"), Result);
	}

	if (UnmapResult != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::ErrorUnmapping, TEXT("Failed to unmap the D3D11 texture"), TEXT("NVDEC"), UnmapResult);
	}

	// Nothing orders work on this device before work on the engine's device, so the copy must be done before the caller passes
	// the texture on.
	Result = FCUDAModule::CUDA().cuStreamSynchronize(nullptr);
	if (Result != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::Error, TEXT("Failed to wait for the copy to the D3D11 texture"), TEXT("NVDEC"), Result);
	}

	return EAVResult::Success;
}

void FVideoDecoderNVDECD3D11::UnregisterTexture()
{
	if (GraphicsResource != nullptr)
	{
		FCUDAContextScope const ContextGuard(GetDevice()->GetContext<FVideoContextCUDA>()->Raw);

		CUresult const Result = FCUDAModule::CUDA().cuGraphicsUnregisterResource(GraphicsResource);
		if (Result != CUDA_SUCCESS)
		{
			FAVResult::Log(EAVResult::ErrorUnmapping, TEXT("Failed to unregister the D3D11 texture"), TEXT("NVDEC"), Result);
		}

		GraphicsResource = nullptr;
	}

	RegisteredTexture.SafeRelease();
	RegisteredHandle = nullptr;
}

#endif
