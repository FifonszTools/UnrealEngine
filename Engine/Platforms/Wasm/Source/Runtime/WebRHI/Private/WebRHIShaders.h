// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "WebRHIResources.h"
#include "WebShaderCode.h"

// Per binding, what the bound resources need where the module allows more than one answer: the texel format of a storage
// texture, the sample type of a sampled texture, the binding type of a sampler. Defaults come from the container.
using FWebBindingOverrides = TArray<uint8, TInlineAllocator<32>>;

struct FWebShaderVariant
{
	WGPUShaderModule Module = nullptr;
	WGPUBindGroupLayout Layout = nullptr;
};

// Executor-side shader: the container, its default module and layout, and the variants bound formats ask for
struct FWebGpuShader
{
	TArray<uint8> Bytes;
	FWebShaderCodeView Code;
	FString Name;
	WGPUShaderStage Visibility = WGPUShaderStage_None;
	// Order of each uniform binding among the stage's dynamic offsets, or -1
	TArray<int8> DynamicSlots;
	uint32 NumDynamic = 0;
	uint32 NumGatherHeaps = 0;
	bool bHasOverridableBindings = false;
	FWebBindingOverrides Defaults;

	TMap<uint64, WGPUShaderModule> Modules;
	TMap<uint64, WGPUBindGroupLayout> Layouts;
	// Compute pipelines made for this shader, by variant, shared by its pipeline states
	TMap<uint64, WGPUComputePipeline> ComputePipelines;
	// Variants being made ahead for any of this shader's pipeline states, so another state neither starts nor reports them again
	TSet<uint64> ComputeVariantsInFlight;

	~FWebGpuShader();

	static uint64 HashOverrides(TConstArrayView<uint8> Overrides, bool bStorageOnly, const FWebGpuShader& Shader);
	FWebShaderVariant GetVariant(TConstArrayView<uint8> Overrides);

private:
	WGPUShaderModule CreateModule(TConstArrayView<uint8> Overrides);
	WGPUBindGroupLayout CreateLayout(TConstArrayView<uint8> Overrides);
};

template <typename TBase>
class TWebRHIShader final : public TBase
{
public:
	virtual ~TWebRHIShader() override
	{
		UE::WebRHI::DeleteOnExecutor(Gpu);
	}

	FWebGpuShader* Gpu = nullptr;
};

using FWebRHIVertexShader = TWebRHIShader<FRHIVertexShader>;
using FWebRHIPixelShader = TWebRHIShader<FRHIPixelShader>;
using FWebRHIComputeShader = TWebRHIShader<FRHIComputeShader>;

struct FWebVertexBufferLayout
{
	// The engine's vertex stream this slot reads; only streams the vertex shader reads get a slot
	uint32 Stream = 0;
	uint32 ArrayStride = 0;
	WGPUVertexStepMode StepMode = WGPUVertexStepMode_Undefined;
	uint32 FirstAttribute = 0;
	uint32 NumAttributes = 0;
};

// The attachments of the render pass a pipeline draws in; pipelines must match it exactly
struct FWebPassSignature
{
	WGPUTextureFormat Colors[MaxSimultaneousRenderTargets] = {};
	uint32 NumColors = 0;
	WGPUTextureFormat Depth = WGPUTextureFormat_Undefined;
	uint32 NumSamples = 1;

	uint64 GetHash() const
	{
		uint64 Hash = (uint64(NumColors) << 56) ^ (uint64(Depth) << 40) ^ (uint64(NumSamples) << 32);
		for (uint32 Index = 0; Index < NumColors; ++Index)
		{
			Hash = (Hash ^ uint64(Colors[Index])) * 0x100000001b3ull;
		}
		return Hash;
	}
};

struct FWebGpuGraphicsPipeline
{
	// Kept alive while the pipeline is: one made ahead of time can outlive its pipeline state
	TRefCountPtr<FRHIShader> ShaderRefs[2];
	FWebGpuShader* VS = nullptr;
	FWebGpuShader* PS = nullptr;
	FString Name;

	WGPUPrimitiveState Primitive = WGPU_PRIMITIVE_STATE_INIT;
	bool bHasDepthStencil = false;
	WGPUDepthStencilState DepthStencil = WGPU_DEPTH_STENCIL_STATE_INIT;
	WGPUMultisampleState Multisample = WGPU_MULTISAMPLE_STATE_INIT;
	TArray<WGPUColorTargetState, TInlineAllocator<MaxSimultaneousRenderTargets>> Targets;
	TArray<WGPUBlendState, TInlineAllocator<MaxSimultaneousRenderTargets>> Blends;
	TArray<WGPUVertexAttribute, TInlineAllocator<16>> Attributes;
	TArray<FWebVertexBufferLayout, TInlineAllocator<MaxVertexElementCount>> Buffers;
	// The render pass the initializer describes, which the pipeline made ahead of time is made for
	FWebPassSignature InitializerPass;

	TMap<uint64, WGPURenderPipeline> Variants;
	TSet<uint64> PendingKeys;
	int32 NumPending = 0;
	int32 NumQueued = 0;
	bool bReleased = false;

	~FWebGpuGraphicsPipeline();

	uint64 GetKey(uint64 VSHash, uint64 PSHash, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass) const;
	// Replay: the variant for the bound formats and the pass; one not made ahead of time is made now and logged
	WGPURenderPipeline GetPipeline(const FWebShaderVariant& VSVariant, uint64 VSHash, const FWebShaderVariant* PSVariant, uint64 PSHash, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass,
		TConstArrayView<uint8> VSOverrides, TConstArrayView<uint8> PSOverrides);
	// The variant for the default and hinted formats and the initializer's pass, made asynchronously; Done runs when it exists
	void CreateAhead(TUniqueFunction<void()>&& Done);

private:
	template <typename TCreate>
	void Describe(const FWebShaderVariant& VSVariant, const FWebShaderVariant* PSVariant, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass, TCreate&& Create);
};

struct FWebGpuComputePipeline
{
	TRefCountPtr<FRHIShader> ShaderRef;
	FWebGpuShader* CS = nullptr;
	TMap<uint64, WGPUComputePipeline> Variants;
	int32 NumPending = 0;
	int32 NumQueued = 0;
	bool bReleased = false;
	// Queued again for listed variants that found no room: it neither remakes a failed variant nor counts again as made ahead
	bool bStartedAhead = false;
	int32 NumListedVariantsTried = 0;

	~FWebGpuComputePipeline();

	WGPUComputePipeline GetPipeline(const FWebShaderVariant& Variant, uint64 Hash, TConstArrayView<uint8> Overrides);
	void CreateAhead(TUniqueFunction<void()>&& Done);
	// Starts the variants [WebRHI] PrewarmComputeVariants lists for this shader within the budgets; queues itself again for the rest
	void CreateListedVariantsAhead();
	void StartVariantAhead(uint64 Hash, TConstArrayView<uint8> Overrides, TUniqueFunction<void()>&& Done);
	WGPUComputePipeline FindMadeForShader(uint64 Hash);
	void KeepForShader(uint64 Hash, WGPUComputePipeline Pipeline);
};

class FWebRHIGraphicsPipelineState final : public FRHIGraphicsPipelineState
{
public:
	explicit FWebRHIGraphicsPipelineState(const FGraphicsPipelineStateInitializer& InInitializer);
	virtual ~FWebRHIGraphicsPipelineState() override;

	virtual FRHIGraphicsShader* GetShader(EShaderFrequency Frequency) const override;

	FGraphicsPipelineStateInitializer Initializer;
	FWebGpuGraphicsPipeline* Gpu = nullptr;
};

class FWebRHIComputePipelineState final : public FRHIComputePipelineState
{
public:
	explicit FWebRHIComputePipelineState(FRHIComputeShader* InShader);
	virtual ~FWebRHIComputePipelineState() override;

	FWebGpuComputePipeline* Gpu = nullptr;
};

namespace UE::WebRHI
{
	FWebGpuShader* CreateGpuShader(TConstArrayView<uint8> Code, EShaderFrequency Frequency, FRHIShader* Shader);
	// Reads the [WebRHI] compute lists once; later lookups only read them
	void InitComputeLists();
	void LogFormatFallback(const FWebGpuShader& Shader, int32 BindingIndex, EWebTexelFormat Bound);
	WGPUBindGroupLayout GetEmptyBindGroupLayout();
	// Pipelines queued or being made asynchronously, and pipelines a draw or dispatch needed before they were made ahead of time
	int32 GetNumPendingPipelines();
	// Starts the next queued pipelines within the per-frame and in-flight budgets; bIsFrameStart opens a new frame's budget
	void MakeQueuedPipelinesAhead(bool bIsFrameStart = false);

	// Executor, at shutdown: forgets the pipelines queued to be made ahead without starting them
	void DropQueuedPipelines();
	uint64 ConsumeNumLatePipelines();
	struct FWebMadeAheadStats
	{
		uint64 Num = 0;
		uint64 Cycles = 0;
		uint64 NumModules = 0;
		uint64 ModuleCycles = 0;
	};
	// Pipelines requested ahead of time and shader modules made, and the device thread's time spent on each
	FWebMadeAheadStats ConsumeMadeAheadStats();
	// Releases a pipeline once no asynchronous creation refers to it
	void ReleaseGpuPipeline(FWebGpuGraphicsPipeline* Pipeline);
	void ReleaseGpuPipeline(FWebGpuComputePipeline* Pipeline);
}
