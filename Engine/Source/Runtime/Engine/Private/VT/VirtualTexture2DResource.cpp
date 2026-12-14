// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TextureResource.h"

#include "DeviceProfiles/DeviceProfile.h"
#include "DeviceProfiles/DeviceProfileManager.h"
#include "Engine/Texture2D.h"
#include "Engine/TextureLODSettingsForTexture.h"
#include "EngineLogs.h"
#include "EngineModule.h"
#include "EngineUtils.h"
#include "HAL/LowLevelMemStats.h"
#include "ProfilingDebugging/AssetMetadataTrace.h"
#include "RenderGraphBuilder.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "TextureCompiler.h"
#include "UObject/Package.h"
#include "VT/UploadingVirtualTexture.h"
#include "VT/VirtualTextureBuiltData.h"
#include "VT/VirtualTextureScalability.h"
#include "VirtualTextureEnum.h"

FVirtualTexture2DResource::FVirtualTexture2DResource()
{
	//NOTE: Empty constructor for use with media textures (which do not derive from UTexture2D).

	// Initialize the shader platform so the resource is re-created on preview platform changes.
	SetShaderPlatformToPending();

	VirtualTextureStreamingPriority = EVTProducerPriority::Normal;
}

FVirtualTexture2DResource::FVirtualTexture2DResource(const UTexture2D* InOwner, FVirtualTextureBuiltData* InVTData, int32 InFirstMipToUse)
{
	check(InOwner);
	bSRGB = InOwner->SRGB;
	bGreyScaleFormat = UE::TextureDefines::ShouldUseGreyScaleEditorVisualization(InOwner->CompressionSettings);
	TextureReferenceRHI = InOwner->TextureReference.TextureReferenceRHI;

	TextureName = InOwner->GetFName();
	PackageName = InOwner->GetOutermost()->GetFName();
	FullNameHash = GetTypeHash(InOwner->GetName().ToLower());

	UTextureLODSettings* TextureLODSettings = UDeviceProfileManager::Get().GetActiveProfile()->GetTextureLODSettings();
	Filter = (ESamplerFilter)UE::TextureLODSettings::GetSamplerFilter(*TextureLODSettings, InOwner);
	AddressU = InOwner->AddressX == TA_Wrap ? AM_Wrap : (InOwner->AddressX == TA_Clamp ? AM_Clamp : AM_Mirror);
	AddressV = InOwner->AddressY == TA_Wrap ? AM_Wrap : (InOwner->AddressY == TA_Clamp ? AM_Clamp : AM_Mirror);

	TexCreateFlags = InOwner->SRGB ? ETextureCreateFlags::SRGB : ETextureCreateFlags::None;
	TexCreateFlags |= InOwner->bNotOfflineProcessed ? ETextureCreateFlags::None : ETextureCreateFlags::OfflineProcessed;
	TexCreateFlags |= InOwner->bNoTiling ? ETextureCreateFlags::NoTiling : ETextureCreateFlags::None;

	bSinglePhysicalSpace = InOwner->IsVirtualTexturedWithSinglePhysicalSpace();
	bRequiresSinglePhysicalPool = InOwner->IsVirtualTexturedWithSinglePhysicalPool();
	
	if (InOwner->bUseVirtualTextureStreamingPriority)
	{
		VirtualTextureStreamingPriority = InOwner->VirtualTextureStreamingPriority;
	}
	else
	{
		VirtualTextureStreamingPriority = TextureLODSettings->GetTextureLODGroup(InOwner->LODGroup).VirtualTextureStreamingPriority;
	}

	bTransparentFallback = TextureLODSettings->GetTextureLODGroup(InOwner->LODGroup).bVirtualTextureTransparentFallback;
	
	check(InVTData);
	VTData = InVTData;

	// Don't allow input mip bias to drop size below a single tile
	const uint32 SizeInTiles = FMath::Max(VTData->GetWidthInTiles(), VTData->GetHeightInTiles());
	const uint32 MaxMip = FMath::CeilLogTwo(SizeInTiles);
	FirstMipToUse = FMath::Min((int32)MaxMip, InFirstMipToUse);

	// Initialize the shader platform so the resource is re-created on preview platform changes.
	SetShaderPlatformToPending();
}

FVirtualTexture2DResource::~FVirtualTexture2DResource()
{
}

void FVirtualTexture2DResource::InitRHI(FRHICommandListBase& RHICmdList)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(FVirtualTexture2DResource::InitRHI);
	LLM_SCOPE_DYNAMIC_STAT_OBJECTPATH_FNAME(PackageName, ELLMTagSet::Assets);
	LLM_SCOPE_DYNAMIC_STAT_OBJECTPATH_FNAME(FRHITextureCreateDesc().GetTraceClassName(), ELLMTagSet::AssetClasses);
	UE_TRACE_METADATA_SCOPE_ASSET_FNAME(NAME_None, FRHITextureCreateDesc().GetTraceClassName(), PackageName);

	ResolvePendingTextureReference();

	uint32 MaxAnisotropy = 0;
	if (VirtualTextureScalability::IsAnisotropicFilteringEnabled())
	{
		// Limit HW MaxAnisotropy to avoid sampling outside VT borders
		MaxAnisotropy = FMath::Min<int32>(VirtualTextureScalability::GetMaxAnisotropy(), VTData->TileBorderSize);
	}

	// We always create a sampler state if we're attached to a texture. This is used to sample the cache texture during actual rendering and the miptails editor resource.
	// If we're not attached to a texture it likely means we're light maps which have sampling handled differently.
	FSamplerStateInitializerRHI SamplerStateInitializer
	(
		// This will ensure nearest/linear/trilinear which does matter when sampling both the cache and the miptail
		Filter,

		// This doesn't really matter when sampling the cache texture but it does when sampling the miptail texture
		AddressU,
		AddressV,
		AM_Wrap,

		// This doesn't really matter when sampling the cache texture (as it only has a level 0, so whatever the bias that is sampled) but it does when we sample miptail texture
		0, // VT currently ignores global mip bias ensure the miptail works the same -> UTexture2D::GetGlobalMipMapLODBias()
		MaxAnisotropy
	);

	if (MaxAnisotropy == 0u)
	{
		if (SamplerStateInitializer.Filter == SF_AnisotropicLinear || SamplerStateInitializer.Filter == SF_AnisotropicPoint)
		{
			SamplerStateInitializer.Filter = SF_Bilinear;
		}
	}

	SamplerStateRHI = GetOrCreateSamplerState(SamplerStateInitializer);

	const int32 MaxLevel = VTData->GetNumMips() - FirstMipToUse - 1;
	check(MaxLevel >= 0);

	FVTProducerDescription ProducerDesc;
	ProducerDesc.Name = TextureName;
	ProducerDesc.FullNameHash = FullNameHash;
	ProducerDesc.Dimensions = 2;
	ProducerDesc.TileSize = VTData->TileSize;
	ProducerDesc.TileBorderSize = VTData->TileBorderSize;
	ProducerDesc.BlockWidthInTiles = FMath::DivideAndRoundUp<uint32>(GetNumTilesX(), VTData->WidthInBlocks);
	ProducerDesc.BlockHeightInTiles = FMath::DivideAndRoundUp<uint32>(GetNumTilesY(), VTData->HeightInBlocks);
	ProducerDesc.WidthInBlocks = VTData->WidthInBlocks;
	ProducerDesc.HeightInBlocks = VTData->HeightInBlocks;
	ProducerDesc.DepthInTiles = 1u;
	ProducerDesc.MaxLevel = MaxLevel;
	ProducerDesc.NumTextureLayers = VTData->GetNumLayers();
	ProducerDesc.NumPhysicalGroups = bSinglePhysicalSpace ? 1 : VTData->GetNumLayers();
	for (uint32 LayerIndex = 0u; LayerIndex < VTData->GetNumLayers(); ++LayerIndex)
	{
		ProducerDesc.LayerFormat[LayerIndex] = VTData->LayerTypes[LayerIndex];
		ProducerDesc.LayerFallbackColor[LayerIndex] = bTransparentFallback ? FLinearColor::Transparent : VTData->LayerFallbackColors[LayerIndex];
		ProducerDesc.PhysicalGroupIndex[LayerIndex] = bSinglePhysicalSpace ? 0 : LayerIndex;
		ProducerDesc.bIsLayerSRGB[LayerIndex] = bSRGB;
	}
	ProducerDesc.bRequiresSinglePhysicalPool = bRequiresSinglePhysicalPool;
	ProducerDesc.Priority = VirtualTextureStreamingPriority;

	FUploadingVirtualTexture* VirtualTexture = new FUploadingVirtualTexture(ProducerDesc.Name, VTData, FirstMipToUse);
	ProducerHandle = GetRendererModule().RegisterVirtualTextureProducer(RHICmdList, ProducerDesc, VirtualTexture);

	// Only create the miptails mini-texture in-editor.
#if WITH_EDITOR
	InitializeEditorResources(RHICmdList, VirtualTexture);
#endif

	if (TextureRHI.IsValid())
	{
		TextureRHI->SetOwnerName(GetOwnerName());
	}
}

#if WITH_EDITOR
void FVirtualTexture2DResource::InitializeEditorResources(FRHICommandListBase& RHICmdList, IVirtualTexture* InVirtualTexture)
{
	// Create a texture resource for use when we try to access the VT as a regular texture.
	// This may happen for debugging or when we are in a preview mode that doesn't support VT.
	if (GIsEditor && !IsRunningCommandlet())
	{
		// Choose a mip level for the thumbnail texture to ensure proper size
		const uint32 MaxTargetSize = FMath::Min(1024u, GetMax2DTextureDimension());
		const uint32 TargetSize = FMath::Clamp(128u, GetTileSize(), MaxTargetSize);
		const uint32 MaxMipLevel = VTData->GetNumMips() - 1u;
		
		uint32 MipLevel = 0;
		uint32 MipWidth = GetSizeX();
		uint32 MipHeight = GetSizeY();
		while (((MipWidth > TargetSize && MipHeight > TargetSize) || MipWidth > MaxTargetSize || MipHeight > MaxTargetSize) && MipLevel < MaxMipLevel)
		{
			++MipLevel;
			MipWidth = FMath::DivideAndRoundUp(MipWidth, 2u);
			MipHeight = FMath::DivideAndRoundUp(MipHeight, 2u);
		}

		FString Name = TextureName.ToString();
		EPixelFormat PixelFormat = VTData->LayerTypes[0];

		FTextureRHIRef Texture2DRHI = nullptr;

		// We only handle the single layer case.
		bool bUseFallbackTexture = GetNumLayers() != 1;
		// If the VT texture is very skewed on one dimension so that other dimension is very small then we may have less than VT block size.
		bUseFallbackTexture |= IsBlockCompressedFormat(PixelFormat) && ((MipWidth % 4 != 0) || (MipHeight % 4 != 0));

		if (bUseFallbackTexture)
		{
			// Fallback to simple 1x1 texture of the fallback color.
			const FRHITextureCreateDesc TextureDesc =
				FRHITextureCreateDesc::Create2D(*Name, 1, 1, EPixelFormat::PF_B8G8R8A8)
				.AddFlags(TexCreateFlags)
				.SetInitActionInitializer();

			FRHITextureInitializer Initializer = RHICmdList.CreateTextureInitializer(TextureDesc);

			{
				FRHITextureSubresourceInitializer Subresource = Initializer.GetTexture2DSubresource(0);
				Subresource.WriteColor(VTData->LayerFallbackColors[0].ToFColor(true));
			}

			Texture2DRHI = Initializer.Finalize();
		}
		else
		{
			FRDGBuilder GraphBuilder(RHICmdList.GetAsImmediate());

			// We want to strip borders when compositing tiles since we're just laying out tiles in a regular texture.
			// But if we have block compressed formats with border not divisible by 4 then doing this will lead to an unaligned copy. We keep the small unwanted borders in that case.
			const bool bCopyUnwantedBordersForAlignment = (VTData->TileBorderSize % 4 != 0) && IsBlockCompressedFormat(PixelFormat);
			const uint32 MipScaleFactor = (1u << MipLevel);
			const uint32 MipWidthInTiles = FMath::DivideAndRoundUp(GetNumTilesX(), MipScaleFactor);
			const uint32 MipHeightInTiles = FMath::DivideAndRoundUp(GetNumTilesY(), MipScaleFactor);
			const uint32 TileSizeInPixels = bCopyUnwantedBordersForAlignment ? GetTileSize() + 2 * GetBorderSize() : GetTileSize();
			const uint32 LayerMask = 1u;			
			const ETextureCreateFlags RHITexCreateFlags = ETextureCreateFlags::ShaderResource | (this->TexCreateFlags & TexCreate_SRGB);

			// Get or create the target texture to composite tiles to.
			// First try reusing the current referenced texture.
			// We do that because swapping the referenced texture can be expensive if we are doing a recreate of all textures.
			if (FRHITexture* ReferencedTexture = TextureReferenceRHI->GetReferencedTexture())
			{
				FRHITextureDesc const& ExistingDesc = ReferencedTexture->GetDesc();
				if (ExistingDesc.Format == PixelFormat && ExistingDesc.GetSize() == FIntVector(MipWidthInTiles * TileSizeInPixels, MipHeightInTiles * TileSizeInPixels, 1) &&
					ExistingDesc.Flags == RHITexCreateFlags )
				{
					Texture2DRHI = ReferencedTexture;
				}
			}

			// If we can't reuse the referenced texture then create it.
			if (Texture2DRHI == nullptr)
			{
				const FRHITextureCreateDesc Desc =
					FRHITextureCreateDesc::Create2D(TEXT("VTEditorResource"), MipWidthInTiles * TileSizeInPixels, MipHeightInTiles * TileSizeInPixels, PixelFormat)
					.SetFlags(RHITexCreateFlags);

				Texture2DRHI = RHICmdList.CreateTexture(Desc);
			}
			
			TRefCountPtr<IPooledRenderTarget> PooledRenderTarget = CreateRenderTarget(Texture2DRHI, TEXT("VTEditorResource"));

			// Produce all the tiles.
			TArray<IVirtualTextureFinalizer*> Finalizers;

			for (uint32 TileY = 0u; TileY < MipHeightInTiles; ++TileY)
			{
				for (uint32 TileX = 0u; TileX < MipWidthInTiles; ++TileX)
				{
					const uint32 vAddress = FMath::MortonCode2(TileX) | (FMath::MortonCode2(TileY) << 1);
					const FVTRequestPageResult RequestResult = InVirtualTexture->RequestPageData(RHICmdList, ProducerHandle, LayerMask, MipLevel, vAddress, EVTRequestPagePriority::High);

					// High priority request should never be Saturated.
					// It's possible for status to be Invalid, if requesting data from a mip level that doesn't exist for the given producer (when using sparse UDIMs).
					// Technically we could try to handle this, by checking LocalMipBias, grabbing lower resolution tile, and resizing...but that would make this code much more complex for very little gain.
					if (VTRequestPageStatus_HasData(RequestResult.Status))
					{
						FVTProduceTargetLayer TargetLayer;
						TargetLayer.PooledRenderTarget = PooledRenderTarget;
						TargetLayer.pPageLocation = FIntVector(TileX, TileY, 0);

						IVirtualTextureFinalizer* Finalizer = InVirtualTexture->ProducePageData(
							RHICmdList,
							GMaxRHIFeatureLevel,
							bCopyUnwantedBordersForAlignment ? EVTProducePageFlags::None : EVTProducePageFlags::SkipPageBorders,
							ProducerHandle, LayerMask, MipLevel, vAddress,
							RequestResult.Handle,
							&TargetLayer);

						Finalizers.AddUnique(Finalizer);
					}
				}
			}

			for (IVirtualTextureFinalizer* Finalizer : Finalizers)
			{
				if (Finalizer)
				{
					Finalizer->Finalize(GraphBuilder);
				}
			}

			GraphBuilder.Execute();

			RHICmdList.BindDebugLabelName(Texture2DRHI, *Name);
		}

		TextureRHI = Texture2DRHI;
		
		// Only update texture reference if necessary.
		if (TextureRHI != TextureReferenceRHI->GetReferencedTexture())
		{
			RHICmdList.UpdateTextureReference(TextureReferenceRHI, TextureRHI);
		}
	}
}
#endif // WITH_EDITOR

void FVirtualTexture2DResource::ReleaseRHI()
{
	ReleaseAllocatedVT();

	GetRendererModule().ReleaseVirtualTextureProducer(ProducerHandle);
	ProducerHandle = FVirtualTextureProducerHandle();
}

class IAllocatedVirtualTexture* FVirtualTexture2DResource::AcquireAllocatedVT()
{
	check(IsInRenderingThread());
	if (!AllocatedVT)
	{
		FAllocatedVTDescription VTDesc;
		VTDesc.Dimensions = 2;
		VTDesc.TileSize = GetTileSize();
		VTDesc.TileBorderSize = GetBorderSize();
		VTDesc.NumTextureLayers = GetNumLayers();
		VTDesc.bShareDuplicateLayers = bSinglePhysicalSpace;

		for (uint32 LayerIndex = 0u; LayerIndex < VTDesc.NumTextureLayers; ++LayerIndex)
		{
			VTDesc.ProducerHandle[LayerIndex] = ProducerHandle; // use the same producer for each layer
			VTDesc.ProducerLayerIndex[LayerIndex] = LayerIndex;
		}
		AllocatedVT = GetRendererModule().AllocateVirtualTexture(VTDesc);
	}
	return AllocatedVT;
}

void FVirtualTexture2DResource::ReleaseAllocatedVT()
{
	if (AllocatedVT)
	{
		GetRendererModule().DestroyVirtualTexture(AllocatedVT);
		AllocatedVT = nullptr;
	}
}

uint32 FVirtualTexture2DResource::GetSizeX() const
{
	return FMath::Max(VTData->Width >> FirstMipToUse, 1u);
}

uint32 FVirtualTexture2DResource::GetSizeY() const
{
	return FMath::Max(VTData->Height >> FirstMipToUse, 1u);
}

EPixelFormat FVirtualTexture2DResource::GetFormat(uint32 LayerIndex) const
{
	return VTData->LayerTypes[LayerIndex];
}

FIntPoint FVirtualTexture2DResource::GetSizeInBlocks() const
{
	return FIntPoint(VTData->WidthInBlocks, VTData->HeightInBlocks);
}

uint32 FVirtualTexture2DResource::GetNumTilesX() const
{
	return FMath::Max(VTData->GetWidthInTiles() >> FirstMipToUse, 1u);
}

uint32 FVirtualTexture2DResource::GetNumTilesY() const
{
	return FMath::Max(VTData->GetHeightInTiles() >> FirstMipToUse, 1u);
}

uint32 FVirtualTexture2DResource::GetBorderSize() const
{
	return VTData->TileBorderSize;
}

uint32 FVirtualTexture2DResource::GetNumMips() const
{
	ensure((int32)VTData->GetNumMips() > FirstMipToUse);
	return VTData->GetNumMips() - FirstMipToUse;
}

uint32 FVirtualTexture2DResource::GetNumLayers() const
{
	return VTData->GetNumLayers();
}

uint32 FVirtualTexture2DResource::GetTileSize() const
{
	return VTData->TileSize;
}

uint32 FVirtualTexture2DResource::GetAllocatedvAddress() const
{
	if (AllocatedVT)
	{
		return AllocatedVT->GetVirtualAddress();
	}
	return ~0;
}

FIntPoint FVirtualTexture2DResource::GetPhysicalTextureSize(uint32 LayerIndex) const
{
	if (AllocatedVT)
	{
		const uint32 PhysicalTextureSize = AllocatedVT->GetPhysicalTextureSize(LayerIndex);
		return FIntPoint(PhysicalTextureSize, PhysicalTextureSize);
	}
	return FIntPoint(0, 0);
}
