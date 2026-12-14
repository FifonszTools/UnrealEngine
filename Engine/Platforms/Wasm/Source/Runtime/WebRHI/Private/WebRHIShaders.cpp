// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHIShaders.h"
#include "WebRHIQueue.h"
#include "Wasm/WebRHIBrowserDevice.h"
#include "HAL/IConsoleManager.h"
#include "Algo/AllOf.h"
#include "Algo/Compare.h"
#include "Containers/StringView.h"
#include "Misc/Char.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Misc/StringBuilder.h"
#include "RHICoreShader.h"
#include "Serialization/MemoryReader.h"
#include "String/HexToBytes.h"
#include "ShaderCore.h"

namespace UE::WebRHI
{
	static WGPUTextureViewDimension ToViewDimension(EWebTextureViewDimension Dimension)
	{
		switch (Dimension)
		{
		case EWebTextureViewDimension::D1: return WGPUTextureViewDimension_1D;
		case EWebTextureViewDimension::D2Array: return WGPUTextureViewDimension_2DArray;
		case EWebTextureViewDimension::Cube: return WGPUTextureViewDimension_Cube;
		case EWebTextureViewDimension::CubeArray: return WGPUTextureViewDimension_CubeArray;
		case EWebTextureViewDimension::D3: return WGPUTextureViewDimension_3D;
		default: return WGPUTextureViewDimension_2D;
		}
	}

	static WGPUTextureSampleType ToSampleType(EWebTextureSampleType Type)
	{
		switch (Type)
		{
		case EWebTextureSampleType::UnfilterableFloat: return WGPUTextureSampleType_UnfilterableFloat;
		case EWebTextureSampleType::Depth: return WGPUTextureSampleType_Depth;
		case EWebTextureSampleType::Sint: return WGPUTextureSampleType_Sint;
		case EWebTextureSampleType::Uint: return WGPUTextureSampleType_Uint;
		default: return WGPUTextureSampleType_Float;
		}
	}

	static WGPUSamplerBindingType ToSamplerType(EWebSamplerBindingType Type)
	{
		switch (Type)
		{
		case EWebSamplerBindingType::NonFiltering: return WGPUSamplerBindingType_NonFiltering;
		case EWebSamplerBindingType::Comparison: return WGPUSamplerBindingType_Comparison;
		default: return WGPUSamplerBindingType_Filtering;
		}
	}

	static WGPUStorageTextureAccess ToStorageAccess(EWebStorageAccess Access)
	{
		switch (Access)
		{
		case EWebStorageAccess::ReadOnly: return WGPUStorageTextureAccess_ReadOnly;
		case EWebStorageAccess::ReadWrite: return WGPUStorageTextureAccess_ReadWrite;
		default: return WGPUStorageTextureAccess_WriteOnly;
		}
	}

	static std::atomic<int32> GNumPendingPipelines = 0;
	static std::atomic<uint64> GNumLatePipelines = 0;
	static std::atomic<uint64> GNumMadeAhead = 0;
	static std::atomic<uint64> GNumModules = 0;
	static std::atomic<uint64> GModuleCycles = 0;
	static std::atomic<uint64> GMadeAheadCycles = 0;
	static std::atomic<uint64> GNumMadeAtDrawTime = 0;
	static int32 GNumInFlight = 0;
	static uint64 GNumMadeSinceIdle = 0;

	static FString GetBindingName(const FWebGpuShader& Shader, const FWebShaderBinding& Binding);

	struct FFallbackEntry
	{
		int32 Count = 0;
		bool bHintMismatch = false;
	};
	static FCriticalSection GFallbackMutex;
	static TMap<FString, FFallbackEntry> GFallbacks;

	void LogFormatFallback(const FWebGpuShader& Shader, int32 BindingIndex, EWebTexelFormat Bound)
	{
		const FWebShaderBinding& Binding = Shader.Code.Bindings[BindingIndex];
		const bool bHintMismatch = Binding.StorageFormatSource == EWebStorageFormatSource::Hinted;
		const FString Key = FString::Printf(TEXT("%s @group(%u) @binding(%u): %s -> %s"), *Shader.Name, Binding.Group, Binding.Binding,
			*FString(UE::WebShaderCode::GetTexelFormatToken(Binding.StorageFormat)), *FString(UE::WebShaderCode::GetTexelFormatToken(Bound)));
		FScopeLock Lock(&GFallbackMutex);
		FFallbackEntry& Entry = GFallbacks.FindOrAdd(Key);
		Entry.bHintMismatch = bHintMismatch;
		if (Entry.Count++ == 0)
		{
			UE_LOGF(LogWebRHI, Log, "Storage format %ls: %ls", bHintMismatch ? TEXT("hint mismatch") : TEXT("fallback"), *Key);
		}
	}

	static FAutoConsoleCommand GDumpFormatFallbacks(
		TEXT("WebRHI.DumpFormatFallbacks"),
		TEXT("Lists the storage texture format variants made at bind time, most used first, so the shaders to hint next stand out"),
		FConsoleCommandDelegate::CreateLambda([]()
		{
			FScopeLock Lock(&GFallbackMutex);
			TArray<TPair<FString, FFallbackEntry>> Sorted = GFallbacks.Array();
			Sorted.Sort([](const TPair<FString, FFallbackEntry>& A, const TPair<FString, FFallbackEntry>& B) { return A.Value.Count > B.Value.Count; });
			UE_LOGF(LogWebRHI, Display, "%d storage format variants", Sorted.Num());
			for (const TPair<FString, FFallbackEntry>& Entry : Sorted)
			{
				UE_LOGF(LogWebRHI, Display, "%6d %ls%ls", Entry.Value.Count, Entry.Value.bHintMismatch ? TEXT("[hint mismatch] ") : TEXT(""), *Entry.Key);
			}
		}));

	WGPUBindGroupLayout GetEmptyBindGroupLayout()
	{
		static WGPUBindGroupLayout Layout = nullptr;
		if (!Layout)
		{
			WGPUBindGroupLayoutDescriptor Desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
			Layout = wgpuDeviceCreateBindGroupLayout(GetDevice().Device, &Desc);
		}
		return Layout;
	}

	// A typed buffer's format literal, "0x%08xu"
	static uint32 ParseTypedBufferFormat(FAnsiStringView Literal)
	{
		uint32 Code = 0;
		for (int32 Index = 2; Index < Literal.Len() && FChar::IsHexDigit(TCHAR(Literal[Index])); ++Index)
		{
			Code = (Code << 4) | uint32(FParse::HexDigit(TCHAR(Literal[Index])));
		}
		return Code;
	}

	FWebGpuShader* CreateGpuShader(TConstArrayView<uint8> Code, EShaderFrequency Frequency, FRHIShader* Shader)
	{
		FShaderCodeReader Reader(Code);
		FWebGpuShader* Gpu = new FWebGpuShader();
		Gpu->Bytes = TArray<uint8>(Code.GetData(), Reader.GetActualShaderCodeSize());
		if (!Gpu->Code.Parse(Gpu->Bytes))
		{
			UE_LOGF(LogWebRHI, Fatal, "Shader code is not a WebShaderCode container (version %u expected); recook the shaders", UE::WebShaderCode::Version);
		}

		{
			FMemoryReaderView Ar(Gpu->Code.ResourceTable);
			Shader->SerializeShaderResourceTable(Ar);
		}
		UE::RHICore::InitStaticUniformBufferSlots(Shader);
#if RHI_INCLUDE_SHADER_DEBUG_DATA
		UE::RHICore::SetupShaderCodeValidationData(Shader, Reader);
		if (const ANSICHAR* Name = Reader.FindOptionalData(FShaderCodeName::Key))
		{
			Shader->Debug.ShaderName = ANSI_TO_TCHAR(Name);
		}
		Gpu->Name = Shader->Debug.ShaderName;
#endif
		if (Gpu->Name.IsEmpty())
		{
			Gpu->Name = FString(Gpu->Code.EntryPoint);
		}

		Gpu->Visibility = Frequency == SF_Pixel ? WGPUShaderStage_Fragment : (Frequency == SF_Compute ? WGPUShaderStage_Compute : WGPUShaderStage_Vertex);
		const uint32 MaxDynamic = GetDevice().Limits.maxDynamicUniformBuffersPerPipelineLayout / (Frequency == SF_Compute ? 1 : 2);
		Gpu->DynamicSlots.Init(-1, Gpu->Code.Bindings.Num());
		Gpu->Defaults.SetNumZeroed(Gpu->Code.Bindings.Num());
		for (int32 Index = 0; Index < Gpu->Code.Bindings.Num(); ++Index)
		{
			const FWebShaderBinding& Binding = Gpu->Code.Bindings[Index];
			Gpu->NumGatherHeaps += EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::GatherHeap) ? 1 : 0;
			switch (Binding.Kind)
			{
			case EWebBindingKind::UniformBuffer:
				if (Gpu->NumDynamic < MaxDynamic)
				{
					Gpu->DynamicSlots[Index] = int8(Gpu->NumDynamic++);
				}
				break;
			case EWebBindingKind::StorageTexture:
				Gpu->Defaults[Index] = uint8(Binding.StorageFormat);
				Gpu->bHasOverridableBindings = true;
				break;
			case EWebBindingKind::SampledTexture:
				Gpu->Defaults[Index] = uint8(Binding.SampleType);
				Gpu->bHasOverridableBindings |= Binding.SampleClass == EWebSampleClass::BindTime || Binding.SampleType == EWebTextureSampleType::Depth;
				break;
			case EWebBindingKind::Sampler:
				Gpu->Defaults[Index] = uint8(Binding.SamplerType);
				Gpu->bHasOverridableBindings |= Binding.SampleClass == EWebSampleClass::BindTime;
				break;
			default:
				break;
			}
			if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::TypedBuffer) && Binding.StorageFormatOffset != UE::WebShaderCode::NoOffset)
			{
				Gpu->Defaults[Index] = UE::WebShaderCode::PackTypedBufferFormat(ParseTypedBufferFormat(Gpu->Code.Code.Mid(Binding.StorageFormatOffset, Binding.StorageFormatLength)));
				Gpu->bHasOverridableBindings = true;
			}
		}

		// WebGPU takes dynamic offsets in ascending binding order
		TArray<int32, TInlineAllocator<16>> Dynamic;
		for (int32 Index = 0; Index < Gpu->DynamicSlots.Num(); ++Index)
		{
			if (Gpu->DynamicSlots[Index] >= 0)
			{
				Dynamic.Add(Index);
			}
		}

		Dynamic.Sort([Gpu](int32 A, int32 B) { return Gpu->Code.Bindings[A].Binding < Gpu->Code.Bindings[B].Binding; });
		for (int32 Rank = 0; Rank < Dynamic.Num(); ++Rank)
		{
			Gpu->DynamicSlots[Dynamic[Rank]] = int8(Rank);
		}

		if (Frequency == SF_Compute)
		{
			const uint32* Size = Gpu->Code.Header->WorkgroupSize;
			const uint32 Invocations = Size[0] * Size[1] * Size[2];
			if (Invocations > GetDevice().Limits.maxComputeInvocationsPerWorkgroup)
			{
				UE_LOGF(LogWebRHI, Error, "Compute shader %ls has %u invocations per workgroup; this device allows %u. It needs a permutation within the limit (DDSPI MaxComputeWorkgroupInvocations).",
					*Gpu->Name, Invocations, GetDevice().Limits.maxComputeInvocationsPerWorkgroup);
			}
		}

		UE_CLOGF(Gpu->NumGatherHeaps > 0, LogWebRHI, Verbose, "%ls reads gathered buffers through %u heaps", *Gpu->Name, Gpu->NumGatherHeaps);

		return Gpu;
	}
}

using namespace UE::WebRHI;

FWebGpuShader::~FWebGpuShader()
{
	for (const TPair<uint64, WGPUShaderModule>& Module : Modules)
	{
		wgpuShaderModuleRelease(Module.Value);
	}
	for (const TPair<uint64, WGPUBindGroupLayout>& Layout : Layouts)
	{
		wgpuBindGroupLayoutRelease(Layout.Value);
	}
	for (const TPair<uint64, WGPUComputePipeline>& Pipeline : ComputePipelines)
	{
		wgpuComputePipelineRelease(Pipeline.Value);
	}
}

uint64 FWebGpuShader::HashOverrides(TConstArrayView<uint8> Overrides, bool bStorageOnly, const FWebGpuShader& Shader)
{
	uint64 Hash = 0xcbf29ce484222325ull;
	for (int32 Index = 0; Index < Overrides.Num(); ++Index)
	{
		const FWebShaderBinding& Binding = Shader.Code.Bindings[Index];
		if (bStorageOnly && Binding.Kind != EWebBindingKind::StorageTexture && !EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::TypedBuffer))
		{
			continue;
		}
		Hash = (Hash ^ Overrides[Index]) * 0x100000001b3ull;
	}
	return Hash;
}

FWebShaderVariant FWebGpuShader::GetVariant(TConstArrayView<uint8> Overrides)
{
	FWebShaderVariant Variant;
	const uint64 ModuleHash = HashOverrides(Overrides, true, *this);
	if (WGPUShaderModule* Module = Modules.Find(ModuleHash))
	{
		Variant.Module = *Module;
	}
	else
	{
		Variant.Module = Modules.Add(ModuleHash, CreateModule(Overrides));
	}
	const uint64 LayoutHash = HashOverrides(Overrides, false, *this);
	if (WGPUBindGroupLayout* Layout = Layouts.Find(LayoutHash))
	{
		Variant.Layout = *Layout;
	}
	else
	{
		Variant.Layout = Layouts.Add(LayoutHash, CreateLayout(Overrides));
	}
	return Variant;
}

WGPUShaderModule FWebGpuShader::CreateModule(TConstArrayView<uint8> Overrides)
{
	struct FReplacement
	{
		uint32 Offset;
		uint32 Length;
		FAnsiStringView Token;
	};
	TArray<FReplacement, TInlineAllocator<8>> Replacements;
	TArray<TAnsiStringBuilder<16>, TInlineAllocator<8>> Literals;
	Literals.Reserve(Code.Bindings.Num());
	for (int32 Index = 0; Index < Code.Bindings.Num(); ++Index)
	{
		const FWebShaderBinding& Binding = Code.Bindings[Index];
		if (Binding.StorageFormatOffset == UE::WebShaderCode::NoOffset || Overrides[Index] == Defaults[Index])
		{
			continue;
		}
		if (Binding.Kind == EWebBindingKind::StorageTexture)
		{
			Replacements.Add({ Binding.StorageFormatOffset, Binding.StorageFormatLength, UE::WebShaderCode::GetTexelFormatToken(EWebTexelFormat(Overrides[Index])) });
		}
		else if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::TypedBuffer))
		{
			TAnsiStringBuilder<16>& Literal = Literals.AddDefaulted_GetRef();
			Literal.Appendf("0x%08xu", UE::WebShaderCode::UnpackTypedBufferFormat(Overrides[Index]));
			Replacements.Add({ Binding.StorageFormatOffset, Binding.StorageFormatLength, Literal.ToView() });
		}
	}

	TArray<ANSICHAR> Source;
	if (Replacements.Num() > 0)
	{
		Replacements.Sort([](const FReplacement& A, const FReplacement& B) { return A.Offset < B.Offset; });
		Source.Reserve(Code.Code.Len() + 64);
		uint32 Cursor = 0;
		for (const FReplacement& Replacement : Replacements)
		{
			Source.Append(Code.Code.GetData() + Cursor, Replacement.Offset - Cursor);
			Source.Append(Replacement.Token.GetData(), Replacement.Token.Len());
			Cursor = Replacement.Offset + Replacement.Length;
		}
		Source.Append(Code.Code.GetData() + Cursor, Code.Code.Len() - Cursor);
	}

	WGPUShaderSourceWGSL Wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
	Wgsl.code = Replacements.Num() > 0 ? WGPUStringView{ Source.GetData(), size_t(Source.Num()) } : WGPUStringView{ Code.Code.GetData(), size_t(Code.Code.Len()) };
	const FLabel Label(*Name);
	WGPUShaderModuleDescriptor Desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
	Desc.nextInChain = &Wgsl.chain;
	Desc.label = Label.View();
	const uint64 Start = FPlatformTime::Cycles64();
	WGPUShaderModule Module = wgpuDeviceCreateShaderModule(GetDevice().Device, &Desc);
	GModuleCycles += FPlatformTime::Cycles64() - Start;
	++GNumModules;
	return Module;
}

WGPUBindGroupLayout FWebGpuShader::CreateLayout(TConstArrayView<uint8> Overrides)
{
	TArray<WGPUBindGroupLayoutEntry, TInlineAllocator<32>> Entries;
	for (int32 Index = 0; Index < Code.Bindings.Num(); ++Index)
	{
		const FWebShaderBinding& Binding = Code.Bindings[Index];
		if (EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Gathered))
		{
			continue;
		}
		WGPUBindGroupLayoutEntry& Entry = Entries.Add_GetRef(WGPU_BIND_GROUP_LAYOUT_ENTRY_INIT);
		Entry.binding = Binding.Binding;
		Entry.visibility = Visibility;
		switch (Binding.Kind)
		{
		case EWebBindingKind::UniformBuffer:
			Entry.buffer.type = WGPUBufferBindingType_Uniform;
			Entry.buffer.hasDynamicOffset = DynamicSlots[Index] >= 0;
			Entry.buffer.minBindingSize = Binding.MinBindingSize;
			break;
		case EWebBindingKind::StorageBuffer:
			Entry.buffer.type = Binding.BufferKind == EWebBufferKind::ReadOnlyStorage ? WGPUBufferBindingType_ReadOnlyStorage : WGPUBufferBindingType_Storage;
			break;
		case EWebBindingKind::Sampler:
			Entry.sampler.type = ToSamplerType(EWebSamplerBindingType(Overrides[Index]));
			break;
		case EWebBindingKind::SampledTexture:
			Entry.texture.sampleType = ToSampleType(EWebTextureSampleType(Overrides[Index]));
			Entry.texture.viewDimension = ToViewDimension(Binding.ViewDimension);
			Entry.texture.multisampled = EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::Multisampled);
			break;
		case EWebBindingKind::StorageTexture:
			Entry.storageTexture.access = ToStorageAccess(Binding.Access);
			Entry.storageTexture.format = GetTextureFormat(EWebTexelFormat(Overrides[Index]));
			Entry.storageTexture.viewDimension = ToViewDimension(Binding.ViewDimension);
			break;
		}
	}
	const int32 NumStorageBuffers = Entries.FilterByPredicate([](const WGPUBindGroupLayoutEntry& Entry) { return Entry.buffer.type == WGPUBufferBindingType_Storage || Entry.buffer.type == WGPUBufferBindingType_ReadOnlyStorage; }).Num();
	checkf(NumStorageBuffers <= int32(UE::WebShaderCode::MaxStorageBuffersPerStage), TEXT("%s binds %d storage buffers; the shader format keeps a stage within %u"), *Name, NumStorageBuffers, UE::WebShaderCode::MaxStorageBuffersPerStage);

	WGPUBindGroupLayoutDescriptor Desc = WGPU_BIND_GROUP_LAYOUT_DESCRIPTOR_INIT;
	Desc.entryCount = Entries.Num();
	Desc.entries = Entries.GetData();
	return wgpuDeviceCreateBindGroupLayout(GetDevice().Device, &Desc);
}

static WGPUCompareFunction ToCompare(ECompareFunction Function)
{
	switch (Function)
	{
	case CF_Less: return WGPUCompareFunction_Less;
	case CF_LessEqual: return WGPUCompareFunction_LessEqual;
	case CF_Greater: return WGPUCompareFunction_Greater;
	case CF_GreaterEqual: return WGPUCompareFunction_GreaterEqual;
	case CF_Equal: return WGPUCompareFunction_Equal;
	case CF_NotEqual: return WGPUCompareFunction_NotEqual;
	case CF_Never: return WGPUCompareFunction_Never;
	default: return WGPUCompareFunction_Always;
	}
}

static WGPUStencilOperation ToStencilOp(EStencilOp Op)
{
	switch (Op)
	{
	case SO_Zero: return WGPUStencilOperation_Zero;
	case SO_Replace: return WGPUStencilOperation_Replace;
	case SO_SaturatedIncrement: return WGPUStencilOperation_IncrementClamp;
	case SO_SaturatedDecrement: return WGPUStencilOperation_DecrementClamp;
	case SO_Invert: return WGPUStencilOperation_Invert;
	case SO_Increment: return WGPUStencilOperation_IncrementWrap;
	case SO_Decrement: return WGPUStencilOperation_DecrementWrap;
	default: return WGPUStencilOperation_Keep;
	}
}

static WGPUBlendFactor ToBlendFactor(EBlendFactor Factor)
{
	switch (Factor)
	{
	case BF_Zero: return WGPUBlendFactor_Zero;
	case BF_One: return WGPUBlendFactor_One;
	case BF_SourceColor: return WGPUBlendFactor_Src;
	case BF_InverseSourceColor: return WGPUBlendFactor_OneMinusSrc;
	case BF_SourceAlpha: return WGPUBlendFactor_SrcAlpha;
	case BF_InverseSourceAlpha: return WGPUBlendFactor_OneMinusSrcAlpha;
	case BF_DestAlpha: return WGPUBlendFactor_DstAlpha;
	case BF_InverseDestAlpha: return WGPUBlendFactor_OneMinusDstAlpha;
	case BF_DestColor: return WGPUBlendFactor_Dst;
	case BF_InverseDestColor: return WGPUBlendFactor_OneMinusDst;
	case BF_ConstantBlendFactor: return WGPUBlendFactor_Constant;
	case BF_InverseConstantBlendFactor: return WGPUBlendFactor_OneMinusConstant;
	case BF_Source1Color: return WGPUBlendFactor_Src1;
	case BF_InverseSource1Color: return WGPUBlendFactor_OneMinusSrc1;
	case BF_Source1Alpha: return WGPUBlendFactor_Src1Alpha;
	case BF_InverseSource1Alpha: return WGPUBlendFactor_OneMinusSrc1Alpha;
	default: return WGPUBlendFactor_One;
	}
}

static WGPUBlendOperation ToBlendOp(EBlendOperation Op)
{
	switch (Op)
	{
	case BO_Subtract: return WGPUBlendOperation_Subtract;
	case BO_Min: return WGPUBlendOperation_Min;
	case BO_Max: return WGPUBlendOperation_Max;
	case BO_ReverseSubtract: return WGPUBlendOperation_ReverseSubtract;
	default: return WGPUBlendOperation_Add;
	}
}

static WGPUBlendComponent ToBlendComponent(EBlendOperation Op, EBlendFactor Src, EBlendFactor Dst)
{
	WGPUBlendComponent Component = WGPU_BLEND_COMPONENT_INIT;
	Component.operation = ToBlendOp(Op);
	const bool bMinMax = Op == BO_Min || Op == BO_Max;
	Component.srcFactor = bMinMax ? WGPUBlendFactor_One : ToBlendFactor(Src);
	Component.dstFactor = bMinMax ? WGPUBlendFactor_One : ToBlendFactor(Dst);
	return Component;
}

namespace UE::WebRHI
{

	int32 GetNumPendingPipelines()
	{
		return GNumPendingPipelines;
	}

	uint64 ConsumeNumLatePipelines()
	{
		return GNumLatePipelines.exchange(0);
	}

	uint64 GetNumPipelinesMadeAtDrawTime()
	{
		return GNumMadeAtDrawTime;
	}

	FWebMadeAheadStats ConsumeMadeAheadStats()
	{
		return { GNumMadeAhead.exchange(0), GMadeAheadCycles.exchange(0), GNumModules.exchange(0), GModuleCycles.exchange(0) };
	}

	static WGPUPipelineLayout CreatePipelineLayout(WGPUBindGroupLayout Layout0, WGPUBindGroupLayout Layout1)
	{
		const WGPUBindGroupLayout Layouts[2] = { Layout0, Layout1 };
		WGPUPipelineLayoutDescriptor Desc = WGPU_PIPELINE_LAYOUT_DESCRIPTOR_INIT;
		Desc.bindGroupLayoutCount = Layout1 ? 2 : 1;
		Desc.bindGroupLayouts = Layouts;
		return wgpuDeviceCreatePipelineLayout(GetDevice().Device, &Desc);
	}

	static void LogLatePipeline(const FString& Name, uint64 Key, const TCHAR* Reason)
	{
		++GNumLatePipelines;
		++GNumMadeAtDrawTime;
		static TSet<uint64> Logged;
		bool bAlreadyLogged = false;
		Logged.Add(Key ^ GetTypeHash(Name), &bAlreadyLogged);
		UE_CLOGF(!bAlreadyLogged, LogWebRHI, Log, "Pipeline %ls was not made ahead of time (%ls); made at draw time", *Name, Reason);
	}

	static FString GetBindingName(const FWebGpuShader& Shader, const FWebShaderBinding& Binding)
	{
		const FString Code(Shader.Code.Code);
		const FString BindingTag = FString::Printf(TEXT("@binding(%uu)"), Binding.Binding);
		const FString GroupTag = FString::Printf(TEXT("@group(%uu)"), Binding.Group);
		for (int32 At = Code.Find(BindingTag); At != INDEX_NONE; At = Code.Find(BindingTag, ESearchCase::CaseSensitive, ESearchDir::FromStart, At + 1))
		{
			int32 LineStart = At;
			while (LineStart > 0 && Code[LineStart - 1] != TEXT('\n'))
			{
				--LineStart;
			}
			int32 LineEnd = Code.Find(TEXT("\n"), ESearchCase::CaseSensitive, ESearchDir::FromStart, At);
			const FString Line = Code.Mid(LineStart, (LineEnd == INDEX_NONE ? Code.Len() : LineEnd) - LineStart);
			if (!Line.Contains(GroupTag))
			{
				continue;
			}
			int32 Cursor = Line.Find(TEXT("var"));
			if (Cursor == INDEX_NONE)
			{
				break;
			}
			Cursor += 3;
			if (Cursor < Line.Len() && Line[Cursor] == '<')
			{
				Cursor = Line.Find(TEXT(">"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Cursor) + 1;
			}
			FString Name = Line.Mid(Cursor).TrimStart();
			int32 End = 0;
			while (End < Name.Len() && (FChar::IsAlnum(Name[End]) || Name[End] == '_'))
			{
				++End;
			}
			return Name.Left(End);
		}
		return GroupTag + TEXT(" ") + BindingTag;
	}

	static FString DescribeOverrides(const FWebGpuShader& Shader, TConstArrayView<uint8> Overrides)
	{
		FString Text;
		for (int32 Index = 0; Index < Overrides.Num(); ++Index)
		{
			if (Overrides[Index] != Shader.Defaults[Index])
			{
				const FWebShaderBinding& Binding = Shader.Code.Bindings[Index];
				const bool bStorage = Binding.Kind == EWebBindingKind::StorageTexture;
				const bool bTyped = EnumHasAnyFlags(Binding.Flags, EWebBindingFlags::TypedBuffer);
				auto Describe = [bStorage, bTyped](uint8 Value)
				{
					return bStorage ? FString(UE::WebShaderCode::GetTexelFormatToken(EWebTexelFormat(Value)))
						: (bTyped ? FString::Printf(TEXT("typed format 0x%x"), UE::WebShaderCode::UnpackTypedBufferFormat(Value)) : FString::FromInt(Value));
				};
				Text += FString::Printf(TEXT("%s%s %s: %s -> %s"), Text.IsEmpty() ? TEXT("") : TEXT(", "), *Shader.Name, *GetBindingName(Shader, Binding),
					*Describe(Shader.Defaults[Index]), *Describe(Overrides[Index]));
			}
		}
		return Text;
	}

	static FString DescribePass(const FWebPassSignature& Pass)
	{
		FString Text;
		for (uint32 Index = 0; Index < Pass.NumColors; ++Index)
		{
			Text += FString::Printf(TEXT("%d "), int32(Pass.Colors[Index]));
		}
		return Text + FString::Printf(TEXT("depth %d, %u samples"), int32(Pass.Depth), Pass.NumSamples);
	}

	template <typename TPipeline>
	static void ReleaseWhenIdle(TPipeline* Pipeline)
	{
		if (Pipeline)
		{
			GetExecutor().Enqueue([Pipeline]()
			{
				if (Pipeline->NumPending > 0)
				{
					Pipeline->bReleased = true;
				}
				else
				{
					delete Pipeline;
				}
			});
		}
	}

	void ReleaseGpuPipeline(FWebGpuGraphicsPipeline* Pipeline)
	{
		ReleaseWhenIdle(Pipeline);
	}

	void ReleaseGpuPipeline(FWebGpuComputePipeline* Pipeline)
	{
		ReleaseWhenIdle(Pipeline);
	}

	static void ReleaseHandle(WGPURenderPipeline Handle) { wgpuRenderPipelineRelease(Handle); }
	static void ReleaseHandle(WGPUComputePipeline Handle) { wgpuComputePipelineRelease(Handle); }

	static bool HasRoomToMakeAhead();
	static void CountStartedAhead();
	static void RequeueForListedVariants(FWebGpuComputePipeline* Pipeline);

	static void EndPendingPipeline()
	{
		if (--GNumPendingPipelines == 0)
		{
			UE_CLOGF(GNumMadeSinceIdle >= 64, LogWebRHI, Log, "All %llu pipelines requested ahead are made, %.2f s after start", GNumMadeSinceIdle, FPlatformTime::Seconds() - GStartTime);
			GNumMadeSinceIdle = 0;
		}
	}

	static void OnPipelineDone()
	{
		++GNumMadeSinceIdle;
		EndPendingPipeline();
	}

	template <typename TPipeline, typename THandle>
	struct TPendingPipeline
	{
		TPipeline* Pipeline = nullptr;
		uint64 Key = 0;
		TUniqueFunction<void()> Done;
		FString Name;
		uint64 StartCycles = FPlatformTime::Cycles64();

		static void Complete(WGPUCreatePipelineAsyncStatus Status, THandle Handle, WGPUStringView Message, void* UserData)
		{
			GetExecutor().EndPendingCallback();
			--GNumInFlight;
			OnPipelineDone();
			TPendingPipeline* Pending = static_cast<TPendingPipeline*>(UserData);
			TPipeline* Owner = Pending->Pipeline;
			const double Seconds = FPlatformTime::ToSeconds64(FPlatformTime::Cycles64() - Pending->StartCycles);
			UE_CLOGF(Seconds > 2.0, LogWebRHI, Log, "Pipeline %ls took %.1f s to make", *Pending->Name, Seconds);
			--Owner->NumPending;
			constexpr bool bIsCompute = std::is_same_v<TPipeline, FWebGpuComputePipeline>;
			if constexpr (bIsCompute)
			{
				Owner->CS->ComputeVariantsInFlight.Remove(Pending->Key);
			}
			else
			{
				Owner->PendingKeys.Remove(Pending->Key);
			}
			if (Status == WGPUCreatePipelineAsyncStatus_Success && Handle)
			{
				if constexpr (bIsCompute)
				{
					Owner->KeepForShader(Pending->Key, Handle);
					// Another state may have made and cached this variant meanwhile; share that one
					const WGPUComputePipeline* Shared = Owner->CS->ComputePipelines.Find(Pending->Key);
					if (Shared && *Shared != Handle)
					{
						wgpuComputePipelineAddRef(*Shared);
						ReleaseHandle(Handle);
						Handle = *Shared;
					}
				}
				if (Owner->bReleased || Owner->Variants.Contains(Pending->Key))
				{
					ReleaseHandle(Handle);
				}
				else
				{
					Owner->Variants.Add(Pending->Key, Handle);
				}
			}
			else
			{
				if (Status != WGPUCreatePipelineAsyncStatus_CallbackCancelled)
				{
					const FUtf8StringView Text = Message.data ? FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Message.data), Message.length == WGPU_STRLEN ? FCStringAnsi::Strlen(Message.data) : int32(Message.length)) : FUtf8StringView();
					UE_LOGF(LogWebRHI, Error, "Pipeline creation failed (status %d): %ls", int32(Status), *FString(Text));
				}
				if (Handle)
				{
					ReleaseHandle(Handle);
				}
			}
			if (Pending->Done)
			{
				Pending->Done();
			}
			if (Owner->bReleased && Owner->NumPending == 0)
			{
				delete Owner;
			}
			delete Pending;
			MakeQueuedPipelinesAhead();
		}
	};
	using FPendingRenderPipeline = TPendingPipeline<FWebGpuGraphicsPipeline, WGPURenderPipeline>;
	using FPendingComputePipeline = TPendingPipeline<FWebGpuComputePipeline, WGPUComputePipeline>;
}

FWebGpuGraphicsPipeline::~FWebGpuGraphicsPipeline()
{
	for (const TPair<uint64, WGPURenderPipeline>& Variant : Variants)
	{
		wgpuRenderPipelineRelease(Variant.Value);
	}
}

static WGPUShaderModule GetEmptyFragmentModule()
{
	static WGPUShaderModule Module = nullptr;
	if (!Module)
	{
		WGPUShaderSourceWGSL Wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
		Wgsl.code = { "@fragment fn main() {}", WGPU_STRLEN };
		WGPUShaderModuleDescriptor Desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
		Desc.nextInChain = &Wgsl.chain;
		Module = wgpuDeviceCreateShaderModule(GetDevice().Device, &Desc);
	}
	return Module;
}

uint64 FWebGpuGraphicsPipeline::GetKey(uint64 VSHash, uint64 PSHash, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass) const
{
	const bool bStrip = Primitive.topology == WGPUPrimitiveTopology_TriangleStrip || Primitive.topology == WGPUPrimitiveTopology_LineStrip;
	const uint64 IndexFormat = bStrip ? uint64(StripIndexFormat) : 0;
	return (VSHash * 0x9E3779B97F4A7C15ull) ^ (PSHash + 0x632BE59BD9B4E019ull) ^ (IndexFormat << 61) ^ (Pass.GetHash() * 0xC2B2AE3D27D4EB4Full);
}

template <typename TCreate>
void FWebGpuGraphicsPipeline::Describe(const FWebShaderVariant& VSVariant, const FWebShaderVariant* PSVariant, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass, TCreate&& Create)
{
	TArray<WGPUVertexBufferLayout, TInlineAllocator<MaxVertexElementCount>> VertexBuffers;
	for (const FWebVertexBufferLayout& Buffer : Buffers)
	{
		WGPUVertexBufferLayout& Layout = VertexBuffers.Add_GetRef(WGPU_VERTEX_BUFFER_LAYOUT_INIT);
		Layout.arrayStride = Buffer.ArrayStride;
		Layout.stepMode = Buffer.StepMode;
		Layout.attributeCount = Buffer.NumAttributes;
		Layout.attributes = Buffer.NumAttributes > 0 ? &Attributes[Buffer.FirstAttribute] : nullptr;
	}

	const FLabel Label(*Name);
	WGPURenderPipelineDescriptor Desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
	Desc.label = Label.View();
	Desc.layout = CreatePipelineLayout(VSVariant.Layout, PSVariant ? PSVariant->Layout : GetEmptyBindGroupLayout());
	Desc.vertex.module = VSVariant.Module;
	Desc.vertex.entryPoint = { VS->Code.EntryPoint.GetData(), size_t(VS->Code.EntryPoint.Len()) };
	Desc.vertex.bufferCount = VertexBuffers.Num();
	Desc.vertex.buffers = VertexBuffers.GetData();
	Desc.primitive = Primitive;
	if (Primitive.topology == WGPUPrimitiveTopology_TriangleStrip || Primitive.topology == WGPUPrimitiveTopology_LineStrip)
	{
		Desc.primitive.stripIndexFormat = StripIndexFormat;
	}
	Desc.multisample = Multisample;
	Desc.multisample.count = Pass.NumSamples;
	Desc.multisample.alphaToCoverageEnabled = Multisample.alphaToCoverageEnabled && Pass.NumSamples > 1;

	WGPUDepthStencilState PassDepthStencil = DepthStencil;
	if (Pass.Depth != WGPUTextureFormat_Undefined)
	{
		if (!bHasDepthStencil)
		{
			PassDepthStencil = WGPU_DEPTH_STENCIL_STATE_INIT;
			PassDepthStencil.depthWriteEnabled = WGPUOptionalBool_False;
			PassDepthStencil.depthCompare = WGPUCompareFunction_Always;
			PassDepthStencil.stencilReadMask = 0;
			PassDepthStencil.stencilWriteMask = 0;
		}
		PassDepthStencil.format = Pass.Depth;
		Desc.depthStencil = &PassDepthStencil;
	}

	TArray<WGPUColorTargetState, TInlineAllocator<MaxSimultaneousRenderTargets>> FragmentTargets = Targets;
	FragmentTargets.SetNum(Pass.NumColors);
	for (uint32 Index = 0; Index < Pass.NumColors; ++Index)
	{
		if (Index >= uint32(Targets.Num()) || Targets[Index].format == WGPUTextureFormat_Undefined)
		{
			FragmentTargets[Index] = WGPU_COLOR_TARGET_STATE_INIT;
			FragmentTargets[Index].writeMask = WGPUColorWriteMask_None;
		}
		FragmentTargets[Index].format = Pass.Colors[Index];
	}

	WGPUFragmentState Fragment = WGPU_FRAGMENT_STATE_INIT;
	if (!PS && FragmentTargets.Num() > 0)
	{
		for (WGPUColorTargetState& Target : FragmentTargets)
		{
			Target.writeMask = WGPUColorWriteMask_None;
			Target.blend = nullptr;
		}
		Fragment.module = GetEmptyFragmentModule();
		Fragment.entryPoint = { "main", WGPU_STRLEN };
		Fragment.targetCount = FragmentTargets.Num();
		Fragment.targets = FragmentTargets.GetData();
		Desc.fragment = &Fragment;
	}
	if (PS && PSVariant)
	{
		for (int32 Index = 0; Index < FragmentTargets.Num(); ++Index)
		{
			const bool bWritten = PS->Code.StageOutputs.ContainsByPredicate([Index](const FWebStageVariable& Output) { return Output.Location == Index; });
			if (!bWritten)
			{
				FragmentTargets[Index].writeMask = WGPUColorWriteMask_None;
				FragmentTargets[Index].blend = nullptr;
			}
			else if (!FragmentTargets[Index].blend || Index >= Blends.Num())
			{
				FragmentTargets[Index].blend = nullptr;
			}
			else if (IsBlendable(FragmentTargets[Index].format, GetDevice()))
			{
				FragmentTargets[Index].blend = &Blends[Index];
			}
			else
			{
				const WGPUTextureFormat Format = FragmentTargets[Index].format;
				UE_CALL_ONCE([Format] { UE_LOGF(LogWebRHI, Warning, "Blending into texture format %d is unavailable on this adapter; the target is written without blending (logged once)", int32(Format)); });
				FragmentTargets[Index].blend = nullptr;
			}
		}
		Fragment.module = PSVariant->Module;
		Fragment.entryPoint = { PS->Code.EntryPoint.GetData(), size_t(PS->Code.EntryPoint.Len()) };
		Fragment.targetCount = FragmentTargets.Num();
		Fragment.targets = FragmentTargets.GetData();
		Desc.fragment = &Fragment;
	}

	Create(Desc);
	wgpuPipelineLayoutRelease(Desc.layout);
}

WGPURenderPipeline FWebGpuGraphicsPipeline::GetPipeline(const FWebShaderVariant& VSVariant, uint64 VSHash, const FWebShaderVariant* PSVariant, uint64 PSHash, WGPUIndexFormat StripIndexFormat, const FWebPassSignature& Pass,
	TConstArrayView<uint8> VSOverrides, TConstArrayView<uint8> PSOverrides)
{
	const uint64 Key = GetKey(VSHash, PSHash, StripIndexFormat, Pass);
#if WITH_WEBGPU_DAWN_NATIVE
	if (PendingKeys.Contains(Key))
	{
		GetExecutor().PollUntil([this, Key]() { return !PendingKeys.Contains(Key); });
	}
#endif
	if (WGPURenderPipeline* Found = Variants.Find(Key))
	{
		return *Found;
	}

	const bool bDefaultFormats = VSHash == FWebGpuShader::HashOverrides(VS->Defaults, false, *VS) && (!PS || PSHash == FWebGpuShader::HashOverrides(PS->Defaults, false, *PS));
	const bool bIsRequestedAhead = bDefaultFormats && Key == GetKey(VSHash, PSHash, WGPUIndexFormat_Uint16, InitializerPass);
	const FString Reason = PendingKeys.Contains(Key) ? FString(TEXT("still being made"))
		: NumQueued > 0 && bDefaultFormats && Pass.GetHash() == InitializerPass.GetHash() ? FString(TEXT("queued to be made ahead"))
		: bIsRequestedAhead ? FString(TEXT("its creation ahead of time failed"))
		: bDefaultFormats ? FString::Printf(TEXT("pass formats %s, the initializer's %s"), *DescribePass(Pass), *DescribePass(InitializerPass))
		: TEXT("bound formats differ from the shader's defaults: ") + DescribeOverrides(*VS, VSOverrides) + (PS ? DescribeOverrides(*PS, PSOverrides) : FString());
	LogLatePipeline(Name, Key, *Reason);
	WGPURenderPipeline Pipeline = nullptr;
	Describe(VSVariant, PSVariant, StripIndexFormat, Pass, [&Pipeline](const WGPURenderPipelineDescriptor& Desc)
	{
		Pipeline = wgpuDeviceCreateRenderPipeline(GetDevice().Device, &Desc);
	});
	Variants.Add(Key, Pipeline);
	return Pipeline;
}

void FWebGpuGraphicsPipeline::CreateAhead(TUniqueFunction<void()>&& Done)
{
	const FWebShaderVariant VSVariant = VS->GetVariant(VS->Defaults);
	const uint64 VSHash = FWebGpuShader::HashOverrides(VS->Defaults, false, *VS);
	FWebShaderVariant PSVariant;
	uint64 PSHash = 0;
	if (PS)
	{
		PSVariant = PS->GetVariant(PS->Defaults);
		PSHash = FWebGpuShader::HashOverrides(PS->Defaults, false, *PS);
	}
	const uint64 Key = GetKey(VSHash, PSHash, WGPUIndexFormat_Uint16, InitializerPass);
	if (Variants.Contains(Key))
	{
		OnPipelineDone();
		if (Done)
		{
			Done();
		}
		return;
	}

	++GNumInFlight;
	FPendingRenderPipeline* Pending = new FPendingRenderPipeline();
	Pending->Pipeline = this;
	Pending->Key = Key;
	Pending->Name = Name;
	PendingKeys.Add(Key);
	Pending->Done = MoveTemp(Done);
	++NumPending;
	GetExecutor().BeginPendingCallback();
	Describe(VSVariant, PS ? &PSVariant : nullptr, WGPUIndexFormat_Uint16, InitializerPass, [Pending](const WGPURenderPipelineDescriptor& Desc)
	{
		WGPUCreateRenderPipelineAsyncCallbackInfo Callback = WGPU_CREATE_RENDER_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
		Callback.mode = ExecutorCallbackMode;
		Callback.userdata1 = Pending;
		Callback.callback = [](WGPUCreatePipelineAsyncStatus Status, WGPURenderPipeline Pipeline, WGPUStringView Message, void* UserData1, void* UserData2)
		{
			FPendingRenderPipeline::Complete(Status, Pipeline, Message, UserData1);
		};
		wgpuDeviceCreateRenderPipelineAsync(GetDevice().Device, &Desc, Callback);
	});
}

FWebGpuComputePipeline::~FWebGpuComputePipeline()
{
	for (const TPair<uint64, WGPUComputePipeline>& Variant : Variants)
	{
		wgpuComputePipelineRelease(Variant.Value);
	}
}

static void DescribeCompute(const FWebGpuShader& CS, const FWebShaderVariant& Variant, const FLabel& Label, WGPUComputePipelineDescriptor& Desc)
{
	Desc.label = Label.View();
	Desc.layout = CreatePipelineLayout(Variant.Layout, nullptr);
	Desc.compute.module = Variant.Module;
	Desc.compute.entryPoint = { CS.Code.EntryPoint.GetData(), size_t(CS.Code.EntryPoint.Len()) };
}

namespace UE::WebRHI
{
	// A [WebRHI] PrewarmComputeVariants entry: the shader's hash, 16 hex digits, then one hex byte per binding override
	static FString FormatListedVariant(uint64 ShaderHash, TConstArrayView<uint8> Overrides)
	{
		TStringBuilder<128> Text;
		Text.Appendf(TEXT("%016llx:"), ShaderHash);
		for (const uint8 Override : Overrides)
		{
			Text.Appendf(TEXT("%02x"), Override);
		}
		return FString(Text.ToView());
	}

	static bool IsHexText(FStringView Text)
	{
		return Algo::AllOf(Text, [](TCHAR Char) { return FChar::IsHexDigit(Char); });
	}

	// -WebRHIIgnoreComputeLists: a run logs a list line for every compute pipeline made at dispatch, for recording the lists
	static bool ShouldIgnoreComputeLists()
	{
#if UE_BUILD_SHIPPING
		return false;
#else
		static const bool bIgnore = FParse::Param(FCommandLine::Get(), TEXT("WebRHIIgnoreComputeLists"));
		return bIgnore;
#endif
	}

	// [WebRHI] PrewarmComputeVariants, by shader hash
	static const TMultiMap<uint64, FWebBindingOverrides>& GetListedComputeVariants()
	{
		static const TMultiMap<uint64, FWebBindingOverrides> Listed = []()
		{
			TMultiMap<uint64, FWebBindingOverrides> Result;
			if (ShouldIgnoreComputeLists())
			{
				return Result;
			}
			TArray<FString> Entries;
			GConfig->GetArray(TEXT("WebRHI"), TEXT("PrewarmComputeVariants"), Entries, GEngineIni);
			for (const FString& Entry : Entries)
			{
				FString HashText;
				FString OverridesText;
				if (!Entry.Split(TEXT(":"), &HashText, &OverridesText) || HashText.Len() != 16 || OverridesText.IsEmpty() || OverridesText.Len() % 2 != 0
					|| !IsHexText(HashText) || !IsHexText(OverridesText))
				{
					UE_LOGF(LogWebRHI, Warning, "WebRHI PrewarmComputeVariants: %ls is not <shader hash>:<overrides>", *Entry);
					continue;
				}
				FWebBindingOverrides Overrides;
				Overrides.SetNumUninitialized(OverridesText.Len() / 2);
				UE::String::HexToBytes(OverridesText, Overrides.GetData());
				Result.Add(FCString::Strtoui64(*HashText, nullptr, 16), MoveTemp(Overrides));
			}
			return Result;
		}();
		return Listed;
	}

	static bool IsListedComputeVariant(uint64 ShaderHash, TConstArrayView<uint8> Overrides)
	{
		for (TMultiMap<uint64, FWebBindingOverrides>::TConstKeyIterator It(GetListedComputeVariants(), ShaderHash); It; ++It)
		{
			if (Algo::Compare(It.Value(), Overrides))
			{
				return true;
			}
		}
		return false;
	}

	// [WebRHI] PriorityComputeShaders: shaders whose pipelines are made ahead before any other queued pipeline
	static const TSet<uint64>& GetPriorityComputeShaders()
	{
		static const TSet<uint64> Listed = []()
		{
			TSet<uint64> Result;
			if (ShouldIgnoreComputeLists())
			{
				return Result;
			}
			TArray<FString> Entries;
			GConfig->GetArray(TEXT("WebRHI"), TEXT("PriorityComputeShaders"), Entries, GEngineIni);
			for (const FString& Entry : Entries)
			{
				if (Entry.Len() != 16 || !IsHexText(Entry))
				{
					UE_LOGF(LogWebRHI, Warning, "WebRHI PriorityComputeShaders: %ls is not a shader hash", *Entry);
					continue;
				}
				Result.Add(FCString::Strtoui64(*Entry, nullptr, 16));
			}
			return Result;
		}();
		return Listed;
	}

	void InitComputeLists()
	{
		GetListedComputeVariants();
		GetPriorityComputeShaders();
	}
}

WGPUComputePipeline FWebGpuComputePipeline::GetPipeline(const FWebShaderVariant& Variant, uint64 Hash, TConstArrayView<uint8> Overrides)
{
#if WITH_WEBGPU_DAWN_NATIVE
	if (CS->ComputeVariantsInFlight.Contains(Hash))
	{
		GetExecutor().PollUntil([this, Hash]() { return !CS->ComputeVariantsInFlight.Contains(Hash); });
	}
#endif
	if (WGPUComputePipeline* Found = Variants.Find(Hash))
	{
		return *Found;
	}
	if (WGPUComputePipeline Made = FindMadeForShader(Hash))
	{
		return Made;
	}
	const bool bDefaultFormats = Hash == FWebGpuShader::HashOverrides(CS->Defaults, false, *CS);
	const bool bBeingMade = CS->ComputeVariantsInFlight.Contains(Hash);
	LogLatePipeline(CS->Name, Hash, bBeingMade ? TEXT("still being made") : NumQueued > 0 && bDefaultFormats ? TEXT("queued to be made ahead") : *(TEXT("bound formats differ from the shader's defaults: ") + DescribeOverrides(*CS, Overrides)));
	const uint64 ShaderHash = ShaderRef->GetHash().Hash;
	if (!bDefaultFormats && !bBeingMade)
	{
		if (!IsListedComputeVariant(ShaderHash, Overrides))
		{
			UE_LOGF(LogWebRHI, Log, "Compute variant to list for %ls: +PrewarmComputeVariants=%ls", *CS->Name, *FormatListedVariant(ShaderHash, Overrides));
		}
		else if (NumQueued == 0)
		{
			UE_LOGF(LogWebRHI, Log, "Compute variant listed for %ls but not made ahead (failed, or not queued yet)", *CS->Name);
		}
		else if (!GetPriorityComputeShaders().Contains(ShaderHash))
		{
			UE_LOGF(LogWebRHI, Log, "Compute variant listed for %ls but still queued, shader to list: +PriorityComputeShaders=%016llx", *CS->Name, ShaderHash);
		}
		else
		{
			UE_LOGF(LogWebRHI, Log, "Compute variant listed for %ls but still queued", *CS->Name);
		}
	}
	else if (bDefaultFormats && !GetPriorityComputeShaders().Contains(ShaderHash))
	{
		UE_LOGF(LogWebRHI, Log, "Compute shader to list for %ls: +PriorityComputeShaders=%016llx", *CS->Name, ShaderHash);
	}
	const FLabel Label(*CS->Name);
	WGPUComputePipelineDescriptor Desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
	DescribeCompute(*CS, Variant, Label, Desc);
	WGPUComputePipeline Pipeline = wgpuDeviceCreateComputePipeline(GetDevice().Device, &Desc);
	wgpuPipelineLayoutRelease(Desc.layout);
	Variants.Add(Hash, Pipeline);
	KeepForShader(Hash, Pipeline);
	return Pipeline;
}

WGPUComputePipeline FWebGpuComputePipeline::FindMadeForShader(uint64 Hash)
{
	WGPUComputePipeline* Found = CS->ComputePipelines.Find(Hash);
	if (!Found)
	{
		return nullptr;
	}
	wgpuComputePipelineAddRef(*Found);
	Variants.Add(Hash, *Found);
	return *Found;
}

void FWebGpuComputePipeline::KeepForShader(uint64 Hash, WGPUComputePipeline Pipeline)
{
	if (Pipeline && !CS->ComputePipelines.Contains(Hash))
	{
		wgpuComputePipelineAddRef(Pipeline);
		CS->ComputePipelines.Add(Hash, Pipeline);
	}
}

void FWebGpuComputePipeline::CreateAhead(TUniqueFunction<void()>&& Done)
{
	const uint64 Hash = FWebGpuShader::HashOverrides(CS->Defaults, false, *CS);
	// Queued again for its listed variants, the default one may still be being made or may have failed
	const bool bStartedBefore = bStartedAhead;
	bStartedAhead = true;
	// Another pipeline state of this shader may be making the default variant already
	const bool bInFlight = !bStartedBefore && CS->ComputeVariantsInFlight.Contains(Hash);
	if (bStartedBefore || bInFlight || Variants.Contains(Hash) || FindMadeForShader(Hash))
	{
		CreateListedVariantsAhead();
		if (bStartedBefore)
		{
			EndPendingPipeline();
		}
		else
		{
			OnPipelineDone();
		}
		if (Done)
		{
#if WITH_WEBGPU_DAWN_NATIVE
			if (bInFlight)
			{
				GetExecutor().PollUntil([this, Hash]() { return !CS->ComputeVariantsInFlight.Contains(Hash); });
			}
#endif
			Done();
		}
		return;
	}
	++GNumInFlight;
	StartVariantAhead(Hash, CS->Defaults, MoveTemp(Done));
	CreateListedVariantsAhead();
}

void FWebGpuComputePipeline::CreateListedVariantsAhead()
{
	const TMultiMap<uint64, FWebBindingOverrides>& Listed = GetListedComputeVariants();
	int32 Index = 0;
	for (TMultiMap<uint64, FWebBindingOverrides>::TConstKeyIterator It(Listed, ShaderRef->GetHash().Hash); It; ++It, ++Index)
	{
		if (Index < NumListedVariantsTried)
		{
			continue;
		}
		const FWebBindingOverrides& Overrides = It.Value();
		if (Overrides.Num() != CS->Defaults.Num())
		{
			continue;
		}
		const uint64 Hash = FWebGpuShader::HashOverrides(Overrides, false, *CS);
		if (Variants.Contains(Hash) || CS->ComputeVariantsInFlight.Contains(Hash) || CS->ComputePipelines.Contains(Hash))
		{
			continue;
		}
		if (!HasRoomToMakeAhead())
		{
			NumListedVariantsTried = Index;
			RequeueForListedVariants(this);
			return;
		}
		CountStartedAhead();
		++GNumPendingPipelines;
		++GNumInFlight;
		StartVariantAhead(Hash, Overrides, {});
	}
}

void FWebGpuComputePipeline::StartVariantAhead(uint64 Hash, TConstArrayView<uint8> Overrides, TUniqueFunction<void()>&& Done)
{
	FPendingComputePipeline* Pending = new FPendingComputePipeline();
	Pending->Pipeline = this;
	Pending->Key = Hash;
	Pending->Name = CS->Name;
	CS->ComputeVariantsInFlight.Add(Hash);
	Pending->Done = MoveTemp(Done);
	++NumPending;
	GetExecutor().BeginPendingCallback();
	const FLabel Label(*CS->Name);
	WGPUComputePipelineDescriptor Desc = WGPU_COMPUTE_PIPELINE_DESCRIPTOR_INIT;
	DescribeCompute(*CS, CS->GetVariant(Overrides), Label, Desc);
	WGPUCreateComputePipelineAsyncCallbackInfo Callback = WGPU_CREATE_COMPUTE_PIPELINE_ASYNC_CALLBACK_INFO_INIT;
	Callback.mode = ExecutorCallbackMode;
	Callback.userdata1 = Pending;
	Callback.callback = [](WGPUCreatePipelineAsyncStatus Status, WGPUComputePipeline Pipeline, WGPUStringView Message, void* UserData1, void* UserData2)
	{
		FPendingComputePipeline::Complete(Status, Pipeline, Message, UserData1);
	};
	wgpuDeviceCreateComputePipelineAsync(GetDevice().Device, &Desc, Callback);
	wgpuPipelineLayoutRelease(Desc.layout);
}

namespace UE::WebRHI
{
	// A compute pipeline queued again for its listed variants is counted as made ahead only once
	template <typename TPipeline>
	static bool WasStartedAhead(const TPipeline* Pipeline)
	{
		if constexpr (std::is_same_v<TPipeline, FWebGpuComputePipeline>)
		{
			return Pipeline->bStartedAhead;
		}
		else
		{
			return false;
		}
	}

	template <typename TPipeline>
	static void TimeCreateAhead(TPipeline* Pipeline, TUniqueFunction<void()>&& Done)
	{
		const bool bStartedBefore = WasStartedAhead(Pipeline);
		const uint64 Start = FPlatformTime::Cycles64();
		Pipeline->CreateAhead(MoveTemp(Done));
		GMadeAheadCycles += FPlatformTime::Cycles64() - Start;
		if (!bStartedBefore)
		{
			++GNumMadeAhead;
		}
	}

	static TAutoConsoleVariable<int32> CVarPipelinesAheadPerFrame(
		TEXT("WebRHI.PipelinesAheadPerFrame"),
		2,
		TEXT("Pipelines made ahead that are not waited for: how many start per frame, so the GPU process keeps presenting frames"));

	static TAutoConsoleVariable<int32> CVarPipelinesAheadInFlight(
		TEXT("WebRHI.PipelinesAheadInFlight"),
		4,
		TEXT("Pipelines made ahead that are not waited for: how many may be in flight at once"));

	template <typename TPipeline>
	struct TPipelineQueue
	{
		TArray<TPipeline*> Pipelines;
		int32 First = 0;

		bool IsEmpty() const { return First == Pipelines.Num(); }

		TPipeline* Pop()
		{
			TPipeline* Pipeline = Pipelines[First++];
			if (IsEmpty())
			{
				Pipelines.Reset();
				First = 0;
			}
			return Pipeline;
		}
	};
	// Started in this order: [WebRHI] PriorityComputeShaders ones, other compute ones, then graphics ones
	static TPipelineQueue<FWebGpuComputePipeline> GQueuedPriorityCompute;
	static TPipelineQueue<FWebGpuComputePipeline> GQueuedCompute;
	static TPipelineQueue<FWebGpuGraphicsPipeline> GQueuedGraphics;
	static int32 GNumStartedThisFrame = 0;

	/** Removes one queued request for the pipeline; deletes a released pipeline that has no other request left. Returns whether the pipeline is still wanted. */
	template <typename TPipeline>
	static bool TakeQueued(TPipeline* Pipeline)
	{
		--Pipeline->NumQueued;
		--Pipeline->NumPending;
		if (!Pipeline->bReleased)
		{
			return true;
		}

		if (Pipeline->NumPending == 0)
		{
			delete Pipeline;
		}

		return false;
	}

	template <typename TPipeline>
	static void StartQueued(TPipeline* Pipeline)
	{
		const bool bStartedBefore = WasStartedAhead(Pipeline);
		if (!TakeQueued(Pipeline))
		{
			if (bStartedBefore)
			{
				EndPendingPipeline();
			}
			else
			{
				OnPipelineDone();
			}
			return;
		}

		TimeCreateAhead(Pipeline, {});
	}

	void MakeQueuedPipelinesAhead(bool bIsFrameStart)
	{
		if (bIsFrameStart)
		{
			GNumStartedThisFrame = 0;
		}

		const int32 PerFrame = FMath::Max(CVarPipelinesAheadPerFrame.GetValueOnAnyThread(), 1);
		const int32 InFlight = FMath::Max(CVarPipelinesAheadInFlight.GetValueOnAnyThread(), 1);
		// Counted before it starts, so its listed variants see the budget it takes
		while (GNumStartedThisFrame < PerFrame && GNumInFlight < InFlight)
		{
			TPipelineQueue<FWebGpuComputePipeline>& ComputeQueue = GQueuedPriorityCompute.IsEmpty() ? GQueuedCompute : GQueuedPriorityCompute;
			if (!ComputeQueue.IsEmpty())
			{
				FWebGpuComputePipeline* Pipeline = ComputeQueue.Pop();
				// One queued again only starts listed variants, which count themselves
				if (!WasStartedAhead(Pipeline))
				{
					++GNumStartedThisFrame;
				}
				StartQueued(Pipeline);
			}
			else if (!GQueuedGraphics.IsEmpty())
			{
				++GNumStartedThisFrame;
				StartQueued(GQueuedGraphics.Pop());
			}
			else
			{
				break;
			}
		}
	}

	template <typename TPipeline>
	static void DropQueue(TPipelineQueue<TPipeline>& Queue)
	{
		for (TPipeline* Pipeline : MakeArrayView(Queue.Pipelines).RightChop(Queue.First))
		{
			TakeQueued(Pipeline);
			--GNumPendingPipelines;
		}

		Queue.Pipelines.Empty();
		Queue.First = 0;
	}

	void DropQueuedPipelines()
	{
		DropQueue(GQueuedPriorityCompute);
		DropQueue(GQueuedCompute);
		DropQueue(GQueuedGraphics);
	}

	static void Queue(FWebGpuGraphicsPipeline* Pipeline) { GQueuedGraphics.Pipelines.Add(Pipeline); }
	static void Queue(FWebGpuComputePipeline* Pipeline)
	{
		const bool bPriority = GetPriorityComputeShaders().Contains(Pipeline->ShaderRef->GetHash().Hash);
		(bPriority ? GQueuedPriorityCompute : GQueuedCompute).Pipelines.Add(Pipeline);
	}

	static bool HasRoomToMakeAhead()
	{
		return GNumInFlight < FMath::Max(CVarPipelinesAheadInFlight.GetValueOnAnyThread(), 1)
			&& GNumStartedThisFrame < FMath::Max(CVarPipelinesAheadPerFrame.GetValueOnAnyThread(), 1);
	}

	static void CountStartedAhead()
	{
		++GNumStartedThisFrame;
	}

	// Queues a compute pipeline again, so its listed variants that found no room start once there is room
	static void RequeueForListedVariants(FWebGpuComputePipeline* Pipeline)
	{
		++GNumPendingPipelines;
		++Pipeline->NumQueued;
		++Pipeline->NumPending;
		Queue(Pipeline);
	}

	// Natively, creating a pipeline state returns once its pipeline exists, so the engine's precache completion means the pipeline
	// is ready. Nothing waits where the device thread could itself be waiting on the waiting thread: in the browser the main thread
	// delivers the callback and can be waiting on the render thread, and a device thread that runs UE's RHI thread can be waiting on
	// pipeline creation tasks. There the pipelines are queued and started as a callback frees room, so the GPU process keeps
	// presenting frames, and nothing here waits for a frame.
	template <typename TPipeline>
	static void CreatePipelineAhead(TPipeline* Pipeline)
	{
		++GNumPendingPipelines;
#if WITH_WEBGPU_DAWN_NATIVE
		if (!GetExecutor().IsInExecutor() && !GetExecutor().DrivesRHIThread())
		{
			GetExecutor().EnqueueAsyncAndWait([Pipeline](FWebRHIExecutor::FDone&& Done) { TimeCreateAhead(Pipeline, MoveTemp(Done)); });
			return;
		}
#endif
		GetExecutor().Enqueue([Pipeline]()
		{
			++Pipeline->NumQueued;
			++Pipeline->NumPending;
			Queue(Pipeline);
			MakeQueuedPipelinesAhead();
		});
	}
}

FWebRHIGraphicsPipelineState::FWebRHIGraphicsPipelineState(const FGraphicsPipelineStateInitializer& InInitializer)
	: Initializer(InInitializer)
{
	Gpu = new FWebGpuGraphicsPipeline();
	FWebRHIVertexShader* VertexShader = static_cast<FWebRHIVertexShader*>(Initializer.BoundShaderState.GetVertexShader());
	FWebRHIPixelShader* PixelShader = static_cast<FWebRHIPixelShader*>(Initializer.BoundShaderState.GetPixelShader());
	check(VertexShader);
	Gpu->ShaderRefs[0] = VertexShader;
	Gpu->ShaderRefs[1] = PixelShader;
	Gpu->VS = VertexShader->Gpu;
	Gpu->PS = PixelShader ? PixelShader->Gpu : nullptr;
	Gpu->Name = Gpu->VS->Name + (Gpu->PS ? TEXT(" / ") + Gpu->PS->Name : FString());

	WGPUPrimitiveState& Primitive = Gpu->Primitive;
	switch (Initializer.PrimitiveType)
	{
	case PT_TriangleStrip: Primitive.topology = WGPUPrimitiveTopology_TriangleStrip; break;
	case PT_LineList: Primitive.topology = WGPUPrimitiveTopology_LineList; break;
	case PT_PointList: Primitive.topology = WGPUPrimitiveTopology_PointList; break;
	case PT_TriangleList: Primitive.topology = WGPUPrimitiveTopology_TriangleList; break;
	default:
		UE_LOGF(LogWebRHI, Error, "Primitive type %d has no WebGPU topology", int32(Initializer.PrimitiveType));
		Primitive.topology = WGPUPrimitiveTopology_TriangleList;
		break;
	}
	Primitive.frontFace = WGPUFrontFace_CCW;

	FRasterizerStateInitializerRHI Rasterizer;
	if (Initializer.RasterizerState)
	{
		Initializer.RasterizerState->GetInitializer(Rasterizer);
	}

	if (Rasterizer.FillMode == FM_Wireframe)
	{
		UE_CALL_ONCE([] { UE_LOGF(LogWebRHI, Warning, "WebGPU has no wireframe fill mode; pipelines that ask for it draw solid"); });
	}

	Primitive.cullMode = Rasterizer.CullMode == CM_CW ? WGPUCullMode_Back : (Rasterizer.CullMode == CM_CCW ? WGPUCullMode_Front : WGPUCullMode_None);
	Primitive.unclippedDepth = Rasterizer.DepthClipMode == ERasterizerDepthClipMode::DepthClamp && GetDevice().Features.bDepthClipControl;

	const FWebFormatInfo& DepthInfo = GetFormatInfo(Initializer.DepthStencilTargetFormat);
	if (Initializer.DepthStencilTargetFormat != PF_Unknown && DepthInfo.Format != WGPUTextureFormat_Undefined)
	{
		FDepthStencilStateInitializerRHI DepthState;
		if (Initializer.DepthStencilState)
		{
			Initializer.DepthStencilState->GetInitializer(DepthState);
		}
		Gpu->bHasDepthStencil = true;
		WGPUDepthStencilState& Depth = Gpu->DepthStencil;
		Depth.format = DepthInfo.Format;
		Depth.depthWriteEnabled = DepthState.bEnableDepthWrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
		Depth.depthCompare = ToCompare(DepthState.DepthTest);
		if (DepthInfo.bStencil)
		{
			auto MakeFace = [](ECompareFunction Test, EStencilOp Fail, EStencilOp DepthFail, EStencilOp Pass)
			{
				WGPUStencilFaceState Face = WGPU_STENCIL_FACE_STATE_INIT;
				Face.compare = ToCompare(Test);
				Face.failOp = ToStencilOp(Fail);
				Face.depthFailOp = ToStencilOp(DepthFail);
				Face.passOp = ToStencilOp(Pass);
				return Face;
			};
			if (DepthState.bEnableFrontFaceStencil || DepthState.bEnableBackFaceStencil)
			{
				Depth.stencilFront = MakeFace(DepthState.FrontFaceStencilTest, DepthState.FrontFaceStencilFailStencilOp, DepthState.FrontFaceDepthFailStencilOp, DepthState.FrontFacePassStencilOp);
				Depth.stencilBack = DepthState.bEnableBackFaceStencil
					? MakeFace(DepthState.BackFaceStencilTest, DepthState.BackFaceStencilFailStencilOp, DepthState.BackFaceDepthFailStencilOp, DepthState.BackFacePassStencilOp)
					: Depth.stencilFront;
				Depth.stencilReadMask = DepthState.StencilReadMask;
				Depth.stencilWriteMask = DepthState.StencilWriteMask;
			}
			else
			{
				Depth.stencilReadMask = 0;
				Depth.stencilWriteMask = 0;
			}
		}
		else
		{
			Depth.stencilReadMask = 0;
			Depth.stencilWriteMask = 0;
		}
		const float DepthScale = DepthInfo.Format == WGPUTextureFormat_Depth16Unorm ? float(1 << 16) : float(1 << 24);
		Depth.depthBias = FMath::FloorToInt(Rasterizer.DepthBias * DepthScale);
		Depth.depthBiasSlopeScale = Rasterizer.SlopeScaleDepthBias;
	}

	Gpu->Multisample.count = ToSampleCount(Initializer.NumSamples);

	FBlendStateInitializerRHI Blend{ FBlendStateInitializerRHI::FRenderTarget() };
	if (Initializer.BlendState)
	{
		Initializer.BlendState->GetInitializer(Blend);
	}

	Gpu->Multisample.alphaToCoverageEnabled = Blend.bUseAlphaToCoverage;

	const int32 NumTargets = int32(Initializer.ComputeNumValidRenderTargets());
	Gpu->Targets.SetNum(NumTargets);
	Gpu->Blends.SetNum(NumTargets);
	for (int32 Index = 0; Index < NumTargets; ++Index)
	{
		WGPUColorTargetState& Target = Gpu->Targets[Index];
		Target = WGPU_COLOR_TARGET_STATE_INIT;
		const EPixelFormat Format = EPixelFormat(Initializer.RenderTargetFormats[Index]);
		if (Format == PF_Unknown)
		{
			Target.format = WGPUTextureFormat_Undefined;
			Target.writeMask = WGPUColorWriteMask_None;
			continue;
		}
		Target.format = GetTextureFormat(Format, EnumHasAnyFlags(Initializer.RenderTargetFlags[Index], ETextureCreateFlags::SRGB));
		const FBlendStateInitializerRHI::FRenderTarget& RT = Blend.RenderTargets[Blend.bUseIndependentRenderTargetBlendStates ? Index : 0];
		Target.writeMask = WGPUColorWriteMask(uint32(RT.ColorWriteMask) & WGPUColorWriteMask_All);
		const bool bBlend = !(RT.ColorBlendOp == BO_Add && RT.ColorSrcBlend == BF_One && RT.ColorDestBlend == BF_Zero
			&& RT.AlphaBlendOp == BO_Add && RT.AlphaSrcBlend == BF_One && RT.AlphaDestBlend == BF_Zero);
		if (bBlend)
		{
			Gpu->Blends[Index].color = ToBlendComponent(RT.ColorBlendOp, RT.ColorSrcBlend, RT.ColorDestBlend);
			Gpu->Blends[Index].alpha = ToBlendComponent(RT.AlphaBlendOp, RT.AlphaSrcBlend, RT.AlphaDestBlend);
			Target.blend = &Gpu->Blends[Index];
		}
	}

	TMap<uint32, int32> StreamToBuffer;
	FVertexDeclarationElementList Elements;
	if (Initializer.BoundShaderState.VertexDeclarationRHI)
	{
		Initializer.BoundShaderState.VertexDeclarationRHI->GetInitializer(Elements);
	}
	uint32 MaxStream = 0;
	for (const FVertexElement& Element : Elements)
	{
		MaxStream = FMath::Max<uint32>(MaxStream, Element.StreamIndex + 1);
	}
	for (uint32 Stream = 0; Stream < MaxStream; ++Stream)
	{
		FWebVertexBufferLayout Buffer;
		Buffer.Stream = Stream;
		Buffer.FirstAttribute = Gpu->Attributes.Num();
		for (const FVertexElement& Element : Elements)
		{
			if (Element.StreamIndex != Stream)
			{
				continue;
			}
			const bool bUsed = Gpu->VS->Code.VertexInputs.ContainsByPredicate([&Element](const FWebStageVariable& Input) { return Input.Location == Element.AttributeIndex; });
			if (!bUsed)
			{
				continue;
			}
			Buffer.ArrayStride = Element.Stride;
			Buffer.StepMode = Element.bUseInstanceIndex ? WGPUVertexStepMode_Instance : WGPUVertexStepMode_Vertex;
			WGPUVertexAttribute& Attribute = Gpu->Attributes.Add_GetRef(WGPU_VERTEX_ATTRIBUTE_INIT);
			Attribute.format = GetVertexFormat(EVertexElementType(Element.Type));
			Attribute.offset = Element.Offset;
			Attribute.shaderLocation = Element.AttributeIndex;
			++Buffer.NumAttributes;
		}
		if (Buffer.NumAttributes > 0)
		{
			Gpu->Buffers.Add(Buffer);
		}
	}

	const uint32 NumVertexBuffers = uint32(Gpu->Buffers.Num());
	const uint32 MaxVertexBuffers = GetDevice().Limits.maxVertexBuffers;
	if (NumVertexBuffers > MaxVertexBuffers)
	{
		UE_CALL_ONCE([](uint32 NumBuffers, uint32 MaxBuffers) { UE_LOGF(LogWebRHI, Warning, "A vertex declaration uses %u vertex buffers, more than the device limit of %u; its pipelines fail", NumBuffers, MaxBuffers); }, NumVertexBuffers, MaxVertexBuffers);
	}

	// Attributes grew while the layouts were filled, so their pointers are taken only when the pipeline is made

	FWebPassSignature& Pass = Gpu->InitializerPass;
	Pass.NumColors = uint32(NumTargets);
	for (int32 Index = 0; Index < NumTargets; ++Index)
	{
		Pass.Colors[Index] = Gpu->Targets[Index].format;
	}
	Pass.Depth = Gpu->bHasDepthStencil ? Gpu->DepthStencil.format : WGPUTextureFormat_Undefined;
	Pass.NumSamples = Gpu->Multisample.count;

	CreatePipelineAhead(Gpu);
}

FWebRHIGraphicsPipelineState::~FWebRHIGraphicsPipelineState()
{
	ReleaseGpuPipeline(Gpu);
}

FRHIGraphicsShader* FWebRHIGraphicsPipelineState::GetShader(EShaderFrequency Frequency) const
{
	switch (Frequency)
	{
	case SF_Vertex: return Initializer.BoundShaderState.GetVertexShader();
	case SF_Pixel: return Initializer.BoundShaderState.GetPixelShader();
	default: return nullptr;
	}
}

FWebRHIComputePipelineState::FWebRHIComputePipelineState(FRHIComputeShader* InShader)
	: FRHIComputePipelineState(InShader)
{
	Gpu = new FWebGpuComputePipeline();
	Gpu->ShaderRef = InShader;
	Gpu->CS = static_cast<FWebRHIComputeShader*>(InShader)->Gpu;
	CreatePipelineAhead(Gpu);
}

FWebRHIComputePipelineState::~FWebRHIComputePipelineState()
{
	ReleaseGpuPipeline(Gpu);
}
