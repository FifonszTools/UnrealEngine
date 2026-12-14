// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Fonts/FontTypes.h"
#include "Fonts/FontCoreCsv.h"

#include "HAL/PlatformMisc.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"

UE_TRACE_CHANNEL_DEFINE(SlateFontAtlasChannel,
	"Per-slot font atlas packing detail (slot search and pixel copy); "
	"one event per glyph inserted, so off by default (use 'trace.enable cpu,slatefontatlas').");

FFontAtlas::FFontAtlas(uint32 InWidth, uint32 InHeight, EFontAtlasContentType InContentType, ETextureAtlasPaddingStyle InPaddingStyle)
	: FTextureAtlas(InWidth, InHeight, GetFontAtlasContentBytesPerPixel(InContentType), InPaddingStyle, true), ContentType(InContentType)
{
}

FFontAtlas::~FFontAtlas()
{
}	

EFontAtlasContentType FFontAtlas::GetContentType() const
{
	return ContentType;
}

void FFontAtlas::GetAtlasDataCopy(TArray<uint8>& OutData) const
{
	OutData = AtlasData;
}

const FAtlasedTextureSlot* FFontAtlas::AddCharacter( const FCharacterRenderData& RenderData )
{
	check(RenderData.ContentType == GetContentType());

	// Deliberately duplicates FTextureAtlas::AddTexture rather than calling it, so slot search and
	// pixel copy can be timed for fonts alone; the shared base also serves the Slate image atlas.
	const FAtlasedTextureSlot* NewSlot = nullptr;
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL_STR("FFontAtlas::FindSlotForTexture", SlateFontAtlasChannel);
		FONTCORE_CSV_SCOPED_TIMING_STAT(FontAtlasFindSlot);

		NewSlot = FindSlotForTexture(RenderData.SizeX, RenderData.SizeY);
	}

	// handle cases like space, where the size of the glyph is zero. The copy data code doesn't handle zero sized source data with a padding
	// so make sure to skip this call.
	if (NewSlot && RenderData.SizeX > 0 && RenderData.SizeY > 0)
	{
		{
			TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL_STR("FFontAtlas::CopyDataIntoSlot", SlateFontAtlasChannel);
			FONTCORE_CSV_SCOPED_TIMING_STAT(FontAtlasCopyPixels);

			CopyDataIntoSlot(NewSlot, RenderData.RawPixels);
		}

		MarkSlotDirty(*NewSlot);
	}

	return NewSlot;
}

bool FFontAtlas::BeginDeferredAddCharacter(const int16 InWidth, const int16 InHeight, FDeferredCharacterRenderData& OutCharInfo)
{
	if (InWidth > 0 && InHeight > 0)
	{
		TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL_STR("FFontAtlas::FindSlotForTextureDeferred", SlateFontAtlasChannel);
		FONTCORE_CSV_SCOPED_TIMING_STAT(FontAtlasFindSlotDeferred);

		if (const FAtlasedTextureSlot* NewSlot = FindSlotForTexture(InWidth, InHeight))
		{
			OutCharInfo.StartU = NewSlot->X + NewSlot->Padding;
			OutCharInfo.StartV = NewSlot->Y + NewSlot->Padding;
			OutCharInfo.USize = NewSlot->Width - 2 * NewSlot->Padding;
			OutCharInfo.VSize = NewSlot->Height - 2 * NewSlot->Padding;
			return true;
		}
	}
	return false;
}

void FFontAtlas::EndDeferredAddCharacter(const FDeferredCharacterRenderData& CharInfo)
{
	TRACE_CPUPROFILER_EVENT_SCOPE_ON_CHANNEL_STR("FFontAtlas::CopyDataIntoSlotDeferred", SlateFontAtlasChannel);
	FONTCORE_CSV_SCOPED_TIMING_STAT(FontAtlasCopyPixelsDeferred);

	const uint32 Padding = (PaddingStyle == ETextureAtlasPaddingStyle::NoPadding) ? 0 : 1;
	if (CharInfo.USize > 0 && CharInfo.VSize > 0 && CharInfo.StartU >= (int16)Padding && CharInfo.StartV >= (int16)Padding && CharInfo.RawPixels.Num() == GetFontAtlasContentBytesPerPixel(ContentType) * CharInfo.USize * CharInfo.VSize)
	{
		const FAtlasedTextureSlot Subregion(CharInfo.StartU - Padding,
											CharInfo.StartV - Padding,
											CharInfo.USize + 2 * Padding,
											CharInfo.VSize + 2 * Padding,
											Padding);
		CopyDataIntoSlot(&Subregion, CharInfo.RawPixels);
		MarkSlotDirty(Subregion);
	}
}

void FFontAtlas::Flush()
{
	SCOPED_NAMED_EVENT(Slate_FontAtlas_Flush, FColor::Red);

	{
		SCOPED_NAMED_EVENT(Slate_FontAtlas_EmptyAtlasData, FColor::Red);

		// Empty the atlas
		EmptyAtlasData();
	}

	{
		SCOPED_NAMED_EVENT(Slate_FontAtlas_InitAtlasData, FColor::Red);

		// Recreate the data
		InitAtlasData();
	}

	bNeedsUpdate = true;
	ConditionalUpdateTexture();
}
