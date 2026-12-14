// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "WebRHIFormats.h"
#include "RHI.h"
#include "Math/Float16.h"
#include "Math/PackedVector.h"

namespace UE::WebRHI
{
	using namespace UE::WebShaderCode;

	static FWebFormatInfo GFormats[PF_MAX];

	enum class EKind : uint8
	{
		Float,
		Unorm,
		Snorm,
		Uint,
		Sint,
		Depth,
		Compressed,
	};

	static EWebTypedBufferComponentKind ToTypedKind(EKind Kind)
	{
		switch (Kind)
		{
		case EKind::Unorm: return EWebTypedBufferComponentKind::Unorm;
		case EKind::Snorm: return EWebTypedBufferComponentKind::Snorm;
		case EKind::Uint: return EWebTypedBufferComponentKind::Uint;
		case EKind::Sint: return EWebTypedBufferComponentKind::Sint;
		default: return EWebTypedBufferComponentKind::Float;
		}
	}

	static EWebTypedBufferComponentSize ToTypedSize(uint32 Bits)
	{
		return Bits == 8 ? EWebTypedBufferComponentSize::Bits8 : (Bits == 16 ? EWebTypedBufferComponentSize::Bits16 : EWebTypedBufferComponentSize::Bits32);
	}

	struct FFormatDef
	{
		EPixelFormat Pixel;
		WGPUTextureFormat Format;
		WGPUTextureFormat Srgb;
		EKind Kind;
		uint32 NumComponents;
		uint32 ComponentBits;
		bool bBGRA;
	};

	static const FFormatDef GDefs[] =
	{
		{ PF_A32B32G32R32F,       WGPUTextureFormat_RGBA32Float,   WGPUTextureFormat_Undefined, EKind::Float, 4, 32, false },
		{ PF_B8G8R8A8,            WGPUTextureFormat_BGRA8Unorm,    WGPUTextureFormat_BGRA8UnormSrgb, EKind::Unorm, 4, 8, true },
		{ PF_G8,                  WGPUTextureFormat_R8Unorm,       WGPUTextureFormat_Undefined, EKind::Unorm, 1, 8, false },
		{ PF_G16,                 WGPUTextureFormat_R16Unorm,      WGPUTextureFormat_Undefined, EKind::Unorm, 1, 16, false },
		{ PF_DXT1,                WGPUTextureFormat_BC1RGBAUnorm,  WGPUTextureFormat_BC1RGBAUnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_DXT3,                WGPUTextureFormat_BC2RGBAUnorm,  WGPUTextureFormat_BC2RGBAUnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_DXT5,                WGPUTextureFormat_BC3RGBAUnorm,  WGPUTextureFormat_BC3RGBAUnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_FloatRGB,            WGPUTextureFormat_RG11B10Ufloat, WGPUTextureFormat_Undefined, EKind::Float, 3, 0, false },
		{ PF_FloatRGBA,           WGPUTextureFormat_RGBA16Float,   WGPUTextureFormat_Undefined, EKind::Float, 4, 16, false },
		{ PF_DepthStencil,        WGPUTextureFormat_Depth24PlusStencil8, WGPUTextureFormat_Undefined, EKind::Depth, 0, 0, false },
		{ PF_ShadowDepth,         WGPUTextureFormat_Depth16Unorm,  WGPUTextureFormat_Undefined, EKind::Depth, 0, 0, false },
		{ PF_R32_FLOAT,           WGPUTextureFormat_R32Float,      WGPUTextureFormat_Undefined, EKind::Float, 1, 32, false },
		{ PF_G16R16,              WGPUTextureFormat_RG16Unorm,     WGPUTextureFormat_Undefined, EKind::Unorm, 2, 16, false },
		{ PF_G16R16F,             WGPUTextureFormat_RG16Float,     WGPUTextureFormat_Undefined, EKind::Float, 2, 16, false },
		{ PF_G16R16F_FILTER,      WGPUTextureFormat_RG16Float,     WGPUTextureFormat_Undefined, EKind::Float, 2, 16, false },
		{ PF_G32R32F,             WGPUTextureFormat_RG32Float,     WGPUTextureFormat_Undefined, EKind::Float, 2, 32, false },
		{ PF_A2B10G10R10,         WGPUTextureFormat_RGB10A2Unorm,  WGPUTextureFormat_Undefined, EKind::Unorm, 4, 0, false },
		{ PF_A16B16G16R16,        WGPUTextureFormat_RGBA16Unorm,   WGPUTextureFormat_Undefined, EKind::Unorm, 4, 16, false },
		{ PF_D24,                 WGPUTextureFormat_Depth32Float,  WGPUTextureFormat_Undefined, EKind::Depth, 0, 0, false },
		{ PF_R16F,                WGPUTextureFormat_R16Float,      WGPUTextureFormat_Undefined, EKind::Float, 1, 16, false },
		{ PF_R16F_FILTER,         WGPUTextureFormat_R16Float,      WGPUTextureFormat_Undefined, EKind::Float, 1, 16, false },
		{ PF_BC5,                 WGPUTextureFormat_BC5RGUnorm,    WGPUTextureFormat_Undefined, EKind::Compressed, 0, 0, false },
		{ PF_V8U8,                WGPUTextureFormat_RG8Snorm,      WGPUTextureFormat_Undefined, EKind::Snorm, 2, 8, false },
		{ PF_FloatR11G11B10,      WGPUTextureFormat_RG11B10Ufloat, WGPUTextureFormat_Undefined, EKind::Float, 3, 0, false },
		{ PF_A8,                  WGPUTextureFormat_R8Unorm,       WGPUTextureFormat_Undefined, EKind::Unorm, 1, 8, false },
		{ PF_R32_UINT,            WGPUTextureFormat_R32Uint,       WGPUTextureFormat_Undefined, EKind::Uint, 1, 32, false },
		{ PF_R32_SINT,            WGPUTextureFormat_R32Sint,       WGPUTextureFormat_Undefined, EKind::Sint, 1, 32, false },
		{ PF_R16_UINT,            WGPUTextureFormat_R16Uint,       WGPUTextureFormat_Undefined, EKind::Uint, 1, 16, false },
		{ PF_R16_SINT,            WGPUTextureFormat_R16Sint,       WGPUTextureFormat_Undefined, EKind::Sint, 1, 16, false },
		{ PF_R16G16B16A16_UINT,   WGPUTextureFormat_RGBA16Uint,    WGPUTextureFormat_Undefined, EKind::Uint, 4, 16, false },
		{ PF_R16G16B16A16_SINT,   WGPUTextureFormat_RGBA16Sint,    WGPUTextureFormat_Undefined, EKind::Sint, 4, 16, false },
		{ PF_R8G8B8A8,            WGPUTextureFormat_RGBA8Unorm,    WGPUTextureFormat_RGBA8UnormSrgb, EKind::Unorm, 4, 8, false },
		{ PF_BC4,                 WGPUTextureFormat_BC4RUnorm,     WGPUTextureFormat_Undefined, EKind::Compressed, 0, 0, false },
		{ PF_R8G8,                WGPUTextureFormat_RG8Unorm,      WGPUTextureFormat_Undefined, EKind::Unorm, 2, 8, false },
		{ PF_X24_G8,              WGPUTextureFormat_Depth24PlusStencil8, WGPUTextureFormat_Undefined, EKind::Depth, 0, 0, false },
		{ PF_ETC2_RGB,            WGPUTextureFormat_ETC2RGB8Unorm, WGPUTextureFormat_ETC2RGB8UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_ETC2_RGBA,           WGPUTextureFormat_ETC2RGBA8Unorm, WGPUTextureFormat_ETC2RGBA8UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_R32G32B32A32_UINT,   WGPUTextureFormat_RGBA32Uint,    WGPUTextureFormat_Undefined, EKind::Uint, 4, 32, false },
		{ PF_R16G16_UINT,         WGPUTextureFormat_RG16Uint,      WGPUTextureFormat_Undefined, EKind::Uint, 2, 16, false },
		{ PF_R16G16_SINT,         WGPUTextureFormat_RG16Sint,      WGPUTextureFormat_Undefined, EKind::Sint, 2, 16, false },
		{ PF_ASTC_4x4,            WGPUTextureFormat_ASTC4x4Unorm,  WGPUTextureFormat_ASTC4x4UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_ASTC_6x6,            WGPUTextureFormat_ASTC6x6Unorm,  WGPUTextureFormat_ASTC6x6UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_ASTC_8x8,            WGPUTextureFormat_ASTC8x8Unorm,  WGPUTextureFormat_ASTC8x8UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_ASTC_10x10,          WGPUTextureFormat_ASTC10x10Unorm, WGPUTextureFormat_ASTC10x10UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_ASTC_12x12,          WGPUTextureFormat_ASTC12x12Unorm, WGPUTextureFormat_ASTC12x12UnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_BC6H,                WGPUTextureFormat_BC6HRGBUfloat, WGPUTextureFormat_Undefined, EKind::Compressed, 0, 0, false },
		{ PF_BC7,                 WGPUTextureFormat_BC7RGBAUnorm,  WGPUTextureFormat_BC7RGBAUnormSrgb, EKind::Compressed, 0, 0, false },
		{ PF_R8_UINT,             WGPUTextureFormat_R8Uint,        WGPUTextureFormat_Undefined, EKind::Uint, 1, 8, false },
		{ PF_R8_SINT,             WGPUTextureFormat_R8Sint,        WGPUTextureFormat_Undefined, EKind::Sint, 1, 8, false },
		{ PF_L8,                  WGPUTextureFormat_R8Unorm,       WGPUTextureFormat_Undefined, EKind::Unorm, 1, 8, false },
		{ PF_R8G8B8A8_UINT,       WGPUTextureFormat_RGBA8Uint,     WGPUTextureFormat_Undefined, EKind::Uint, 4, 8, false },
		{ PF_R8G8B8A8_SNORM,      WGPUTextureFormat_RGBA8Snorm,    WGPUTextureFormat_Undefined, EKind::Snorm, 4, 8, false },
		{ PF_R16G16B16A16_UNORM,  WGPUTextureFormat_RGBA16Unorm,   WGPUTextureFormat_Undefined, EKind::Unorm, 4, 16, false },
		{ PF_R16G16B16A16_SNORM,  WGPUTextureFormat_RGBA16Snorm,   WGPUTextureFormat_Undefined, EKind::Snorm, 4, 16, false },
		{ PF_R32G32_UINT,         WGPUTextureFormat_RG32Uint,      WGPUTextureFormat_Undefined, EKind::Uint, 2, 32, false },
		{ PF_ETC2_R11_EAC,        WGPUTextureFormat_EACR11Unorm,   WGPUTextureFormat_Undefined, EKind::Compressed, 0, 0, false },
		{ PF_ETC2_RG11_EAC,       WGPUTextureFormat_EACRG11Unorm,  WGPUTextureFormat_Undefined, EKind::Compressed, 0, 0, false },
		{ PF_R8,                  WGPUTextureFormat_R8Unorm,       WGPUTextureFormat_Undefined, EKind::Unorm, 1, 8, false },
		{ PF_G16R16_SNORM,        WGPUTextureFormat_RG16Snorm,     WGPUTextureFormat_Undefined, EKind::Snorm, 2, 16, false },
		{ PF_R8G8_UINT,           WGPUTextureFormat_RG8Uint,       WGPUTextureFormat_Undefined, EKind::Uint, 2, 8, false },
		{ PF_R32G32B32_UINT,      WGPUTextureFormat_Undefined,     WGPUTextureFormat_Undefined, EKind::Uint, 3, 32, false },
		{ PF_R32G32B32_SINT,      WGPUTextureFormat_Undefined,     WGPUTextureFormat_Undefined, EKind::Sint, 3, 32, false },
		{ PF_R32G32B32F,          WGPUTextureFormat_Undefined,     WGPUTextureFormat_Undefined, EKind::Float, 3, 32, false },
		{ PF_R9G9B9EXP5,          WGPUTextureFormat_RGB9E5Ufloat,  WGPUTextureFormat_Undefined, EKind::Float, 3, 0, false },
	};

	struct FFormatCaps
	{
		bool bRenderable = false;
		bool bBlendable = false;
		bool bStorage = false;
		bool bReadWriteStorage = false;
		bool bFilterable = true;
		bool bSupported = true;
		// Compressed formats only: 3D textures need the matching sliced-3D feature
		bool bVolume = false;
	};

	static FFormatCaps GetCaps(WGPUTextureFormat Format, const FWebRHIFeatures& Features)
	{
		FFormatCaps Caps;
		const bool bTier1 = Features.bTextureFormatsTier1;
		const bool bTier2 = Features.bTextureFormatsTier2;
		switch (Format)
		{
		case WGPUTextureFormat_R8Unorm:
		case WGPUTextureFormat_RG8Unorm:
			Caps.bRenderable = Caps.bBlendable = true;
			Caps.bStorage = bTier1;
			Caps.bReadWriteStorage = bTier2 && Format == WGPUTextureFormat_R8Unorm;
			break;
		case WGPUTextureFormat_R8Snorm:
		case WGPUTextureFormat_RG8Snorm:
			Caps.bRenderable = Caps.bBlendable = bTier1;
			Caps.bStorage = bTier1;
			break;
		case WGPUTextureFormat_R8Uint:
		case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_RG8Uint:
		case WGPUTextureFormat_RG8Sint:
			Caps.bRenderable = true;
			Caps.bStorage = bTier1;
			Caps.bReadWriteStorage = bTier2 && (Format == WGPUTextureFormat_R8Uint || Format == WGPUTextureFormat_R8Sint);
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_RGBA8Unorm:
			Caps.bRenderable = Caps.bBlendable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			break;
		case WGPUTextureFormat_RGBA8UnormSrgb:
		case WGPUTextureFormat_BGRA8UnormSrgb:
			Caps.bRenderable = Caps.bBlendable = true;
			break;
		case WGPUTextureFormat_RGBA8Snorm:
			Caps.bRenderable = Caps.bBlendable = bTier1;
			Caps.bStorage = true;
			break;
		case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_RGBA8Sint:
			Caps.bRenderable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_BGRA8Unorm:
			Caps.bRenderable = Caps.bBlendable = true;
			Caps.bStorage = Features.bBGRA8UnormStorage;
			break;
		case WGPUTextureFormat_R16Unorm:
		case WGPUTextureFormat_RG16Unorm:
		case WGPUTextureFormat_RGBA16Unorm:
			Caps.bSupported = Features.bUnorm16TextureFormats;
			Caps.bRenderable = Caps.bBlendable = Features.bUnorm16TextureFormats;
			Caps.bStorage = bTier1;
			// Unfilterable on Dawn native too, to match texture-formats-tier1 in the browser
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_R16Snorm:
		case WGPUTextureFormat_RG16Snorm:
		case WGPUTextureFormat_RGBA16Snorm:
			Caps.bSupported = Features.bSnorm16TextureFormats;
			Caps.bRenderable = Caps.bBlendable = bTier1;
			Caps.bStorage = bTier1;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_R16Float:
		case WGPUTextureFormat_RG16Float:
			Caps.bRenderable = Caps.bBlendable = true;
			Caps.bStorage = bTier1;
			Caps.bReadWriteStorage = bTier2 && Format == WGPUTextureFormat_R16Float;
			break;
		case WGPUTextureFormat_RGBA16Float:
			Caps.bRenderable = Caps.bBlendable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			break;
		case WGPUTextureFormat_R16Uint:
		case WGPUTextureFormat_R16Sint:
		case WGPUTextureFormat_RG16Uint:
		case WGPUTextureFormat_RG16Sint:
			Caps.bRenderable = true;
			Caps.bStorage = bTier1;
			Caps.bReadWriteStorage = bTier2 && (Format == WGPUTextureFormat_R16Uint || Format == WGPUTextureFormat_R16Sint);
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_RGBA16Sint:
			Caps.bRenderable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_R32Float:
			Caps.bRenderable = Caps.bStorage = Caps.bReadWriteStorage = true;
			Caps.bBlendable = Features.bFloat32Blendable;
			Caps.bFilterable = Features.bFloat32Filterable;
			break;
		case WGPUTextureFormat_RG32Float:
		case WGPUTextureFormat_RGBA32Float:
			Caps.bRenderable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			Caps.bBlendable = Features.bFloat32Blendable;
			Caps.bFilterable = Features.bFloat32Filterable;
			break;
		case WGPUTextureFormat_R32Uint:
		case WGPUTextureFormat_R32Sint:
			Caps.bRenderable = Caps.bStorage = Caps.bReadWriteStorage = true;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_RG32Uint:
		case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGBA32Sint:
			Caps.bRenderable = Caps.bStorage = true;
			Caps.bReadWriteStorage = bTier2;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_RGB10A2Unorm:
			Caps.bRenderable = Caps.bBlendable = true;
			Caps.bStorage = bTier1;
			break;
		case WGPUTextureFormat_RG11B10Ufloat:
			Caps.bRenderable = Caps.bBlendable = Features.bRG11B10UfloatRenderable || bTier1;
			Caps.bStorage = bTier1;
			break;
		case WGPUTextureFormat_RGB9E5Ufloat:
			break;
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32Float:
			Caps.bRenderable = true;
			Caps.bFilterable = false;
			break;
		case WGPUTextureFormat_Depth32FloatStencil8:
			Caps.bRenderable = true;
			Caps.bFilterable = false;
			Caps.bSupported = Features.bDepth32FloatStencil8;
			break;
		case WGPUTextureFormat_BC1RGBAUnorm:
		case WGPUTextureFormat_BC2RGBAUnorm:
		case WGPUTextureFormat_BC3RGBAUnorm:
		case WGPUTextureFormat_BC4RUnorm:
		case WGPUTextureFormat_BC5RGUnorm:
		case WGPUTextureFormat_BC6HRGBUfloat:
		case WGPUTextureFormat_BC7RGBAUnorm:
			Caps.bSupported = Features.bTextureCompressionBC;
			Caps.bVolume = Features.bTextureCompressionBCSliced3D;
			break;
		case WGPUTextureFormat_ETC2RGB8Unorm:
		case WGPUTextureFormat_ETC2RGBA8Unorm:
		case WGPUTextureFormat_EACR11Unorm:
		case WGPUTextureFormat_EACRG11Unorm:
			Caps.bSupported = Features.bTextureCompressionETC2;
			break;
		case WGPUTextureFormat_ASTC4x4Unorm:
		case WGPUTextureFormat_ASTC6x6Unorm:
		case WGPUTextureFormat_ASTC8x8Unorm:
		case WGPUTextureFormat_ASTC10x10Unorm:
		case WGPUTextureFormat_ASTC12x12Unorm:
			Caps.bSupported = Features.bTextureCompressionASTC;
			Caps.bVolume = Features.bTextureCompressionASTCSliced3D;
			break;
		case WGPUTextureFormat_Undefined:
			Caps.bSupported = false;
			break;
		default:
			break;
		}
		return Caps;
	}

	EWebTexelFormat GetTexelFormat(WGPUTextureFormat Format)
	{
		switch (Format)
		{
		case WGPUTextureFormat_R8Unorm: return EWebTexelFormat::R8Unorm;
		case WGPUTextureFormat_R8Snorm: return EWebTexelFormat::R8Snorm;
		case WGPUTextureFormat_R8Uint: return EWebTexelFormat::R8Uint;
		case WGPUTextureFormat_R8Sint: return EWebTexelFormat::R8Sint;
		case WGPUTextureFormat_RG8Unorm: return EWebTexelFormat::Rg8Unorm;
		case WGPUTextureFormat_RG8Snorm: return EWebTexelFormat::Rg8Snorm;
		case WGPUTextureFormat_RG8Uint: return EWebTexelFormat::Rg8Uint;
		case WGPUTextureFormat_RG8Sint: return EWebTexelFormat::Rg8Sint;
		case WGPUTextureFormat_RGBA8Unorm: return EWebTexelFormat::Rgba8Unorm;
		case WGPUTextureFormat_RGBA8Snorm: return EWebTexelFormat::Rgba8Snorm;
		case WGPUTextureFormat_RGBA8Uint: return EWebTexelFormat::Rgba8Uint;
		case WGPUTextureFormat_RGBA8Sint: return EWebTexelFormat::Rgba8Sint;
		case WGPUTextureFormat_BGRA8Unorm: return EWebTexelFormat::Bgra8Unorm;
		case WGPUTextureFormat_R16Unorm: return EWebTexelFormat::R16Unorm;
		case WGPUTextureFormat_R16Snorm: return EWebTexelFormat::R16Snorm;
		case WGPUTextureFormat_R16Uint: return EWebTexelFormat::R16Uint;
		case WGPUTextureFormat_R16Sint: return EWebTexelFormat::R16Sint;
		case WGPUTextureFormat_R16Float: return EWebTexelFormat::R16Float;
		case WGPUTextureFormat_RG16Unorm: return EWebTexelFormat::Rg16Unorm;
		case WGPUTextureFormat_RG16Snorm: return EWebTexelFormat::Rg16Snorm;
		case WGPUTextureFormat_RG16Uint: return EWebTexelFormat::Rg16Uint;
		case WGPUTextureFormat_RG16Sint: return EWebTexelFormat::Rg16Sint;
		case WGPUTextureFormat_RG16Float: return EWebTexelFormat::Rg16Float;
		case WGPUTextureFormat_RGBA16Unorm: return EWebTexelFormat::Rgba16Unorm;
		case WGPUTextureFormat_RGBA16Snorm: return EWebTexelFormat::Rgba16Snorm;
		case WGPUTextureFormat_RGBA16Uint: return EWebTexelFormat::Rgba16Uint;
		case WGPUTextureFormat_RGBA16Sint: return EWebTexelFormat::Rgba16Sint;
		case WGPUTextureFormat_RGBA16Float: return EWebTexelFormat::Rgba16Float;
		case WGPUTextureFormat_R32Uint: return EWebTexelFormat::R32Uint;
		case WGPUTextureFormat_R32Sint: return EWebTexelFormat::R32Sint;
		case WGPUTextureFormat_R32Float: return EWebTexelFormat::R32Float;
		case WGPUTextureFormat_RG32Uint: return EWebTexelFormat::Rg32Uint;
		case WGPUTextureFormat_RG32Sint: return EWebTexelFormat::Rg32Sint;
		case WGPUTextureFormat_RG32Float: return EWebTexelFormat::Rg32Float;
		case WGPUTextureFormat_RGBA32Uint: return EWebTexelFormat::Rgba32Uint;
		case WGPUTextureFormat_RGBA32Sint: return EWebTexelFormat::Rgba32Sint;
		case WGPUTextureFormat_RGBA32Float: return EWebTexelFormat::Rgba32Float;
		case WGPUTextureFormat_RGB10A2Unorm: return EWebTexelFormat::Rgb10a2Unorm;
		case WGPUTextureFormat_RGB10A2Uint: return EWebTexelFormat::Rgb10a2Uint;
		case WGPUTextureFormat_RG11B10Ufloat: return EWebTexelFormat::Rg11b10Ufloat;
		default: return EWebTexelFormat::Unknown;
		}
	}

	WGPUTextureFormat GetTextureFormat(EWebTexelFormat Texel)
	{
		static const WGPUTextureFormat Formats[] =
		{
			WGPUTextureFormat_Undefined,
			WGPUTextureFormat_R8Unorm, WGPUTextureFormat_R8Snorm, WGPUTextureFormat_R8Uint, WGPUTextureFormat_R8Sint,
			WGPUTextureFormat_RG8Unorm, WGPUTextureFormat_RG8Snorm, WGPUTextureFormat_RG8Uint, WGPUTextureFormat_RG8Sint,
			WGPUTextureFormat_RGBA8Unorm, WGPUTextureFormat_RGBA8Snorm, WGPUTextureFormat_RGBA8Uint, WGPUTextureFormat_RGBA8Sint, WGPUTextureFormat_BGRA8Unorm,
			WGPUTextureFormat_R16Unorm, WGPUTextureFormat_R16Snorm, WGPUTextureFormat_R16Uint, WGPUTextureFormat_R16Sint, WGPUTextureFormat_R16Float,
			WGPUTextureFormat_RG16Unorm, WGPUTextureFormat_RG16Snorm, WGPUTextureFormat_RG16Uint, WGPUTextureFormat_RG16Sint, WGPUTextureFormat_RG16Float,
			WGPUTextureFormat_RGBA16Unorm, WGPUTextureFormat_RGBA16Snorm, WGPUTextureFormat_RGBA16Uint, WGPUTextureFormat_RGBA16Sint, WGPUTextureFormat_RGBA16Float,
			WGPUTextureFormat_R32Uint, WGPUTextureFormat_R32Sint, WGPUTextureFormat_R32Float,
			WGPUTextureFormat_RG32Uint, WGPUTextureFormat_RG32Sint, WGPUTextureFormat_RG32Float,
			WGPUTextureFormat_RGBA32Uint, WGPUTextureFormat_RGBA32Sint, WGPUTextureFormat_RGBA32Float,
			WGPUTextureFormat_RGB10A2Unorm, WGPUTextureFormat_RGB10A2Uint, WGPUTextureFormat_RG11B10Ufloat,
		};
		static_assert(UE_ARRAY_COUNT(Formats) == int32(EWebTexelFormat::Num));
		return uint8(Texel) < uint8(EWebTexelFormat::Num) ? Formats[uint8(Texel)] : WGPUTextureFormat_Undefined;
	}

	EWebTextureSampleType GetNaturalSampleType(WGPUTextureFormat Format, bool bStencilAspect)
	{
		if (bStencilAspect)
		{
			return EWebTextureSampleType::Uint;
		}
		switch (Format)
		{
		case WGPUTextureFormat_Depth16Unorm:
		case WGPUTextureFormat_Depth24Plus:
		case WGPUTextureFormat_Depth24PlusStencil8:
		case WGPUTextureFormat_Depth32Float:
		case WGPUTextureFormat_Depth32FloatStencil8:
			return EWebTextureSampleType::Depth;
		case WGPUTextureFormat_R8Uint: case WGPUTextureFormat_RG8Uint: case WGPUTextureFormat_RGBA8Uint:
		case WGPUTextureFormat_R16Uint: case WGPUTextureFormat_RG16Uint: case WGPUTextureFormat_RGBA16Uint:
		case WGPUTextureFormat_R32Uint: case WGPUTextureFormat_RG32Uint: case WGPUTextureFormat_RGBA32Uint:
		case WGPUTextureFormat_RGB10A2Uint:
			return EWebTextureSampleType::Uint;
		case WGPUTextureFormat_R8Sint: case WGPUTextureFormat_RG8Sint: case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_R16Sint: case WGPUTextureFormat_RG16Sint: case WGPUTextureFormat_RGBA16Sint:
		case WGPUTextureFormat_R32Sint: case WGPUTextureFormat_RG32Sint: case WGPUTextureFormat_RGBA32Sint:
			return EWebTextureSampleType::Sint;
		case WGPUTextureFormat_R32Float: case WGPUTextureFormat_RG32Float: case WGPUTextureFormat_RGBA32Float:
			return GFormats[PF_R32_FLOAT].SampleType;
		case WGPUTextureFormat_R16Unorm: case WGPUTextureFormat_RG16Unorm: case WGPUTextureFormat_RGBA16Unorm:
		case WGPUTextureFormat_R16Snorm: case WGPUTextureFormat_RG16Snorm: case WGPUTextureFormat_RGBA16Snorm:
			return EWebTextureSampleType::UnfilterableFloat;
		default:
			return EWebTextureSampleType::Float;
		}
	}

	bool SkipDepth24PlusBufferCopy(WGPUTextureFormat Format)
	{
		if (Format != WGPUTextureFormat_Depth24Plus && Format != WGPUTextureFormat_Depth24PlusStencil8)
		{
			return false;
		}

		static std::atomic<bool> bLogged = false;
		UE_CLOGF(!bLogged.exchange(true), LogWebRHI, Warning, "Skipping a depth24plus copy to or from a buffer, which WebGPU cannot do");
		return true;
	}

	bool IsBlendable(WGPUTextureFormat Format, const FWebRHIDevice& Device)
	{
		const FFormatCaps Caps = GetCaps(Format, Device.Features);
		return Caps.bSupported && Caps.bBlendable;
	}

	uint32 GetBytesPerBlock(WGPUTextureFormat Format)
	{
		switch (Format)
		{
		case WGPUTextureFormat_R8Unorm: case WGPUTextureFormat_R8Snorm: case WGPUTextureFormat_R8Uint: case WGPUTextureFormat_R8Sint:
		case WGPUTextureFormat_Stencil8:
			return 1;
		case WGPUTextureFormat_R16Unorm: case WGPUTextureFormat_R16Snorm: case WGPUTextureFormat_R16Uint: case WGPUTextureFormat_R16Sint: case WGPUTextureFormat_R16Float:
		case WGPUTextureFormat_RG8Unorm: case WGPUTextureFormat_RG8Snorm: case WGPUTextureFormat_RG8Uint: case WGPUTextureFormat_RG8Sint:
		case WGPUTextureFormat_Depth16Unorm:
			return 2;
		case WGPUTextureFormat_RG16Unorm: case WGPUTextureFormat_RG16Snorm: case WGPUTextureFormat_RG16Uint: case WGPUTextureFormat_RG16Sint: case WGPUTextureFormat_RG16Float:
		case WGPUTextureFormat_R32Float: case WGPUTextureFormat_R32Uint: case WGPUTextureFormat_R32Sint:
		case WGPUTextureFormat_RGBA8Unorm: case WGPUTextureFormat_RGBA8UnormSrgb: case WGPUTextureFormat_RGBA8Snorm: case WGPUTextureFormat_RGBA8Uint: case WGPUTextureFormat_RGBA8Sint:
		case WGPUTextureFormat_BGRA8Unorm: case WGPUTextureFormat_BGRA8UnormSrgb:
		case WGPUTextureFormat_RGB10A2Uint: case WGPUTextureFormat_RGB10A2Unorm: case WGPUTextureFormat_RG11B10Ufloat: case WGPUTextureFormat_RGB9E5Ufloat:
		case WGPUTextureFormat_Depth32Float: case WGPUTextureFormat_Depth24Plus: case WGPUTextureFormat_Depth24PlusStencil8: case WGPUTextureFormat_Depth32FloatStencil8:
			return 4;
		case WGPUTextureFormat_RG32Float: case WGPUTextureFormat_RG32Uint: case WGPUTextureFormat_RG32Sint:
		case WGPUTextureFormat_RGBA16Unorm: case WGPUTextureFormat_RGBA16Snorm: case WGPUTextureFormat_RGBA16Uint: case WGPUTextureFormat_RGBA16Sint: case WGPUTextureFormat_RGBA16Float:
		case WGPUTextureFormat_BC1RGBAUnorm: case WGPUTextureFormat_BC1RGBAUnormSrgb: case WGPUTextureFormat_BC4RUnorm: case WGPUTextureFormat_BC4RSnorm:
		case WGPUTextureFormat_ETC2RGB8Unorm: case WGPUTextureFormat_ETC2RGB8UnormSrgb: case WGPUTextureFormat_EACR11Unorm: case WGPUTextureFormat_EACR11Snorm:
			return 8;
		case WGPUTextureFormat_RGBA32Float: case WGPUTextureFormat_RGBA32Uint: case WGPUTextureFormat_RGBA32Sint:
			return 16;
		default:
			return 16;
		}
	}

	FIntPoint GetBlockSize(WGPUTextureFormat Format)
	{
		switch (Format)
		{
		case WGPUTextureFormat_ASTC6x6Unorm: case WGPUTextureFormat_ASTC6x6UnormSrgb: return FIntPoint(6, 6);
		case WGPUTextureFormat_ASTC8x8Unorm: case WGPUTextureFormat_ASTC8x8UnormSrgb: return FIntPoint(8, 8);
		case WGPUTextureFormat_ASTC10x10Unorm: case WGPUTextureFormat_ASTC10x10UnormSrgb: return FIntPoint(10, 10);
		case WGPUTextureFormat_ASTC12x12Unorm: case WGPUTextureFormat_ASTC12x12UnormSrgb: return FIntPoint(12, 12);
		default:
			if ((Format >= WGPUTextureFormat_BC1RGBAUnorm && Format <= WGPUTextureFormat_ASTC12x12UnormSrgb))
			{
				return FIntPoint(4, 4);
			}
			return FIntPoint(1, 1);
		}
	}

	void InitPixelFormats(const FWebRHIDevice& Device)
	{
		const FWebRHIFeatures& Features = Device.Features;

		for (int32 Index = 0; Index < PF_MAX; ++Index)
		{
			GFormats[Index] = FWebFormatInfo();
			GPixelFormats[Index].Supported = false;
			GPixelFormats[Index].PlatformFormat = 0;
			GPixelFormats[Index].Capabilities = EPixelFormatCapabilities::None;
		}

		for (const FFormatDef& Def : GDefs)
		{
			FWebFormatInfo& Info = GFormats[Def.Pixel];
			Info.Format = Def.Format;
			Info.SrgbFormat = Def.Srgb;
			if ((Def.Pixel == PF_DepthStencil || Def.Pixel == PF_X24_G8) && Features.bDepth32FloatStencil8)
			{
				Info.Format = WGPUTextureFormat_Depth32FloatStencil8;
			}

			const FFormatCaps Caps = GetCaps(Info.Format, Features);
			Info.bDepth = Def.Kind == EKind::Depth;
			Info.bStencil = Info.Format == WGPUTextureFormat_Depth24PlusStencil8 || Info.Format == WGPUTextureFormat_Depth32FloatStencil8;
			Info.bCompressed = Def.Kind == EKind::Compressed;
			Info.bRenderable = Caps.bSupported && Caps.bRenderable;
			Info.bBlendable = Caps.bSupported && Caps.bBlendable;
			Info.bStorage = Caps.bSupported && Caps.bStorage;
			Info.bReadWriteStorage = Caps.bSupported && Caps.bReadWriteStorage;
			Info.Texel = Info.bStorage ? GetTexelFormat(Info.Format) : EWebTexelFormat::Unknown;
			if (Def.Pixel == PF_X24_G8)
			{
				Info.SampleType = EWebTextureSampleType::Uint;
			}
			else if (Info.bDepth)
			{
				Info.SampleType = EWebTextureSampleType::Depth;
			}
			else if (Def.Kind == EKind::Uint)
			{
				Info.SampleType = EWebTextureSampleType::Uint;
			}
			else if (Def.Kind == EKind::Sint)
			{
				Info.SampleType = EWebTextureSampleType::Sint;
			}
			else
			{
				Info.SampleType = Caps.bFilterable ? EWebTextureSampleType::Float : EWebTextureSampleType::UnfilterableFloat;
			}

			if (Def.NumComponents > 0 && Def.Kind != EKind::Compressed && Def.Kind != EKind::Depth)
			{
				if (Def.ComponentBits > 0)
				{
					Info.TypedBufferCode = MakeTypedBufferFormat(Def.NumComponents, ToTypedSize(Def.ComponentBits), ToTypedKind(Def.Kind), Def.bBGRA);
					Info.TypedBufferStride = Def.NumComponents * Def.ComponentBits / 8;
					Info.bTypedBufferStore = Def.ComponentBits == 32;
				}
				else if (Def.Pixel == PF_A2B10G10R10)
				{
					Info.TypedBufferCode = MakeTypedBufferFormat(4, EWebTypedBufferComponentSize::Packed1010102, EWebTypedBufferComponentKind::Unorm);
					Info.TypedBufferStride = 4;
					Info.bTypedBufferStore = true;
				}
			}

			FPixelFormatInfo& Pixel = GPixelFormats[Def.Pixel];
			const bool bTextureSupported = Caps.bSupported && Info.Format != WGPUTextureFormat_Undefined;
			const bool bBufferOnly = Info.Format == WGPUTextureFormat_Undefined && Info.TypedBufferCode != 0;
			Pixel.Supported = bTextureSupported || bBufferOnly;
			Pixel.PlatformFormat = uint32(Info.Format);
			if (Info.Format == WGPUTextureFormat_Depth16Unorm)
			{
				Pixel.BlockBytes = 2;
			}
			else if (Info.Format == WGPUTextureFormat_Depth32FloatStencil8)
			{
				Pixel.BlockBytes = 5;
			}

			if (Def.Pixel == PF_DepthStencil)
			{
				Pixel.bIs24BitUnormDepthStencil = Info.Format == WGPUTextureFormat_Depth24PlusStencil8;
			}

			EPixelFormatCapabilities Capabilities = EPixelFormatCapabilities::None;
			if (bTextureSupported)
			{
				Capabilities |= EPixelFormatCapabilities::Texture2D | EPixelFormatCapabilities::TextureCube | EPixelFormatCapabilities::TextureMipmaps
					| EPixelFormatCapabilities::TextureLoad | EPixelFormatCapabilities::TextureSample | EPixelFormatCapabilities::TextureGather;
				if (!Info.bDepth)
				{
					Capabilities |= EPixelFormatCapabilities::Texture3D;
				}
				if (Info.SampleType == EWebTextureSampleType::Float)
				{
					Capabilities |= EPixelFormatCapabilities::TextureFilterable;
				}
				if (Info.bRenderable)
				{
					Capabilities |= Info.bDepth ? EPixelFormatCapabilities::DepthStencil : EPixelFormatCapabilities::RenderTarget;
				}
				if (Info.bBlendable)
				{
					Capabilities |= EPixelFormatCapabilities::TextureBlendable;
				}
				if (Info.bStorage)
				{
					Capabilities |= EPixelFormatCapabilities::UAV | EPixelFormatCapabilities::TextureStore | EPixelFormatCapabilities::TypedUAVStore;
					if (Info.bReadWriteStorage)
					{
						Capabilities |= EPixelFormatCapabilities::TypedUAVLoad;
					}
				}
			}
			if (Info.TypedBufferCode != 0)
			{
				Capabilities |= EPixelFormatCapabilities::Buffer | EPixelFormatCapabilities::BufferLoad | EPixelFormatCapabilities::VertexBuffer;
				if (Info.bTypedBufferStore)
				{
					Capabilities |= EPixelFormatCapabilities::BufferStore;
				}

				if ((Def.Kind == EKind::Uint || Def.Kind == EKind::Sint) && Def.ComponentBits == 32 && Def.NumComponents == 1)
				{
					Capabilities |= EPixelFormatCapabilities::BufferAtomics;
				}
			}
			if (Def.Pixel == PF_R16_UINT || Def.Pixel == PF_R32_UINT)
			{
				Capabilities |= EPixelFormatCapabilities::IndexBuffer;
			}
			if (Info.bCompressed)
			{
				Capabilities &= ~EPixelFormatCapabilities::TextureGather;
				if (!Caps.bVolume)
				{
					Capabilities &= ~EPixelFormatCapabilities::Texture3D;
				}
			}
			Pixel.Capabilities = Capabilities;
		}
	}

	const FWebFormatInfo& GetFormatInfo(EPixelFormat Format)
	{
		return GFormats[Format];
	}

	WGPUTextureFormat GetTextureFormat(EPixelFormat Format, bool bSRGB)
	{
		const FWebFormatInfo& Info = GFormats[Format];
		return bSRGB && Info.SrgbFormat != WGPUTextureFormat_Undefined ? Info.SrgbFormat : Info.Format;
	}

	WGPUVertexFormat GetVertexFormat(EVertexElementType Type)
	{
		switch (Type)
		{
		case VET_Float1: return WGPUVertexFormat_Float32;
		case VET_Float2: return WGPUVertexFormat_Float32x2;
		case VET_Float3: return WGPUVertexFormat_Float32x3;
		case VET_Float4: return WGPUVertexFormat_Float32x4;
		case VET_PackedNormal: return WGPUVertexFormat_Snorm8x4;
		case VET_UByte4: return WGPUVertexFormat_Uint8x4;
		case VET_UByte4N: return WGPUVertexFormat_Unorm8x4;
		case VET_Color: return WGPUVertexFormat_Unorm8x4BGRA;
		case VET_Short2: return WGPUVertexFormat_Sint16x2;
		case VET_Short4: return WGPUVertexFormat_Sint16x4;
		case VET_Short2N: return WGPUVertexFormat_Snorm16x2;
		case VET_Half2: return WGPUVertexFormat_Float16x2;
		case VET_Half4: return WGPUVertexFormat_Float16x4;
		case VET_Short4N: return WGPUVertexFormat_Snorm16x4;
		case VET_UShort2: return WGPUVertexFormat_Uint16x2;
		case VET_UShort4: return WGPUVertexFormat_Uint16x4;
		case VET_UShort2N: return WGPUVertexFormat_Unorm16x2;
		case VET_UShort4N: return WGPUVertexFormat_Unorm16x4;
		case VET_URGB10A2N: return WGPUVertexFormat_Unorm10_10_10_2;
		case VET_UInt: return WGPUVertexFormat_Uint32;
		case VET_UInt2: return WGPUVertexFormat_Uint32x2;
		default: return WGPUVertexFormat(0);
		}
	}

	template <typename T>
	static void AppendValue(TArray<uint8, TInlineAllocator<16>>& Out, T Value)
	{
		Out.Append(reinterpret_cast<const uint8*>(&Value), sizeof(T));
	}

	bool EncodeTexel(EPixelFormat Format, const FVector4f& FloatValue, const FUintVector4& UintValue, bool bFloat, TArray<uint8, TInlineAllocator<16>>& OutTexel)
	{
		OutTexel.Reset();
		const FWebFormatInfo& Info = GFormats[Format];
		const FFormatDef* Def = nullptr;
		for (const FFormatDef& Candidate : GDefs)
		{
			if (Candidate.Pixel == Format)
			{
				Def = &Candidate;
				break;
			}
		}
		if (!Def || Def->Kind == EKind::Compressed || Def->Kind == EKind::Depth)
		{
			return false;
		}

		const float Floats[4] = { FloatValue.X, FloatValue.Y, FloatValue.Z, FloatValue.W };
		const uint32 Uints[4] = { UintValue.X, UintValue.Y, UintValue.Z, UintValue.W };
		auto FloatOf = [&](int32 C) { return bFloat ? Floats[C] : float(Uints[C]); };
		auto UintOf = [&](int32 C) { return bFloat ? uint32(Floats[C]) : Uints[C]; };

		if (Def->Pixel == PF_A2B10G10R10)
		{
			auto Unorm = [&](int32 C, uint32 Max) { return bFloat ? uint32(FMath::RoundToInt(FMath::Clamp(Floats[C], 0.0f, 1.0f) * Max)) : FMath::Min(Uints[C], Max); };
			AppendValue<uint32>(OutTexel, Unorm(0, 1023) | (Unorm(1, 1023) << 10) | (Unorm(2, 1023) << 20) | (Unorm(3, 3) << 30));
			return true;
		}
		if (Def->Format == WGPUTextureFormat_RG11B10Ufloat)
		{
			FFloat3Packed Packed(FLinearColor(FloatOf(0), FloatOf(1), FloatOf(2), 0.0f));
			AppendValue<uint32>(OutTexel, Packed.v);
			return true;
		}
		if (Def->Format == WGPUTextureFormat_RGB9E5Ufloat || Def->ComponentBits == 0)
		{
			return false;
		}

		for (uint32 Component = 0; Component < Def->NumComponents; ++Component)
		{
			const int32 C = Def->bBGRA ? (Component == 0 ? 2 : (Component == 2 ? 0 : int32(Component))) : int32(Component);
			switch (Def->Kind)
			{
			case EKind::Float:
				if (Def->ComponentBits == 16)
				{
					FFloat16 Half;
					Half.Set(FloatOf(C));
					AppendValue<uint16>(OutTexel, Half.Encoded);
				}
				else
				{
					AppendValue<float>(OutTexel, FloatOf(C));
				}
				break;
			case EKind::Unorm:
			{
				const uint32 Max = (1u << Def->ComponentBits) - 1u;
				const uint32 Value = bFloat ? uint32(FMath::RoundToInt(FMath::Clamp(Floats[C], 0.0f, 1.0f) * float(Max))) : FMath::Min(Uints[C], Max);
				Def->ComponentBits == 8 ? AppendValue<uint8>(OutTexel, uint8(Value)) : AppendValue<uint16>(OutTexel, uint16(Value));
				break;
			}
			case EKind::Snorm:
			{
				const int32 Max = (1 << (Def->ComponentBits - 1)) - 1;
				const int32 Value = bFloat ? FMath::RoundToInt(FMath::Clamp(Floats[C], -1.0f, 1.0f) * float(Max)) : int32(Uints[C]);
				Def->ComponentBits == 8 ? AppendValue<int8>(OutTexel, int8(Value)) : AppendValue<int16>(OutTexel, int16(Value));
				break;
			}
			case EKind::Uint:
			case EKind::Sint:
			{
				uint32 Value = UintOf(C);
				if (Def->ComponentBits < 32)
				{
					if (Def->Kind == EKind::Uint)
					{
						Value = FMath::Min(Value, (1u << Def->ComponentBits) - 1u);
					}
					else
					{
						const int32 Max = (1 << (Def->ComponentBits - 1)) - 1;
						Value = uint32(FMath::Clamp(int32(Value), -Max - 1, Max));
					}
				}
				if (Def->ComponentBits == 8)
				{
					AppendValue<uint8>(OutTexel, uint8(Value));
				}
				else if (Def->ComponentBits == 16)
				{
					AppendValue<uint16>(OutTexel, uint16(Value));
				}
				else
				{
					AppendValue<uint32>(OutTexel, Value);
				}
				break;
			}
			default:
				return false;
			}
		}
		return true;
	}
}
