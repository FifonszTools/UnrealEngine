// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHI.h"
#include "WebRHIStandalone.h"
#include "WebRHIViewport.h"
#include "WebRHIQueue.h"
#include "WebRHIReplay.h"
#include "WebRHIFormats.h"
#include "WebRHIShaders.h"
#include "WebShaderCode.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GPUProfiler.h"
#include "Modules/ModuleManager.h"
#include "RenderResource.h"
#include "RHICommandList.h"
#include "RHIStrings.h"
#include "HAL/IConsoleManager.h"

FWebRHI::FWebRHI()
{
}

// The one queue the engine's GPU profiler and end-of-pipe stats see
static constexpr UE::RHI::GPUProfiler::FQueue WebRHIGPUProfilerQueue(UE::RHI::GPUProfiler::FQueue::EType::Graphics, 0, 0);

void FWebRHI::InitDevice()
{
	// Statics in the replay, the uniform allocator and the browser device keep handles from the first device
	static bool bWasInitialized = false;
	check(!bWasInitialized);
	bWasInitialized = true;

	Device = UE::WebRHI::CreateDevice();
	if (Device.Limits.maxStorageBuffersPerShaderStage < UE::WebShaderCode::MaxStorageBuffersPerStage)
	{
		UE_LOGF(LogWebRHI, Fatal, "WebRHI: %ls allows %u storage buffers per shader stage; shaders need %u", *Device.AdapterName, Device.Limits.maxStorageBuffersPerShaderStage, UE::WebShaderCode::MaxStorageBuffersPerStage);
	}

	UE::WebRHI::GetQueue().Init(Device);
	UE::WebRHI::GetExecutor().Start(Device.Instance);
	UE::WebRHI::InitPixelFormats(Device);
	InitGlobals();
	UE::RHI::GPUProfiler::InitializeQueues(MakeConstArrayView(&WebRHIGPUProfilerQueue, 1));
}

// The mobile scene color default picks PF_FloatR11G11B10 when supported; WebGPU can support it without rendering to it
static void NormalizeMobileSceneColorFormat(IConsoleVariable* SceneColorFormat)
{
	const int32 SceneColorFormatValue = SceneColorFormat->GetInt();
	const bool bIsMobileHDR = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MobileHDR"))->GetInt() != 0;
	const bool bPicksDefault = SceneColorFormatValue < 1 || SceneColorFormatValue > 3;
	const bool bPicksR11G11B10 = SceneColorFormatValue == 2 || (bIsMobileHDR && bPicksDefault);
	if (!bPicksR11G11B10 || UE::WebRHI::GetFormatInfo(PF_FloatR11G11B10).bRenderable)
	{
		return;
	}

	SceneColorFormat->ReplaceCurrentPriorityAndTag(1);
}

// WebGPU has only 1x and 4x MSAA; the renderer must know the count the targets get
static void NormalizeMSAACount(IConsoleVariable* MSAACount)
{
	const int32 MSAACountValue = MSAACount->GetInt();
	if (MSAACountValue <= 1 || MSAACountValue == 4)
	{
		return;
	}

	MSAACount->ReplaceCurrentPriorityAndTag(4);
}

void FWebRHI::InitGlobals()
{
	GMaxRHIShaderPlatform = ShaderFormatToLegacyShaderPlatform(FName(TEXT("SF_WEBGPU_MOBILE")));
	checkf(GMaxRHIShaderPlatform != SP_NumPlatforms, TEXT("WebRHI: no shader platform uses SF_WEBGPU_MOBILE"));
	GMaxRHIFeatureLevel = ERHIFeatureLevel::ES3_1;
	for (int32 FeatureLevel = 0; FeatureLevel < ERHIFeatureLevel::Num; ++FeatureLevel)
	{
		GShaderPlatformForFeatureLevel[FeatureLevel] = SP_NumPlatforms;
	}
	GShaderPlatformForFeatureLevel[ERHIFeatureLevel::ES3_1] = GMaxRHIShaderPlatform;

	GRHIAdapterName = Device.AdapterName;
	GRHIVendorId = Device.VendorId;
	GRHIDeviceId = Device.DeviceId;

	const WGPULimits& Limits = Device.Limits;
	GMaxTextureDimensions = int32(Limits.maxTextureDimension2D);
	GMaxCubeTextureDimensions = int32(Limits.maxTextureDimension2D);
	GMaxVolumeTextureDimensions = int32(Limits.maxTextureDimension3D);
	GMaxTextureArrayLayers = int32(Limits.maxTextureArrayLayers);
	GMaxTextureMipCount = FMath::Min<int32>(MAX_TEXTURE_MIP_COUNT, FMath::CeilLogTwo(Limits.maxTextureDimension2D) + 1);
	GMaxShadowDepthBufferSizeX = int32(Limits.maxTextureDimension2D);
	GMaxShadowDepthBufferSizeY = int32(Limits.maxTextureDimension2D);
	GRHIMaxConstantBufferByteSize = int64(Limits.maxUniformBufferBindingSize);
	GMaxComputeSharedMemory = int64(Limits.maxComputeWorkgroupStorageSize);
	GMaxWorkGroupInvocations = int32(Limits.maxComputeInvocationsPerWorkgroup);
	GMaxComputeDispatchDimension = int32(Limits.maxComputeWorkgroupsPerDimension);
	GRHIMaxDispatchThreadGroupsPerDimension = FIntVector(int32(Limits.maxComputeWorkgroupsPerDimension));
	GMaxTextureSamplers = int32(Limits.maxSamplersPerShaderStage);
	GRHIGlobals.MaxSimultaneousUAVs = int32(FMath::Min(Limits.maxStorageBuffersPerShaderStage, Limits.maxStorageTexturesPerShaderStage));
	GRHIGlobals.MaxComputeStorageBuffers = int32(Limits.maxStorageBuffersPerShaderStage);
	GRHIGlobals.MaxViewSizeBytesForNonTypedBuffer = Limits.maxStorageBufferBindingSize;
	// Typed buffers are storage buffers here; the widest element is 16 bytes, and shaders address their bits in 32 bits.
	GRHIGlobals.MaxViewDimensionForTypedBuffer = FMath::Min<uint64>(Limits.maxStorageBufferBindingSize / 16, 1u << 25);

	GRHISupportsMultithreading = true;
	GRHISupportsMultithreadedResources = true;
	GRHISupportsMultithreadedShaderCreation = true;
	GRHISupportsRHIThread = true;
	GRHISupportsParallelRHIExecute = false;
	GRHISupportsAsyncTextureCreation = false;
	GRHISupportsPSOPrecaching = true;
	GRHISupportsPipelineFileCache = true;
	GRHISupportsBaseVertexIndex = true;
	GRHISupportsFirstInstance = Device.Features.bIndirectFirstInstance;
	GRHISupportsMultiDrawIndirect = false;
	GRHISupportsPixelShaderUAVs = true;
	GRHIGlobals.SupportsVertexShaderUAVs = false;
	GRHISupportsTextureViews = true;
	GRHISupportsRectTopology = false;
	GRHISupportsQuadTopology = false;
	GSupportsTexture3D = true;
	GSupportsVolumeTextureRendering = false;
	GSupportsSeparateRenderTargetBlendState = true;
	GSupportsDualSrcBlending = false;
	GSupportsDepthBoundsTest = false;
	GSupportsTimestampRenderQueries = false;
	GRHISupportsDynamicResolution = false;
	GRHISupportsExactOcclusionQueries = false;
	GSupportsParallelOcclusionQueries = false;
	GSupportsShaderFramebufferFetch = false;
	GSupportsRenderTargetFormat_PF_G8 = true;
	GSupportsRenderTargetFormat_PF_FloatRGBA = true;
	GRHISupportsWaveOperations = false;
	GRHISupportsShaderRootConstants = false;
	GRHISupportsArrayIndexFromAnyShader = false;
	GRHISupportsMSAADepthSampleAccess = false;
	GRHISupportsDepthStencilResolve = false;
	GRHISupportsBackBufferWithCustomDepthStencil = true;
	GRHIGlobals.SupportLinearTextureVolumeFormat = false;
	GRHIGlobals.NeedsShaderUnbinds = false;
	GRHIGlobals.RequiresWholeBlockCompressedTextureSize = true;

	// Scalability changes these again after init, so each change is normalized as it is made
	IConsoleVariable* SceneColorFormat = IConsoleManager::Get().FindConsoleVariable(TEXT("r.Mobile.SceneColorFormat"));
	NormalizeMobileSceneColorFormat(SceneColorFormat);
	SceneColorFormat->OnChangedDelegate().AddStatic(&NormalizeMobileSceneColorFormat);

	IConsoleVariable* MSAACount = IConsoleManager::Get().FindConsoleVariable(TEXT("r.MSAACount"));
	if (MSAACount)
	{
		NormalizeMSAACount(MSAACount);
		MSAACount->OnChangedDelegate().AddStatic(&NormalizeMSAACount);
	}
}

void FWebRHI::Init()
{
	UE::WebRHI::InitComputeLists();
	InitDevice();
	FRenderResource::InitPreRHIResources();
	GIsRHIInitialized = true;
}

void FWebRHI::Shutdown()
{
	GIsRHIInitialized = false;
	FRenderResource::ReleaseRHIForAllResources();
	FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
	RHIBlockUntilGPUIdle();

	FWebRHIExecutor& Executor = UE::WebRHI::GetExecutor();
	Executor.EnqueueAndWait([]()
	{
		UE::WebRHI::ReplayShutdown();
		UE::WebRHI::GetQueue().Shutdown();
		UE::WebRHI::ShutdownBufferPool();
		UE::WebRHI::ShutdownUniformAllocator();
	});
	for (FWebRHICommandContext* Context : FreeContexts)
	{
		delete Context;
	}
	FreeContexts.Empty();
	Executor.Shutdown();
	Executor.EnqueueAndWait([this]() { UE::WebRHI::ReleaseDevice(Device); });
}

void FWebRHI::RHIEndFrame(const FRHIEndFrameArgs& Args)
{
	// The stats system keeps every frame's data until the RHI reports the frame's end of pipe
	UE::RHI::GPUProfiler::FEventStream EventStream(WebRHIGPUProfilerQueue);
	if (FrameStats)
	{
		EventStream.Emplace<UE::RHI::GPUProfiler::FEvent::FStats>() = FrameStats;
		FrameStats = {};
	}

	EventStream.Emplace<UE::RHI::GPUProfiler::FEvent::FFrameBoundary>(ERHIPipeline::Graphics, Args, FPlatformTime::Cycles64());
	UE::RHI::GPUProfiler::ProcessEvents(MakeArrayView(&EventStream, 1));

	UE::WebRHI::GetExecutor().Enqueue([]()
	{
		UE::WebRHI::ReplayEndFrame();
		wgpuInstanceProcessEvents(UE::WebRHI::GetQueue().GetDevice().Instance);
	});
}

// GPU completion is polled on the executor thread; there is no other per-tick work.
void FWebRHI::RHITick(float DeltaTime)
{
}

void FWebRHI::RHIBlockUntilGPUIdle()
{
	UE::WebRHI::GetExecutor().EnqueueAsyncAndWait([](FWebRHIExecutor::FDone&& Done)
	{
		FWebRHIQueue& Queue = UE::WebRHI::GetQueue();
		Queue.OnCompleted(Queue.Submit(nullptr), MoveTemp(Done));
	});
}

static TAutoConsoleVariable<int32> CVarDriveRHIThread(
	TEXT("WebRHI.DriveRHIThread"),
	WITH_WEBGPU_DAWN_NATIVE ? 0 : 1,
	TEXT("1: the device thread is UE's RHI thread, woken by the task graph; no engine RHI thread is created. On by default in the browser, off natively"),
	ECVF_ReadOnly);

bool FWebRHI::RHIStartExternalRHIThread()
{
	if (CVarDriveRHIThread.GetValueOnAnyThread() == 0)
	{
		return false;
	}
	UE::WebRHI::GetExecutor().DriveRHIThread();
	return true;
}

void FWebRHI::RHIStopExternalRHIThread()
{
	UE::WebRHI::GetExecutor().StopDrivingRHIThread();
}

void* FWebRHI::RHIGetNativeDevice()
{
	return Device.Device;
}

// A window or canvas has no fixed display modes.
bool FWebRHI::RHIGetAvailableResolutions(FScreenResolutionArray& Resolutions, bool bIgnoreRefreshRate)
{
	return false;
}

void FWebRHI::RHIGetSupportedResolution(uint32& Width, uint32& Height)
{
}

IRHICommandContext* FWebRHI::RHIGetDefaultContext()
{
	return &ImmediateContext;
}

FWebRHICommandContext* FWebRHI::AcquireContext()
{
	FScopeLock Lock(&ContextMutex);
	return FreeContexts.Num() > 0 ? FreeContexts.Pop(EAllowShrinking::No) : new FWebRHICommandContext();
}

void FWebRHI::ReleaseContext(FWebRHICommandContext* Context)
{
	FScopeLock Lock(&ContextMutex);
	FreeContexts.Add(Context);
}

IRHIComputeContext* FWebRHI::RHIGetCommandContext(ERHIPipeline Pipeline)
{
	checkf(Pipeline == ERHIPipeline::Graphics, TEXT("WebRHI has one queue; async compute is not reported"));
	return AcquireContext();
}

FDynamicRHI::FRHIFinalizeContextsResult FWebRHI::RHIFinalizeContexts(FRHIFinalizeContextsArgs&& Args)
{
	FRHIFinalizeContextsResult Result;
	for (ERHIPipeline Pipeline : MakeFlagsRange(ERHIPipeline::All))
	{
		if (IRHIComputeContext* Context = Args.Contexts[Pipeline])
		{
			FWebRHICommandContext* WebContext = static_cast<FWebRHICommandContext*>(&Context->GetLowestLevelContext());
			FWebRHIPlatformCommandList* List = new FWebRHIPlatformCommandList();
			WebContext->Finalize(*List);
			List->bImmediateContext = WebContext == &ImmediateContext;
			Result.CommandLists[Pipeline] = List;
			if (!List->bImmediateContext)
			{
				ReleaseContext(WebContext);
			}
		}
	}
	checkf(!Args.UploadContext, TEXT("WebRHI has no upload context"));
	return Result;
}

void FWebRHI::RHISubmitCommandLists(FRHISubmitCommandListsArgs&& Args)
{
	TArray<FWebRHIPlatformCommandList*> Lists;
	for (IRHIPlatformCommandList* List : Args.CommandLists)
	{
		FWebRHIPlatformCommandList* WebList = static_cast<FWebRHIPlatformCommandList*>(List);
		FrameStats += WebList->Stats;
		Lists.Add(WebList);
	}
	UE::WebRHI::GetExecutor().Enqueue([Lists = MoveTemp(Lists)]()
	{
		for (FWebRHIPlatformCommandList* List : Lists)
		{
			UE::WebRHI::ReplayStream(List->Stream, List->bImmediateContext);
			delete List;
		}
	});
}

FViewportRHIRef FWebRHI::RHICreateViewport(const FRHIViewportCreateDesc& CreateDesc)
{
	return new FWebRHIViewport(Device, CreateDesc);
}

void FWebRHI::RHIReconfigureViewport(FRHIViewport* Viewport, const FRHIViewportDesc& NewDesc)
{
	static_cast<FWebRHIViewport*>(Viewport)->Reconfigure(NewDesc);
}

FTextureRHIRef FWebRHI::RHIGetViewportBackBuffer(FRHIViewport* Viewport)
{
	return static_cast<FWebRHIViewport*>(Viewport)->GetBackBuffer();
}

void FWebRHI::RHIEndDrawingViewport(FRHICommandListImmediate& RHICmdList, FRHIViewport* Viewport, const FRHIPresentArgsWithStats& PresentArgs)
{
	if (!PresentArgs.bPresent)
	{
		return;
	}
	// Keeps the CPU at most two frames ahead of the presents the executor has submitted
	static uint64 NumPresents = 0;
	++NumPresents;
	if (NumPresents > MaxFramesInFlight)
	{
		UE::WebRHI::WaitForPresents(NumPresents - MaxFramesInFlight);
	}

	FWebRHIViewport* PresentedViewport = static_cast<FWebRHIViewport*>(Viewport);
	RHICmdList.EnqueueLambda(TEXT("WebRHIPresent"), [WebViewport = TRefCountPtr<FWebRHIViewport>(PresentedViewport), OnPresentBegin = PresentArgs.PresentBeginLatencyCallback, OnPresentEnd = PresentArgs.PresentEndLatencyCallback, bIsLockedToVsync = PresentArgs.bLockToVsync != 0](FRHICommandListImmediate& InRHICmdList)
	{
		if (OnPresentBegin)
		{
			OnPresentBegin();
		}

		FWebRHICommandContext::Get(InRHICmdList).RecordPresent(WebViewport->GetGpu(), bIsLockedToVsync);
		if (OnPresentEnd)
		{
			OnPresentEnd();
		}
	});
}

namespace UE::WebRHI
{
	void CreateStandaloneRHI()
	{
		check(!GDynamicRHI);
		FGenericDataDrivenShaderPlatformInfo::Initialize();
		GRHICommandList.LatchBypass();

		FWebRHI* RHI = static_cast<FWebRHI*>(FModuleManager::LoadModuleChecked<IDynamicRHIModule>(TEXT("WebRHI")).CreateRHI());
		GDynamicRHI = RHI;
		RHI->InitDevice();
		FRHICommandListImmediate::Get().InitializeImmediateContexts();
		GIsRHIInitialized = true;
	}

	void DestroyStandaloneRHI()
	{
		FRHICommandListImmediate::Get().ImmediateFlush(EImmediateFlushType::FlushRHIThreadFlushResources);
		GDynamicRHI->Shutdown();
		delete GDynamicRHI;
		GDynamicRHI = nullptr;
	}

	void SetViewportClearColor(FRHIViewport* Viewport, const FLinearColor& Color)
	{
		static_cast<FWebRHIViewport*>(Viewport)->SetClearColor(Color);
	}
}
