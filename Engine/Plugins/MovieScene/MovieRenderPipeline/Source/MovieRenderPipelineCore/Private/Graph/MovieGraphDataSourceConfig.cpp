// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Graph/MovieGraphDataSourceConfig.h"

#include "Graph/MovieGraphDataTypes.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(MovieGraphDataSourceConfig)

#define LOCTEXT_NAMESPACE "MovieGraphDataSourceConfig"

UMovieGraphDataSourceConfig::UMovieGraphDataSourceConfig()
{
	// Edits in the queue's Details panel are undoable, as they are for the job that holds the configuration.
	if (!HasAnyFlags(RF_ClassDefaultObject))
	{
		SetFlags(RF_Transactional);
	}
}

TSubclassOf<UMovieGraphDataSourceBase> UMovieGraphDataSourceConfig::GetDataSourceClass() const
{
	return nullptr;
}

FString UMovieGraphDataSourceConfig::GetSourceName() const
{
	return FString();
}

FFrameRate UMovieGraphDataSourceConfig::GetDisplayRate() const
{
	return FFrameRate(24, 1);
}

bool UMovieGraphDataSourceConfig::Validate(FText& OutError) const
{
	const TSubclassOf<UMovieGraphDataSourceBase> DataSourceClass = GetDataSourceClass();
	if (!DataSourceClass || DataSourceClass->HasAnyClassFlags(CLASS_Abstract))
	{
		OutError = FText::Format(LOCTEXT("NoDataSourceClass", "its data source '{0}' names no data source class that can render."), FText::FromString(GetClass()->GetName()));
		return false;
	}
	const FFrameRate DisplayRate = GetDisplayRate();
	if (DisplayRate.Numerator <= 0 || DisplayRate.Denominator <= 0)
	{
		OutError = FText::Format(LOCTEXT("InvalidDisplayRate", "its data source '{0}' has no valid frame rate ({1}/{2})."), FText::FromString(GetClass()->GetName()), DisplayRate.Numerator, DisplayRate.Denominator);
		return false;
	}
	return true;
}

#undef LOCTEXT_NAMESPACE
