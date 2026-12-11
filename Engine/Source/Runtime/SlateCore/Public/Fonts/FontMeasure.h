// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "CoreMinimal.h"
#include "Fonts/FontTypes.h"
#include "Fonts/SlateFontAliases.h"
#include "Types/SlateVector2.h"

#define UE_API SLATECORE_API

struct FSlateFontMeasureCache;

typedef class FLRUStringCache FMeasureCache;
struct FSlateFontMeasureCache;

/**
 * Measures text with the font cache, through its character lists.
 * The measuring methods are AUTORTFM_OPEN: they fill this measure cache and the font caches, which a transaction must not
 * write (see the AutoRTFM note on FFontCache), and they only return sizes and indices.
 * The FText overloads stay closed: getting the string of an FText can rebuild it and run its callbacks, which have to be
 * rolled back by an abort, so they get the string in the closed and then call the open FStringView overloads.
 */
class FSlateFontMeasure final : public TSharedFromThis<FSlateFontMeasure>
{
public:

	static UE_API TSharedRef< FSlateFontMeasure > Create( const TSharedRef<class FFontCache>& FontCache );

public:

	/** 
	 * Measures the width and height of a passed in string.  The height is the maximum height of the largest character in the font/size pair
	 * 
	 * @param Text			The string to measure
	 * @param InFontInfo	Information about the font that the string is drawn with
	 * @param FontScale	The scale to apply to the font
	 * @return The width and height of the string.
	 */
	AUTORTFM_OPEN UE_API FVector2f Measure( FStringView Text, const FSlateFontInfo &InFontInfo, float FontScale = 1.0f ) const;

	/** 
	 * Measures the width and height of a passed in text.  The height is the maximum height of the largest character in the font/size pair
	 * 
	 * @param Text			The text to measure
	 * @param InFontInfo	Information about the font that the text is drawn with
	 * @param FontScale	The scale to apply to the font
	 * @return The width and height of the text.
	 */
	UE_API FVector2f Measure( const FText& Text, const FSlateFontInfo &InFontInfo, float FontScale = 1.0f ) const;
	
	/** 
	 * Measures the width and height of a passed in string.  The height is the maximum height of the largest character in the font/size pair
	 * 
	 * @param Text			The string to measure
	 * @param StartIndex	The inclusive index to start measuring the string at
	 * @param EndIndex		The exclusive index to stop measuring the string at
	 * @param InFontInfo	Information about the font that the string is drawn with
	 * @param FontScale	The scale to apply to the font
	 * @return The width and height of the string.
	 */
	AUTORTFM_OPEN UE_API FVector2f Measure( FStringView Text, int32 StartIndex, int32 EndIndex, const FSlateFontInfo &InFontInfo, bool IncludeKerningWithPrecedingChar = true, float FontScale = 1.0f ) const;

	/** 
	 * Finds the last whole character index before the specified position in pixels along the string horizontally
	 * 
	 * @param Text				The string to measure
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the last whole character before the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindLastWholeCharacterIndexBeforeOffset( FStringView Text, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the last whole character index before the specified position in pixels along the string horizontally
	 * 
	 * @param Text				The string to measure
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the last whole character before the specified horizontal offset
	 */
	UE_API int32 FindLastWholeCharacterIndexBeforeOffset( const FText& Text, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the last whole character index before the specified position in pixels along the text horizontally
	 * 
	 * @param Text			The text to measure
	 * @param StartIndex	The inclusive index to start measuring the string at
	 * @param EndIndex		The exclusive index to stop measuring the string at
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the last whole character before the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindLastWholeCharacterIndexBeforeOffset( FStringView Text, int32 StartIndex, int32 EndIndex, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, bool IncludeKerningWithPrecedingChar = true, float FontScale = 1.0f ) const;

	/** 
	 * Finds the first whole character index after the specified position in pixels along the string horizontally
	 * 
	 * @param Text				The string to measure
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the first whole character after the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindFirstWholeCharacterIndexAfterOffset( FStringView Text, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the first whole character index after the specified position in pixels along the string horizontally
	 * 
	 * @param Text				The string to measure
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the first whole character after the specified horizontal offset
	 */
	UE_API int32 FindFirstWholeCharacterIndexAfterOffset( const FText& Text, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the first whole character index after the specified position in pixels along the string horizontally
	 * 
	 * @param Text				The string to measure
	 * @param StartIndex	The inclusive index to start measuring the string at
	 * @param EndIndex		The exclusive index to stop measuring the string at
	 * @param InFontInfo	Information about the font used to draw the string
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 *
	 * @return The index of the first whole character after the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindFirstWholeCharacterIndexAfterOffset( FStringView Text, int32 StartIndex, int32 EndIndex, const FSlateFontInfo& InFontInfo, const int32 HorizontalOffset, bool IncludeKerningWithPrecedingChar = true, float FontScale = 1.0f ) const;

	/** 
	 * Finds the character index at the specified position in pixels along the string horizontally
	 * 
	 * @param Text	The string to measure
	 * @param InFontInfo	Information about the font that the string is drawn with
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 * @param FontScale	The scale to apply to the font
	 *
	 * @return The index of the character closest to the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindCharacterIndexAtOffset( FStringView Text, const FSlateFontInfo &InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the character index at the specified position in pixels along the text horizontally
	 * 
	 * @param Text	The text to measure
	 * @param InFontInfo	Information about the font that the text is drawn with
	 * @param HorizontalOffset  Offset horizontally into the text, in pixels
	 * @param FontScale	The scale to apply to the font
	 *
	 * @return The index of the character closest to the specified horizontal offset
	 */
	UE_API int32 FindCharacterIndexAtOffset( const FText& Text, const FSlateFontInfo &InFontInfo, const int32 HorizontalOffset, float FontScale = 1.0f ) const;

	/** 
	 * Finds the character index at the specified position in pixels along the string horizontally
	 * 
	 * @param Text	The string to measure
	 * @param StartIndex	The inclusive index to start measuring the string at
	 * @param EndIndex		The exclusive index to stop measuring the string at
	 * @param InFontInfo	Information about the font that the string is drawn with
	 * @param HorizontalOffset  Offset horizontally into the string, in pixels
	 * @param FontScale	The scale to apply to the font
	 *
	 * @return The index of the character closest to the specified horizontal offset
	 */
	AUTORTFM_OPEN UE_API int32 FindCharacterIndexAtOffset( FStringView Text, int32 StartIndex, int32 EndIndex, const FSlateFontInfo &InFontInfo, const int32 HorizontalOffset, bool IncludeKerningWithPrecedingChar = true, float FontScale = 1.0f ) const;

	/**
	 * Returns the height of the largest character in the font. 
	 *
	 * @param InFontInfo	A descriptor of the font to get character size for 
	 * @param FontScale		The scale to apply to the font
	 * 
	 * @return The largest character height
	 */
	AUTORTFM_OPEN UE_API uint16 GetMaxCharacterHeight( const FSlateFontInfo& InFontInfo, float FontScale = 1.0f ) const;

	/**
	 * Returns the kerning value for the specified pair of characters.
	 *
	 * @param InFontInfo           A descriptor of the font to get kerning for
	 * @param FontScale            The scale to apply to the font
	 * @param PreviousCharacter    The character preceding the current character that you want to measure kerning for
	 * @param CurrentCharacter     The current character to you to measure kerning for when precede by the specified PreviousCharacter
	 *
	 * @return the kerning value used between the two specified characters
	 */
	AUTORTFM_OPEN UE_API int8 GetKerning(const FSlateFontInfo& InFontInfo, float FontScale, TCHAR PreviousCharacter, TCHAR CurrentCharacter) const;

	/**
	 * Returns the baseline for the specified font.
	 *
	 * @param InFontInfo	A descriptor of the font to get character size for 
	 * @param FontScale		The scale to apply to the font
	 * 
	 * @return The offset from the bottom of the max character height to the baseline.
	 */
	AUTORTFM_OPEN UE_API int16 GetBaseline( const FSlateFontInfo& InFontInfo, float FontScale = 1.0f ) const;

	AUTORTFM_OPEN UE_API void FlushCache();


private:

	FSlateFontMeasure( const TSharedRef<class FFontCache>& InFontCache );

	// Non-copyable: it is only used through the shared reference that Create returns
	FSlateFontMeasure( const FSlateFontMeasure& ) = delete;
	FSlateFontMeasure& operator=( const FSlateFontMeasure& ) = delete;

	enum ELastCharacterIndexFormat
	{
		// The last whole character before the horizontal offset
		LastWholeCharacterBeforeOffset,
		// The character directly at the offset
		CharacterAtOffset,
		// Not used
		Unused,
	};

	/** 
	 * Measures a string, optionally stopped after the specified horizontal offset in pixels is reached
	 * 
	 * @param Text	The string to measure
	 * @param StartIndex	The inclusive index to start measuring the string at
	 * @param EndIndex	The exclusive index to stop measuring the string at
	 * @param InFontInfo	Information about the font that the string is drawn with
	 * @param StopAfterHorizontalOffset  Offset horizontally into the string to stop measuring characters after, in pixels (or INDEX_NONE)
	 * @param CharIndexFormat  Behavior to use for StopAfterHorizontalOffset
	 * @param OutCharacterIndex  The index of the last character processed (used with StopAfterHorizontalOffset)
	 * @param FontScale	The scale to apply when measuring the text
	 *
	 * @return The width and height of the string.
	 */
	FVector2f MeasureStringInternal( FStringView Text, int32 StartIndex, int32 EndIndex, const FSlateFontInfo& InFontInfo, bool IncludeKerningWithPrecedingChar, float FontScale, int32 StopAfterHorizontalOffset, ELastCharacterIndexFormat CharIndexFormat, int32& OutLastCharacterIndex ) const;

	/**
	 * Check to see if there's an existing cached measurement, or failing that, add a new entry so that we can cache a new measurement
	 */
	FMeasureCache* FindOrAddMeasureCache( const FSlateFontInfo& InFontInfo, const float InFontScale ) const;

private:
	/** Mapping Font keys to cached data */
	mutable TMap<FSlateFontKey, TSharedPtr<FSlateFontMeasureCache>, FDefaultSetAllocator, FSlateFontKeyFuncs<TSharedPtr<FSlateFontMeasureCache>>> FontToMeasureCache;

	TSharedRef<class FFontCache> FontCache;
};

#undef UE_API
