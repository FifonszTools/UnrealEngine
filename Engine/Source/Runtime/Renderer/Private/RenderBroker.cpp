// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RenderBroker.h"

#include "CommonRenderResources.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "GlobalShader.h"
#include "PixelShaderUtils.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "RHIStaticStates.h"
#include "RenderResponseReadback.h"
#include "SceneRendering.h"
#include "ScreenPass.h"
#include "ShaderParameterStruct.h"

#define LOCTEXT_NAMESPACE "RenderBroker"

static bool IsDepthTexture(const FRDGTextureDesc& Desc)
{
	return EnumHasAnyFlags(Desc.Flags, TexCreate_DepthStencilTargetable);
}

class FRenderResponseResampleCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRenderResponseResampleCS);
	SHADER_USE_PARAMETER_STRUCT(FRenderResponseResampleCS, FGlobalShader);

	/** How the texels are read and written, see VALUE_TYPE in RenderResponseResample.usf. */
	enum class EValueType : uint8
	{
		Float,
		Uint,
		Int,
		MAX
	};

	/** How the source is read, see SOURCE_TYPE in RenderResponseResample.usf. */
	enum class ESourceType : uint8
	{
		Texture2D,
		Multisampled,
		/** A slice of an array or cube, viewed as a one-slice Texture2DArray. */
		ArraySlice,
		MAX
	};

	class FValueType : SHADER_PERMUTATION_INT("VALUE_TYPE", int32(EValueType::MAX));
	class FSourceType : SHADER_PERMUTATION_INT("SOURCE_TYPE", int32(ESourceType::MAX));
	using FPermutationDomain = TShaderPermutationDomain<FValueType, FSourceType>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D, SourceTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2DMS, SourceTextureMS)
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray, SourceTextureArray)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D, OutputTexture)
		SHADER_PARAMETER(FIntPoint, SourceMin)
		SHADER_PARAMETER(FIntPoint, SourceSize)
		SHADER_PARAMETER(FIntPoint, OutputMin)
		SHADER_PARAMETER(FIntPoint, OutputSize)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		SetTypeDefines(OutEnvironment);
	}

	/** The values VALUE_TYPE and SOURCE_TYPE are compared against in RenderResponseResample.usf. */
	static void SetTypeDefines(FShaderCompilerEnvironment& OutEnvironment)
	{
		OutEnvironment.SetDefine(TEXT("VALUE_TYPE_FLOAT"), int32(EValueType::Float));
		OutEnvironment.SetDefine(TEXT("VALUE_TYPE_UINT"), int32(EValueType::Uint));
		OutEnvironment.SetDefine(TEXT("VALUE_TYPE_INT"), int32(EValueType::Int));
		OutEnvironment.SetDefine(TEXT("SOURCE_TYPE_TEXTURE2D"), int32(ESourceType::Texture2D));
		OutEnvironment.SetDefine(TEXT("SOURCE_TYPE_MULTISAMPLED"), int32(ESourceType::Multisampled));
		OutEnvironment.SetDefine(TEXT("SOURCE_TYPE_ARRAY_SLICE"), int32(ESourceType::ArraySlice));
	}

	/** How shaders read and write the texture: depth reads as float. */
	static EValueType GetValueType(const FRDGTextureDesc& Desc)
	{
		if (IsDepthTexture(Desc) || !IsInteger(Desc.Format))
		{
			return EValueType::Float;
		}

		switch (Desc.Format)
		{
		case PF_R32_SINT:
		case PF_R16_SINT:
		case PF_R16G16B16A16_SINT:
		case PF_R32G32B32_SINT:
		case PF_R8_SINT:
		case PF_R16G16_SINT:
			return EValueType::Int;
		default:
			return EValueType::Uint;
		}
	}

	/** Whether the resample shader can load the texels of a texture, so it can be resampled at all. */
	static bool CanResample(const FRDGTextureDesc& Desc)
	{
		return Desc.Format != PF_R64_UINT && (IsDepthTexture(Desc) || UE::PixelFormat::HasCapabilities(Desc.Format, EPixelFormatCapabilities::TextureLoad));
	}
};

IMPLEMENT_GLOBAL_SHADER(FRenderResponseResampleCS, "/Engine/Private/RenderResponseResample.usf", "MainCS", SF_Compute);

/** The raster resample of float array and cube slices, which FCopyRectSrvPS can't read: it only takes a Texture2D. */
class FRenderResponseResampleArrayPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRenderResponseResampleArrayPS);
	SHADER_USE_PARAMETER_STRUCT(FRenderResponseResampleArrayPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2DArray, SourceTextureArray)
		SHADER_PARAMETER(FIntPoint, SourceMin)
		SHADER_PARAMETER(FIntPoint, SourceSize)
		SHADER_PARAMETER(FIntPoint, OutputMin)
		SHADER_PARAMETER(FIntPoint, OutputSize)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		FRenderResponseResampleCS::SetTypeDefines(OutEnvironment);
		OutEnvironment.SetDefine(TEXT("VALUE_TYPE"), int32(FRenderResponseResampleCS::EValueType::Float));
		OutEnvironment.SetDefine(TEXT("SOURCE_TYPE"), int32(FRenderResponseResampleCS::ESourceType::ArraySlice));
	}
};

IMPLEMENT_GLOBAL_SHADER(FRenderResponseResampleArrayPS, "/Engine/Private/RenderResponseResample.usf", "MainPS", SF_Pixel);

namespace UE::Renderer::Requests
{
	FBroker& FBroker::Get(const FSceneView& View)
	{
		check(View.Family && View.Family->bIsViewFamilyInfo);
		return *static_cast<FSceneRenderer*>(View.Family->GetSceneRenderer())->RenderBroker;
	}

	FBroker::FBroker(const FSceneViewFamily& InViewFamily)
		: ViewFamily(InViewFamily)
	{
		for (const TSharedRef<const FRequest>& Request : ViewFamily.RenderRequests)
		{
			// Requests for other render contexts are left to renders of those contexts. The same request may be added twice,
			// e.g. by two extensions; it is answered once.
			if (Request->Context == ViewFamily.RenderContext)
			{
				AddSlot(Request);
			}
		}

		OfferedRequests.Reserve(Slots.Num());
	}

	void FBroker::AddRequest(const TSharedRef<const FRequest>& Request)
	{
		check(IsInRenderingThread());

		// Offer returns views into OfferedRequests, which must not reallocate once anything is offered.
		if (!ensureMsgf(OfferedRequests.IsEmpty() && !bFinished, TEXT("Render request for %s is added after endpoints were offered."), *Request->Endpoint.ToString()))
		{
			return;
		}

		AddSlot(Request);
		OfferedRequests.Reserve(Slots.Num());
	}

	void FBroker::AddSlot(const TSharedRef<const FRequest>& Request)
	{
		if (!FindSlot(*Request))
		{
			SlotsByEndpoint.FindOrAdd(Request->Endpoint).Add(Slots.Num());
			Slots.Emplace(Request);
		}
	}

	FBroker::FSlot* FBroker::FindSlot(const FRequest& Request)
	{
		return Slots.FindByPredicate([&Request](const FSlot& Slot) { return &Slot.Request.Get() == &Request; });
	}

	bool FBroker::TakePoolEntry(FSlot& Slot)
	{
		const FRequest& Request = *Slot.Request;
		// Without a pool, the request is only answered in the graph and needs no entry.
		if (Slot.bHasPoolEntry || !Private::HasResponsePool(Request))
		{
			return true;
		}

		TOptional<FResponse> Entry = Private::TakePoolEntry(Request);
		if (!Entry)
		{
			return false;
		}

		ensureMsgf(Entry->Buffers.IsEmpty(), TEXT("The response pool of a %s request holds buffers. Client-provided buffers are currently not (yet) supported."), *Request.Endpoint.ToString());
		Slot.PoolTextures = MoveTemp(Entry->Textures);
		Slot.bHasPoolEntry = true;
		return true;
	}

	FPendingResponse FBroker::MakePendingResponse(const FSlot& Slot) const
	{
		const FSlot& Served = Slot.ServedSlot != INDEX_NONE ? Slots[Slot.ServedSlot] : Slot;

		FPendingResponse Response;
		Response.FrameNumber = ViewFamily.FrameCounter;
		Response.PrimaryOutput = Slot.PrimaryOutput;
		Response.RequestParameters = Served.Request->Parameters;
		return Response;
	}

	void FBroker::FailSlot(FSlot& Slot, EResultCode ResultCode, FText Reason)
	{
		Slot.Response = MakePendingResponse(Slot);
		Slot.UsedPoolTextures.Empty();
		Slot.Response.ResultCode = ResultCode;
		Slot.Response.Reason = MoveTemp(Reason);
		Slot.State = ESlotState::Answered;
	}

	bool FBroker::ReserveOutput(FSlot& Slot, uint64 Bytes)
	{
		if (!Slot.Request->OutputBudget)
		{
			return true;
		}
		if (!Slot.OutputReservation)
		{
			Slot.OutputReservation = MakeShared<FOutputResourceReservation, ESPMode::ThreadSafe>(Slot.Request->OutputBudget.ToSharedRef());
		}
		// Charge responses independently, even when duplicate requests share an output.
		// Coalescing duplicate requests is separate from memory budgeting.
		FText Reason;
		if (!Slot.OutputReservation->TryAdd(Bytes, Reason))
		{
			// Failed responses still hold charges for earlier graph allocations.
			FailSlot(Slot, EResultCode::Unavailable, MoveTemp(Reason));
			return false;
		}
		return true;
	}

	bool FBroker::ReserveTexture(FSlot& Slot, const FRDGTextureDesc& Desc, FRDGTextureRef Texture)
	{
		if (!Slot.Request->OutputBudget || (Texture && Slot.ChargedMappedTextures.Contains(Texture)))
		{
			return true;
		}
		uint64 Bytes;
		if (!FOutputResourceBudget::EstimateTextureBytes(Desc, Bytes))
		{
			FailSlot(Slot, EResultCode::Unavailable, LOCTEXT("OutputEstimateInvalid", "The retained output allocation size cannot be estimated; waiting cannot admit this output."));
			return false;
		}
		return ReserveOutput(Slot, Bytes);
	}

	TConstArrayView<const FRequest*> FBroker::OfferEndpoint(const FSceneView& View, const FEndpointOffer& EndpointOffer, bool bOnlyFirst)
	{
		if (!ensureMsgf(!bFinished, TEXT("Render endpoint %s is offered after the render's requests were finished."), *EndpointOffer.EndpointName.ToString()))
		{
			return {};
		}

		const FName Endpoint = EndpointOffer.EndpointName;
		const uint32 EndpointHash = GetTypeHash(Endpoint);

#if UE_WITH_RENDER_ENDPOINT_DISCOVERY
		if (IsGatheringEndpoints())
		{
			bool bAlreadyOffered = false;
			OfferedEndpoints.AddByHash(EndpointHash, Endpoint, &bAlreadyOffered);
			if (!bAlreadyOffered)
			{
				Offers.Add(EndpointOffer);
			}
		}
#endif

		const TArray<int32, TInlineAllocator<1>>* EndpointSlots = SlotsByEndpoint.FindByHash(EndpointHash, Endpoint);
		if (!EndpointSlots)
		{
			return {};
		}

		const int32 ViewIndex = ViewFamily.Views.IndexOfByKey(&View);
		check(ViewIndex != INDEX_NONE);

		if (View.Family != &ViewFamily)
		{
			return {};
		}

		const int32 FirstOffered = OfferedRequests.Num();
		int32 ServedSlotIndex = INDEX_NONE;
		TArray<int32, TInlineAllocator<1>> EligibleSlots;
		for (const int32 SlotIndex : *EndpointSlots)
		{
			FSlot& Slot = Slots[SlotIndex];
			if (Slot.State != ESlotState::Pending || Slot.Request->ViewIndex != ViewIndex)
			{
				continue;
			}

			// Before anything can answer it, so every response returns a pool entry.
			if (!TakePoolEntry(Slot))
			{
				Slot.State = ESlotState::Skipped;
				continue;
			}

			if (Slot.Request->OutputBudget && (!Private::HasResponsePool(*Slot.Request) || !Slot.PoolTextures.IsEmpty()))
			{
				FailSlot(Slot, EResultCode::BadRequest, LOCTEXT("UnsupportedBudgetPool", "Retained output budgets require a nonempty default response pool without client-provided textures."));
				continue;
			}

			if (EndpointOffer.Access > Slot.Request->AcceptedAccess)
			{
				const UEnum* AccessEnum = StaticEnum<ERenderEndpointAccess>();
				FailSlot(Slot, EResultCode::NotFound, FText::Format(
					LOCTEXT("EndpointAccess", "{0} is a {1} endpoint, but the request only accepts {2} endpoints. See FRequest::AcceptedAccess."),
					FText::FromName(Endpoint),
					AccessEnum->GetDisplayNameTextByValue(int64(EndpointOffer.Access)),
					AccessEnum->GetDisplayNameTextByValue(int64(Slot.Request->AcceptedAccess))));
				continue;
			}

			const UScriptStruct* RequestParametersType = Slot.Request->Parameters.GetScriptStruct();
			const UScriptStruct* ParametersType = EndpointOffer.ParametersType;
			if (RequestParametersType && RequestParametersType != ParametersType)
			{
				FailSlot(Slot, EResultCode::BadRequest, FText::Format(
					LOCTEXT("ParametersMismatch", "{0} takes parameters of type {1}, but the request has {2}."),
					FText::FromName(Endpoint),
					ParametersType ? FText::FromString(ParametersType->GetName()) : LOCTEXT("NoParameters", "none"),
					FText::FromString(RequestParametersType->GetName())));
				continue;
			}

			Slot.PrimaryOutput = EndpointOffer.PrimaryOutput;

			if (bOnlyFirst)
			{
				EligibleSlots.Add(SlotIndex);
				// A budget rejection during mapping would prevent the producer from answering any of the waiting requests.
				if (ServedSlotIndex == INDEX_NONE || (!Slot.Request->OutputBudget && Slots[ServedSlotIndex].Request->OutputBudget))
				{
					ServedSlotIndex = SlotIndex;
				}
				continue;
			}

			OfferedRequests.Add(&Slot.Request.Get());
			Slot.State = ESlotState::Offered;
		}

		if (ServedSlotIndex != INDEX_NONE)
		{
			FSlot& ServedSlot = Slots[ServedSlotIndex];
			OfferedRequests.Add(&ServedSlot.Request.Get());
			ServedSlot.State = ESlotState::Offered;
			for (const int32 SlotIndex : EligibleSlots)
			{
				if (SlotIndex != ServedSlotIndex)
				{
					FSlot& Slot = Slots[SlotIndex];
					Slot.State = ESlotState::Limited;
					Slot.ServedSlot = ServedSlotIndex;
				}
			}
		}

		return TConstArrayView<const FRequest*>(OfferedRequests.GetData() + FirstOffered, OfferedRequests.Num() - FirstOffered);
	}

	namespace
	{
		/** Where MapTransform takes source pixels from and draws them. */
		struct FOutputMapping
		{
			/** The pixels of the source that are drawn. */
			FIntRect SourceRect;

			/** Where they are drawn: at the top-left of the viewport, clipped to it. */
			FIntRect DrawnRect;

			float Scale = 1.0f;

			bool NeedsResampling() const
			{
				return SourceRect.Size() != DrawnRect.Size();
			}
		};

		/**
		 * Maps the source region SourceViewRect into Viewport, which is the region to draw into, or empty for unbounded.
		 * bCanScale is false for formats that can only be copied. Returns false if the transform can't be applied: the crop
		 * or a bounded viewport selects no pixels on an axis, the scale limits are invalid, the format can't be scaled and the limits exclude 1, or an unbounded
		 * output would exceed the maximum texture size even at MinScale.
		 */
		bool MapTransform(const FOutputTransform& Transform, const FIntRect& SourceViewRect, const FIntRect& Viewport, bool bCanScale, FOutputMapping& OutMapping)
		{
			const float MinScale = Transform.MinScale;
			const float MaxScale = Transform.MaxScale;
			if (!(MinScale >= 0.0f && MaxScale > 0.0f && MinScale <= MaxScale))
			{
				return false;
			}

			// Crop
			const FBox2f& Crop = Transform.Crop;
			const FVector2f ViewSize(SourceViewRect.Size());
			FIntRect CropRect(
				SourceViewRect.Min + FIntPoint(FMath::RoundToInt32(Crop.Min.X * ViewSize.X), FMath::RoundToInt32(Crop.Min.Y * ViewSize.Y)),
				SourceViewRect.Min + FIntPoint(FMath::RoundToInt32(Crop.Max.X * ViewSize.X), FMath::RoundToInt32(Crop.Max.Y * ViewSize.Y)));
			CropRect.Clip(SourceViewRect);
			// FIntRect::IsEmpty only checks for both axes being zero.
			if (CropRect.Width() <= 0 || CropRect.Height() <= 0)
			{
				return false;
			}

			// An empty viewport is unbounded, but one with a single zero axis would draw nothing.
			const bool bBounded = !Viewport.IsEmpty();
			if (bBounded && (Viewport.Width() <= 0 || Viewport.Height() <= 0))
			{
				return false;
			}
			const FIntPoint CropSize = CropRect.Size();

			// Scale
			float Scale = MaxScale;
			if (bBounded)
			{
				const float FitScale = FMath::Min(float(Viewport.Width()) / float(CropSize.X), float(Viewport.Height()) / float(CropSize.Y));
				Scale = FMath::Clamp(FitScale, MinScale, MaxScale);
			}
			else
			{
				// The output is allocated at the drawn size, which must be a valid texture size.
				const float MaxDimension = float(GetMax2DTextureDimension());
				const float FitScale = FMath::Min(MaxDimension / float(CropSize.X), MaxDimension / float(CropSize.Y));
				if (FitScale < MinScale)
				{
					return false;
				}
				Scale = FMath::Min(Scale, FitScale);
			}

			if (!bCanScale)
			{
				if (MinScale > 1.0f || MaxScale < 1.0f)
				{
					return false;
				}
				Scale = 1.0f;
			}

			FIntPoint SourceSize = CropSize;
			FIntPoint DrawnSize(FMath::Max(FMath::RoundToInt32(CropSize.X * Scale), 1), FMath::Max(FMath::RoundToInt32(CropSize.Y * Scale), 1));
			if (!bBounded)
			{
				DrawnSize = DrawnSize.ComponentMin(FIntPoint(int32(GetMax2DTextureDimension())));
			}

			// Clipping drops whole source pixels, so the drawn pixels keep the exact scale and may fall short of the viewport.
			const auto ClipAxis = [Scale](int32 ViewportSize, int32 CropAxisSize, int32& InOutSourceSize, int32& InOutDrawnSize)
			{
				if (InOutDrawnSize > ViewportSize)
				{
					InOutSourceSize = FMath::Clamp(FMath::FloorToInt32(float(ViewportSize) / Scale + UE_KINDA_SMALL_NUMBER), 1, CropAxisSize);
					InOutDrawnSize = FMath::Min(ViewportSize, FMath::Max(FMath::RoundToInt32(InOutSourceSize * Scale), 1));
				}
			};

			if (bBounded)
			{
				ClipAxis(Viewport.Width(), CropSize.X, SourceSize.X, DrawnSize.X);
				ClipAxis(Viewport.Height(), CropSize.Y, SourceSize.Y, DrawnSize.Y);
			}

			OutMapping.SourceRect = FIntRect(CropRect.Min, CropRect.Min + SourceSize);
			OutMapping.DrawnRect = FIntRect(Viewport.Min, Viewport.Min + DrawnSize);
			OutMapping.Scale = Scale;
			return true;
		}

		/**
		 * How an output is written into its destination. ResampleRaster and ResampleCompute point sample identically; both also
		 * convert formats at 1:1.
		 */
		enum class EOutputPass : uint8
		{
			None,
			Copy,

			/** Supports destinations that are render targets but not UAVs, sRGB formats, formats without typed UAV store support on every platform. */
			ResampleRaster,

			/** Loads and stores texels of any type, so it covers integer, depth and multisampled sources. Needs SM5 and a typed UAV. */
			ResampleCompute,
		};

		/** The 2D subresource of a texture an output is read from. */
		struct FSourceSubresource
		{
			int32 MipIndex = 0;
			int32 Slice = 0;

			/** A slice of an array or cube, read through a one-slice Texture2DArray view. Slice counts faces for cubes. */
			bool bArraySlice = false;
		};

		/**
		 * Reads the subresource: as a Texture2D, or for array and cube slices, as a one-slice Texture2DArray. A Texture2D view
		 * can't select a slice: D3D12 ignores the array range of Texture2D views, and RDG rejects them for cubes.
		 */
		FRDGTextureSRVRef CreateSourceSRV(FRDGBuilder& GraphBuilder, FRDGTextureRef Texture, const FSourceSubresource& Subresource)
		{
			FRDGTextureSRVDesc SRVDesc = FRDGTextureSRVDesc::CreateForMipLevel(Texture, Subresource.MipIndex);
			if (Subresource.bArraySlice)
			{
				SRVDesc.FirstArraySlice = uint16(Subresource.Slice);
				SRVDesc.NumArraySlices = 1;
				SRVDesc.DimensionOverride = ETextureDimension::Texture2DArray;
			}
			return GraphBuilder.CreateSRV(SRVDesc);
		}

		/** Whether the compute pass can store into the destination. UAV stores don't encode sRGB. */
		bool CanStoreCompute(const FRDGTextureDesc& Destination, EShaderPlatform ShaderPlatform)
		{
			return IsFeatureLevelSupported(ShaderPlatform, ERHIFeatureLevel::SM5)
				&& EnumHasAnyFlags(Destination.Flags, TexCreate_UAV) && !EnumHasAnyFlags(Destination.Flags, TexCreate_SRGB)
				&& UE::PixelFormat::HasCapabilities(Destination.Format, EPixelFormatCapabilities::TypedUAVStore);
		}

		/**
		 * A raster pass, which samples and renders float data, when it can be used. Otherwise a copy, which needs matching formats and
		 * no resampling, or the compute pass, which loads and stores texels of any type but needs a UAV. Multisampled sources are
		 * point sampled by their first sample, in the compute pass only.
		 * Source describes the 2D subresource that is read.
		 */
		EOutputPass SelectOutputPass(const FRDGTextureDesc& Source, const FRDGTextureDesc& Destination, const FOutputMapping& Mapping, EShaderPlatform ShaderPlatform)
		{
			if (Destination.NumSamples > 1 || Source.Dimension != ETextureDimension::Texture2D || Destination.Dimension != ETextureDimension::Texture2D)
			{
				return EOutputPass::None;
			}

			const FRenderResponseResampleCS::EValueType ValueType = FRenderResponseResampleCS::GetValueType(Source);
			const bool bSameValueType = ValueType == FRenderResponseResampleCS::GetValueType(Destination) && !IsDepthTexture(Destination);
			// The compute pass reads the source through an SRV.
			const bool bCanLoad = FRenderResponseResampleCS::CanResample(Source) && EnumHasAnyFlags(Source.Flags, TexCreate_ShaderResource);

			if (Source.NumSamples > 1)
			{
				return bSameValueType && bCanLoad && CanStoreCompute(Destination, ShaderPlatform) ? EOutputPass::ResampleCompute : EOutputPass::None;
			}

			// Drawn rather than copied when possible: the source may not be a copy source, without its description saying so.
			// E.g. Vulkan swapchain images, which the view family texture can be, lack transfer source usage.
			if (bSameValueType && ValueType == FRenderResponseResampleCS::EValueType::Float && !IsDepthTexture(Source)
				&& EnumHasAnyFlags(Source.Flags, TexCreate_ShaderResource)
				&& UE::PixelFormat::HasCapabilities(Source.Format, EPixelFormatCapabilities::TextureSample)
				&& EnumHasAnyFlags(Destination.Flags, TexCreate_RenderTargetable))
			{
				return EOutputPass::ResampleRaster;
			}

			// Block compressed copies would need block aligned regions. Depth can only be copied as whole subresources, e.g. on D3D12.
			const bool bCopiesWholeSubresource = Mapping.SourceRect == FIntRect(FIntPoint::ZeroValue, Source.Extent)
				&& Mapping.DrawnRect == FIntRect(FIntPoint::ZeroValue, Destination.Extent);
			if (!Mapping.NeedsResampling() && Source.Format == Destination.Format && !IsBlockCompressedFormat(Source.Format)
				&& (!IsDepthTexture(Source) || bCopiesWholeSubresource))
			{
				return EOutputPass::Copy;
			}

			if (!bSameValueType)
			{
				return EOutputPass::None;
			}

			if (bCanLoad && CanStoreCompute(Destination, ShaderPlatform))
			{
				return EOutputPass::ResampleCompute;
			}

			return EOutputPass::None;
		}

		/** Why SelectOutputPass found no pass, for error messages. */
		FText GetOutputPassFailureReason(const FRDGTextureDesc& Source, const FRDGTextureDesc& Destination, EShaderPlatform ShaderPlatform)
		{
			const FText SourceFormat = FText::FromString(GPixelFormats[Source.Format].Name);
			const FText DestinationFormat = FText::FromString(GPixelFormats[Destination.Format].Name);

			if (Destination.NumSamples > 1)
			{
				return LOCTEXT("MultisampledDestination", "multisampled destinations aren't supported.");
			}
			if (Source.Dimension != ETextureDimension::Texture2D || Destination.Dimension != ETextureDimension::Texture2D)
			{
				return LOCTEXT("Not2D", "only 2D textures are supported.");
			}
			if (IsDepthTexture(Destination))
			{
				return LOCTEXT("DepthDestination", "depth destinations can't be written, only copied into as a whole, from a depth texture of the same format and size.");
			}
			if (FRenderResponseResampleCS::GetValueType(Source) != FRenderResponseResampleCS::GetValueType(Destination))
			{
				return FText::Format(LOCTEXT("ValueTypeMismatch", "the source format {0} and destination format {1} hold different kinds of values (float, uint or int; depth reads as float)."),
					SourceFormat, DestinationFormat);
			}
			if (!FRenderResponseResampleCS::CanResample(Source))
			{
				return FText::Format(LOCTEXT("CantLoadSource", "shaders can't load format {0}, so it can only be copied: unscaled, into the same format."), SourceFormat);
			}
			if (Source.NumSamples > 1)
			{
				if (!EnumHasAnyFlags(Source.Flags, TexCreate_ShaderResource))
				{
					return LOCTEXT("MultisampledNotShaderResource", "the source is multisampled, and isn't a shader resource to load its samples from.");
				}
				if (!CanStoreCompute(Destination, ShaderPlatform))
				{
					return FText::Format(LOCTEXT("MultisampledNoUAV", "the source is multisampled, which needs SM5 and a non-sRGB typed UAV destination, and format {0} isn't one."), DestinationFormat);
				}
			}
			return FText::Format(LOCTEXT("DestinationNotWritable", "format {0} is neither render targetable for float data nor a non-sRGB typed UAV."), DestinationFormat);
		}

		/** Whether the compute pass, which can't encode sRGB, writes the source's output, which then needs more than 8 bits to keep the source's precision. */
		bool IsMultisampledSRGB(const FRDGTextureDesc& Source)
		{
			return Source.NumSamples > 1 && EnumHasAnyFlags(Source.Flags, TexCreate_SRGB) && !IsDepthTexture(Source);
		}

		/**
		 * The format the broker allocates an output in: the source's, so copied texels read back as they do from the source. Depth
		 * becomes float, written by the resample shader. Never holds fewer bits per channel than the source.
		 */
		EPixelFormat GetAllocatedOutputFormat(const FRDGTextureDesc& Source)
		{
			if (IsDepthTexture(Source))
			{
				return PF_R32_FLOAT;
			}
			return IsMultisampledSRGB(Source) ? PF_FloatRGBA : Source.Format;
		}

		/**
		 * For float sources whose own format no pass can write, e.g. block compressed formats, or B8G8R8A8 on platforms that can't
		 * store it in a UAV for a multisampled source: a format that can be written and holds the same values, with no fewer bits
		 * per channel. PF_Unknown if there is none.
		 */
		EPixelFormat GetFallbackOutputFormat(const FRDGTextureDesc& Source)
		{
			if (IsDepthTexture(Source) || IsMultisampledSRGB(Source) || FRenderResponseResampleCS::GetValueType(Source) != FRenderResponseResampleCS::EValueType::Float)
			{
				return PF_Unknown;
			}

			EPixelFormat Format = PF_A32B32G32R32F;
			switch (Source.Format)
			{
			// Unsigned normalized with at most 8 bits per channel. BC7 decodes to 8 bits, BC1-3 from at most 8-bit endpoints.
			case PF_B8G8R8A8:
			case PF_R8G8B8A8:
			case PF_A8R8G8B8:
			case PF_G8:
			case PF_A8:
			case PF_R8:
			case PF_R8G8:
			case PF_R5G6B5_UNORM:
			case PF_B5G5R5A1_UNORM:
			case PF_DXT1:
			case PF_DXT3:
			case PF_DXT5:
			case PF_BC7:
				Format = PF_R8G8B8A8;
				break;

			// Floats with at most half precision.
			case PF_FloatRGBA:
			case PF_FloatRGB:
			case PF_FloatR11G11B10:
			case PF_R9G9B9EXP5:
			case PF_R16F:
			case PF_R16F_FILTER:
			case PF_G16R16F:
			case PF_G16R16F_FILTER:
			case PF_BC6H:
				Format = PF_FloatRGBA;
				break;

			// Everything else, e.g. 10 and 16-bit normalized formats, snorm, or BC4 and BC5, which decode with more than 8 bits, fits into 32-bit float.
			default:
				break;
			}
			return Format != Source.Format ? Format : PF_Unknown;
		}

		/**
		 * The texture the broker allocates for an output in Format. sRGB is kept for 8-bit formats, except for multisampled sources:
		 * only the compute pass reads those, and UAV stores can't encode sRGB.
		 */
		FRDGTextureDesc GetAllocatedOutputDesc(const FRDGTextureDesc& Source, EPixelFormat Format, FIntPoint Extent)
		{
			const bool bSRGB = !IsDepthTexture(Source) && EnumHasAnyFlags(Source.Flags, TexCreate_SRGB) && Source.NumSamples == 1
				&& (Format == Source.Format || Format == PF_R8G8B8A8);

			ETextureCreateFlags Flags = TexCreate_ShaderResource;
			if (bSRGB)
			{
				Flags |= TexCreate_SRGB;
			}
			if (!IsDepthTexture(Source) && FRenderResponseResampleCS::GetValueType(Source) == FRenderResponseResampleCS::EValueType::Float && UE::PixelFormat::HasCapabilities(Format, EPixelFormatCapabilities::RenderTarget))
			{
				Flags |= TexCreate_RenderTargetable;
			}

			// UAV stores don't encode sRGB.
			if (!bSRGB && UE::PixelFormat::HasCapabilities(Format, EPixelFormatCapabilities::TypedUAVStore))
			{
				Flags |= TexCreate_UAV;
			}
			return FRDGTextureDesc::Create2D(Extent, Format, FClearValueBinding::None, Flags);
		}

		void AddOutputPass(FRDGBuilder& GraphBuilder, ERHIFeatureLevel::Type FeatureLevel, EShaderPlatform ShaderPlatform, EOutputPass Pass, FRDGTextureRef Source,
			const FSourceSubresource& SourceSubresource, FRDGTextureRef Destination, const FOutputMapping& Mapping)
		{
			const FScreenPassViewInfo ViewInfo(FeatureLevel);

			if (Pass == EOutputPass::ResampleCompute)
			{
				FRenderResponseResampleCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FRenderResponseResampleCS::FParameters>();
				using ESourceType = FRenderResponseResampleCS::ESourceType;
				const ESourceType SourceType = Source->Desc.NumSamples > 1 ? ESourceType::Multisampled
					: SourceSubresource.bArraySlice ? ESourceType::ArraySlice
					: ESourceType::Texture2D;
				if (SourceType == ESourceType::Multisampled)
				{
					// Bound whole: AnswerSlot rejects multisampled arrays, so this is a single 2D subresource.
					PassParameters->SourceTextureMS = Source;
				}
				else if (SourceType == ESourceType::ArraySlice)
				{
					PassParameters->SourceTextureArray = CreateSourceSRV(GraphBuilder, Source, SourceSubresource);
				}
				else
				{
					PassParameters->SourceTexture = CreateSourceSRV(GraphBuilder, Source, SourceSubresource);
				}
				PassParameters->OutputTexture = GraphBuilder.CreateUAV(Destination);
				PassParameters->SourceMin = Mapping.SourceRect.Min;
				PassParameters->SourceSize = Mapping.SourceRect.Size();
				PassParameters->OutputMin = Mapping.DrawnRect.Min;
				PassParameters->OutputSize = Mapping.DrawnRect.Size();

				FRenderResponseResampleCS::FPermutationDomain PermutationVector;
				PermutationVector.Set<FRenderResponseResampleCS::FValueType>(int32(FRenderResponseResampleCS::GetValueType(Source->Desc)));
				PermutationVector.Set<FRenderResponseResampleCS::FSourceType>(int32(SourceType));
				TShaderMapRef<FRenderResponseResampleCS> ComputeShader(GetGlobalShaderMap(ShaderPlatform), PermutationVector);

				FComputeShaderUtils::AddPass(
					GraphBuilder,
					RDG_EVENT_NAME("RenderResponseResample %dx%d -> %dx%d", Mapping.SourceRect.Width(), Mapping.SourceRect.Height(), Mapping.DrawnRect.Width(), Mapping.DrawnRect.Height()),
					ComputeShader,
					PassParameters,
					FComputeShaderUtils::GetGroupCount(Mapping.DrawnRect.Size(), 8));
			}
			else if (Pass == EOutputPass::ResampleRaster)
			{
				// Pixels outside the drawn region may belong to the client, so they're loaded unless the draw covers the whole texture.
				const bool bCoversDestination = Mapping.DrawnRect == FIntRect(FIntPoint::ZeroValue, Destination->Desc.Extent);
				const ERenderTargetLoadAction LoadAction = bCoversDestination ? ERenderTargetLoadAction::ENoAction : ERenderTargetLoadAction::ELoad;

				if (SourceSubresource.bArraySlice)
				{
					FRenderResponseResampleArrayPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FRenderResponseResampleArrayPS::FParameters>();
					PassParameters->SourceTextureArray = CreateSourceSRV(GraphBuilder, Source, SourceSubresource);
					PassParameters->SourceMin = Mapping.SourceRect.Min;
					PassParameters->SourceSize = Mapping.SourceRect.Size();
					PassParameters->OutputMin = Mapping.DrawnRect.Min;
					PassParameters->OutputSize = Mapping.DrawnRect.Size();
					PassParameters->RenderTargets[0] = FRenderTargetBinding(Destination, LoadAction);

					TShaderMapRef<FRenderResponseResampleArrayPS> PixelShader(GetGlobalShaderMap(ShaderPlatform));
					FPixelShaderUtils::AddFullscreenPass(
						GraphBuilder,
						GetGlobalShaderMap(ShaderPlatform),
						RDG_EVENT_NAME("RenderResponseResample %dx%d -> %dx%d", Mapping.SourceRect.Width(), Mapping.SourceRect.Height(), Mapping.DrawnRect.Width(), Mapping.DrawnRect.Height()),
						PixelShader,
						PassParameters,
						Mapping.DrawnRect);
					return;
				}

				// Not AddDrawTexturePass: it copies when formats and sizes match, which SelectOutputPass avoids.
				FCopyRectSrvPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FCopyRectSrvPS::FParameters>();
				PassParameters->InputTexture = CreateSourceSRV(GraphBuilder, Source, SourceSubresource);
				PassParameters->InputSampler = TStaticSamplerState<SF_Point>::GetRHI();
				PassParameters->RenderTargets[0] = FRenderTargetBinding(Destination, LoadAction);

				const FIntPoint SourceExtent(FMath::Max(Source->Desc.Extent.X >> SourceSubresource.MipIndex, 1), FMath::Max(Source->Desc.Extent.Y >> SourceSubresource.MipIndex, 1));

				TShaderMapRef<FCopyRectSrvPS> PixelShader(GetGlobalShaderMap(ShaderPlatform));
				AddDrawScreenPass(
					GraphBuilder,
					RDG_EVENT_NAME("RenderResponseResample %dx%d -> %dx%d", Mapping.SourceRect.Width(), Mapping.SourceRect.Height(), Mapping.DrawnRect.Width(), Mapping.DrawnRect.Height()),
					ViewInfo,
					FScreenPassTextureViewport(Destination->Desc.Extent, Mapping.DrawnRect),
					FScreenPassTextureViewport(SourceExtent, Mapping.SourceRect),
					PixelShader,
					PassParameters);
			}
			else if (ensure(Pass == EOutputPass::Copy))
			{
				FRHICopyTextureInfo CopyInfo;
				CopyInfo.SourcePosition = FIntVector(Mapping.SourceRect.Min.X, Mapping.SourceRect.Min.Y, 0);
				CopyInfo.DestPosition = FIntVector(Mapping.DrawnRect.Min.X, Mapping.DrawnRect.Min.Y, 0);
				CopyInfo.Size = FIntVector(Mapping.DrawnRect.Width(), Mapping.DrawnRect.Height(), 1);
				CopyInfo.SourceMipIndex = SourceSubresource.MipIndex;
				CopyInfo.SourceSliceIndex = SourceSubresource.Slice;
				AddCopyTexturePass(GraphBuilder, Source, Destination, CopyInfo);
			}
		}

		/** The request's transform for an output, or null. The None key is for the primary output. OutKey is the key it was found by. */
		const FOutputTransform* FindOutputTransform(const FRequest& Request, FName PrimaryOutput, FName Output, FName& OutKey)
		{
			OutKey = Output;
			if (const FOutputTransform* Transform = Request.OutputTransforms.Find(Output))
			{
				return Transform;
			}

			if (Output == PrimaryOutput && !Output.IsNone())
			{
				OutKey = NAME_None;
				return Request.OutputTransforms.Find(NAME_None);
			}
			return nullptr;
		}

		/** The index of the pool texture for an output, or INDEX_NONE. An unnamed pool texture is for the primary output. */
		int32 FindPoolTextureIndex(TConstArrayView<FResponseTexture> PoolTextures, FName PrimaryOutput, FName Output)
		{
			int32 PoolTextureIndex = PoolTextures.IndexOfByPredicate([Output](const FResponseTexture& PoolTexture) { return PoolTexture.Name == Output; });
			if (PoolTextureIndex == INDEX_NONE && Output == PrimaryOutput)
			{
				PoolTextureIndex = PoolTextures.IndexOfByPredicate([](const FResponseTexture& PoolTexture) { return PoolTexture.Name.IsNone(); });
			}
			return PoolTextureIndex;
		}

		/** Whether a producer writing with the format and RenderTargetable / UAV flags of OutputDesc can write Target directly. */
		bool CanWriteDirectly(const FRDGTextureDesc& Target, const FRDGTextureDesc& OutputDesc)
		{
			const bool bWritesRenderTarget = EnumHasAnyFlags(OutputDesc.Flags, TexCreate_RenderTargetable);
			const bool bWritesUAV = EnumHasAnyFlags(OutputDesc.Flags, TexCreate_UAV);

			if (IsDepthTexture(Target) || Target.NumSamples > 1 || Target.Dimension != ETextureDimension::Texture2D
				|| FRenderResponseResampleCS::GetValueType(Target) != FRenderResponseResampleCS::GetValueType(OutputDesc))
			{
				return false;
			}

			if (bWritesRenderTarget && !EnumHasAnyFlags(Target.Flags, TexCreate_RenderTargetable))
			{
				return false;
			}

			// UAV stores don't encode sRGB.
			if (bWritesUAV && (!EnumHasAnyFlags(Target.Flags, TexCreate_UAV) || EnumHasAnyFlags(Target.Flags, TexCreate_SRGB)
				|| !UE::PixelFormat::HasCapabilities(Target.Format, EPixelFormatCapabilities::TypedUAVStore)))
			{
				return false;
			}
			return bWritesRenderTarget || bWritesUAV;
		}

		/** The transform as the broker applied it, for the response. */
		FOutputTransform MakeAppliedTransform(const FOutputMapping& Mapping, const FIntRect& SourceViewRect)
		{
			const FVector2f ViewMin(SourceViewRect.Min);
			const FVector2f ViewSize(SourceViewRect.Size());

			FOutputTransform Applied;
			Applied.Crop = FBox2f((FVector2f(Mapping.SourceRect.Min) - ViewMin) / ViewSize, (FVector2f(Mapping.SourceRect.Max) - ViewMin) / ViewSize);
			Applied.MinScale = Mapping.Scale;
			Applied.MaxScale = Mapping.Scale;
			Applied.Viewport = Mapping.DrawnRect;
			return Applied;
		}
	}

	void FBroker::Respond(FRDGBuilder& GraphBuilder, const FRequest& Request, FResponseBuilder&& Response)
	{
		check(IsInRenderingThread());

		FSlot* Slot = FindSlot(Request);
		if (!ensureMsgf(Slot, TEXT("Responding to a request that isn't part of this render.")))
		{
			return;
		}

		if (!ensureMsgf(Slot->State == ESlotState::Offered, TEXT("Render request for %s is answered twice, or was never offered."), *Request.Endpoint.ToString()))
		{
			return;
		}

		AnswerSlot(GraphBuilder, *Slot, Response);

		// The requests OfferOne didn't return get the served request's outputs, drawn into their own textures. Outputs the producer
		// mapped with MapOutputTexture keep the served request's transform: whether they're still useful is up to the client.
		const int32 ServedSlotIndex = UE_PTRDIFF_TO_INT32(Slot - Slots.GetData());
		for (FSlot& OtherSlot : Slots)
		{
			if (OtherSlot.State != ESlotState::Limited || OtherSlot.ServedSlot != ServedSlotIndex)
			{
				continue;
			}

			OtherSlot.AppliedTransforms = Slots[ServedSlotIndex].AppliedTransforms;
			AnswerSlot(GraphBuilder, OtherSlot, Response);
			if (!IsError(OtherSlot.Response.ResultCode))
			{
				OtherSlot.Response.ResultCode = EResultCode::Limited;
			}
		}
	}

	bool FBroker::ResolveViewport(FRDGBuilder& GraphBuilder, FSlot& Slot, FName Output, const FOutputTransform& Transform, const TRefCountPtr<IPooledRenderTarget>& PoolTexture,
		FRDGTextureRef& OutTexture, FIntRect& OutViewport)
	{
		const FRequest& Request = *Slot.Request;

		OutViewport = Transform.Viewport;
		OutTexture = nullptr;
		if (!PoolTexture)
		{
			if (OutViewport.Min != FIntPoint::ZeroValue)
			{
				FailSlot(Slot, EResultCode::BadRequest, FText::Format(
					LOCTEXT("ViewportOffsetWithoutTexture", "The viewport for {0} of the {1} request has an offset, but there is no texture to draw into."),
					FText::FromName(Output),
					FText::FromName(Request.Endpoint)));
				return false;
			}
			return true;
		}

		// Returns the texture already registered, e.g. by a producer that rendered into it directly.
		OutTexture = GraphBuilder.RegisterExternalTexture(PoolTexture);

		const FIntPoint TextureExtent = OutTexture->Desc.Extent;
		if (OutViewport.IsEmpty())
		{
			OutViewport = FIntRect(FIntPoint::ZeroValue, TextureExtent);
		}

		if (OutViewport.Min.X < 0 || OutViewport.Min.Y < 0 || OutViewport.Max.X > TextureExtent.X || OutViewport.Max.Y > TextureExtent.Y)
		{
			FailSlot(Slot, EResultCode::BadRequest, FText::Format(
				LOCTEXT("ViewportOutsideTarget", "The viewport for {0} of the {1} request doesn't lie inside its texture."),
				FText::FromName(Output),
				FText::FromName(Request.Endpoint)));
			return false;
		}
		return true;
	}

	bool FBroker::MapOutputTexture(FRDGBuilder& GraphBuilder, const FRequest& Request, FName Output, const FScreenPassTextureViewport& Input,
		const FRDGTextureDesc& OutputDesc, FOutputTextureMapping& OutMapping)
	{
		check(IsInRenderingThread());

		FSlot* Slot = FindSlot(Request);
		if (!ensureMsgf(Slot && Slot->State == ESlotState::Offered, TEXT("Mapping an output of a request for %s that wasn't offered, or was already answered."), *Request.Endpoint.ToString()))
		{
			return false;
		}

		FName TransformKey;
		const FOutputTransform* RequestedTransform = FindOutputTransform(Request, Slot->PrimaryOutput, Output, TransformKey);
		const FOutputTransform Transform = RequestedTransform ? *RequestedTransform : Request.DefaultOutputTransform.Get(FOutputTransform());

		const int32 PoolTextureIndex = FindPoolTextureIndex(Slot->PoolTextures, Slot->PrimaryOutput, Output);
		const TRefCountPtr<IPooledRenderTarget> PoolTexture = PoolTextureIndex != INDEX_NONE ? Slot->PoolTextures[PoolTextureIndex].Texture : nullptr;

		FRDGTextureRef RequestTexture = nullptr;
		FIntRect Viewport;
		if (!ResolveViewport(GraphBuilder, *Slot, Output, Transform, PoolTexture, RequestTexture, Viewport))
		{
			return false;
		}

		// The producer computes each output pixel, so it can scale any format.
		FOutputMapping Mapping;
		if (!MapTransform(Transform, Input.Rect, Viewport, /*bCanScale*/ true, Mapping))
		{
			FailSlot(*Slot, EResultCode::BadRequest, FText::Format(
				LOCTEXT("InvalidProducerTransform", "The output transform for {0} of the {1} request can't be applied: the crop and viewport must select pixels, MinScale must not exceed MaxScale, and the output must fit the maximum texture size at MinScale."),
				FText::FromName(Output),
				FText::FromName(Request.Endpoint)));
			return false;
		}

		if (RequestTexture && CanWriteDirectly(RequestTexture->Desc, OutputDesc))
		{
			// Loaded: the rest of the pool texture belongs to the client.
			OutMapping.Output = FScreenPassRenderTarget(RequestTexture, Mapping.DrawnRect, ERenderTargetLoadAction::ELoad);
		}
		else
		{
			// Drawn at the origin; when there is a pool texture, Respond copies it into the viewport. Without one, a sized
			// viewport sets the size of the output.
			FRDGTextureDesc Desc = OutputDesc;
			Desc.Extent = !RequestTexture && !Viewport.IsEmpty() ? Viewport.Size() : Mapping.DrawnRect.Size();
			if (!ReserveTexture(*Slot, Desc))
			{
				return false;
			}
			FRDGTextureRef Texture = GraphBuilder.CreateTexture(Desc, TEXT("RenderResponse.Output"));
			if (Request.OutputBudget)
			{
				Slot->ChargedMappedTextures.Add(Texture);
			}
			OutMapping.Output = FScreenPassRenderTarget(Texture, FIntRect(FIntPoint::ZeroValue, Mapping.DrawnRect.Size()), ERenderTargetLoadAction::ENoAction);
		}

		OutMapping.Input = FScreenPassTextureViewport(Input.Extent, Mapping.SourceRect);
		OutMapping.OutputToInput = FScreenTransform::ChangeRectFromTo(OutMapping.Output.ViewRect, Mapping.SourceRect);

		Slot->AppliedTransforms.Emplace(Output, MakeAppliedTransform(Mapping, Input.Rect));
		return true;
	}

	void FBroker::AnswerSlot(FRDGBuilder& GraphBuilder, FSlot& Slot, const FResponseBuilder& Response)
	{
		const FRequest& Request = *Slot.Request;
		const ERHIFeatureLevel::Type FeatureLevel = ViewFamily.GetFeatureLevel();
		const EShaderPlatform ShaderPlatform = ViewFamily.GetShaderPlatform();
		const FOutputTransform DefaultTransform = Request.DefaultOutputTransform.Get(FOutputTransform());
		const TRefCountPtr<IPooledRenderTarget> NoPoolTexture;

		// Pending responses hold graph resources, so Finish must run in the graph they're built in.
		ensureMsgf(!AnswerGraphBuilder || AnswerGraphBuilder == &GraphBuilder, TEXT("%s is answered in a different graph than the render's other requests."), *Request.Endpoint.ToString());
		AnswerGraphBuilder = &GraphBuilder;
		Slot.AnswerGPUMask = GraphBuilder.RHICmdList.GetGPUMask();

		// In a scope wider than the view's, e.g. AllViewsGPUMask, the passes also ran on GPUs that didn't render the view, from stale
		// copies of its inputs. The response is valid on the GPUs that rendered the view.
		const FSceneView* View = ViewFamily.Views.IsValidIndex(Request.ViewIndex) ? ViewFamily.Views[Request.ViewIndex] : nullptr;
		if (View && View->bIsViewInfo && Slot.AnswerGPUMask.Intersects(View->GPUMask))
		{
			Slot.AnswerGPUMask &= View->GPUMask;
		}

		FPendingResponse Answer = MakePendingResponse(Slot);
		Answer.ResultCode = Response.ResultCode;
		Answer.Data = Response.Data;

		// Each transform and pool texture serves one output; a second output of the same name is returned unchanged.
		TArray<FName, TInlineAllocator<2>> UsedTransformKeys;
		TBitArray<> UsedPoolTextures(false, Slot.PoolTextures.Num());
		for (int32 TextureIndex = 0; TextureIndex < Response.Textures.Num(); TextureIndex++)
		{
			const FProducedTexture& Produced = Response.Textures[TextureIndex];
			const FName Output = Produced.Name;
			FRDGTextureRef Texture = Produced.Texture.Texture;
			if (!ensureMsgf(Texture, TEXT("%s responded with output %s without a texture."), *Request.Endpoint.ToString(), *Output.ToString()))
			{
				FailSlot(Slot, EResultCode::InternalError, FText::Format(
					LOCTEXT("MissingTexture", "{0} returned {1} without a texture."),
					FText::FromName(Request.Endpoint),
					FText::FromName(Output)));
				return;
			}

			// Everything below reads the output's 2D subresource, described by SourceDesc.
			const FRDGTextureDesc& TextureDesc = Texture->Desc;
			const FSourceSubresource SourceSubresource{ Produced.MipIndex, Produced.Slice, TextureDesc.Dimension != ETextureDimension::Texture2D };
			const bool bSubresource = TextureDesc.Dimension != ETextureDimension::Texture2D || Produced.MipIndex != 0 || Produced.Slice != 0;
			FRDGTextureDesc SourceDesc = TextureDesc;
			if (bSubresource)
			{
				if (TextureDesc.IsTexture3D())
				{
					FailSlot(Slot, EResultCode::NotImplemented, FText::Format(
						LOCTEXT("VolumeOutput", "{0} of the {1} request is a volume texture, which isn't supported yet."),
						FText::FromName(Output),
						FText::FromName(Request.Endpoint)));
					return;
				}

				const int32 SliceCount = TextureDesc.ArraySize * (TextureDesc.IsTextureCube() ? 6 : 1);
				if (Produced.MipIndex < 0 || Produced.MipIndex >= TextureDesc.NumMips || Produced.Slice < 0 || Produced.Slice >= SliceCount)
				{
					FailSlot(Slot, EResultCode::BadRequest, FText::Format(
						LOCTEXT("SubresourceOutOfRange", "{0} of the {1} request has {2} mips and {3} slices, mip {4} slice {5} doesn't exist."),
						FText::FromName(Output),
						FText::FromName(Request.Endpoint),
						TextureDesc.NumMips, SliceCount, Produced.MipIndex, Produced.Slice));
					return;
				}

				// The resample shader reads multisampled sources as a whole Texture2DMS, which has no slices to select from.
				if (TextureDesc.NumSamples > 1 && SliceCount > 1)
				{
					FailSlot(Slot, EResultCode::NotImplemented, FText::Format(
						LOCTEXT("MultisampledArrayOutput", "{0} of the {1} request is a multisampled array texture, which isn't supported yet."),
						FText::FromName(Output),
						FText::FromName(Request.Endpoint)));
					return;
				}

				SourceDesc.Dimension = ETextureDimension::Texture2D;
				SourceDesc.Extent = FIntPoint(FMath::Max(TextureDesc.Extent.X >> Produced.MipIndex, 1), FMath::Max(TextureDesc.Extent.Y >> Produced.MipIndex, 1));
				SourceDesc.ArraySize = 1;
				SourceDesc.NumMips = 1;
			}

			const FIntRect SourceViewRect = Produced.Texture.ViewRect.IsEmpty() ? FIntRect(FIntPoint::ZeroValue, SourceDesc.Extent) : Produced.Texture.ViewRect;

			FName TransformKey;
			const FOutputTransform* RequestedTransform = FindOutputTransform(Request, Slot.PrimaryOutput, Output, TransformKey);
			if (RequestedTransform && UsedTransformKeys.Contains(TransformKey))
			{
				RequestedTransform = nullptr;
			}
			if (RequestedTransform)
			{
				UsedTransformKeys.Add(TransformKey);
			}
			const FOutputTransform& Requested = RequestedTransform ? *RequestedTransform : DefaultTransform;

			int32 PoolTextureIndex = FindPoolTextureIndex(Slot.PoolTextures, Slot.PrimaryOutput, Output);
			if (PoolTextureIndex != INDEX_NONE && UsedPoolTextures[PoolTextureIndex])
			{
				PoolTextureIndex = INDEX_NONE;
			}
			if (PoolTextureIndex != INDEX_NONE)
			{
				UsedPoolTextures[PoolTextureIndex] = true;
			}
			const TRefCountPtr<IPooledRenderTarget>& PoolTexture = PoolTextureIndex != INDEX_NONE ? Slot.PoolTextures[PoolTextureIndex].Texture : NoPoolTexture;

			// A producer that applied the transform rendered the final pixels: they're only placed into the viewport, unscaled.
			const bool bTransformApplied = EnumHasAnyFlags(Produced.Flags, EResourceExportFlags::TransformApplied);
			FOutputTransform Transform = Requested;
			if (bTransformApplied)
			{
				Transform = FOutputTransform();
				Transform.MinScale = 1.0f;
				Transform.Viewport = Requested.Viewport;
			}

			const auto MakeResponseTransform = [&Slot, &Produced, &Requested, &SourceViewRect, bTransformApplied](const FOutputMapping& Mapping)
			{
				if (bTransformApplied)
				{
					const TPair<FName, FOutputTransform>* MappedOutput = Slot.AppliedTransforms.FindByPredicate([&Produced](const TPair<FName, FOutputTransform>& Entry)
					{
						return Entry.Key == Produced.Name;
					});

					FOutputTransform Applied = MappedOutput ? MappedOutput->Value : Requested;
					Applied.Viewport = Mapping.DrawnRect;
					return Applied;
				}
				return MakeAppliedTransform(Mapping, SourceViewRect);
			};

			FRDGTextureRef TargetTexture = nullptr;
			FIntRect Viewport;
			if (!ResolveViewport(GraphBuilder, Slot, Output, Requested, PoolTexture, TargetTexture, Viewport))
			{
				return;
			}
			const bool bRenderedIntoTarget = TargetTexture && TargetTexture == Texture;

			// Mapped textures are never copied: the request's own texture can't be copied into itself, and the texture created in its place
			// belongs to the response. A Copy here means the producer expects to keep writing a texture the client receives as is.
			ensureMsgf(!EnumHasAllFlags(Produced.Flags, EResourceExportFlags::TransformApplied | EResourceExportFlags::Copy),
				TEXT("%s responded with %s as both TransformApplied and Copy. The broker doesn't copy mapped textures: drop Copy, and don't write it after Respond."),
				*Request.Endpoint.ToString(), *Output.ToString());
			ensureMsgf(!bRenderedIntoTarget || bTransformApplied,
				TEXT("%s rendered %s into the request's texture without the TransformApplied flag."),
				*Request.Endpoint.ToString(), *Output.ToString());

			const bool bCanScale = FRenderResponseResampleCS::CanResample(SourceDesc);

			FOutputMapping Mapping;
			if (!MapTransform(Transform, SourceViewRect, Viewport, bCanScale, Mapping))
			{
				FailSlot(Slot, EResultCode::BadRequest, FText::Format(
					LOCTEXT("InvalidTransform", "The output transform for {0} of the {1} request can't be applied: the crop and viewport must select pixels, MinScale must not exceed MaxScale, the output must fit the maximum texture size at MinScale, and since format {2} can't be resampled, the scale range must include 1."),
					FText::FromName(Output),
					FText::FromName(Request.Endpoint),
					FText::FromString(GPixelFormats[SourceDesc.Format].Name)));
				return;
			}

			// A response may reference the producer's texture only if nothing writes to it later: a texture created in this graph that
			// the producer is done with, which the response then holds exclusively, or the request's own target. Other external textures,
			// like the view family target or history buffers, are written again by later renders while the response is still queued.
			const bool bResponseOwnsTexture = bTransformApplied || !EnumHasAnyFlags(Produced.Flags, EResourceExportFlags::Copy);
			// A subresource is always copied out into a 2D texture of its own.
			const bool bCanReferenceTexture = ((!Texture->IsExternal() && bResponseOwnsTexture) || bRenderedIntoTarget) && !bSubresource;

			if (!TargetTexture)
			{
				// The broker allocates the output when it resamples, when the request sized it, or when it can't reference the producer's texture.
				const bool bAllocate = Mapping.NeedsResampling() || (!bTransformApplied && !Viewport.IsEmpty()) || !bCanReferenceTexture;
				if (!bAllocate)
				{
					if (!ReserveTexture(Slot, TextureDesc, Texture))
					{
						return;
					}
					// The output is a region of the producer's texture: nothing to copy.
					Mapping.DrawnRect = Mapping.SourceRect;
					Answer.Textures.Add({ Output, Texture, MakeResponseTransform(Mapping), /*bRendererOwned*/ true });
					continue;
				}

				const FIntPoint Extent = Viewport.IsEmpty() ? Mapping.DrawnRect.Size() : Viewport.Size();
				FRDGTextureDesc OutputDesc = GetAllocatedOutputDesc(SourceDesc, GetAllocatedOutputFormat(SourceDesc), Extent);
				EOutputPass Pass = SelectOutputPass(SourceDesc, OutputDesc, Mapping, ShaderPlatform);
				if (const EPixelFormat FallbackFormat = GetFallbackOutputFormat(SourceDesc); Pass == EOutputPass::None && FallbackFormat != PF_Unknown)
				{
					OutputDesc = GetAllocatedOutputDesc(SourceDesc, FallbackFormat, Extent);
					Pass = SelectOutputPass(SourceDesc, OutputDesc, Mapping, ShaderPlatform);
				}
				if (Pass == EOutputPass::None)
				{
					FailSlot(Slot, EResultCode::Unavailable, FText::Format(
						LOCTEXT("CantAllocateOutput", "{0} of the {1} request can't be written into a texture on this platform: {2}"),
						FText::FromName(Output),
						FText::FromName(Request.Endpoint),
						GetOutputPassFailureReason(SourceDesc, OutputDesc, ShaderPlatform)));
					return;
				}

				if (!ReserveTexture(Slot, OutputDesc))
				{
					return;
				}
				FRDGTextureRef OutputTexture = GraphBuilder.CreateTexture(OutputDesc, TEXT("RenderResponse.Output"));
				AddOutputPass(GraphBuilder, FeatureLevel, ShaderPlatform, Pass, Texture, SourceSubresource, OutputTexture, Mapping);
				Answer.Textures.Add({ Output, OutputTexture, MakeResponseTransform(Mapping), /*bRendererOwned*/ true });
				continue;
			}

			// A producer that rendered into the target directly can't have its output moved or resampled afterwards.
			if (bRenderedIntoTarget)
			{
				if (Mapping.SourceRect != Mapping.DrawnRect)
				{
					FailSlot(Slot, EResultCode::InternalError, FText::Format(
						LOCTEXT("DirectTargetMismatch", "{0} rendered {1} directly into the target, but not where the output transform draws it."),
						FText::FromName(Request.Endpoint),
						FText::FromName(Output)));
					return;
				}

				Answer.Textures.Add({ Output, TargetTexture, MakeResponseTransform(Mapping) });
				continue;
			}

			const EOutputPass Pass = SelectOutputPass(SourceDesc, TargetTexture->Desc, Mapping, ShaderPlatform);
			if (Pass == EOutputPass::None)
			{
				FailSlot(Slot, EResultCode::BadRequest, FText::Format(
					LOCTEXT("TargetNotWritable", "The texture for {0} of the {1} request can't be written: {2}"),
					FText::FromName(Output),
					FText::FromName(Request.Endpoint),
					GetOutputPassFailureReason(SourceDesc, TargetTexture->Desc, ShaderPlatform)));
				return;
			}

			AddOutputPass(GraphBuilder, FeatureLevel, ShaderPlatform, Pass, Texture, SourceSubresource, TargetTexture, Mapping);
			Answer.Textures.Add({ Output, TargetTexture, MakeResponseTransform(Mapping) });
		}

		// An output the client asked for, with a transform or a texture, that the producer didn't produce isn't an error: the
		// endpoint may produce it in some renders only. The response reports Partial, and the client's texture comes back holding
		// nothing. An error response keeps the producer's result code.
		if (!IsError(Response.ResultCode))
		{
			TOptional<FName> MissingOutput;
			for (const TPair<FName, FOutputTransform>& Transform : Request.OutputTransforms)
			{
				if (!UsedTransformKeys.Contains(Transform.Key))
				{
					MissingOutput = Transform.Key;
					break;
				}
			}

			const int32 UnusedPoolTextureIndex = UsedPoolTextures.Find(false);
			if (!MissingOutput && UnusedPoolTextureIndex != INDEX_NONE)
			{
				MissingOutput = Slot.PoolTextures[UnusedPoolTextureIndex].Name;
			}

			if (MissingOutput)
			{
				Answer.ResultCode = EResultCode::Partial;
				Answer.Reason = FText::Format(
					LOCTEXT("OutputNotProduced", "{0} didn't produce output {1}."),
					FText::FromName(Request.Endpoint),
					FText::FromName(MissingOutput->IsNone() ? Slot.PrimaryOutput : *MissingOutput));
			}
		}

		for (const FProducedBuffer& Produced : Response.Buffers)
		{
			if (!ensureMsgf(Produced.Buffer, TEXT("%s responded with buffer %s without a buffer."), *Request.Endpoint.ToString(), *Produced.Name.ToString()))
			{
				continue;
			}

			ensureMsgf(!EnumHasAnyFlags(Produced.Flags, EResourceExportFlags::TransformApplied),
				TEXT("%s responded with buffer %s as TransformApplied, which only applies to textures."),
				*Request.Endpoint.ToString(), *Produced.Name.ToString());

			// Copied unless the response can hold the buffer exclusively, as for textures.
			FRDGBufferRef Buffer = Produced.Buffer;
			if (Request.OutputBudget && Buffer->HasPendingNumElementsCallback())
			{
				FailSlot(Slot, EResultCode::Unavailable,
					LOCTEXT("DeferredBufferBudget", "Budgeted render responses require buffer sizes to be known when the producer answers."));
				return;
			}
			const bool bCopyBuffer = Buffer->IsExternal() || EnumHasAnyFlags(Produced.Flags, EResourceExportFlags::Copy);
			const uint64 BufferBytes = uint64(Buffer->Desc.BytesPerElement) * Buffer->Desc.NumElements;
			const uint32 NumBufferGPUs = FMath::Max<uint32>(FPlatformMath::CountBits(FRHIGPUMask::All().GetNative()), 1u);
			if (BufferBytes > MAX_uint64 / NumBufferGPUs)
			{
				FailSlot(Slot, EResultCode::Unavailable, LOCTEXT("OutputEstimateInvalid", "The retained output allocation size cannot be estimated; waiting cannot admit this output."));
				return;
			}
			if (!ReserveOutput(Slot, BufferBytes * NumBufferGPUs))
			{
				return;
			}
			if (bCopyBuffer)
			{
				FRDGBufferRef Copy = GraphBuilder.CreateBuffer(Buffer->Desc, TEXT("RenderResponse.Buffer"));
				AddCopyBufferPass(GraphBuilder, Copy, Buffer);
				Buffer = Copy;
			}
			Answer.Buffers.Add({ Produced.Name, Buffer });
		}

		Slot.Response = MoveTemp(Answer);
		Slot.UsedPoolTextures = MoveTemp(UsedPoolTextures);
		Slot.State = ESlotState::Answered;
	}

	void FBroker::Fail(const FRequest& Request, EResultCode ResultCode, FText Reason)
	{
		check(IsInRenderingThread());
		ensureMsgf(IsRequestError(ResultCode) || IsRendererError(ResultCode), TEXT("Failing a render request needs an error result code."));

		FSlot* Slot = FindSlot(Request);
		if (!ensureMsgf(Slot, TEXT("Failing a request that isn't part of this render.")))
		{
			return;
		}

		if (!ensureMsgf(Slot->State == ESlotState::Offered, TEXT("Render request for %s is answered twice, or was never offered."), *Request.Endpoint.ToString()))
		{
			return;
		}

		FailSlot(*Slot, ResultCode, MoveTemp(Reason));
	}

	const FPendingResponse* FBroker::GetPendingResponse(const FRequest& Request) const
	{
		check(IsInRenderingThread());

		const FSlot* Slot = Slots.FindByPredicate([&Request](const FSlot& Slot) { return &Slot.Request.Get() == &Request; });
		return Slot && Slot->State == ESlotState::Answered ? &Slot->Response : nullptr;
	}

	bool FBroker::HasRequestForEndpointStartingWith(FStringView Prefix) const
	{
		check(IsInRenderingThread());

		for (const FSlot& Slot : Slots)
		{
			if (Slot.State == ESlotState::Pending)
			{
				const FNameBuilder EndpointName(Slot.Request->Endpoint);
				if (FStringView(EndpointName).StartsWith(Prefix, ESearchCase::IgnoreCase))
				{
					return true;
				}
			}
		}
		return false;
	}

	const FRequest* FBroker::FindRequestForEndpoint(FName Endpoint) const
	{
		check(IsInRenderingThread());

		if (const TArray<int32, TInlineAllocator<1>>* EndpointSlots = SlotsByEndpoint.Find(Endpoint))
		{
			for (const int32 SlotIndex : *EndpointSlots)
			{
				if (Slots[SlotIndex].State == ESlotState::Pending)
				{
					return &Slots[SlotIndex].Request.Get();
				}
			}
		}
		return nullptr;
	}

#if WITH_MGPU
	BEGIN_SHADER_PARAMETER_STRUCT(FResponseTransferParameters, )
		RDG_TEXTURE_ACCESS_ARRAY(Textures)
		RDG_BUFFER_ACCESS_ARRAY(Buffers)
	END_SHADER_PARAMETER_STRUCT()

	/**
	 * Copies a response's resources from the first GPU of SourceGPUMask, which wrote them, to the GPUs of DestGPUMask it doesn't contain.
	 * Returns false, adding nothing, if a resource isn't allocated on all of those GPUs, so their contents can't be the response's.
	 */
	static bool AddResponseTransferPass(FRDGBuilder& GraphBuilder, const FPendingResponse& Response, FRHIGPUMask SourceGPUMask, FRHIGPUMask DestGPUMask)
	{
		TArray<uint32, TInlineAllocator<2>> DestGPUIndices;
		for (const uint32 GPUIndex : DestGPUMask)
		{
			if (!SourceGPUMask.Contains(GPUIndex))
			{
				DestGPUIndices.Add(GPUIndex);
			}
		}
		if (DestGPUIndices.IsEmpty() || (Response.Textures.IsEmpty() && Response.Buffers.IsEmpty()))
		{
			return true;
		}

		const uint32 SourceGPUIndex = SourceGPUMask.GetFirstIndex();
		auto IsOnBothGPUs = [SourceGPUIndex, DestGPUMask](FRHIGPUMask ResourceGPUMask, const TCHAR* Name)
		{
			return ensureMsgf(ResourceGPUMask.Contains(SourceGPUIndex) && ResourceGPUMask.ContainsAll(DestGPUMask),
				TEXT("Response resource %s isn't allocated on GPU%u and the GPUs it's transferred to, so it can't be transferred."), Name, SourceGPUIndex);
		};

		// Of a 2D texture, only the viewport of mip 0 is transferred, which the response wrote, so the rest of a shared or client
		// texture keeps its GPU0 contents. An empty rect transfers the whole resource: other textures, which a transfer rect
		// can't describe, and the renderer's own mipmapped textures, which only the response wrote.
		TArray<FIntRect, TInlineAllocator<2>> TextureRects;
		for (const FPendingResponseTexture& Texture : Response.Textures)
		{
			// RegisterExternalTexture rebuilds the RDG desc from the pooled render target's, which loses the RHI texture's GPU mask.
			const FRDGTextureDesc& Desc = Texture.Texture->Desc;
			const FRHIGPUMask TextureGPUMask = Texture.Texture->IsExternal() ? Texture.Texture->GetRHIUnchecked()->GetDesc().GPUMask : Desc.GPUMask;
			if (!IsOnBothGPUs(TextureGPUMask, Texture.Texture->Name))
			{
				return false;
			}

			FIntRect Rect;
			if (Desc.IsTexture2D() && !Desc.IsTextureArray() && !(Texture.bRendererOwned && Desc.NumMips > 1))
			{
				const FIntRect FullRect(FIntPoint::ZeroValue, Desc.Extent);
				Rect = Texture.Transform.Viewport.IsEmpty() ? FullRect : Texture.Transform.Viewport;

				// Copy regions of block-compressed textures are whole blocks, or end at the texture's edge. Rounding out also transfers the
				// texels sharing a block with the viewport.
				const FIntPoint BlockSize(GPixelFormats[Desc.Format].BlockSizeX, GPixelFormats[Desc.Format].BlockSizeY);
				if (BlockSize != FIntPoint(1, 1))
				{
					Rect.Min = FIntPoint(AlignDown(Rect.Min.X, BlockSize.X), AlignDown(Rect.Min.Y, BlockSize.Y));
					Rect.Max = FIntPoint(FMath::Min(Align(Rect.Max.X, BlockSize.X), Desc.Extent.X), FMath::Min(Align(Rect.Max.Y, BlockSize.Y), Desc.Extent.Y));
				}

				// D3D12 copies depth-stencil and multisampled textures only as whole subresources, without a region.
				if (IsDepthOrStencilFormat(Desc.Format) || Desc.NumSamples > 1)
				{
					const bool bWholeResource = Texture.bRendererOwned || (Rect == FullRect && Desc.NumMips == 1);
					if (!ensureMsgf(bWholeResource, TEXT("Response texture %s is depth-stencil or multisampled, so it can only be transferred whole, but the response covers part of it."), Texture.Texture->Name))
					{
						return false;
					}
					Rect = FIntRect();
				}
			}
			TextureRects.Add(Rect);
		}
		// The RDG buffer desc has no GPU mask: buffers RDG allocates are on all GPUs, except NNE ones, which D3D12 allocates on GPU0 only.
		// Registered buffers are checked by their RHI buffer.
		for (const FPendingResponseBuffer& Buffer : Response.Buffers)
		{
			FRHIGPUMask BufferGPUMask = FRHIGPUMask::All();
			if (Buffer.Buffer->IsExternal())
			{
				BufferGPUMask = Buffer.Buffer->GetRHIUnchecked()->GetDesc().GPUMask;
			}
			else if (EnumHasAnyFlags(Buffer.Buffer->Desc.Usage, EBufferUsageFlags::NNE))
			{
				BufferGPUMask = FRHIGPUMask::GPU0();
			}
			if (!IsOnBothGPUs(BufferGPUMask, Buffer.Buffer->Name))
			{
				return false;
			}
		}

		FResponseTransferParameters* PassParameters = GraphBuilder.AllocParameters<FResponseTransferParameters>();
		for (const FPendingResponseTexture& Texture : Response.Textures)
		{
			PassParameters->Textures.Emplace(Texture.Texture, ERHIAccess::CopySrc);
		}
		for (const FPendingResponseBuffer& Buffer : Response.Buffers)
		{
			PassParameters->Buffers.Emplace(Buffer.Buffer, ERHIAccess::CopySrc);
		}

		RDG_GPU_MASK_SCOPE(GraphBuilder, FRHIGPUMask::All());
		GraphBuilder.AddPass(
			RDG_EVENT_NAME("RenderResponseTransfer"),
			PassParameters,
			ERDGPassFlags::Copy | ERDGPassFlags::NeverCull,
			[PassParameters, TextureRects = MoveTemp(TextureRects), SourceGPUIndex, DestGPUIndices = MoveTemp(DestGPUIndices)](FRHICommandList& RHICmdList)
		{
			TArray<FTransferResourceParams, TInlineAllocator<2>> TransferParams;
			for (const uint32 DestGPUIndex : DestGPUIndices)
			{
				for (int32 TextureIndex = 0; TextureIndex < PassParameters->Textures.Num(); ++TextureIndex)
				{
					FRHITexture* Texture = PassParameters->Textures[TextureIndex]->GetRHI();
					const FIntRect& Rect = TextureRects[TextureIndex];
					if (Rect.IsEmpty())
					{
						TransferParams.Emplace(Texture, SourceGPUIndex, DestGPUIndex, true, true);
					}
					else
					{
						// Not SetRect, which turns a full-extent rect into a whole-resource transfer, including the other mips.
						TransferParams.Emplace(Texture, Rect, SourceGPUIndex, DestGPUIndex, true, true);
					}
				}
				for (const FRDGBufferAccess& Buffer : PassParameters->Buffers)
				{
					TransferParams.Emplace(Buffer->GetRHI(), SourceGPUIndex, DestGPUIndex, true, true);
				}
			}
			RHICmdList.TransferResources(TransferParams);
		});
		return true;
	}
#endif

	void FBroker::TransferPendingResponses(FRDGBuilder& GraphBuilder, int32 ViewIndex, FRHIGPUMask DestGPUMask)
	{
#if WITH_MGPU
		check(IsInRenderingThread());

		for (FSlot& Slot : Slots)
		{
			// Limited slots share the served slot's resources, which that slot transfers. Exported responses are transferred by Finish.
			if (Slot.Request->ViewIndex != ViewIndex || Slot.State != ESlotState::Answered || IsError(Slot.Response.ResultCode)
				|| Private::HasResponsePool(*Slot.Request))
			{
				continue;
			}

			if (!AddResponseTransferPass(GraphBuilder, Slot.Response, Slot.AnswerGPUMask, DestGPUMask))
			{
				Slot.Response.ResultCode = EResultCode::InternalError;
				Slot.Response.Reason = INVTEXT("A response resource isn't allocated on the GPUs it's read on.");
				Slot.Response.Textures.Reset();
				Slot.Response.Buffers.Reset();
			}
		}
#endif
	}

	void FBroker::Finish(FRDGBuilder& GraphBuilder)
	{
		check(IsInRenderingThread());
		ensureMsgf(!AnswerGraphBuilder || AnswerGraphBuilder == &GraphBuilder, TEXT("The render's requests are finished in a different graph than they were answered in."));
		bFinished = true;

		for (FSlot& Slot : Slots)
		{
			const FRequest& Request = *Slot.Request;

			if (Slot.State == ESlotState::Pending)
			{
				if (!TakePoolEntry(Slot))
				{
					Slot.State = ESlotState::Skipped;
				}
				else if (!ViewFamily.Views.IsValidIndex(Request.ViewIndex))
				{
					FailSlot(Slot, EResultCode::BadRequest, FText::Format(
						LOCTEXT("InvalidView", "The view family has no view {0}."), FText::AsNumber(Request.ViewIndex)));
				}
				else
				{
					FailSlot(Slot, EResultCode::NotFound, FText::Format(
						LOCTEXT("NotOffered", "Nothing offered {0} for view {1}."), FText::FromName(Request.Endpoint), FText::AsNumber(Request.ViewIndex)));
				}
			}
			else if (Slot.State == ESlotState::Offered)
			{
				FailSlot(Slot, EResultCode::InternalError, FText::Format(
					LOCTEXT("NotAnswered", "{0} was offered for view {1}, but the request wasn't answered."), FText::FromName(Request.Endpoint), FText::AsNumber(Request.ViewIndex)));
			}
		}

		// After the loop above, so the served slot has its final answer.
		TArray<TPair<TSharedRef<const FRequest>, FResponse>> Exported;
		for (FSlot& Slot : Slots)
		{
			// Still waiting means the served request got no outputs to share, only an error: share that, keeping the slot's own pool textures.
			if (Slot.State == ESlotState::Limited)
			{
				const FPendingResponse& ServedResponse = Slots[Slot.ServedSlot].Response;
				FailSlot(Slot, ServedResponse.ResultCode, ServedResponse.Reason);
				Slot.Response.Data = ServedResponse.Data;
			}

			// Requests without a response pool are only answered in the graph, so their resources stay transient.
			if (Slot.State == ESlotState::Skipped || !Private::HasResponsePool(*Slot.Request))
			{
				continue;
			}

			FResponse Response;
			// Keep failed outputs charged through graph execution and response retirement.
			Response.OutputReservation = MoveTemp(Slot.OutputReservation);
			Response.FrameNumber = Slot.Response.FrameNumber;
#if WITH_MGPU
			if (!AddResponseTransferPass(GraphBuilder, Slot.Response, Slot.AnswerGPUMask, FRHIGPUMask::GPU0()))
			{
				// The pool's textures go back to the client unused below.
				Slot.Response.ResultCode = EResultCode::InternalError;
				Slot.Response.Reason = INVTEXT("A response resource isn't allocated on GPU0, which exported responses are read from.");
				Slot.Response.Textures.Reset();
				Slot.Response.Buffers.Reset();
				Slot.UsedPoolTextures.Reset();
			}
#endif
			Response.ResultCode = Slot.Response.ResultCode;
			Response.Reason = Slot.Response.Reason;
			Response.PrimaryOutput = Slot.Response.PrimaryOutput;
			Response.Data = Slot.Response.Data;
			Response.RequestParameters = Slot.Response.RequestParameters;

			// The client's pool textures were registered in the graph, so exporting returns the client's texture.
			for (const FPendingResponseTexture& Texture : Slot.Response.Textures)
			{
				Response.Textures.Add({ Texture.Name, GraphBuilder.ConvertToExternalTexture(Texture.Texture), Texture.Transform, Texture.bRendererOwned });
				// Overrides a producer's extraction access: later graphs pick up the tracked access, but clients reading outside one can't.
				GraphBuilder.SetTextureAccessFinal(Texture.Texture, ERHIAccess::SRVMask);
			}
			for (const FPendingResponseBuffer& Buffer : Slot.Response.Buffers)
			{
				Response.Buffers.Add({ Buffer.Name, GraphBuilder.ConvertToExternalBuffer(Buffer.Buffer) });
			}

			// The pool's textures go back to the client with the response; those no output was drawn into hold none.
			// Tracked by index, as a client may use one texture for several outputs.
			for (int32 PoolTextureIndex = 0; PoolTextureIndex < Slot.PoolTextures.Num(); PoolTextureIndex++)
			{
				const bool bHoldsOutput = Slot.UsedPoolTextures.IsValidIndex(PoolTextureIndex) && Slot.UsedPoolTextures[PoolTextureIndex];
				if (!bHoldsOutput)
				{
					const FResponseTexture& PoolTexture = Slot.PoolTextures[PoolTextureIndex];
					Response.Textures.Add({ PoolTexture.Name, PoolTexture.Texture });
				}
			}

			Exported.Emplace(Slot.Request, MoveTemp(Response));
		}

		if (!Exported.IsEmpty())
		{
			GraphBuilder.AddPostExecuteCallback([Exported = MoveTemp(Exported)]() mutable
			{
				for (TPair<TSharedRef<const FRequest>, FResponse>& Entry : Exported)
				{
					Private::EnqueueResponse(*Entry.Key, MoveTemp(Entry.Value));
				}
			});

			// After the callback above queued the responses.
			Readback::ProcessResponses(GraphBuilder);
		}

#if UE_WITH_RENDER_ENDPOINT_DISCOVERY
		if (IsGatheringEndpoints())
		{
			UE::Renderer::Requests::Private::PublishOffers(ViewFamily.RenderContext, MoveTemp(Offers));
		}
#endif
	}
}

#undef LOCTEXT_NAMESPACE
