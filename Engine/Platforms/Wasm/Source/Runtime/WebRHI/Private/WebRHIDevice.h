// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WebRHICommon.h"

struct FWebRHIFeatures
{
	bool bFloat32Filterable = false;
	bool bFloat32Blendable = false;
	bool bTextureCompressionBC = false;
	bool bTextureCompressionBCSliced3D = false;
	bool bTextureCompressionETC2 = false;
	bool bTextureCompressionASTC = false;
	bool bTextureCompressionASTCSliced3D = false;
	bool bDepth32FloatStencil8 = false;
	bool bIndirectFirstInstance = false;
	bool bRG11B10UfloatRenderable = false;
	bool bBGRA8UnormStorage = false;
	bool bTextureFormatsTier1 = false;
	bool bTextureFormatsTier2 = false;
	bool bUnorm16TextureFormats = false;
	bool bSnorm16TextureFormats = false;
	bool bDepthClipControl = false;
	bool bTimestampQuery = false;
};

struct FWebRHIDevice
{
	WGPUInstance Instance = nullptr;
	WGPUAdapter Adapter = nullptr;
	WGPUDevice Device = nullptr;
	WGPUQueue Queue = nullptr;
	WGPULimits Limits = WGPU_LIMITS_INIT;
	FWebRHIFeatures Features;

	FString AdapterName;
	uint32 VendorId = 0;
	uint32 DeviceId = 0;
};

namespace UE::WebRHI
{
	// Per platform: Windows/ for native Dawn, Wasm/ for the browser.
	FWebRHIDevice CreateDevice();
	WGPUSurface CreateSurface(WGPUInstance Instance, void* WindowHandle);
	void PresentSurface(WGPUSurface Surface);
	void WaitForFuture(WGPUInstance Instance, WGPUFuture Future);

	struct FDeviceRequest
	{
		WGPULimits Limits = WGPU_LIMITS_INIT;
		TArray<WGPUFeatureName> Features;
		WGPUDeviceDescriptor Descriptor = WGPU_DEVICE_DESCRIPTOR_INIT;
	};

	// The adapter's full limits and every optional feature WebRHI uses that the adapter has
	void MakeDeviceRequest(WGPUAdapter Adapter, FDeviceRequest& OutRequest);
	void CompleteDevice(FWebRHIDevice& Device);
	void ReleaseDevice(FWebRHIDevice& Device);
}
