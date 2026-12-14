// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/StringView.h"
#include "Fonts/FontCache.h"
#include "Fonts/FontCacheKerning.h"
#include "Math/Vector2D.h"
#include "Math/Vector4.h"
#include "Misc/Char.h"

/**
 * Lays out a line of text as one quad per glyph of the font cache.
 * The layout gives each glyph its pen position, and FGlyphQuad gives the quad at a pen position.
 * Positions are y-down pixels, from the top left corner of the text. The caller batches the quads and picks the atlas page:
 * FCharacterEntry::TextureIndex and FShapedGlyphFontAtlasData::TextureIndex are indices for FFontCache::GetFontTexture.
 */
namespace UE::Font
{
	/** Where the quad of one glyph goes, apart from the pen position, and which part of its atlas page it samples. */
	struct FGlyphQuad
	{
		float U0;
		float V0;
		float U1;
		float V1;
		float SizeX;
		float SizeY;
		/** Offset of the quad's top from the pen position, below the top of the line. */
		double BaselineY;
		/** Offset of the quad from the pen position that the shaper chose for the glyph, in pixels at Scale. Zero for a glyph of a character list. */
		double GlyphOffsetX;
		double GlyphOffsetY;
		int16 HorizontalOffset;
		int16 VerticalOffset;

		/** The quad of a character of a character list. InvTextureSize is 1 / the size of the atlas page that Entry.TextureIndex names. */
		static FORCEINLINE FGlyphQuad Make(const FCharacterEntry& Entry, float InvTextureSizeX, float InvTextureSizeY, const FVector2D& Scale, float ScaledMaxHeight)
		{
			const float InvBitmapRenderScale = 1.0f / Entry.BitmapRenderScale;

			const float U = Entry.StartU * InvTextureSizeX;
			const float V = Entry.StartV * InvTextureSizeY;
			const float SizeX = Entry.USize * Scale.X * Entry.BitmapRenderScale;
			const float SizeY = Entry.VSize * Scale.Y * Entry.BitmapRenderScale;
			const float SizeU = Entry.USize * InvTextureSizeX;
			const float SizeV = Entry.VSize * InvTextureSizeY;

			FGlyphQuad Quad;
			Quad.U0 = U;
			Quad.V0 = V;
			Quad.U1 = U + SizeU;
			Quad.V1 = V + SizeV;
			Quad.SizeX = SizeX;
			Quad.SizeY = SizeY;
			Quad.BaselineY = ((Entry.GlobalDescender * Scale.Y) + ScaledMaxHeight) * InvBitmapRenderScale;
			Quad.GlyphOffsetX = 0.0;
			Quad.GlyphOffsetY = 0.0;
			Quad.HorizontalOffset = Entry.HorizontalOffset;
			Quad.VerticalOffset = Entry.VerticalOffset;
			return Quad;
		}

		/**
		 * The quad of a glyph of a shaped sequence. InvTextureSize is 1 / the size of the atlas page that AtlasData.TextureIndex names.
		 * ScaledMaxHeight and ScaledBaseline are the sequence's GetMaxTextHeight and GetTextBaseline times Scale.Y.
		 */
		static FORCEINLINE FGlyphQuad Make(const FShapedGlyphEntry& Glyph, const FShapedGlyphFontAtlasData& AtlasData, float InvTextureSizeX, float InvTextureSizeY, const FVector2D& Scale, float ScaledMaxHeight, float ScaledBaseline)
		{
			const float BitmapRenderScale = Glyph.GetBitmapRenderScale();
			const float InvBitmapRenderScale = 1.0f / BitmapRenderScale;

			const float U = AtlasData.StartU * InvTextureSizeX;
			const float V = AtlasData.StartV * InvTextureSizeY;
			const float SizeX = AtlasData.USize * Scale.X * BitmapRenderScale;
			const float SizeY = AtlasData.VSize * Scale.Y * BitmapRenderScale;
			const float SizeU = AtlasData.USize * InvTextureSizeX;
			const float SizeV = AtlasData.VSize * InvTextureSizeY;

			FGlyphQuad Quad;
			Quad.U0 = U;
			Quad.V0 = V;
			Quad.U1 = U + SizeU;
			Quad.V1 = V + SizeV;
			Quad.SizeX = SizeX;
			Quad.SizeY = SizeY;
			Quad.BaselineY = (ScaledBaseline + ScaledMaxHeight) * InvBitmapRenderScale;
			Quad.GlyphOffsetX = Glyph.XOffset * Scale.X;
			Quad.GlyphOffsetY = Glyph.YOffset * Scale.Y;
			Quad.HorizontalOffset = AtlasData.HorizontalOffset;
			Quad.VerticalOffset = AtlasData.VerticalOffset;
			return Quad;
		}

		/**
		 * Returns Left, Top, Right, Bottom, times Depth. LineX and PosY are the pen position that the layout gives,
		 * relative to DrawPos + Offset, the top left corner of the text.
		 */
		FORCEINLINE FVector4f GetRect(const FVector2D& DrawPos, const FVector2f& Offset, float LineX, float PosY, const FVector2D& Scale, float Depth) const
		{
			const float X = (DrawPos.X + Offset.X) + LineX + (HorizontalOffset * Scale.X) + GlyphOffsetX;
			const float Y = (DrawPos.Y + Offset.Y) + PosY - (VerticalOffset * Scale.Y) + GlyphOffsetY + BaselineY;

			const float Left = X * Depth;
			const float Top = Y * Depth;
			const float Right = (X + SizeX) * Depth;
			const float Bottom = (Y + SizeY) * Depth;
			return FVector4f(Left, Top, Right, Bottom);
		}
	};

	/**
	 * Lays out Text with the characters of CharacterList, with kerning, and '\n' starting a new line.
	 * Calls Sink(const FCharacterEntry& Entry, bool bIsWhitespace, float LineX, float PosY) for each character that is not '\n',
	 * at its pen position after kerning. A whitespace or invalid entry has no quad but still advances the pen.
	 * Entry is valid only during the call: Sink must not look up characters of CharacterList.
	 * Returns the size of the text, as FCanvasTextItem::DrawnSize.
	 */
	template <typename SinkType>
	FVector2D LayoutCharacters(FCharacterList& CharacterList, FStringView Text, EFontFallback FontFallback, const FVector2D& Scale, float HorizSpacingAdjust, SinkType&& Sink)
	{
		FVector2D DrawnSize = FVector2D::ZeroVector;

		const float PosX = 0.0f;
		float PosY = 0.0f;

		const float ScaledHorizSpacingAdjust = HorizSpacingAdjust * Scale.X;
		const float ScaledMaxHeight = CharacterList.GetMaxHeight() * Scale.Y;

		float LineX = PosX;

		// Kerning data of the last character that was not a newline.
		FCharacterEntry PreviousEntry;
		bool bHasPreviousEntry = false;

		TCHAR PreviousChar = 0;
		const int32 TextLen = Text.Len();
		for (int32 CharIndex = 0; CharIndex < TextLen; ++CharIndex)
		{
			const TCHAR CurrentChar = Text[CharIndex];

			if (DrawnSize.Y == 0)
			{
				// We have a valid character so initialize vertical DrawnSize
				DrawnSize.Y = ScaledMaxHeight;
			}

			if (CurrentChar == '\n')
			{
				// Move down: we are drawing the next line.
				PosY += ScaledMaxHeight;
				// Carriage return
				LineX = PosX;
				// Increase the vertical DrawnSize
				DrawnSize.Y += ScaledMaxHeight;
				continue;
			}

			// A pointer, because the lookup of U+0000 below can invalidate the entry, which is then fetched again.
			const FCharacterEntry* EntryPtr = &CharacterList.GetCharacter(CurrentChar, FontFallback);

			const bool bIsWhitespace = !EntryPtr->Valid || FChar::IsWhitespace(CurrentChar);

			int32 Kerning = 0;
			if (!bIsWhitespace && CharIndex > 0)
			{
				if (bHasPreviousEntry)
				{
					// We can't store a pointer to the previous entry as calls to CharacterList.GetCharacter can invalidate previous pointers.
					Kerning = CharacterList.GetKerning(PreviousEntry, *EntryPtr) * Scale.X;
				}
				else
				{
					// Only newlines so far, so the previous character is U+0000. Its lookup can invalidate EntryPtr: use a copy, then fetch the entry again.
					const FCharacterEntry EntryCopy = *EntryPtr;
					const FCharacterEntry& NullCharEntry = CharacterList.GetCharacter(PreviousChar, FontFallback);
					Kerning = CharacterList.GetKerning(NullCharEntry, EntryCopy) * Scale.X;
					EntryPtr = &CharacterList.GetCharacter(CurrentChar, FontFallback);
				}
			}

			const FCharacterEntry& Entry = *EntryPtr;

			LineX += Kerning;

			Sink(Entry, bIsWhitespace, LineX, PosY);

			LineX += Entry.XAdvance * Scale.X;
			LineX += ScaledHorizSpacingAdjust;

			// Increase the Horizontal DrawnSize
			if (LineX > DrawnSize.X)
			{
				DrawnSize.X = LineX;
			}

			SetPreviousEntryForKerning(PreviousEntry, Entry);
			bHasPreviousEntry = true;
			PreviousChar = CurrentChar;
		}

		return DrawnSize;
	}

	/**
	 * Lays out the glyphs of a shaped sequence on one line.
	 * Calls Sink(const FShapedGlyphEntry& Glyph, const FShapedGlyphFontAtlasData& AtlasData, float LineX, float PosY)
	 * for each visible glyph that has atlas data, at its pen position. Every glyph advances the pen.
	 * Returns the size of the text, as FCanvasShapedTextItem::DrawnSize.
	 */
	template <typename SinkType>
	FVector2D LayoutShapedGlyphs(FFontCache& FontCache, const FShapedGlyphSequence& ShapedGlyphSequence, const FVector2D& Scale, float HorizSpacingAdjust, SinkType&& Sink)
	{
		FVector2D DrawnSize = FVector2D::ZeroVector;

		const float PosX = 0.0f;
		const float PosY = 0.0f;

		const float ScaledHorizSpacingAdjust = HorizSpacingAdjust * Scale.X;
		const float ScaledMaxHeight = ShapedGlyphSequence.GetMaxTextHeight() * Scale.Y;

		float LineX = PosX;

		for (const FShapedGlyphEntry& GlyphToRender : ShapedGlyphSequence.GetGlyphsToRender())
		{
			if (DrawnSize.Y == 0)
			{
				// We have a valid glyph so initialize vertical DrawnSize
				DrawnSize.Y = ScaledMaxHeight;
			}

			if (GlyphToRender.bIsVisible)
			{
				const FShapedGlyphFontAtlasData GlyphAtlasData = FontCache.GetShapedGlyphFontAtlasData(GlyphToRender, FFontOutlineSettings::NoOutline);
				if (GlyphAtlasData.Valid)
				{
					Sink(GlyphToRender, GlyphAtlasData, LineX, PosY);
				}
			}

			LineX += GlyphToRender.XAdvance * Scale.X;
			LineX += ScaledHorizSpacingAdjust;

			// Increase the Horizontal DrawnSize
			if (LineX > DrawnSize.X)
			{
				DrawnSize.X = LineX;
			}
		}

		return DrawnSize;
	}
}
