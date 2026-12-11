// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Fonts/FontCache.h"

namespace UE::Font
{
	/**
	 * Copies what FCharacterList::GetKerning reads from the first entry of a character pair.
	 * A reference to the previous entry cannot be kept: FCharacterList::GetCharacter can invalidate it.
	 */
	inline void SetPreviousEntryForKerning(FCharacterEntry& OutPreviousEntry, const FCharacterEntry& Entry)
	{
		OutPreviousEntry.Character = Entry.Character;
		OutPreviousEntry.GlyphIndex = Entry.GlyphIndex;
		OutPreviousEntry.FontData = Entry.FontData;
		OutPreviousEntry.HasKerning = Entry.HasKerning;
		OutPreviousEntry.Valid = Entry.Valid;
		// Assigning the kerning cache changes an atomic reference count, so skip it when it is the same.
		if (OutPreviousEntry.KerningCache != Entry.KerningCache)
		{
			OutPreviousEntry.KerningCache = Entry.KerningCache;
		}
	}
}
