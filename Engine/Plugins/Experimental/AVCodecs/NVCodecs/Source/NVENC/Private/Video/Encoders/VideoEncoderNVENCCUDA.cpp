// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Video/Encoders/VideoEncoderNVENC.h"
#include "Templates/AlignmentTemplates.h"

FVideoEncoderNVENCCUDA::~FVideoEncoderNVENCCUDA()
{
	Close();
}

FAVResult FVideoEncoderNVENCCUDA::Open(TSharedRef<FAVDevice> const& NewDevice, TSharedRef<FAVInstance> const& NewInstance)
{
	Close();
	
	TVideoEncoder::Open(NewDevice, NewInstance);

	NV_ENC_STRUCT(NV_ENC_OPEN_ENCODE_SESSION_EX_PARAMS, SessionParams);
	SessionParams.apiVersion = NVENCAPI_VERSION;
	SessionParams.deviceType = NV_ENC_DEVICE_TYPE_CUDA;
	SessionParams.device = GetDevice()->GetContext<FVideoContextCUDA>()->Raw;

	return FEncoderNVENC::Open(NewDevice, NewInstance, SessionParams);
}

void FVideoEncoderNVENCCUDA::Close()
{
	if (IsOpen())
	{
		ReleaseInputBuffer();

		if (Buffer != nullptr)
		{
			NVENCSTATUS const Result = FAPI::Get<FNVENC>().nvEncDestroyBitstreamBuffer(Encoder, Buffer);
			if (Result != NV_ENC_SUCCESS)
			{
				FAVResult::Log(EAVResult::ErrorDestroying, TEXT("Failed to destroy output buffer"), TEXT("NVENC-CUDA"), Result);
			}

			Buffer = nullptr;
		}

		if (Encoder != nullptr)
		{
			NVENCSTATUS const Result = FAPI::Get<FNVENC>().nvEncDestroyEncoder(Encoder);
			if (Result != NV_ENC_SUCCESS)
			{
				FAVResult::Log(EAVResult::ErrorDestroying, TEXT("Failed to destroy encoder"), TEXT("NVENC-CUDA"), Result);
			}

			Encoder = nullptr;
		}
	}
}

bool FVideoEncoderNVENCCUDA::IsOpen() const
{
	return Encoder != nullptr;
}

FAVResult FVideoEncoderNVENCCUDA::ApplyConfig()
{
	FAVResult Result = FEncoderNVENC::ApplyConfig(AppliedConfig, EditPendingConfig());
	if (Result.IsNotSuccess())
	{
		return Result;
	}

	return TVideoEncoder::ApplyConfig();
}

bool FVideoEncoderNVENCCUDA::IsInitialized() const
{
	return IsOpen() && Buffer != nullptr;
}

FAVResult FVideoEncoderNVENCCUDA::SendFrame(TSharedPtr<FVideoResourceCUDA> const& Resource, uint32 Timestamp, bool bForceKeyframe)
{
	if (!IsOpen())
	{
		return FAVResult(EAVResult::ErrorInvalidState, TEXT("Encoder not open"), TEXT("NVENC-CUDA"));
	}

	FAVResult AVResult = ApplyConfig();
	if (AVResult.IsNotSuccess())
	{
		return AVResult;
	}

	{
		NV_ENC_STRUCT(NV_ENC_MAP_INPUT_RESOURCE, InputMapResource);
		NV_ENC_STRUCT(NV_ENC_PIC_PARAMS, Picture);

		ON_SCOPE_EXIT
		{
			if (FAVResult UnmapResult = UnmapResource(InputMapResource.mappedResource); UnmapResult.IsNotSuccess())
			{
				UnmapResult.Log();
			}
		};

		NV_ENC_STRUCT(NV_ENC_LOCK_BITSTREAM, BitstreamLock);
		BitstreamLock.outputBitstream = Buffer;

		if (Resource.IsValid())
		{
			TAVResult<NV_ENC_BUFFER_FORMAT> const ConvertedPixelFormat = FVideoEncoderConfigNVENC::ConvertFormat(Resource->GetFormat());
			if (ConvertedPixelFormat.IsNotSuccess())
			{
				return ConvertedPixelFormat;
			}

			DebugDumpFrame(Resource, Timestamp);

			AVResult = EnsureInputBuffer(*Resource, ConvertedPixelFormat);
			if (AVResult.IsNotSuccess())
			{
				return AVResult;
			}

			Resource->Lock();
			AVResult = CopyToInputBuffer(*Resource);
			Resource->Unlock();
			if (AVResult.IsNotSuccess())
			{
				return AVResult;
			}

			AVResult = MapResource(InputMapResource, InputBufferRegistration);
			if (AVResult.IsNotSuccess())
			{
				return AVResult;
			}

			Picture.inputWidth = InputBufferWidth;
			Picture.inputHeight = InputBufferHeight;
			Picture.inputPitch = static_cast<uint32>(InputBufferPitch);
			Picture.inputBuffer = InputMapResource.mappedResource;
			Picture.bufferFmt = InputMapResource.mappedBufferFmt;
			Picture.pictureStruct = NV_ENC_PIC_STRUCT_FRAME;
			Picture.inputTimeStamp = Timestamp;
			Picture.outputBitstream = Buffer;

			if (bForceKeyframe)
			{
				Picture.encodePicFlags |= NV_ENC_PIC_FLAG_FORCEIDR;
			}
		}
		else
		{
			Picture.encodePicFlags = NV_ENC_PIC_FLAG_EOS;
		}

		AVResult = FEncoderNVENC::SendFrame(Picture, BitstreamLock);

		if (AVResult.IsNotSuccess())
		{
			// Log the error instead of returning, so that the input buffer is always unmapped
			AVResult.Log();
		}
	}

	return AVResult;
}

FAVResult FVideoEncoderNVENCCUDA::ReceivePacket(FVideoPacket& OutPacket)
{
	return FEncoderNVENC::ReceivePacket(OutPacket);
}

FAVResult FVideoEncoderNVENCCUDA::OnPostInitialization(FVideoEncoderConfigNVENC& PendingConfig)
{
	NV_ENC_STRUCT(NV_ENC_CREATE_BITSTREAM_BUFFER, CreateBuffer);

	NVENCSTATUS const Result = FAPI::Get<FNVENC>().nvEncCreateBitstreamBuffer(Encoder, &CreateBuffer);
	if (Result != NV_ENC_SUCCESS)
	{
		return FAVResult(EAVResult::ErrorCreating, TEXT("Failed to create output buffer"), TEXT("NVENC-CUDA"), Result);
	}

	Buffer = CreateBuffer.bitstreamBuffer;

	return FAVResult(EAVResult::Success, TEXT("Created output bitstream buffer."), TEXT("NVENC-CUDA"));
}

FAVResult FVideoEncoderNVENCCUDA::EnsureInputBuffer(FVideoResourceCUDA const& Resource, NV_ENC_BUFFER_FORMAT Format)
{
	uint32 const RowBytes = Resource.GetRowBytes();
	if (RowBytes == 0)
	{
		return FAVResult(EAVResult::ErrorUnsupported, FString::Printf(TEXT("Raw format %d cannot be copied to the encoder input"), EnumToUnderlyingType(Resource.GetRawDescriptor().Format)), TEXT("NVENC-CUDA"));
	}
	uint32 const Rows = Resource.GetRawDescriptor().Height;

	// CopyToInputBuffer copies the raw layout, so the buffer can be reused only when the raw layout matches too.
	if (InputBuffer != 0 && InputBufferFormat == Format && InputBufferWidth == Resource.GetWidth() && InputBufferHeight == Resource.GetHeight()
		&& InputBufferRowBytes == RowBytes && InputBufferRows == Rows)
	{
		return EAVResult::Success;
	}

	ReleaseInputBuffer();

	{
		FCUDAContextScope const ContextGuard(GetDevice()->GetContext<FVideoContextCUDA>()->Raw);

		CUresult Result = FCUDAModule::CUDA().cuMemAllocPitch(&InputBuffer, &InputBufferPitch, RowBytes, Rows, 16);
		if (Result != CUDA_SUCCESS)
		{
			InputBuffer = 0;

			return FAVResult(EAVResult::ErrorCreating, TEXT("Failed to allocate input buffer"), TEXT("NVENC-CUDA"), Result);
		}

		// A separate stream, so that the wait for the copy does not also wait for work from other sessions in the shared context.
		Result = FCUDAModule::CUDA().cuStreamCreate(&InputCopyStream, CU_STREAM_NON_BLOCKING);
		if (Result != CUDA_SUCCESS)
		{
			InputCopyStream = nullptr;
			ReleaseInputBuffer();

			return FAVResult(EAVResult::ErrorCreating, TEXT("Failed to create input copy stream"), TEXT("NVENC-CUDA"), Result);
		}
	}

	NV_ENC_STRUCT(NV_ENC_REGISTER_RESOURCE, InputRegisterResource);
	FAVResult const RegisterResult = RegisterResource(
		InputRegisterResource,
		NV_ENC_INPUT_RESOURCE_TYPE_CUDADEVICEPTR,		// ResourceType
		Format,											// ResourceFormat
		reinterpret_cast<void*>(InputBuffer),			// Resource
		Resource.GetWidth(),							// Width
		Resource.GetHeight(),							// Height
		static_cast<uint32>(InputBufferPitch),			// Stride
		NV_ENC_INPUT_IMAGE								// BufferUsage
	);
	if (RegisterResult.IsNotSuccess())
	{
		ReleaseInputBuffer();

		return RegisterResult;
	}

	InputBufferRegistration = InputRegisterResource.registeredResource;
	InputBufferFormat = Format;
	InputBufferWidth = Resource.GetWidth();
	InputBufferHeight = Resource.GetHeight();
	InputBufferRowBytes = RowBytes;
	InputBufferRows = Rows;

	return EAVResult::Success;
}

FAVResult FVideoEncoderNVENCCUDA::CopyToInputBuffer(FVideoResourceCUDA const& Resource)
{
	FCUDAContextScope const ContextGuard(GetDevice()->GetContext<FVideoContextCUDA>()->Raw);

	CUDA_MEMCPY2D CopyParams = {};
	CopyParams.srcMemoryType = CU_MEMORYTYPE_ARRAY;
	CopyParams.srcArray = Resource.GetRaw();
	CopyParams.dstMemoryType = CU_MEMORYTYPE_DEVICE;
	CopyParams.dstDevice = InputBuffer;
	CopyParams.dstPitch = InputBufferPitch;
	CopyParams.WidthInBytes = Resource.GetRowBytes();
	CopyParams.Height = Resource.GetRawDescriptor().Height;

	if (FAVResult const WaitResult = Resource.WaitForFence(InputCopyStream); WaitResult.IsNotSuccess())
	{
		return WaitResult;
	}

	CUresult Result = FCUDAModule::CUDA().cuMemcpy2DAsync(&CopyParams, InputCopyStream);
	if (Result != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::Error, TEXT("Failed to copy frame to input buffer"), TEXT("NVENC-CUDA"), Result);
	}

	Result = FCUDAModule::CUDA().cuStreamSynchronize(InputCopyStream);
	if (Result != CUDA_SUCCESS)
	{
		return FAVResult(EAVResult::Error, TEXT("Failed to wait for frame copy to input buffer"), TEXT("NVENC-CUDA"), Result);
	}

	return EAVResult::Success;
}

void FVideoEncoderNVENCCUDA::ReleaseInputBuffer()
{
	if (FAVResult const UnregisterResult = UnregisterResource(InputBufferRegistration); UnregisterResult.IsNotSuccess())
	{
		UnregisterResult.Log();
	}
	InputBufferRegistration = nullptr;

	if (InputBuffer != 0 || InputCopyStream != nullptr)
	{
		FCUDAContextScope const ContextGuard(GetDevice()->GetContext<FVideoContextCUDA>()->Raw);

		if (InputCopyStream != nullptr)
		{
			CUresult const Result = FCUDAModule::CUDA().cuStreamDestroy(InputCopyStream);
			if (Result != CUDA_SUCCESS)
			{
				FAVResult::Log(EAVResult::ErrorDestroying, TEXT("Failed to destroy input copy stream"), TEXT("NVENC-CUDA"), Result);
			}
		}

		if (InputBuffer != 0)
		{
			CUresult const Result = FCUDAModule::CUDA().cuMemFree(InputBuffer);
			if (Result != CUDA_SUCCESS)
			{
				FAVResult::Log(EAVResult::ErrorDestroying, TEXT("Failed to free input buffer"), TEXT("NVENC-CUDA"), Result);
			}
		}
	}

	InputBuffer = 0;
	InputBufferPitch = 0;
	InputCopyStream = nullptr;
	InputBufferFormat = NV_ENC_BUFFER_FORMAT_UNDEFINED;
	InputBufferWidth = 0;
	InputBufferHeight = 0;
	InputBufferRowBytes = 0;
	InputBufferRows = 0;
}

void FVideoEncoderNVENCCUDA::DebugDumpFrame(TSharedPtr<FVideoResourceCUDA> const& Resource, uint32 Timestamp)
{
	// START DEBUG
#if DEBUG_DUMP_TO_DISK
	{
		TArray64<uint8> OutData;

		Resource->ReadData(OutData);

		FString SaveName = FString::Printf(TEXT("%s/DumpInput/image%05d.%s"), *FPaths::ProjectSavedDir(), Timestamp, ConvertedPixelFormat == NV_ENC_BUFFER_FORMAT_NV12 ? TEXT("nv12") : TEXT("p016"));

		FFileHelper::SaveArrayToFile(OutData, *SaveName);
	}
#endif
	// END DEBUG
}