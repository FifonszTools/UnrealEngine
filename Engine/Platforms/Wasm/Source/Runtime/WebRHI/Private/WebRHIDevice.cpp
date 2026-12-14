// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHIDevice.h"
#include "RHIDefinitions.h"
#include "WebRHIStandalone.h"

namespace UE::WebRHI
{
	static std::atomic<int32> GNumUncapturedErrors = 0;

	static void OnDeviceLost(WGPUDevice const* Device, WGPUDeviceLostReason Reason, WGPUStringView Message, void* UserData1, void* UserData2)
	{
		if (Reason == WGPUDeviceLostReason_Destroyed || Reason == WGPUDeviceLostReason_CallbackCancelled)
		{
			UE_LOGF(LogWebRHI, Log, "Device released: %ls", *ToString(Message));
			return;
		}

		UE_LOGF(LogWebRHI, Fatal, "WebGPU device lost (reason %d): %ls", int32(Reason), *ToString(Message));
	}

	static void OnUncapturedError(WGPUDevice const* Device, WGPUErrorType Type, WGPUStringView Message, void* UserData1, void* UserData2)
	{
		if (Type == WGPUErrorType_OutOfMemory)
		{
			UE_LOGF(LogWebRHI, Fatal, "Out of GPU memory: %ls", *ToString(Message));
		}

		const int32 Count = ++GNumUncapturedErrors;
		if (Count <= 64)
		{
			UE_LOGF(LogWebRHI, Error, "WebGPU error (type %d): %ls", int32(Type), *ToString(Message));
		}
		else if (Count == 65)
		{
			UE_LOGF(LogWebRHI, Error, "Further WebGPU errors are not logged");
		}
	}

	int32 GetNumUncapturedErrors()
	{
		return GNumUncapturedErrors;
	}

	void MakeDeviceRequest(WGPUAdapter Adapter, FDeviceRequest& OutRequest)
	{
		verify(wgpuAdapterGetLimits(Adapter, &OutRequest.Limits) == WGPUStatus_Success);
		OutRequest.Limits.nextInChain = nullptr;

		static const WGPUFeatureName Wanted[] =
		{
			WGPUFeatureName_Float32Filterable,
			WGPUFeatureName_Float32Blendable,
			WGPUFeatureName_TextureCompressionBC,
			// Compressed formats in 3D (volume) textures; without these only 2D textures may use them
			WGPUFeatureName_TextureCompressionBCSliced3D,
			WGPUFeatureName_TextureCompressionETC2,
			WGPUFeatureName_TextureCompressionASTC,
			WGPUFeatureName_TextureCompressionASTCSliced3D,
			WGPUFeatureName_Depth32FloatStencil8,
			WGPUFeatureName_IndirectFirstInstance,
			WGPUFeatureName_RG11B10UfloatRenderable,
			WGPUFeatureName_BGRA8UnormStorage,
			WGPUFeatureName_TextureFormatsTier1,
			WGPUFeatureName_TextureFormatsTier2,
			WGPUFeatureName_DepthClipControl,
#if WITH_WEBGPU_DAWN_NATIVE
			WGPUFeatureName_Unorm16TextureFormats,
#endif
		};
		OutRequest.Features.Reset();
		for (WGPUFeatureName Feature : Wanted)
		{
			if (wgpuAdapterHasFeature(Adapter, Feature))
			{
				OutRequest.Features.Add(Feature);
			}
		}

		WGPUDeviceDescriptor& Descriptor = OutRequest.Descriptor;
		Descriptor = WGPU_DEVICE_DESCRIPTOR_INIT;
		Descriptor.label = { "WebRHI", WGPU_STRLEN };
		Descriptor.requiredLimits = &OutRequest.Limits;
		Descriptor.requiredFeatureCount = OutRequest.Features.Num();
		Descriptor.requiredFeatures = OutRequest.Features.GetData();
		Descriptor.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
		Descriptor.deviceLostCallbackInfo.callback = &OnDeviceLost;
		Descriptor.uncapturedErrorCallbackInfo.callback = &OnUncapturedError;
	}

	void CompleteDevice(FWebRHIDevice& Device)
	{
		Device.Queue = wgpuDeviceGetQueue(Device.Device);
		verify(wgpuDeviceGetLimits(Device.Device, &Device.Limits) == WGPUStatus_Success);

		auto Has = [&Device](WGPUFeatureName Feature) { return bool(wgpuDeviceHasFeature(Device.Device, Feature)); };
		FWebRHIFeatures& Features = Device.Features;
		Features.bFloat32Filterable = Has(WGPUFeatureName_Float32Filterable);
		Features.bFloat32Blendable = Has(WGPUFeatureName_Float32Blendable);
		Features.bTextureCompressionBC = Has(WGPUFeatureName_TextureCompressionBC);
		Features.bTextureCompressionBCSliced3D = Has(WGPUFeatureName_TextureCompressionBCSliced3D);
		Features.bTextureCompressionETC2 = Has(WGPUFeatureName_TextureCompressionETC2);
		Features.bTextureCompressionASTC = Has(WGPUFeatureName_TextureCompressionASTC);
		Features.bTextureCompressionASTCSliced3D = Has(WGPUFeatureName_TextureCompressionASTCSliced3D);
		Features.bDepth32FloatStencil8 = Has(WGPUFeatureName_Depth32FloatStencil8);
		Features.bIndirectFirstInstance = Has(WGPUFeatureName_IndirectFirstInstance);
		Features.bRG11B10UfloatRenderable = Has(WGPUFeatureName_RG11B10UfloatRenderable);
		Features.bBGRA8UnormStorage = Has(WGPUFeatureName_BGRA8UnormStorage);
		Features.bTextureFormatsTier1 = Has(WGPUFeatureName_TextureFormatsTier1);
		Features.bTextureFormatsTier2 = Has(WGPUFeatureName_TextureFormatsTier2);
		Features.bDepthClipControl = Has(WGPUFeatureName_DepthClipControl);
		Features.bTimestampQuery = Has(WGPUFeatureName_TimestampQuery);
#if WITH_WEBGPU_DAWN_NATIVE
		Features.bUnorm16TextureFormats = Features.bTextureFormatsTier1 || Has(WGPUFeatureName_Unorm16TextureFormats);
#else
		Features.bUnorm16TextureFormats = Features.bTextureFormatsTier1;
#endif
		Features.bSnorm16TextureFormats = Features.bTextureFormatsTier1;

		WGPUAdapterInfo Info = WGPU_ADAPTER_INFO_INIT;
		verify(wgpuAdapterGetInfo(Device.Adapter, &Info) == WGPUStatus_Success);
		Device.VendorId = Info.vendorID;
		if (Device.VendorId == 0)
		{
			// Browsers do not report the vendor's PCI id. Native drivers' vendor workarounds do not apply to a browser's translation layer either.
			Device.VendorId = uint32(EGpuVendorId::Unknown);
		}
		Device.DeviceId = Info.deviceID;
		Device.AdapterName = ToString(Info.device);
		if (Device.AdapterName.IsEmpty())
		{
			Device.AdapterName = ToString(Info.description);
		}
		wgpuAdapterInfoFreeMembers(Info);

		const WGPULimits& Limits = Device.Limits;
		UE_LOGF(LogWebRHI, Log, "Adapter: %ls (vendor 0x%x, device 0x%x)", *Device.AdapterName, Device.VendorId, Device.DeviceId);
		UE_LOGF(LogWebRHI, Log, "Limits per stage: %u storage buffers, %u storage textures, %u sampled textures, %u samplers; %u workgroup invocations; %u dynamic uniform buffers per layout",
			Limits.maxStorageBuffersPerShaderStage, Limits.maxStorageTexturesPerShaderStage, Limits.maxSampledTexturesPerShaderStage,
			Limits.maxSamplersPerShaderStage, Limits.maxComputeInvocationsPerWorkgroup, Limits.maxDynamicUniformBuffersPerPipelineLayout);
	}

	void ReleaseDevice(FWebRHIDevice& Device)
	{
		if (Device.Queue)
		{
			wgpuQueueRelease(Device.Queue);
		}
		if (Device.Device)
		{
			wgpuDeviceRelease(Device.Device);
		}
		if (Device.Adapter)
		{
			wgpuAdapterRelease(Device.Adapter);
		}
		if (Device.Instance)
		{
			wgpuInstanceRelease(Device.Instance);
		}
		Device = FWebRHIDevice();
	}
}
