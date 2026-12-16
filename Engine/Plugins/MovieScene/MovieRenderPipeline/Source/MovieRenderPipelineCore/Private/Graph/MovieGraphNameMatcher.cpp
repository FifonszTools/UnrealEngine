// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Graph/MovieGraphNameMatcher.h"

FMovieGraphNameMatcher::FMovieGraphNameMatcher(const FString& Patterns)
	: bMatchesAll(Patterns == TEXT("*"))
{
	if (!bMatchesAll)
	{
		Patterns.ParseIntoArrayLines(Wildcards);
	}
}

bool FMovieGraphNameMatcher::Matches(const FString& Name) const
{
	return bMatchesAll || Wildcards.ContainsByPredicate([&Name](const FString& Wildcard) { return Name.MatchesWildcard(Wildcard); });
}

bool FMovieGraphNameMatcher::MatchesAll() const
{
	return bMatchesAll;
}
