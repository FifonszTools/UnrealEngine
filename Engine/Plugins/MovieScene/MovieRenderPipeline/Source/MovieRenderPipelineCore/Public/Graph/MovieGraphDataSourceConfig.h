// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Misc/FrameRate.h"
#include "Templates/SubclassOf.h"
#include "UObject/Object.h"

#include "MovieGraphDataSourceConfig.generated.h"

#define UE_API MOVIERENDERPIPELINECORE_API

class UMovieGraphDataSourceBase;

/**
 * Describes what a job renders and any settings specific to that kind of source, such as the asset to render. A job
 * (UMoviePipelineExecutorJob::DataSource) holds one, serialized with the job; the graph pipeline creates the runtime
 * data source (GetDataSourceClass) that evaluates it during the render. A job without one renders its level sequence.
 */
UCLASS(MinimalAPI, Abstract, BlueprintType, EditInlineNew, DefaultToInstanced)
class UMovieGraphDataSourceConfig : public UObject
{
	GENERATED_BODY()

public:
	UE_API UMovieGraphDataSourceConfig();

	/** The runtime data source the graph pipeline creates to evaluate this configuration. */
	UE_API virtual TSubclassOf<UMovieGraphDataSourceBase> GetDataSourceClass() const;

	/** The name of what is rendered, for output file names and burn-ins ({sequence_name}). */
	UE_API virtual FString GetSourceName() const;

	/** The frame rate of what is rendered, before any configuration overrides it. */
	UE_API virtual FFrameRate GetDisplayRate() const;

	/**
	 * Whether there is something to render, checked before a render starts. Fills OutError with the reason when there isn't. The default
	 * refuses a configuration whose GetDataSourceClass is null or abstract, which the pipeline can't create, or whose
	 * GetDisplayRate isn't a positive rate.
	 */
	UE_API virtual bool Validate(FText& OutError) const;
};

#undef UE_API
