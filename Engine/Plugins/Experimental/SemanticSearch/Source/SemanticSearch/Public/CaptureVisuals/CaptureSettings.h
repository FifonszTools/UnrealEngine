// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#include "CaptureSettings.generated.h"

/** Elevation range for orbit camera candidates. */
USTRUCT(BlueprintType)
struct FOrbitPitchRange
{
	GENERATED_BODY()

	/** Min/max elevation in degrees. Positive = above target, negative = below.
	 *  Full range -90 to 90. Default (0 to 90) renders from level to overhead. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Min = 0.f;

	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Max = 90.f;

	/** Degrees between elevation rings. Default 22.5 gives 5 rings, Max included (0 to 90, with 90 clamped to 89). */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Step = 22.5f;
};

/** Horizontal angle range for orbit camera candidates. */
USTRUCT(BlueprintType)
struct FOrbitYawRange
{
	GENERATED_BODY()

	/** Horizontal range (0 = front, 90 = right, 180 = back).
	 *  Min > Max wraps through 0° (e.g. Min=300, Max=60 = front 120°). */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Min = 0.f;

	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Max = 360.f;

	/** Degrees between horizontal directions. Default 45 gives 8 per ring. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Step = 45.f;
};

/** Camera orbit grid. Default 40 candidates: 5 elevation rings x 8 directions. */
USTRUCT(BlueprintType)
struct FOrbitAngleGrid
{
	GENERATED_BODY()

	/** Elevation range and step for orbit camera rings. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	FOrbitPitchRange Pitch;

	/** Horizontal angle range and step for orbit directions. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	FOrbitYawRange Yaw;
};

/** Settings for orbit-based captures (actor group and individual mesh assets). */
USTRUCT(BlueprintType)
struct FOrbitSettings
{
	GENERATED_BODY()

	/** Max images to return per orbit subject (actor group or mesh asset). */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	int32 NumShots = 2;

	/** Square output pixel size per shot. Clamped to 1024. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	int32 Resolution = 512;

	/** Fraction of the frame edge to leave empty on each side.
	 *  0.05 = 5% margin per edge; geometry fills 90% of the frame on each axis.
	 *  Applies in both adaptive and fixed aspect ratio modes. Clamped to [0, 0.45]. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float Padding = 0.05f;

	/** Camera orbit grid. 40 candidates by default (5 rings x 8 directions). */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	FOrbitAngleGrid AngleGrid;
};

/** Output settings shared by the render tools: a single square resolution plus optional
 *  field-of-view and shadow toggle. Resolution applies to every render; FOV applies to
 *  point-of-view renders (orbit uses a fixed framing FOV, thumbnails have none); the shadow
 *  toggle applies to orbit + POV renders (thumbnails ignore it). */
USTRUCT(BlueprintType)
struct FRenderSettings
{
	GENERATED_BODY()

	/** Output size in pixels (square). */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	int32 Resolution = 512;

	/** Horizontal field of view in degrees. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	float FOV = 60.f;

	/** Disable dynamic shadows. */
	UPROPERTY(BlueprintReadWrite, Category = "SemanticSearch")
	bool bDisableShadows = true;
};
