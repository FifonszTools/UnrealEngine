// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "RDGEndpoints.h"
#include "ShowFlags/EditorShowFlags.h"
#include "GlobalShader.h"
#include "RDGEndpointProvider.h"
#include "RenderBroker.h"
#include "RenderGraphUtils.h"
#include "SceneRendering.h"
#include "ShaderParameterStruct.h"

#define LOCTEXT_NAMESPACE "RDGEndpoints"

#if UE_RDG_SUPPORTS_OBSERVER
class FRDGEndpointCopyStencilCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRDGEndpointCopyStencilCS);
	SHADER_USE_PARAMETER_STRUCT(FRDGEndpointCopyStencilCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE_SRV(Texture2D<uint4>, DepthStencilTexture)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<uint>, RWStencilTexture)
		SHADER_PARAMETER(FUintVector2, Extent)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FRDGEndpointCopyStencilCS, "/Engine/Private/RDGEndpointStencil.usf", "CopyStencilCS", SF_Compute);
#endif

namespace UE::Renderer::RDGEndpoints
{
	static FName MakeEndpointName(FStringView Prefix, FStringView ResourceName)
	{
		TStringBuilder<256> Name;
		Name << Prefix << ResourceName;
		return FName(Name.ToView());
	}

	FName GetTextureEndpoint(FStringView ResourceName)
	{
		return MakeEndpointName(TexturePrefix, ResourceName);
	}

	FName GetBufferEndpoint(FStringView ResourceName)
	{
		return MakeEndpointName(BufferPrefix, ResourceName);
	}

#if UE_RDG_SUPPORTS_OBSERVER
	TUniquePtr<FResourceEndpointProvider> FResourceEndpointProvider::Create(FSceneRenderer& Renderer)
	{
		if (Renderer.ViewFamily.EngineShowFlags.As<FEditorShowFlags>().HitProxies)
		{
			return nullptr;
		}

		// Unless a listing gathers them, the endpoints are only offered to requests, so observing the graph is wasted without any.
		const Requests::FBroker& Broker = *Renderer.RenderBroker;
		if (!Broker.IsGatheringEndpoints()
			&& !Broker.HasRequestForEndpointStartingWith(TexturePrefix)
			&& !Broker.HasRequestForEndpointStartingWith(BufferPrefix))
		{
			return nullptr;
		}

		return MakeUnique<FResourceEndpointProvider>(Renderer);
	}

	FResourceEndpointProvider::FResourceEndpointProvider(FSceneRenderer& InRenderer)
		: Renderer(InRenderer)
	{
	}

	FResourceEndpointProvider::~FResourceEndpointProvider()
	{
	}

	void FResourceEndpointProvider::Begin(FRDGBuilder& GraphBuilder)
	{
		// Renders observe the graph one after the other.
		if (!ensureMsgf(!GraphBuilder.GetObserver(), TEXT("Cannot observe the render graph, the observer slot is occupied.")))
		{
			return;
		}

		ObservedGraph = &GraphBuilder;
		GraphBuilder.SetObserver(this);
	}

	void FResourceEndpointProvider::Finish(FRDGBuilder& GraphBuilder)
	{
		if (!ObservedGraph)
		{
			return;
		}

		check(ObservedGraph == &GraphBuilder);
		GraphBuilder.SetObserver(nullptr);
		ObservedGraph = nullptr;

		Requests::FBroker& Broker = *Renderer.RenderBroker;
		for (const FResource& Resource : Resources)
		{
			// Requests for resources the render didn't write are left to the broker, which reports them as not offered.
			for (int32 RequestIndex = 0; RequestIndex < Resource.Requests.Num(); ++RequestIndex)
			{
				if (Resource.Answered[RequestIndex])
				{
					continue;
				}

				const Requests::FRequest& Request = *Resource.Requests[RequestIndex];
				const FRDGResourceEndpointParameters* Parameters = Request.Parameters.GetPtr<FRDGResourceEndpointParameters>();
				if (!Parameters || Parameters->Version == INDEX_NONE)
				{
					Respond(GraphBuilder, Resource, Request, Resource.VersionCount - 1);
				}
				else
				{
					Broker.Fail(Request, Requests::EResultCode::NotFound, FText::Format(
						LOCTEXT("VersionNotWritten", "{0} was written {1} times by this render, so it has no version {2}."),
						FText::FromName(Resource.Endpoint),
						Resource.VersionCount,
						Parameters->Version));
				}
			}
		}
	}

	void FResourceEndpointProvider::OnPassAdded(FRDGBuilder& GraphBuilder, const FRDGPass& Pass)
	{
		const FRDGParameterStruct PassParameters = Pass.GetParameters();

		PassParameters.EnumerateTextures([&](FRDGParameter Parameter)
		{
			switch (Parameter.GetType())
			{
			case UBMT_RDG_TEXTURE_ACCESS:
				if (FRDGTextureAccess TextureAccess = Parameter.GetAsTextureAccess(); TextureAccess && IsWritableAccess(TextureAccess.GetAccess()))
				{
					OnTextureWritten(GraphBuilder, TextureAccess.GetTexture());
				}
				break;
			case UBMT_RDG_TEXTURE_ACCESS_ARRAY:
				for (FRDGTextureAccess TextureAccess : Parameter.GetAsTextureAccessArray())
				{
					if (IsWritableAccess(TextureAccess.GetAccess()))
					{
						OnTextureWritten(GraphBuilder, TextureAccess.GetTexture());
					}
				}
				break;
			case UBMT_RDG_TEXTURE_UAV:
				if (FRDGTextureUAVRef UAV = Parameter.GetAsTextureUAV())
				{
					OnTextureWritten(GraphBuilder, UAV->Desc.Texture);
				}
				break;
			case UBMT_RENDER_TARGET_BINDING_SLOTS:
			{
				const FRenderTargetBindingSlots& RenderTargets = Parameter.GetAsRenderTargetBindingSlots();
				RenderTargets.Enumerate([&](FRenderTargetBinding RenderTarget)
				{
					OnTextureWritten(GraphBuilder, RenderTarget.GetTexture());
				});
				if (RenderTargets.DepthStencil.GetDepthStencilAccess().IsAnyWrite())
				{
					OnTextureWritten(GraphBuilder, RenderTargets.DepthStencil.GetTexture());
				}
				break;
			}
			default:
				break;
			}
		});

		PassParameters.EnumerateBuffers([&](FRDGParameter Parameter)
		{
			switch (Parameter.GetType())
			{
			case UBMT_RDG_BUFFER_ACCESS:
				if (FRDGBufferAccess BufferAccess = Parameter.GetAsBufferAccess(); BufferAccess && IsWritableAccess(BufferAccess.GetAccess()))
				{
					OnBufferWritten(GraphBuilder, BufferAccess.GetBuffer());
				}
				break;
			case UBMT_RDG_BUFFER_ACCESS_ARRAY:
				for (FRDGBufferAccess BufferAccess : Parameter.GetAsBufferAccessArray())
				{
					if (IsWritableAccess(BufferAccess.GetAccess()))
					{
						OnBufferWritten(GraphBuilder, BufferAccess.GetBuffer());
					}
				}
				break;
			case UBMT_RDG_BUFFER_UAV:
				if (FRDGBufferUAVRef UAV = Parameter.GetAsBufferUAV())
				{
					OnBufferWritten(GraphBuilder, UAV->GetParent());
				}
				break;
			default:
				break;
			}
		});
	}

	void FResourceEndpointProvider::OnTextureWritten(FRDGBuilder& GraphBuilder, FRDGTextureRef Texture)
	{
		if (!Texture || !Texture->Name || EnumHasAnyFlags(Texture->Desc.Flags, TexCreate_CPUReadback))
		{
			return;
		}

		FResource& Resource = FindOrOfferResource(TextureResources, TexturePrefix, Texture->Name, /*bTexture*/ true);
		Resource.Texture = Texture;
		OnWritten(GraphBuilder, Resource);
	}

	void FResourceEndpointProvider::OnBufferWritten(FRDGBuilder& GraphBuilder, FRDGBufferRef Buffer)
	{
		// Acceleration structures are opaque, driver-specific data that can't leave the acceleration structure state to be copied or read.
		if (!Buffer || !Buffer->Name || EnumHasAnyFlags(Buffer->Desc.Usage, EBufferUsageFlags::AccelerationStructure))
		{
			return;
		}

		FResource& Resource = FindOrOfferResource(BufferResources, BufferPrefix, Buffer->Name, /*bTexture*/ false);
		Resource.Buffer = Buffer;
		OnWritten(GraphBuilder, Resource);
	}

	FResourceEndpointProvider::FResource& FResourceEndpointProvider::FindOrOfferResource(TMap<FString, int32>& ResourcesByName, FStringView Prefix, const TCHAR* Name, bool bTexture)
	{
		// Looked up by view, so nothing is allocated for the names already written.
		const FStringView NameView(Name);
		const uint32 NameHash = GetTypeHash(NameView);
		if (const int32* ResourceIndex = ResourcesByName.FindByHash(NameHash, NameView))
		{
			return Resources[*ResourceIndex];
		}

		const int32 ResourceIndex = Resources.AddDefaulted();
		ResourcesByName.AddByHash(NameHash, FString(NameView), ResourceIndex);

		FResource& Resource = Resources[ResourceIndex];
		Resource.Endpoint = MakeEndpointName(Prefix, NameView);
		Resource.bTexture = bTexture;

		static const FText TextureDescription = LOCTEXT("TextureDescription", "A texture from the render graph, for debugging tools only.");
		static const FText BufferDescription = LOCTEXT("BufferDescription", "A buffer from the render graph, for debugging tools only.");
		const Requests::FEndpointOffer Offer
		{
			.EndpointName = Resource.Endpoint,
			.ParametersType = FRDGResourceEndpointParameters::StaticStruct(),
			.PrimaryOutput = bTexture ? TEXT("Texture") : TEXT("Buffer"),
			.Description = bTexture ? TextureDescription : BufferDescription,
			.Access = ERenderEndpointAccess::Private
		};

		for (const FViewInfo& View : Renderer.Views)
		{
			Resource.Requests.Append(Renderer.RenderBroker->Offer(View, Offer));
		}
		Resource.Answered.Init(false, Resource.Requests.Num());
		return Resource;
	}

	void FResourceEndpointProvider::OnWritten(FRDGBuilder& GraphBuilder, FResource& Resource)
	{
		// Versions count the writes since Begin.
		const int32 Version = Resource.VersionCount++;

		for (int32 RequestIndex = 0; RequestIndex < Resource.Requests.Num(); ++RequestIndex)
		{
			const FRDGResourceEndpointParameters* Parameters = Resource.Requests[RequestIndex]->Parameters.GetPtr<FRDGResourceEndpointParameters>();
			if (!Resource.Answered[RequestIndex] && Parameters && Parameters->Version == Version)
			{
				Respond(GraphBuilder, Resource, *Resource.Requests[RequestIndex], Version);
				Resource.Answered[RequestIndex] = true;
			}
		}
	}

	/** Copies the stencil plane of a subresource of a depth stencil texture into an R8_UINT texture, which the broker can crop and scale. */
	static FRDGTextureRef AddCopyStencilPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, FRDGTextureRef DepthStencilTexture, int32 MipIndex, FIntPoint Extent)
	{
		FRDGTextureRef StencilTexture = GraphBuilder.CreateTexture(
			FRDGTextureDesc::Create2D(Extent, PF_R8_UINT, FClearValueBinding::None, TexCreate_ShaderResource | TexCreate_UAV),
			TEXT("RDGEndpoints.Stencil"));

		FRDGTextureSRVDesc SRVDesc = FRDGTextureSRVDesc::CreateWithPixelFormat(DepthStencilTexture, PF_X24_G8);
		SRVDesc.MipLevel = uint8(MipIndex);
		SRVDesc.NumMipLevels = 1;

		FRDGEndpointCopyStencilCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FRDGEndpointCopyStencilCS::FParameters>();
		PassParameters->DepthStencilTexture = GraphBuilder.CreateSRV(SRVDesc);
		PassParameters->RWStencilTexture = GraphBuilder.CreateUAV(StencilTexture);
		PassParameters->Extent = FUintVector2(Extent.X, Extent.Y);

		TShaderMapRef<FRDGEndpointCopyStencilCS> ComputeShader(View.ShaderMap);
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("CopyStencil"), ComputeShader, PassParameters, FComputeShaderUtils::GetGroupCount(Extent, 8));
		return StencilTexture;
	}

	void FResourceEndpointProvider::Respond(FRDGBuilder& GraphBuilder, const FResource& Resource, const Requests::FRequest& Request, int32 Version)
	{
		Requests::FResponseBuilder Response;

		if (Resource.bTexture && Resource.Texture)
		{
			FRDGTextureRef Texture = Resource.Texture;

			const FRDGResourceEndpointParameters* Parameters = Request.Parameters.GetPtr<FRDGResourceEndpointParameters>();
			const int32 MipIndex = Parameters ? Parameters->MipIndex : 0;
			const int32 Slice = Parameters ? Parameters->Slice : 0;

			const FRDGTextureDesc& Desc = Texture->Desc;
			FIntPoint VisualizeExtent = Texture->GetVisualizeExtent();
			if (VisualizeExtent.X <= 0 || VisualizeExtent.Y <= 0)
			{
				VisualizeExtent = Desc.Extent;
			}
			VisualizeExtent = VisualizeExtent.ComponentMin(Desc.Extent);

			// The region of the subresource that holds the render's views. The broker validates the subresource.
			const int32 MipShift = FMath::Clamp(MipIndex, 0, 31);
			const FIntPoint MipExtent(FMath::Max(VisualizeExtent.X >> MipShift, 1), FMath::Max(VisualizeExtent.Y >> MipShift, 1));

			Requests::FProducedTexture& Produced = Response.Textures.AddDefaulted_GetRef();
			Produced.Name = TEXT("Texture");
			Produced.Texture = FScreenPassTexture(Texture, FIntRect(FIntPoint::ZeroValue, MipExtent));
			Produced.MipIndex = MipIndex;
			Produced.Slice = Slice;
			Produced.Flags = Requests::EResourceExportFlags::Copy;

			// Depth copies are R32F, which can't hold the stencil plane.
			const bool bValidMip = MipIndex >= 0 && MipIndex < int32(Desc.NumMips);
			if (Desc.Format == PF_DepthStencil && Desc.Dimension == ETextureDimension::Texture2D && Desc.NumSamples == 1 && bValidMip
				&& EnumHasAnyFlags(Desc.Flags, TexCreate_ShaderResource))
			{
				Requests::FProducedTexture& Stencil = Response.Textures.AddDefaulted_GetRef();
				Stencil.Name = TEXT("Stencil");
				Stencil.Texture = FScreenPassTexture(AddCopyStencilPass(GraphBuilder, Renderer.Views[Request.ViewIndex], Texture, MipIndex, MipExtent));
				Stencil.Flags = Requests::EResourceExportFlags::None;
			}

			FRDGTextureEndpointData Data;
			Data.Version = Version;
			Data.VersionCount = Resource.VersionCount;
			Data.DescriptionInfo = Translate(Desc).GenerateInfoString();
			Data.Format = uint8(Desc.Format);
			Data.bDepthStencil = EnumHasAnyFlags(Desc.Flags, TexCreate_DepthStencilTargetable);
			Data.VisualizeExtent = VisualizeExtent;
			for (const FViewInfo& View : Renderer.Views)
			{
				Data.ViewRects.Add(View.ViewRect);
			}
			Response.Data = FInstancedStruct::Make(Data);
		}
		else if (!Resource.bTexture && Resource.Buffer)
		{
			Response.Buffers.Add({ TEXT("Buffer"), Resource.Buffer, Requests::EResourceExportFlags::Copy });

			FRDGBufferEndpointData Data;
			Data.Version = Version;
			Data.VersionCount = Resource.VersionCount;
			Response.Data = FInstancedStruct::Make(Data);
		}

		Renderer.RenderBroker->Respond(GraphBuilder, Request, MoveTemp(Response));
	}
#endif // UE_RDG_SUPPORTS_OBSERVER
}

#undef LOCTEXT_NAMESPACE
