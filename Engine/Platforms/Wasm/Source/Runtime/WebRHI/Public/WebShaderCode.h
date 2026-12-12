// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Misc/UEOps.h"

// Shader container of SF_WEBGPU_MOBILE, written by the shader format and read by WebRHI.
// Layout: FWebShaderHeader, then the arrays and byte ranges its offsets point to. Offsets are from the start of the container.

namespace UE::WebShaderCode
{
	inline constexpr uint32 Magic = 0x53424557; // "WEBS"
	inline constexpr uint32 Version = 4;
	inline constexpr uint32 NoOffset = 0xFFFFFFFFu;
	inline constexpr uint32 MaxGatherHeaps = 8;
	// The most storage buffers one stage binds; a device must allow at least this many per stage
	inline constexpr uint32 MaxStorageBuffersPerStage = 16;
}

enum class EWebShaderStage : uint8
{
	Vertex,
	Pixel,
	Compute,
};

enum class EWebBindingKind : uint8
{
	UniformBuffer,
	StorageBuffer,
	Sampler,
	SampledTexture,
	StorageTexture,
};

enum class EWebBufferKind : uint8
{
	None,
	Uniform,
	Storage,
	ReadOnlyStorage,
};

enum class EWebTextureViewDimension : uint8
{
	None,
	D1,
	D2,
	D2Array,
	Cube,
	CubeArray,
	D3,
};

enum class EWebTextureSampleType : uint8
{
	None,
	Float,
	UnfilterableFloat,
	Depth,
	Sint,
	Uint,
};

enum class EWebSamplerBindingType : uint8
{
	None,
	Filtering,
	NonFiltering,
	Comparison,
};

// Whether a sample type or sampler type is fixed by the module, or a default the bound resource may change
enum class EWebSampleClass : uint8
{
	Static,
	BindTime,
};

enum class EWebStorageAccess : uint8
{
	None,
	ReadOnly,
	WriteOnly,
	ReadWrite,
};

enum class EWebStorageFormatSource : uint8
{
	None,
	Hinted,
	Default,
};

// WGSL texel formats, in the order of WebShaderCode::TexelFormatTokens
enum class EWebTexelFormat : uint8
{
	Unknown,
	R8Unorm, R8Snorm, R8Uint, R8Sint,
	Rg8Unorm, Rg8Snorm, Rg8Uint, Rg8Sint,
	Rgba8Unorm, Rgba8Snorm, Rgba8Uint, Rgba8Sint, Bgra8Unorm,
	R16Unorm, R16Snorm, R16Uint, R16Sint, R16Float,
	Rg16Unorm, Rg16Snorm, Rg16Uint, Rg16Sint, Rg16Float,
	Rgba16Unorm, Rgba16Snorm, Rgba16Uint, Rgba16Sint, Rgba16Float,
	R32Uint, R32Sint, R32Float,
	Rg32Uint, Rg32Sint, Rg32Float,
	Rgba32Uint, Rgba32Sint, Rgba32Float,
	Rgb10a2Unorm, Rgb10a2Uint, Rg11b10Ufloat,
	Num
};

namespace UE::WebShaderCode
{
	inline constexpr const ANSICHAR* TexelFormatTokens[] =
	{
		"",
		"r8unorm", "r8snorm", "r8uint", "r8sint",
		"rg8unorm", "rg8snorm", "rg8uint", "rg8sint",
		"rgba8unorm", "rgba8snorm", "rgba8uint", "rgba8sint", "bgra8unorm",
		"r16unorm", "r16snorm", "r16uint", "r16sint", "r16float",
		"rg16unorm", "rg16snorm", "rg16uint", "rg16sint", "rg16float",
		"rgba16unorm", "rgba16snorm", "rgba16uint", "rgba16sint", "rgba16float",
		"r32uint", "r32sint", "r32float",
		"rg32uint", "rg32sint", "rg32float",
		"rgba32uint", "rgba32sint", "rgba32float",
		"rgb10a2unorm", "rgb10a2uint", "rg11b10ufloat",
	};
	static_assert(UE_ARRAY_COUNT(TexelFormatTokens) == (int32)EWebTexelFormat::Num);

	inline FAnsiStringView GetTexelFormatToken(EWebTexelFormat Format)
	{
		return (uint8)Format < (uint8)EWebTexelFormat::Num ? FAnsiStringView(TexelFormatTokens[(uint8)Format]) : FAnsiStringView();
	}

	inline EWebTexelFormat FindTexelFormat(FAnsiStringView Token)
	{
		for (int32 Index = 1; Index < (int32)EWebTexelFormat::Num; ++Index)
		{
			if (Token == TexelFormatTokens[Index])
			{
				return (EWebTexelFormat)Index;
			}
		}
		return EWebTexelFormat::Unknown;
	}
}

// Typed buffer view formats as the shader decodes them: component count, component size and kind
enum class EWebTypedBufferComponentSize : uint8
{
	Bits8,
	Bits16,
	Bits32,
	// 10:10:10:2 in one word
	Packed1010102,
};

enum class EWebTypedBufferComponentKind : uint8
{
	// 32-bit float, or 16-bit half
	Float,
	Unorm,
	Snorm,
	Uint,
	Sint,
};

namespace UE::WebShaderCode
{
	// bits 0-2 component count, 3-4 size, 5-7 kind, 8 BGRA order
	inline constexpr uint32 MakeTypedBufferFormat(uint32 NumComponents, EWebTypedBufferComponentSize Size, EWebTypedBufferComponentKind Kind, bool bBGRA = false)
	{
		return (NumComponents & 7u) | (uint32(Size) << 3) | (uint32(Kind) << 5) | (bBGRA ? 256u : 0u);
	}

	// A typed buffer's format code as the WGSL literal of its module's format constant: "0x%08xu"
	inline constexpr uint32 TypedBufferFormatLiteralLength = 11;

	// A format code in one byte, for binding overrides: component count - 1, size, kind, BGRA order
	inline constexpr uint8 PackTypedBufferFormat(uint32 Code)
	{
		return uint8(((Code & 7u) - 1u) & 3u) | uint8(((Code >> 3) & 3u) << 2) | uint8(((Code >> 5) & 7u) << 4) | uint8((Code & 256u) ? 0x80u : 0u);
	}

	inline constexpr uint32 UnpackTypedBufferFormat(uint8 Packed)
	{
		return ((Packed & 3u) + 1u) | (((Packed >> 2) & 3u) << 3) | (((Packed >> 4) & 7u) << 5) | ((Packed & 0x80u) ? 256u : 0u);
	}
}

enum class EWebBindingFlags : uint8
{
	None = 0,
	Multisampled = 1 << 0,
	PackedGlobals = 1 << 1,
	// A typed buffer (Buffer<T>, RWBuffer<T>) read and written as 32-bit words of a storage buffer. The module is made for one
	// format code (UE::WebShaderCode::MakeTypedBufferFormat), the literal at StorageFormatOffset; a view of another format needs
	// a module with that literal rewritten
	TypedBuffer = 1 << 2,
	// Sampled with an implicit level of detail in a fragment stage
	ImplicitLodSampled = 1 << 3,
	// Unused (container version 3 and earlier: the uniform buffer of typed-buffer format codes)
	TypedBufferFormats = 1 << 4,
	// A read-only storage buffer the module reads through a gather heap instead of its own binding (it has no bind group
	// entry); slot GatherSlot of the GatherRanges binding holds where it lives. A typed buffer keeps its TypedBufferSlot.
	Gathered = 1 << 5,
	// A gather heap, array<u32> holding gathered buffers; GatherSlot is the heap index
	GatherHeap = 1 << 6,
	// The uniform buffer of gather ranges: array<vec4<u32>, N>, slot S is (heap index, word offset, word count, 0)
	GatherRanges = 1 << 7,
};
ENUM_CLASS_FLAGS(EWebBindingFlags);

struct FWebShaderBinding
{
	uint8 Group = 0;
	uint8 Binding = 0;
	EWebBindingKind Kind = EWebBindingKind::UniformBuffer;
	EWebBindingFlags Flags = EWebBindingFlags::None;

	// UE's index: uniform buffer slot, SRV index (sampled textures, read-only storage buffers), sampler index or UAV index
	uint16 UEIndex = 0;
	EWebBufferKind BufferKind = EWebBufferKind::None;
	EWebTextureViewDimension ViewDimension = EWebTextureViewDimension::None;

	EWebTextureSampleType SampleType = EWebTextureSampleType::None;
	EWebSamplerBindingType SamplerType = EWebSamplerBindingType::None;
	EWebSampleClass SampleClass = EWebSampleClass::Static;
	EWebStorageAccess Access = EWebStorageAccess::None;

	EWebTexelFormat StorageFormat = EWebTexelFormat::Unknown;
	EWebStorageFormatSource StorageFormatSource = EWebStorageFormatSource::None;
	// Length in bytes of the texel-format token at StorageFormatOffset
	uint8 StorageFormatLength = 0;
	uint8 TypedBufferSlot = 0;
	uint8 GatherSlot = 0;
	uint8 Padding[3] = {};

	// Byte offset of the texel-format token (storage textures) or format literal (typed buffers) in the WGSL code, or NoOffset
	uint32 StorageFormatOffset = UE::WebShaderCode::NoOffset;
	// Buffers: the minimum binding size in bytes (0: none)
	uint32 MinBindingSize = 0;
};
static_assert(sizeof(FWebShaderBinding) == 28);

// A sampled texture and the sampler it is sampled through (indices into the binding table)
struct FWebTextureSamplerPair
{
	uint16 Texture = 0;
	uint16 Sampler = 0;
};
static_assert(sizeof(FWebTextureSamplerPair) == 4);

enum class EWebComponentType : uint8
{
	Float,
	Sint,
	Uint,
};

enum class EWebInterpolation : uint8
{
	Perspective,
	Linear,
	Flat,
};

enum class EWebInterpolationSampling : uint8
{
	Center,
	Centroid,
	Sample,
};

// A user-defined stage input or output (vertex outputs, fragment inputs and outputs), or a vertex input
struct FWebStageVariable
{
	uint8 Location = 0;
	EWebComponentType ComponentType = EWebComponentType::Float;
	uint8 NumComponents = 4;
	EWebInterpolation Interpolation = EWebInterpolation::Perspective;
	EWebInterpolationSampling Sampling = EWebInterpolationSampling::Center;
	uint8 Pad[3] = {};
};
static_assert(sizeof(FWebStageVariable) == 8);

struct FWebShaderHeader
{
	uint32 Magic = UE::WebShaderCode::Magic;
	uint32 Version = UE::WebShaderCode::Version;
	EWebShaderStage Stage = EWebShaderStage::Vertex;
	uint8 Pad[3] = {};
	uint32 WorkgroupSize[3] = { 1, 1, 1 };

	uint32 BindingsOffset = 0;
	uint32 NumBindings = 0;
	uint32 PairsOffset = 0;
	uint32 NumPairs = 0;
	uint32 VertexInputsOffset = 0;
	uint32 NumVertexInputs = 0;
	uint32 StageInputsOffset = 0;
	uint32 NumStageInputs = 0;
	uint32 StageOutputsOffset = 0;
	uint32 NumStageOutputs = 0;

	uint32 EntryPointOffset = 0;
	uint32 EntryPointLength = 0;
	uint32 CodeOffset = 0;
	uint32 CodeLength = 0;
	// Serialized FShaderResourceTable
	uint32 ResourceTableOffset = 0;
	uint32 ResourceTableLength = 0;
};
static_assert(sizeof(FWebShaderHeader) == 88);

struct FWebShaderCodeView
{
	const FWebShaderHeader* Header = nullptr;
	TConstArrayView<FWebShaderBinding> Bindings;
	TConstArrayView<FWebTextureSamplerPair> Pairs;
	TConstArrayView<FWebStageVariable> VertexInputs;
	TConstArrayView<FWebStageVariable> StageInputs;
	TConstArrayView<FWebStageVariable> StageOutputs;
	FAnsiStringView EntryPoint;
	FAnsiStringView Code;
	TConstArrayView<uint8> ResourceTable;

	bool Parse(TConstArrayView<uint8> Bytes)
	{
		if (Bytes.Num() < (int32)sizeof(FWebShaderHeader))
		{
			return false;
		}
		Header = reinterpret_cast<const FWebShaderHeader*>(Bytes.GetData());
		if (Header->Magic != UE::WebShaderCode::Magic || Header->Version != UE::WebShaderCode::Version)
		{
			return false;
		}
		const uint64 Size = (uint64)Bytes.Num();
		auto InRange = [Size](uint32 Offset, uint64 Length)
		{
			return (uint64)Offset + Length <= Size;
		};
		if (!InRange(Header->BindingsOffset, (uint64)Header->NumBindings * sizeof(FWebShaderBinding))
			|| !InRange(Header->PairsOffset, (uint64)Header->NumPairs * sizeof(FWebTextureSamplerPair))
			|| !InRange(Header->VertexInputsOffset, (uint64)Header->NumVertexInputs * sizeof(FWebStageVariable))
			|| !InRange(Header->StageInputsOffset, (uint64)Header->NumStageInputs * sizeof(FWebStageVariable))
			|| !InRange(Header->StageOutputsOffset, (uint64)Header->NumStageOutputs * sizeof(FWebStageVariable))
			|| !InRange(Header->EntryPointOffset, Header->EntryPointLength)
			|| !InRange(Header->CodeOffset, Header->CodeLength)
			|| !InRange(Header->ResourceTableOffset, Header->ResourceTableLength))
		{
			return false;
		}
		const uint8* Base = Bytes.GetData();
		Bindings = MakeArrayView(reinterpret_cast<const FWebShaderBinding*>(Base + Header->BindingsOffset), Header->NumBindings);
		Pairs = MakeArrayView(reinterpret_cast<const FWebTextureSamplerPair*>(Base + Header->PairsOffset), Header->NumPairs);
		VertexInputs = MakeArrayView(reinterpret_cast<const FWebStageVariable*>(Base + Header->VertexInputsOffset), Header->NumVertexInputs);
		StageInputs = MakeArrayView(reinterpret_cast<const FWebStageVariable*>(Base + Header->StageInputsOffset), Header->NumStageInputs);
		StageOutputs = MakeArrayView(reinterpret_cast<const FWebStageVariable*>(Base + Header->StageOutputsOffset), Header->NumStageOutputs);
		EntryPoint = FAnsiStringView(reinterpret_cast<const ANSICHAR*>(Base + Header->EntryPointOffset), Header->EntryPointLength);
		Code = FAnsiStringView(reinterpret_cast<const ANSICHAR*>(Base + Header->CodeOffset), Header->CodeLength);
		ResourceTable = MakeArrayView(Base + Header->ResourceTableOffset, Header->ResourceTableLength);

		for (const FWebShaderBinding& Binding : Bindings)
		{
			if (Binding.StorageFormatOffset != UE::WebShaderCode::NoOffset && (uint64)Binding.StorageFormatOffset + Binding.StorageFormatLength > Header->CodeLength)
			{
				return false;
			}
		}

		for (const FWebTextureSamplerPair& Pair : Pairs)
		{
			if (Pair.Texture >= Header->NumBindings || Pair.Sampler >= Header->NumBindings)
			{
				return false;
			}
		}

		return true;
	}
};

struct FWebShaderCodeDesc
{
	EWebShaderStage Stage = EWebShaderStage::Vertex;
	uint32 WorkgroupSize[3] = { 1, 1, 1 };
	TConstArrayView<FWebShaderBinding> Bindings;
	TConstArrayView<FWebTextureSamplerPair> Pairs;
	TConstArrayView<FWebStageVariable> VertexInputs;
	TConstArrayView<FWebStageVariable> StageInputs;
	TConstArrayView<FWebStageVariable> StageOutputs;
	FAnsiStringView EntryPoint;
	FAnsiStringView Code;
	TConstArrayView<uint8> ResourceTable;
};

inline TArray<uint8> WriteWebShaderCode(const FWebShaderCodeDesc& Desc)
{
	TArray<uint8> Out;
	Out.AddZeroed(sizeof(FWebShaderHeader));
	FWebShaderHeader Header;
	Header.Stage = Desc.Stage;
	Header.WorkgroupSize[0] = Desc.WorkgroupSize[0];
	Header.WorkgroupSize[1] = Desc.WorkgroupSize[1];
	Header.WorkgroupSize[2] = Desc.WorkgroupSize[2];
	auto Append = [&Out](const void* Data, int32 NumBytes, uint32& OutOffset)
	{
		OutOffset = (uint32)Out.Num();
		Out.Append(static_cast<const uint8*>(Data), NumBytes);
	};
	Append(Desc.Bindings.GetData(), Desc.Bindings.Num() * sizeof(FWebShaderBinding), Header.BindingsOffset);
	Header.NumBindings = Desc.Bindings.Num();
	Append(Desc.Pairs.GetData(), Desc.Pairs.Num() * sizeof(FWebTextureSamplerPair), Header.PairsOffset);
	Header.NumPairs = Desc.Pairs.Num();
	Append(Desc.VertexInputs.GetData(), Desc.VertexInputs.Num() * sizeof(FWebStageVariable), Header.VertexInputsOffset);
	Header.NumVertexInputs = Desc.VertexInputs.Num();
	Append(Desc.StageInputs.GetData(), Desc.StageInputs.Num() * sizeof(FWebStageVariable), Header.StageInputsOffset);
	Header.NumStageInputs = Desc.StageInputs.Num();
	Append(Desc.StageOutputs.GetData(), Desc.StageOutputs.Num() * sizeof(FWebStageVariable), Header.StageOutputsOffset);
	Header.NumStageOutputs = Desc.StageOutputs.Num();
	Append(Desc.EntryPoint.GetData(), Desc.EntryPoint.Len(), Header.EntryPointOffset);
	Header.EntryPointLength = Desc.EntryPoint.Len();
	Append(Desc.Code.GetData(), Desc.Code.Len(), Header.CodeOffset);
	Header.CodeLength = Desc.Code.Len();
	Append(Desc.ResourceTable.GetData(), Desc.ResourceTable.Num(), Header.ResourceTableOffset);
	Header.ResourceTableLength = Desc.ResourceTable.Num();
	FMemory::Memcpy(Out.GetData(), &Header, sizeof(Header));
	return Out;
}
