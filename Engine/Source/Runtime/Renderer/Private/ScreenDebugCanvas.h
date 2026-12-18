// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "Math/Color.h"
#include "Math/IntPoint.h"
#include "Math/IntRect.h"
#include "Math/Matrix.h"
#include "Math/Vector2D.h"
#include "ScreenPass.h"
#include "Templates/FunctionFwd.h"

class FTexture;
enum ESimpleElementBlendMode : int;

enum class EScreenDebugFont : uint8
{
	Regular,
	Mono,
	MonoSmall,
	Num
};

enum class EScreenDebugTileBlend : uint8
{
	Translucent,
	/** Like Translucent, and also blends the color's alpha into the target's alpha. */
	AlphaBlend,
	Opaque,
	Num
};

/**
 * Draws debug text, tiles and lines over a render target, on the rendering thread.
 * Positions and sizes are in pixels before DPI scale, from the top left corner that the base transform maps.
 * Draws show in the order they were made. Text draws nothing in a process that never renders.
 */
class FScreenDebugCanvas
{
public:
	/** Creates the fonts. Call once on the game thread before the first canvas. */
	static void InitFonts();

	/** Releases the fonts. Call once on the game thread after the last canvas was drawn. */
	static void ShutdownFonts();

	/** The size of Text in pixels at DPI scale 1. '\n' starts a new line. */
	static FIntPoint MeasureString(FStringView Text, EScreenDebugFont Font = EScreenDebugFont::Regular);

	/** The height of a line of text in pixels at DPI scale 1. */
	static int32 GetMaxCharHeight(EScreenDebugFont Font = EScreenDebugFont::Regular);

	/** Maps pixels of a SizeX by SizeY area, y down, to clip space. */
	static FMatrix CalcBaseTransform2D(uint32 SizeX, uint32 SizeY);

	const FIntRect& GetViewRect() const
	{
		return ViewRect;
	}

	float GetDPIScale() const
	{
		return DPIScale;
	}

	/** Applies to the draws that follow. The default maps the whole render target, times the DPI scale. */
	void SetBaseTransform(const FMatrix& Transform)
	{
		BaseTransform = Transform;
	}

	/** Draws over the whole render target instead of the view rect. */
	void SetScaledToRenderTarget()
	{
		bIsScaledToRenderTarget = true;
	}

	/** Draws Text with a shadow one pixel down and right. Returns the height of the text in pixels at the DPI scale. */
	int32 DrawShadowedString(double X, double Y, FStringView Text, const FLinearColor& Color,
		const FLinearColor& ShadowColor = FLinearColor::Black, EScreenDebugFont Font = EScreenDebugFont::Regular);

	/** Draws Text over four copies in OutlineColor, one pixel off on each diagonal. Returns the height of the text in pixels at the DPI scale. */
	int32 DrawOutlinedString(double X, double Y, FStringView Text, const FLinearColor& Color, const FLinearColor& OutlineColor,
		EScreenDebugFont Font = EScreenDebugFont::Regular);

	/** Draws Text. Returns the height of the text in pixels at the DPI scale. */
	int32 DrawString(double X, double Y, FStringView Text, const FLinearColor& Color, EScreenDebugFont Font = EScreenDebugFont::Regular);

	void DrawTile(double X, double Y, double SizeX, double SizeY, const FLinearColor& Color, EScreenDebugTileBlend Blend = EScreenDebugTileBlend::Translucent);

	void DrawLine(const FVector2D& Start, const FVector2D& End, const FLinearColor& Color, float Thickness = 0.0f);

	/** Draws the four edges of a rectangle. */
	void DrawBox(const FVector2D& Position, const FVector2D& Size, const FLinearColor& Color, float Thickness = 0.0f);

private:
	struct FElementBatch;

	/** A copy of the text drawn under it. */
	struct FTextUnderlay
	{
		FVector2f Offset;
		FLinearColor Color;
	};

	friend void AddDrawScreenDebugPass(FRDGBuilder& GraphBuilder, FRDGEventName&& PassName, const FSceneView& View,
		const FScreenPassRenderTarget& Output, TFunctionRef<void(FScreenDebugCanvas&)> Function);

	FScreenDebugCanvas(FRDGBuilder& InGraphBuilder, const FSceneView& View, const FScreenPassRenderTarget& InOutput);

	/** The batch that the next draw of this kind goes to: the last one if it matches, else a new one. */
	FElementBatch& GetElementBatch(bool bIsLines, const FTexture* Texture, ESimpleElementBlendMode BlendMode, const FMatrix& Transform);

	int32 DrawStringInternal(double X, double Y, FStringView Text, const FLinearColor& Color, TConstArrayView<FTextUnderlay> Underlays, EScreenDebugFont Font);

	void AddPass(FRDGEventName&& PassName);

	FRDGBuilder& GraphBuilder;
	/** Owned by the graph, as the pass draws them after the canvas is gone. */
	TArray<FElementBatch*>& ElementBatches;
	FMatrix BaseTransform;
	FScreenPassRenderTarget Output;
	FIntRect ViewRect;
	float DPIScale;
	EShaderPlatform ShaderPlatform;
	bool bIsScaledToRenderTarget = false;
	bool bHasText = false;
};

/** Writes lines of text down the screen, starting at Y. */
struct FScreenMessageWriter
{
	void EmptyLine()
	{
		Y += 14;
	}

	void DrawLine(const FText& Message, int32 X = 10, const FLinearColor& Color = FLinearColor(1.0f, 0.05f, 0.05f, 1.0f))
	{
		Canvas.DrawShadowedString(X, Y, Message.ToString(), Color);
		EmptyLine();
	}

	FScreenDebugCanvas& Canvas;
	int32 Y;
};

/** Calls Function with a canvas for Output, then adds one pass that draws what Function drew. */
void AddDrawScreenDebugPass(FRDGBuilder& GraphBuilder, FRDGEventName&& PassName, const FSceneView& View,
	const FScreenPassRenderTarget& Output, TFunctionRef<void(FScreenDebugCanvas&)> Function);
