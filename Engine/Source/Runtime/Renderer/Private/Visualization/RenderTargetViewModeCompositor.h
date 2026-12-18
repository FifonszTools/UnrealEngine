// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "PostProcess/PostProcessEndpoints.h"
#include "RenderBroker.h"
#include "ScreenPass.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"

/** Whether the renderer's visualization endpoints and view mode compositors are compiled in. */
#ifndef UE_WITH_RENDER_VISUALIZATION
#define UE_WITH_RENDER_VISUALIZATION (!UE_BUILD_SHIPPING)
#endif

class FScreenDebugCanvas;
class FRDGBuilder;
class FSceneRenderer;
class FViewInfo;
enum class EDisplayCompositeFlags : uint16;

namespace UE::Renderer::ViewModes
{
	/**
	 * Composes view modes into the view family's render target, for the runtime viewport. Requests the endpoints its view
	 * modes need from the render, and composes the pending responses: layering, labels, legends, ...
	 * The requests should have no response pool, so their resources stay transient.
	 */
	class IRenderTargetViewModeCompositor
	{
	public:
		virtual ~IRenderTargetViewModeCompositor() = default;

		/**
		 * Translates the view mode settings (show flags, console variables, ...) of the renderer's views to requests, and adds
		 * them to its broker. Returns whether there's anything to compose.
		 */
		virtual bool AddRequests(FSceneRenderer& Renderer) = 0;

		/** Draws a view's view modes into Output. */
		virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const = 0;
	};

	/** Adds an internal request for an endpoint to the renderer. */
	TSharedRef<const Requests::FRequest> AddViewRequest(FSceneRenderer& Renderer, int32 ViewIndex, FName Endpoint, float Scale = 1.0f, FInstancedStruct Parameters = FInstancedStruct());

	/** Adds an internal request for an endpoint to the renderer, with a transform for all its texture outputs. */
	TSharedRef<const Requests::FRequest> AddViewRequest(FSceneRenderer& Renderer, int32 ViewIndex, FName Endpoint, const Requests::FOutputTransform& DefaultOutputTransform,
		FInstancedStruct Parameters = FInstancedStruct());

	/** The response to a request, or null if there's no request, or it wasn't answered or failed. */
	const Requests::FPendingResponse* GetResponse(const FSceneRenderer& Renderer, const TSharedPtr<const Requests::FRequest>& Request);

	/** Why GetResponse returns null for a request, prefixed with its endpoint, or empty if there's no request or it was served. */
	FString GetResponseFailure(const FSceneRenderer& Renderer, const TSharedPtr<const Requests::FRequest>& Request);

	/** The first texture of a response, or an invalid texture. */
	FScreenPassTexture GetTexture(const Requests::FPendingResponse* Response);

	/**
	 * The rect of the view in the view family texture, the Output view rect of IRenderTargetViewModeCompositor::Compose. Only valid once the view
	 * rects are prepared, after IRenderTargetViewModeCompositor::AddRequests: RawOutput views output their ViewRect.
	 */
	FIntRect GetOutputRect(const FViewInfo& View);

	/**
	 * Where a texture covering the whole view, like an endpoint output in view space, maps to when Rect shows the view as presented. The
	 * secondary upscale crops the view, e.g. camera overscan's border, so the whole view extends past Rect; stretching it over this rect and
	 * drawing only Rect shows the framing of the final image. Rect itself when the view isn't cropped, see IsSecondaryViewCropApplied.
	 */
	FIntRect GetUncroppedViewRect(const FViewInfo& View, const FIntRect& Rect);

	/**
	 * Whether the view's final image is the crop rect of the view: when its post processing ran the secondary upscale, which mobile post
	 * processing only does for a secondary spatial upscaler. See SetPostProcessingOutput.
	 */
	bool IsSecondaryViewCropApplied(const FViewInfo& View);

	/** The part of the view the presented image shows, in UV of the whole view: (0, 0) to (1, 1) when not cropped. See GetUncroppedViewRect. */
	FBox2f GetViewCropUVRect(const FViewInfo& View);

	/** The texture output of that name of a response, or an invalid texture. */
	FScreenPassTexture GetTexture(const Requests::FPendingResponse* Response, FName Output);

	/** The buffer output of that name of a response, or null. */
	FRDGBufferRef GetBuffer(const Requests::FPendingResponse* Response, FName Output);

	/**
	 * Tells the view mode compositor about the view's final image: its encoding, and whether the secondary upscale produced it, cropping
	 * the view. Called by post processing.
	 */
	void SetPostProcessingOutput(const FViewInfo& View, EDisplayColorEncoding Encoding, bool bSecondaryUpscale);

	/** Composes the view modes of all systems, listed in the cpp. */
	class FRenderTargetViewModeCompositor final : public IRenderTargetViewModeCompositor
	{
	public:
		virtual bool AddRequests(FSceneRenderer& Renderer) override;
		virtual void Compose(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, int32 ViewIndex, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding) const override;

		/** Whether the view family composes view modes. Families without on-screen debug (scene captures, thumbnails, asset previews), hit proxies, and families that don't resolve into their target compose nothing. */
		static bool ShouldCompose(const FSceneViewFamily& ViewFamily);

		/**
		 * Clears the show flags of the view modes the compositor draws when it won't draw them for the family, e.g. for scene captures
		 * into scene textures or custom render passes. Some of them also change how the scene renders, e.g. VisualizeDOF skips depth of
		 * field, which would otherwise apply with no view mode to show for it. Endpoint requests don't depend on the show flags. Call
		 * before DebugViewModes::DisableViewModeWithoutCompositor, which also turns off the debug view shader mode.
		 */
		static void DisableViewModesWithoutCompositor(FSceneViewFamily& ViewFamily);

		/** Composes all views into the view family's render target. Call at the end of the render's graph, before the broker finishes. */
		void ComposeViewFamily(FRDGBuilder& GraphBuilder, const FSceneRenderer& Renderer, FRDGTextureRef ViewFamilyTexture) const;

	private:
		friend void SetPostProcessingOutput(const FViewInfo& View, EDisplayColorEncoding Encoding, bool bSecondaryUpscale);
		friend bool IsSecondaryViewCropApplied(const FViewInfo& View);

		/** See SetPostProcessingOutput. Views without post processing keep the defaults. */
		struct FViewOutput
		{
			EDisplayColorEncoding Encoding = EDisplayColorEncoding::OutputDevice;
			bool bSecondaryUpscale = false;
		};

		/** The output of the view, or null without a view mode compositor. */
		static FViewOutput* FindViewOutput(const FViewInfo& View);

		/** The systems' compositors with requests, composed in this order. */
		TArray<TUniquePtr<IRenderTargetViewModeCompositor>> Compositors;

		/** Per view. */
		TArray<FViewOutput, TInlineAllocator<1>> ViewOutputs;
	};
	
	/**
	 * Draws Input, covering the whole view, into Output's view rect in grayscale, to show a view mode's colors over the scene. Input and Output
	 * share their encoding. See GetUncroppedViewRect.
	 */
	void AddDesaturatePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Input, const FScreenPassRenderTarget& Output);

	/** The AddDisplayCompositePass flags that decode a foreground holding color in Encoding. */
	EDisplayCompositeFlags GetDisplayCompositeFlags(EDisplayColorEncoding Encoding);

	/**
	 * AddDisplayCompositePass of Source stretched over DestRect, clipped to Output's view rect so it can't draw over a neighboring view.
	 * DestRect is in texels of Output's texture. PreExposure is that of a SceneReferred Source.
	 */
	void AddClippedDisplayCompositePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Source, const FIntRect& DestRect,
		const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding, EDisplayCompositeFlags Flags, float PreExposure = 1.0f);

	/**
	 * Draws Source, display-referred color in SourceEncoding covering the whole view, into Output's view rect, replacing what's there: a copy
	 * when the encodings and sizes match and the view isn't cropped, e.g. for color drawn into the post processing chain's scene color,
	 * otherwise filtered from Source's mips, decoded per SourceEncoding. See GetUncroppedViewRect.
	 */
	void AddDrawDisplayTexturePass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& Source, EDisplayColorEncoding SourceEncoding,
		const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding);

	/** A layer of AddViewLayersPass. */
	struct FViewLayer
	{
		FScreenPassTexture Texture;
		/** None by default. */
		EDisplayCompositeFlags Flags{};

		/** Texture shows the output's view rect as presented, rather than the whole view. See GetUncroppedViewRect. */
		bool bCroppedToOutput = false;
	};

	/**
	 * Draws SceneColor (PostProcess.SceneColor, in OutputEncoding), desaturated if requested, with Layers composited over it in order into
	 * Output's view rect, replacing what's there; without scene color, the layers are composited over black. Layers blend in linear space,
	 * which reads the color under them, and Output can be a back buffer that can't be read: they're blended in offscreen textures, the last
	 * of which is drawn into Output. Invalid layers are skipped; nothing is drawn without a valid one. See GetUncroppedViewRect.
	 */
	void AddViewLayersPass(FRDGBuilder& GraphBuilder, const FViewInfo& View, const FScreenPassTexture& SceneColor, bool bDesaturateSceneColor,
		TConstArrayView<FViewLayer> Layers, const FScreenPassRenderTarget& Output, EDisplayColorEncoding OutputEncoding);

	/**
	 * AddDrawScreenDebugPass whose canvas draws in texels relative to Output's view rect, matching the passes drawn into the view rect.
	 * By default, a canvas spreads the whole render target over its view rect. The base transform has no DPI scale, so text item
	 * positions are texels too (their DPI scaling cancels out) and glyphs are drawn at the font's size.
	 */
	void AddDrawViewCanvasPass(FRDGBuilder& GraphBuilder, FRDGEventName&& PassName, const FViewInfo& View, const FScreenPassRenderTarget& Output,
		TFunctionRef<void(FScreenDebugCanvas&)> Function);
}
