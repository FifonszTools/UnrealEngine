// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Engine/NaniteAssemblyData.h"
#include "UObject/ObjectMacros.h"
#include "UObject/ObjectPtr.h"

#include "MeshNaniteSettings.generated.h"

class UTexture2D;

// Build settings for Nanite and ray tracing proxy mesh data, stored on mesh assets as editor-only data.
// They use ScriptPackage=Engine, so assets that saved them under /Script/Engine load them.

UENUM(ScriptPackage=Engine)
enum class ENaniteGenerateFallback : uint8
{
	/** Use platform setting. */
	PlatformDefault,
	/** Generate Nanite fallback regardless of platform setting. */
	Enabled,
};

UENUM(ScriptPackage=Engine)
enum class ENaniteFallbackTarget : uint8
{
	/** Automatic heuristic based on project settings. */
	Auto,
	/** Percentage of triangles to keep from source mesh for fallback. */
	PercentTriangles,
	/** Reduce until the specified error is reached relative to size of the mesh */
	RelativeError
};

USTRUCT(BlueprintType, ScriptPackage=Engine)
struct FMeshDisplacementMap
{
	GENERATED_USTRUCT_BODY()

	UPROPERTY(EditAnywhere, Category = Displacement)
	TObjectPtr<class UTexture2D> Texture = nullptr;

	UPROPERTY(EditAnywhere, Category = Displacement)
	float Magnitude = 0.0f;

	UPROPERTY(EditAnywhere, Category = Displacement)
	float Center = 0.0f;

	FMeshDisplacementMap()
	{}

	bool operator==(const FMeshDisplacementMap& Other) const
	{
		return Texture		== Other.Texture
			&& Magnitude	== Other.Magnitude
			&& Center		== Other.Center;
	}

	bool operator!=(const FMeshDisplacementMap& Other) const
	{
		return !(*this == Other);
	}
};

/**
 * Technique for a Nanite mesh to use to ensure its shape is preserved at a distance
 */
UENUM(ScriptPackage=Engine)
enum class ENaniteShapePreservation : uint8
{
	/** Do not attempt to preserve the object's shape in the distance. */
	None,
	/** Try to maintain the same surface area at all distances (Legacy foliage technique). */
	PreserveArea,
	/** Simplify triangles to voxels in the distance to preserve the perceived volume of the object. Useful for foliage that thins out otherwise. */
	Voxelize
};

/**
 * Settings applied when building Nanite data.
 */
USTRUCT(BlueprintType, ScriptPackage=Engine)
struct FMeshNaniteSettings
{
	GENERATED_USTRUCT_BODY()

	/** If true, Nanite data will be generated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bEnabled : 1;

	/** Whether to store explicit tangents instead of using the implicitly derived ones. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bExplicitTangents : 1;

	/** Whether to interpolate UVs when simplifying.
	 * Should be enabled whenever possible.
	 * For real UV coordinates this allows calculating the lowest error optimal UVs for new vertices when simplifying,
	 * assuming the UVs are used as normal texture coordinates and will interpolate across the face of the triangles.
	 *
	 * Disable if data stored in UVs isn't valid to interpolate, for example if indexes are stored in UVs.
	 * Lerping an index doesn't make sense and would break the shader trying to use it.
	 * Note: If disabled, error from UVs is no longer accounted for when Nanite selects the LOD to render because
	 * error due to arbitrary vertex attributes that aren't interpolatable can't be generally reasoned about.
	 */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bLerpUVs : 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bSeparable : 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bVoxelNDF : 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	uint8 bVoxelOpacity : 1;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	ENaniteShapePreservation ShapePreservation = ENaniteShapePreservation::None;

	/** Position Precision. Step size is 2^(-PositionPrecision) cm. MIN_int32 is auto. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 PositionPrecision = MIN_int32;

	/** Normal Precision in bits. -1 is auto. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 NormalPrecision = -1;

	/** Tangent Precision in bits. -1 is auto. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 TangentPrecision = -1;

	/** Blend Weight Precision in bits. -1 is auto. 0 is rigid. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 BoneWeightPrecision = -1;

	/** How much of the resource should always be resident (In KB). Approximate due to paging. 0: Minimum size (single page). MAX_uint32: Entire mesh.*/
	UPROPERTY(EditAnywhere, Category = NaniteSettings)
	uint32 TargetMinimumResidencyInKB = 0;
	
	/** Percentage of triangles to keep from source mesh. 1.0 = no reduction, 0.0 = no triangles. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float KeepPercentTriangles = 1.0f;

	/** Reduce until at least this amount of error is reached relative to size of the mesh */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float TrimRelativeError = 0.0f;

	/** Whether fallback mesh should be generated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings, meta = (DisplayName = "Generate Fallback Mesh"))
	ENaniteGenerateFallback GenerateFallback = ENaniteGenerateFallback::PlatformDefault;

	/** Which heuristic to use when generating the fallback mesh. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	ENaniteFallbackTarget FallbackTarget = ENaniteFallbackTarget::Auto;
	
	/** Percentage of triangles to keep from source mesh for fallback. 1.0 = no reduction, 0.0 = no triangles. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float FallbackPercentTriangles = 1.0f;

	/** Reduce until at least this amount of error is reached relative to size of the mesh */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float FallbackRelativeError = 1.0f;

	/** Controls the maximum distance allowed between each vertex of the mesh on screen. Can be used to prevent oversimplification
	 * of meshes that are intended to be deformed (e.g. animation using World Position Offset, Spline Mesh Component, etc.).
	 * Should be left at default of 0 unless explicitly needed to fix oversimplification issues. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float MaxEdgeLengthFactor = 0.0f;

	/** Number of rays traced per voxel to sample the surface */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 NumRays = 64;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 VoxelLevel = 0;

	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	float RayBackUp = 0.0f;

	/** UV channel used to sample displacement maps  */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = NaniteSettings)
	int32 DisplacementUVChannel = 0;

	UPROPERTY(EditAnywhere, Category = NaniteSettings)
	TArray<FMeshDisplacementMap> DisplacementMaps;

	/** Nanite Assembly data set up by the import */
	UPROPERTY(VisibleAnywhere, BlueprintReadOnly, Category = NaniteSettings)
	FNaniteAssemblyData NaniteAssemblyData;

	FMeshNaniteSettings()
	: bEnabled(false)
	, bExplicitTangents(false) // TODO: Should this be the default?
	, bLerpUVs(true)
	, bSeparable(false)
	, bVoxelNDF(true)
	, bVoxelOpacity(false)
	{}

	/**
	 * Whether the Nanite builder might reduce the fallback mesh given these settings.
	 * When FallbackTarget is "Auto", there is a possibility of this returning a false
	 * positive if the builder decides it low enough poly to remain unreduced.
	 */
	bool IsFallbackPotentiallyReduced() const
	{
		if (NaniteAssemblyData.IsValid()) return true;
		if (KeepPercentTriangles < 1.0f)  return true;
		if (TrimRelativeError > 0.0f)     return true;

		switch (FallbackTarget)
		{
			case ENaniteFallbackTarget::Auto:
				return true;
			case ENaniteFallbackTarget::PercentTriangles:
				return FallbackPercentTriangles < 1.0f;
			case ENaniteFallbackTarget::RelativeError:
				return FallbackRelativeError > 0.0f;			
			default:
				return true;
		}
	}

	/** Equality operator. */
	bool operator==(const FMeshNaniteSettings& Other) const
	{
		if( DisplacementMaps.Num() != Other.DisplacementMaps.Num() )
			return false;

		for( int32 i = 0; i < DisplacementMaps.Num(); i++ )
		{
			if( DisplacementMaps[i] != Other.DisplacementMaps[i] )
				return false;
		}

		return bEnabled == Other.bEnabled
			&& bExplicitTangents == Other.bExplicitTangents
			&& bLerpUVs == Other.bLerpUVs
			&& ShapePreservation == Other.ShapePreservation
			&& PositionPrecision == Other.PositionPrecision
			&& NormalPrecision == Other.NormalPrecision
			&& TangentPrecision == Other.TangentPrecision
			&& BoneWeightPrecision == Other.BoneWeightPrecision
			&& TargetMinimumResidencyInKB == Other.TargetMinimumResidencyInKB
			&& KeepPercentTriangles == Other.KeepPercentTriangles
			&& TrimRelativeError == Other.TrimRelativeError
			&& GenerateFallback == Other.GenerateFallback
			&& FallbackTarget == Other.FallbackTarget
			&& FallbackPercentTriangles == Other.FallbackPercentTriangles
			&& FallbackRelativeError == Other.FallbackRelativeError
			&& MaxEdgeLengthFactor == Other.MaxEdgeLengthFactor
			&& DisplacementUVChannel == Other.DisplacementUVChannel
			&& NumRays == Other.NumRays
			&& VoxelLevel == Other.VoxelLevel
			&& RayBackUp == Other.RayBackUp
			&& bSeparable == Other.bSeparable
			&& bVoxelNDF == Other.bVoxelNDF
			&& bVoxelOpacity == Other.bVoxelOpacity
			&& NaniteAssemblyData == Other.NaniteAssemblyData;
	}

	/** Inequality operator. */
	bool operator!=(const FMeshNaniteSettings& Other) const
	{
		return !(*this == Other);
	}
};

USTRUCT(BlueprintType, ScriptPackage=Engine)
struct FMeshRayTracingProxySettings
{
	GENERATED_USTRUCT_BODY()

	/** If true, Ray Tracing Proxy data will be generated. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RayTracing)
	uint8 bEnabled : 1;

	/** Which heuristic to use when generating the fallback mesh. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RayTracing)
	ENaniteFallbackTarget FallbackTarget = ENaniteFallbackTarget::Auto;
	
	/** Percentage of triangles to keep from source mesh for fallback. 1.0 = no reduction, 0.0 = no triangles. */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RayTracing)
	float FallbackPercentTriangles = 1.0f;

	/** Reduce until at least this amount of error is reached relative to size of the mesh */
	UPROPERTY(BlueprintReadWrite, EditAnywhere, Category = RayTracing)
	float FallbackRelativeError = 2.0f;
	
	/** A bias to reduce foliage over occlusion in Lumen GI. 0: no adjustment, 1: full strength. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = RayTracing, meta = (NoSpinbox = true, ClampMin = "0.0", ClampMax = "1.0", UIMin = "0.0", UIMax = "1.0"))
	float FoliageOverOcclusionBias = 0.0f;

public:
	FMeshRayTracingProxySettings()
	: bEnabled(false)
	{}

	/** Equality operator. */
	bool operator==(const FMeshRayTracingProxySettings& Other) const
	{
		return bEnabled == Other.bEnabled &&
			Other.FallbackTarget == FallbackTarget &&
			Other.FallbackPercentTriangles == FallbackPercentTriangles &&
			Other.FallbackRelativeError == FallbackRelativeError &&
			Other.FoliageOverOcclusionBias == FoliageOverOcclusionBias;
	}

	/** Inequality operator. */
	bool operator!=(const FMeshRayTracingProxySettings& Other) const
	{
		return !(*this == Other);
	}

	/**
	 * Whether the Nanite builder might reduce the raytracing proxy given these settings.
	 * When FallbackTarget is "Auto", there is a possibility of this returning a false
	 * positive if the builder decides it low enough poly to remain unreduced.
	 */
	bool IsPotentiallyReduced() const
	{
		switch (FallbackTarget)
		{
			case ENaniteFallbackTarget::Auto:
				return true;
			case ENaniteFallbackTarget::PercentTriangles:
				return FallbackPercentTriangles < 1.0f;
			case ENaniteFallbackTarget::RelativeError:
				return FallbackRelativeError > 0.0f;
			default:
				return true;
		}
	}
};

