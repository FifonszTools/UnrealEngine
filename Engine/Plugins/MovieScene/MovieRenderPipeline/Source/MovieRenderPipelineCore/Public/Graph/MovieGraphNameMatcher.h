// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"

/** Parses a name query's newline-separated wildcard patterns once for all names tested by that query. */
class FMovieGraphNameMatcher
{
public:
	explicit MOVIERENDERPIPELINECORE_API FMovieGraphNameMatcher(const FString& Patterns);

	/** Returns true if Name matches any of the patterns. */
	MOVIERENDERPIPELINECORE_API bool Matches(const FString& Name) const;

	/** Returns true when the entire search string is "*", so callers can skip testing individual names. */
	MOVIERENDERPIPELINECORE_API bool MatchesAll() const;

private:
	bool bMatchesAll;
	TArray<FString> Wildcards;
};
