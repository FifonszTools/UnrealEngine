// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/ArrayView.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Math/Color.h"

#define UE_API VERSECODEMODELUTILITIES_API

class FVerseCodeModel;

/** One of the colours `/Verse.org/Colors/NamedColors` declares. */
struct FVerseNamedColor
{
	/** `Tomato`. */
	FString Name;

	/** The sRGB colour its declaration gives `MakeColorFromHex`. */
	FColor Hex = FColor::Black;
};

/** The colours `/Verse.org/Colors/NamedColors` declares, for an editor that offers them by name. */
class FVerseNamedColors
{
public:
	/**
	 * Every named colour, in declaration order. Read once from the module's Verse source, since the code model lists
	 * no definition of a module but its classes. Empty where that source is not on disk.
	 */
	UE_API static TConstArrayView<FVerseNamedColor> List();

	/** The named colour of that name, or null. */
	UE_API static const FVerseNamedColor* Find(FStringView Name);

	/**
	 * The named colours whose name holds FilterText, whatever its case: an exact match, then the names that start with
	 * it, then the others, each in declaration order, so that `red` gives Red before DarkRed. All of them for an
	 * empty filter.
	 */
	UE_API static TArray<const FVerseNamedColor*> Filter(TConstArrayView<FVerseNamedColor> Colors, FStringView FilterText);

	/**
	 * How code in the class at ClassVersePath spells the named colour: `NamedColors.Tomato` where the class's file
	 * reaches the module by name, and the name qualified by the module's path otherwise, which no `using` is needed for.
	 */
	UE_API static FString Spell(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& ClassVersePath, FStringView Name);
};

#undef UE_API
