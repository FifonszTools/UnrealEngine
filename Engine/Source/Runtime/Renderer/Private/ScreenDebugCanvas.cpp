// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ScreenDebugCanvas.h"

#include "BatchedElements.h"
#include "Fonts/FontAtlasRHI.h"
#include "Fonts/FontCache.h"
#include "Fonts/GlyphQuadBuilder.h"
#include "Fonts/LegacyFontInfoCache.h"
#include "Fonts/SlateFontInfo.h"
#include "GlobalRenderResources.h"
#include "MeshPassProcessor.h"
#include "Misc/App.h"
#include "Misc/CoreDelegates.h"
#include "RenderGraphBuilder.h"
#include "RenderingAvailable.h"
#include "RenderTarget.h"
#include "RenderUtils.h"
#include "RenderingThread.h"
#include "RHIStaticStates.h"
#include "SceneView.h"
#include "SimpleElementBlendMode.h"
#include "Templates/UniquePtr.h"
#include "UObject/UObjectBase.h"

namespace
{
	struct FScreenDebugFonts
	{
		TSharedRef<FFontCache> FontCache;
		FSlateFontInfo FontInfos[static_cast<int32>(EScreenDebugFont::Num)];
	};

	/** The fonts every engine font resolves to unless a project names its own: the default font at 10 points. */
	constexpr float GScreenDebugFontSize = 10.0f;
	constexpr float GScreenDebugSmallFontSize = 8.0f;
}

/** Created and destroyed by the game thread. */
static TUniquePtr<FScreenDebugFonts> GScreenDebugFonts;

/** The same object, for the rendering thread: set and cleared by render commands. */
static FScreenDebugFonts* GScreenDebugFontsRenderThread = nullptr;

#if WITH_EDITOR
static UE::RenderCore::FOnRenderingAvailableRegistration GScreenDebugFontsRenderingAvailable;
#endif // WITH_EDITOR

struct FScreenDebugCanvas::FElementBatch
{
	FBatchedElements Elements;
	FMatrix Transform;
	const FTexture* Texture;
	ESimpleElementBlendMode BlendMode;
	bool bIsLines;
};

static void CreateScreenDebugFonts()
{
	checkf(IsInGameThread(), TEXT("The screen debug fonts are created by the game thread."));
	checkf(!GScreenDebugFonts, TEXT("The screen debug fonts were created twice (InitFonts called twice?)."));

	const bool bAllowNonAtlasedTextures = false;
	const TSharedRef<const FCompositeFont> DefaultFont = FLegacyFontInfoCache::Get().GetDefaultFont();
	GScreenDebugFonts = TUniquePtr<FScreenDebugFonts>(new FScreenDebugFonts{
		.FontCache = MakeShared<FFontCache>(MakeShared<FFontAtlasRHIFactory>(FFontAtlasSizes(), bAllowNonAtlasedTextures), ETextureAtlasThreadId::Render),
		.FontInfos = {
			FSlateFontInfo(DefaultFont, GScreenDebugFontSize, TEXT("Regular")),
			FSlateFontInfo(DefaultFont, GScreenDebugFontSize, TEXT("Mono")),
			FSlateFontInfo(DefaultFont, GScreenDebugSmallFontSize, TEXT("Mono")),
		},
	});

	ENQUEUE_RENDER_COMMAND(InitScreenDebugFonts)([Fonts = GScreenDebugFonts.Get()](FRHICommandListImmediate&)
	{
		GScreenDebugFontsRenderThread = Fonts;
	});
}

static FDelegateHandle GScreenDebugFontsPostEngineInitHandle;

static void CreateScreenDebugFontsWhenObjectsExist()
{
	// The default font is held by a garbage collector referencer, which is an object.
	if (UObjectInitialized())
	{
		CreateScreenDebugFonts();
	}
	else
	{
		GScreenDebugFontsPostEngineInitHandle = FCoreDelegates::GetOnPostEngineInit().AddStatic(&CreateScreenDebugFonts);
	}
}

void FScreenDebugCanvas::InitFonts()
{
	// A process that never renders creates no fonts, and an editor that brings rendering up late creates them then.
#if WITH_EDITOR
	GScreenDebugFontsRenderingAvailable.RunWhenAvailable(ERenderingAvailablePhase::Dependents, &CreateScreenDebugFontsWhenObjectsExist);
#else // WITH_EDITOR
	if (FApp::CanEverRender())
	{
		CreateScreenDebugFontsWhenObjectsExist();
	}
#endif // WITH_EDITOR
}

void FScreenDebugCanvas::ShutdownFonts()
{
	checkf(IsInGameThread(), TEXT("The screen debug fonts are destroyed by the game thread."));

#if WITH_EDITOR
	GScreenDebugFontsRenderingAvailable.Reset();
#endif // WITH_EDITOR
	FCoreDelegates::GetOnPostEngineInit().Remove(GScreenDebugFontsPostEngineInitHandle);

	if (!GScreenDebugFonts)
	{
		return;
	}

	ENQUEUE_RENDER_COMMAND(ShutdownScreenDebugFonts)([](FRHICommandListImmediate&)
	{
		GScreenDebugFontsRenderThread->FontCache->ReleaseResources();
		GScreenDebugFontsRenderThread = nullptr;
	});
	FlushRenderingCommands();

	// The pages hand their textures to the rendering thread to delete, which must happen before the RHI goes.
	GScreenDebugFonts.Reset();
	FlushRenderingCommands();
}

FIntPoint FScreenDebugCanvas::MeasureString(FStringView Text, EScreenDebugFont Font)
{
	FScreenDebugFonts* const Fonts = GScreenDebugFontsRenderThread;
	if (!Fonts)
	{
		return FIntPoint::ZeroValue;
	}

	const FSlateFontInfo& FontInfo = Fonts->FontInfos[static_cast<int32>(Font)];
	FCharacterList& CharacterList = Fonts->FontCache->GetCharacterList(FontInfo, 1.0f);
	const FVector2D Size = UE::Font::LayoutCharacters(CharacterList, Text, FontInfo.FontFallback, FVector2D::UnitVector, 0.0f,
		[](const FCharacterEntry&, bool, float, float) {});
	return FIntPoint(FMath::TruncToInt32(Size.X), FMath::TruncToInt32(Size.Y));
}

int32 FScreenDebugCanvas::GetMaxCharHeight(EScreenDebugFont Font)
{
	FScreenDebugFonts* const Fonts = GScreenDebugFontsRenderThread;
	if (!Fonts)
	{
		return 0;
	}

	return Fonts->FontCache->GetCharacterList(Fonts->FontInfos[static_cast<int32>(Font)], 1.0f).GetMaxHeight();
}

FMatrix FScreenDebugCanvas::CalcBaseTransform2D(uint32 SizeX, uint32 SizeY)
{
	const double HalfSizeX = FMath::Max<uint32>(SizeX, 1) / 2.0;
	const double HalfSizeY = FMath::Max<uint32>(SizeY, 1) / 2.0;

	return AdjustProjectionMatrixForRHI(
		FMatrix(
			FPlane(1.0 / HalfSizeX, 0.0, 0.0, 0.0),
			FPlane(0.0, -1.0 / HalfSizeY, 0.0, 0.0),
			FPlane(0.0, 0.0, 1.0, 0.0),
			FPlane(-1.0, 1.0, 0.0, 1.0)));
}

FScreenDebugCanvas::FScreenDebugCanvas(FRDGBuilder& InGraphBuilder, const FSceneView& View, const FScreenPassRenderTarget& InOutput)
	: GraphBuilder(InGraphBuilder)
	, ElementBatches(*InGraphBuilder.AllocObject<TArray<FElementBatch*>>())
	, Output(InOutput)
	, ViewRect(InOutput.ViewRect)
	, DPIScale(View.Family->DebugDPIScale)
	, ShaderPlatform(View.GetShaderPlatform())
{
	const FIntPoint Extent = Output.Texture->Desc.Extent;
	BaseTransform = FScaleMatrix(DPIScale) * CalcBaseTransform2D(Extent.X, Extent.Y);
}

FScreenDebugCanvas::FElementBatch& FScreenDebugCanvas::GetElementBatch(bool bIsLines, const FTexture* Texture, ESimpleElementBlendMode BlendMode, const FMatrix& Transform)
{
	if (!ElementBatches.IsEmpty())
	{
		FElementBatch& Last = *ElementBatches.Last();
		if (Last.bIsLines == bIsLines && Last.Texture == Texture && Last.BlendMode == BlendMode && Last.Transform == Transform)
		{
			return Last;
		}
	}

	FElementBatch* const Batch = GraphBuilder.AllocObject<FElementBatch>();
	Batch->Transform = Transform;
	Batch->Texture = Texture;
	Batch->BlendMode = BlendMode;
	Batch->bIsLines = bIsLines;
	ElementBatches.Add(Batch);
	return *Batch;
}

int32 FScreenDebugCanvas::DrawShadowedString(double X, double Y, FStringView Text, const FLinearColor& Color, const FLinearColor& ShadowColor, EScreenDebugFont Font)
{
	// The shadow fades with the text.
	const FTextUnderlay Shadow{ FVector2f(DPIScale, DPIScale), FLinearColor(ShadowColor.R, ShadowColor.G, ShadowColor.B, Color.A) };
	return DrawStringInternal(X, Y, Text, Color, MakeConstArrayView(&Shadow, 1), Font);
}

int32 FScreenDebugCanvas::DrawOutlinedString(double X, double Y, FStringView Text, const FLinearColor& Color, const FLinearColor& OutlineColor, EScreenDebugFont Font)
{
	const FTextUnderlay Outline[] =
	{
		{ FVector2f(-1.0f, -1.0f), OutlineColor },
		{ FVector2f(-1.0f, 1.0f), OutlineColor },
		{ FVector2f(1.0f, 1.0f), OutlineColor },
		{ FVector2f(1.0f, -1.0f), OutlineColor },
	};
	return DrawStringInternal(X, Y, Text, Color, Outline, Font);
}

int32 FScreenDebugCanvas::DrawString(double X, double Y, FStringView Text, const FLinearColor& Color, EScreenDebugFont Font)
{
	return DrawStringInternal(X, Y, Text, Color, {}, Font);
}

int32 FScreenDebugCanvas::DrawStringInternal(double X, double Y, FStringView Text, const FLinearColor& Color, TConstArrayView<FTextUnderlay> Underlays, EScreenDebugFont Font)
{
	checkf(IsInRenderingThread(), TEXT("The screen debug fonts belong to the rendering thread."));

	FScreenDebugFonts* const Fonts = GScreenDebugFontsRenderThread;
	if (!Fonts || Text.IsEmpty())
	{
		return 0;
	}

	FFontCache& FontCache = Fonts->FontCache.Get();
	const FSlateFontInfo& FontInfo = Fonts->FontInfos[static_cast<int32>(Font)];
	// Text is laid out in pixels of the render target, so that glyphs are rasterized at the size they show at.
	FCharacterList& CharacterList = FontCache.GetCharacterList(FontInfo, DPIScale);
	const FMatrix TextTransform = FScaleMatrix(1.0f / DPIScale) * BaseTransform;
	const FVector2D DrawPosition(X * DPIScale, Y * DPIScale);
	const float MaxHeight = CharacterList.GetMaxHeight();
	const float Depth = 1.0f;

	FBatchedElements* Elements = nullptr;
	const FTexture* PageTexture = nullptr;
	ESimpleElementBlendMode PageBlendMode = SE_BLEND_TranslucentAlphaOnly;
	FLinearColor PageColor = Color;
	uint32 PageIndex = 0;
	float InvPageSizeX = 0.0f;
	float InvPageSizeY = 0.0f;

	const FVector2D Size = UE::Font::LayoutCharacters(CharacterList, Text, FontInfo.FontFallback, FVector2D::UnitVector, 0.0f,
		[&](const FCharacterEntry& Entry, bool bIsWhitespace, float LineX, float PosY)
		{
			if (bIsWhitespace)
			{
				return;
			}

			if (!PageTexture || Entry.TextureIndex != PageIndex)
			{
				PageIndex = Entry.TextureIndex;
				IFontTexture* const Page = FontCache.GetFontTexture(PageIndex);
				PageTexture = Page->GetEngineTexture();

				// A color page holds the glyph's own colors.
				const bool bIsColorPage = Page->GetContentType() == EFontAtlasContentType::Color;
				PageBlendMode = bIsColorPage ? SE_BLEND_Translucent : SE_BLEND_TranslucentAlphaOnly;
				PageColor = bIsColorPage ? FLinearColor::White : Color;

				const bool bIsLines = false;
				Elements = &GetElementBatch(bIsLines, PageTexture, PageBlendMode, TextTransform).Elements;

				InvPageSizeX = 1.0f / PageTexture->GetSizeX();
				InvPageSizeY = 1.0f / PageTexture->GetSizeY();
			}

			const UE::Font::FGlyphQuad Quad = UE::Font::FGlyphQuad::Make(Entry, InvPageSizeX, InvPageSizeY, FVector2D::UnitVector, MaxHeight);

			const auto AddQuad = [&](const FVector2f& Offset, const FLinearColor& QuadColor)
			{
				const FVector4f Rect = Quad.GetRect(DrawPosition, Offset, LineX, PosY, FVector2D::UnitVector, Depth);
				const int32 V00 = Elements->AddVertexf(FVector4f(Rect.X, Rect.Y, 0.0f, Depth), FVector2f(Quad.U0, Quad.V0), QuadColor, FHitProxyId());
				const int32 V10 = Elements->AddVertexf(FVector4f(Rect.Z, Rect.Y, 0.0f, Depth), FVector2f(Quad.U1, Quad.V0), QuadColor, FHitProxyId());
				const int32 V01 = Elements->AddVertexf(FVector4f(Rect.X, Rect.W, 0.0f, Depth), FVector2f(Quad.U0, Quad.V1), QuadColor, FHitProxyId());
				const int32 V11 = Elements->AddVertexf(FVector4f(Rect.Z, Rect.W, 0.0f, Depth), FVector2f(Quad.U1, Quad.V1), QuadColor, FHitProxyId());
				Elements->AddTriangle(V00, V10, V11, PageTexture, PageBlendMode);
				Elements->AddTriangle(V00, V11, V01, PageTexture, PageBlendMode);
			};

			for (const FTextUnderlay& Underlay : Underlays)
			{
				AddQuad(Underlay.Offset, Underlay.Color);
			}

			AddQuad(FVector2f::ZeroVector, PageColor);
		});

	bHasText = true;
	return FMath::TruncToInt32(Size.Y);
}

void FScreenDebugCanvas::DrawTile(double X, double Y, double SizeX, double SizeY, const FLinearColor& Color, EScreenDebugTileBlend Blend)
{
	static constexpr ESimpleElementBlendMode BlendModes[] = { SE_BLEND_Translucent, SE_BLEND_AlphaBlend, SE_BLEND_Opaque };
	static_assert(UE_ARRAY_COUNT(BlendModes) == static_cast<int32>(EScreenDebugTileBlend::Num), "Every EScreenDebugTileBlend needs a blend mode");
	const ESimpleElementBlendMode BlendMode = BlendModes[static_cast<int32>(Blend)];
	const bool bIsLines = false;
	FBatchedElements& Elements = GetElementBatch(bIsLines, GWhiteTexture, BlendMode, BaseTransform).Elements;

	const float Left = static_cast<float>(X);
	const float Top = static_cast<float>(Y);
	const float Right = static_cast<float>(X + SizeX);
	const float Bottom = static_cast<float>(Y + SizeY);
	const int32 V00 = Elements.AddVertexf(FVector4f(Left, Top, 0.0f, 1.0f), FVector2f(0.0f, 0.0f), Color, FHitProxyId());
	const int32 V10 = Elements.AddVertexf(FVector4f(Right, Top, 0.0f, 1.0f), FVector2f(1.0f, 0.0f), Color, FHitProxyId());
	const int32 V01 = Elements.AddVertexf(FVector4f(Left, Bottom, 0.0f, 1.0f), FVector2f(0.0f, 1.0f), Color, FHitProxyId());
	const int32 V11 = Elements.AddVertexf(FVector4f(Right, Bottom, 0.0f, 1.0f), FVector2f(1.0f, 1.0f), Color, FHitProxyId());
	Elements.AddTriangle(V00, V10, V11, GWhiteTexture, BlendMode);
	Elements.AddTriangle(V00, V11, V01, GWhiteTexture, BlendMode);
}

void FScreenDebugCanvas::DrawLine(const FVector2D& Start, const FVector2D& End, const FLinearColor& Color, float Thickness)
{
	const bool bIsLines = true;
	FBatchedElements& Elements = GetElementBatch(bIsLines, nullptr, SE_BLEND_MAX, BaseTransform).Elements;
	Elements.AddLine(FVector(Start.X, Start.Y, 0.0), FVector(End.X, End.Y, 0.0), Color, FHitProxyId(), Thickness);
}

void FScreenDebugCanvas::DrawBox(const FVector2D& Position, const FVector2D& Size, const FLinearColor& Color, float Thickness)
{
	const FVector2D TopRight(Position.X + Size.X, Position.Y);
	const FVector2D BottomRight(Position.X + Size.X, Position.Y + Size.Y);
	const FVector2D BottomLeft(Position.X, Position.Y + Size.Y);

	DrawLine(Position, TopRight, Color, Thickness);
	DrawLine(TopRight, BottomRight, Color, Thickness);
	DrawLine(BottomRight, BottomLeft, Color, Thickness);
	DrawLine(BottomLeft, Position, Color, Thickness);
}

void FScreenDebugCanvas::AddPass(FRDGEventName&& PassName)
{
	if (bHasText)
	{
		// Upload the glyphs that this canvas added to the pages, before the pass reads them.
		GScreenDebugFontsRenderThread->FontCache->UpdateCache();
	}

	if (ElementBatches.IsEmpty())
	{
		return;
	}

	const FIntRect TargetRect(FIntPoint::ZeroValue, Output.Texture->Desc.Extent);
	const FIntRect ViewportRect = (bIsScaledToRenderTarget || ViewRect.Area() <= 0) ? TargetRect : ViewRect;

	FRenderTargetParameters* PassParameters = GraphBuilder.AllocParameters<FRenderTargetParameters>();
	PassParameters->RenderTargets[0] = FRenderTargetBinding(Output.Texture, ERenderTargetLoadAction::ELoad);

	GraphBuilder.AddPass(MoveTemp(PassName), PassParameters, ERDGPassFlags::Raster,
		[&Batches = ElementBatches, ViewportRect, TargetRect, LocalShaderPlatform = ShaderPlatform](FRDGAsyncTask, FRHICommandList& RHICmdList)
		{
			RHICmdList.SetViewport(static_cast<float>(ViewportRect.Min.X), static_cast<float>(ViewportRect.Min.Y), 0.0f,
				static_cast<float>(ViewportRect.Max.X), static_cast<float>(ViewportRect.Max.Y), 1.0f);

			FMeshPassProcessorRenderState DrawRenderState;
			DrawRenderState.SetDepthStencilState(TStaticDepthStencilState<false, CF_Always>::GetRHI());

			const float Gamma = 1.0f / FRenderTarget::GetDefaultDisplayGamma();
			const bool bIsHitTesting = false;

			for (const FElementBatch* Batch : Batches)
			{
				const FSceneView ProxyView = FBatchedElements::CreateProxySceneView(Batch->Transform, TargetRect, LocalShaderPlatform);
				Batch->Elements.Draw(RHICmdList, DrawRenderState, ProxyView, bIsHitTesting, Gamma);
			}
		});
}

void AddDrawScreenDebugPass(FRDGBuilder& GraphBuilder, FRDGEventName&& PassName, const FSceneView& View,
	const FScreenPassRenderTarget& Output, TFunctionRef<void(FScreenDebugCanvas&)> Function)
{
	checkf(Output.IsValid(), TEXT("The screen debug pass '%s' has no render target."), PassName.GetTCHAR());

	FScreenDebugCanvas Canvas(GraphBuilder, View, Output);
	Function(Canvas);
	Canvas.AddPass(MoveTemp(PassName));
}
