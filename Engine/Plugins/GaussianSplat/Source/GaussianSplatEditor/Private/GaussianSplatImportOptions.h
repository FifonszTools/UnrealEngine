// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"

#include "GaussianSplatImportOptions.generated.h"

UENUM()
enum class EGaussianSplatImportCoordinateSpace : uint8
{
	// Try to determine from the import file what the appropriate conversion should be
	// This is not always guaranteed to be correct as different file formats may have multiple spaces that can be used,
	// but one that is more common in which case we try to resolve against the most common space
	Automatic,
	
	// Do not apply any transformation to the incoming coordinates
	None UMETA(DisplayName = "No Transformation"),
	
	// Converts from this space to Unreal (XYZ = Forward/Right/Up)
	// Generally from SPZ splat files
	RH_RUB UMETA(DisplayName = "XYZ = Right/Up/Back"),

	// Converts from this space to Unreal (XYZ = Forward/Right/Up)
	// Generally from COLMAP PLY splat files
	RH_RDF UMETA(DisplayName = "XYZ = Right/Down/Forward"),
};

UENUM()
enum class EGaussianSplatSHDegree : uint8
{
	Zero		UMETA(DisplayName = "0 - Constant"),
	One			UMETA(DisplayName = "1 - Low"),
	Two			UMETA(DisplayName = "2 - Medium"),
	Three		UMETA(DisplayName = "3 - High"),

	// Import every SH degree the file contains
	Unlimited	UMETA(DisplayName = "Unlimited"),
};

namespace UE::GaussianSplatImport
{
	/** Returns the SH degree for the supplied value, or an unset value for Unlimited. */
	TOptional<int32> GetSHDegree(EGaussianSplatSHDegree SHDegree);
}

UCLASS(hidecategories=Object, MinimalAPI)
class UGaussianSplatImportOptions : public UObject
{
public:
	GENERATED_BODY()

	// Coordinate space conversion (if any) to apply
	UPROPERTY(EditAnywhere, Category = "Import Settings")
	EGaussianSplatImportCoordinateSpace CoordinateSpace = EGaussianSplatImportCoordinateSpace::Automatic;

	// Scale to apply during the import
	// Defaults to 100.0 as most formats are 1 = 1m vs 1cm
	UPROPERTY(EditAnywhere, Category = "Import Settings", meta = (ClampMin = "0.01", ClampMax = "1000.0"))
	float ImportScale = 100.0f;

	// Highest SH degree to import
	UPROPERTY(EditAnywhere, Category = "Import Settings", meta = (DisplayName = "Spherical Harmonics Degree"))
	EGaussianSplatSHDegree SHMaxDegree = EGaussianSplatSHDegree::Unlimited;
};
