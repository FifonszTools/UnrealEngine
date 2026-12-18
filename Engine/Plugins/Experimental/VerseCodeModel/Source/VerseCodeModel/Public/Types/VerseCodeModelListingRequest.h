// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "Misc/EnumClassFlags.h"

/** The kinds of definition a listing shows. */
enum class EVerseCodeModelListingKinds : uint8
{
	None      = 0,
	Class     = 1 << 0,
	Interface = 1 << 1,
	Struct    = 1 << 2,
	Module    = 1 << 3,
};
ENUM_CLASS_FLAGS(EVerseCodeModelListingKinds);

/** The order of a listing's rows. */
enum class EVerseCodeModelListingSort : uint8
{
	/** By last path step, case ignored, then by whole path. */
	Name,

	/** As FVersePath::Compare orders them. */
	VersePath,
};

/** What a listing request's text filter is looked for in. */
enum class EVerseCodeModelListingTextMatch : uint8
{
	/** The whole path: the name of a module on the way matches too. */
	VersePath,

	/** The last path step only. */
	Name,
};

/** What a listing shows. A plain value: two requests that compare equal list the same rows. */
struct FVerseCodeModelListingRequest
{
	EVerseCodeModelListingKinds Kinds = EVerseCodeModelListingKinds::Class;

	/** Only what is under one of these, by whole path steps, a root itself included. Empty for the whole program. */
	TArray<UE::Core::FVersePath> RootVersePaths;

	/**
	 * Only classes that inherit from this one, however far down, as FVerseCodeModelQuery::GatherImplementors has them.
	 * Invalid for no bound. With a bound no module is listed.
	 */
	UE::Core::FVersePath SubtypeOfVersePath;

	/** Only paths that contain this text where TextMatch says, case ignored. Empty for no filter. */
	FString TextFilter;

	EVerseCodeModelListingTextMatch TextMatch = EVerseCodeModelListingTextMatch::VersePath;

	EVerseCodeModelListingSort Sort = EVerseCodeModelListingSort::Name;

	/**
	 * The listing has its first rows, in the order of Sort, as soon as this many are found, and is ReadingMore while the
	 * rest are added behind them. 0 for every row at once. For a list over a program too large to wait for whole. Only
	 * with the listing cache on: a listing that reads by itself knows its first rows once all are read and sorted.
	 */
	int32 FirstRowNum = 0;

	bool operator==(const FVerseCodeModelListingRequest& Other) const
	{
		return Kinds == Other.Kinds
			&& RootVersePaths == Other.RootVersePaths
			&& SubtypeOfVersePath == Other.SubtypeOfVersePath
			&& TextFilter.Equals(Other.TextFilter, ESearchCase::IgnoreCase)
			&& TextMatch == Other.TextMatch
			&& Sort == Other.Sort
			&& FirstRowNum == Other.FirstRowNum;
	}

	bool operator!=(const FVerseCodeModelListingRequest& Other) const
	{
		return !(*this == Other);
	}
};
