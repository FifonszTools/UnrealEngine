// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StaticMeshBuildDDCKey.h"
#include "Engine/MeshNaniteSettings.h"
#include "MeshReductionSettings.h"
#include "Serialization/Archive.h"

void UE::MeshBuild::SerializeRayTracingProxySettingsForDDC(FArchive& Ar, FMeshRayTracingProxySettings& Settings)
{
	FArchive_Serialize_BitfieldBool(Ar, Settings.bEnabled);
	Ar << Settings.FallbackTarget;
	Ar << Settings.FallbackPercentTriangles;
	Ar << Settings.FallbackRelativeError;
	Ar << Settings.FoliageOverOcclusionBias;
}

void UE::MeshBuild::SerializeReductionSettingsForDDC(FArchive& Ar, FMeshReductionSettings& ReductionSettings)
{
	// Note: this serializer is only used to build the mesh DDC key, no versioning is required
	Ar << ReductionSettings.TerminationCriterion;
	Ar << ReductionSettings.PercentTriangles;
	Ar << ReductionSettings.MaxNumOfTriangles;
	Ar << ReductionSettings.PercentVertices;
	Ar << ReductionSettings.MaxNumOfVerts;
	Ar << ReductionSettings.MaxDeviation;
	Ar << ReductionSettings.PixelError;
	Ar << ReductionSettings.WeldingThreshold;
	Ar << ReductionSettings.HardAngleThreshold;
	Ar << ReductionSettings.SilhouetteImportance;
	Ar << ReductionSettings.TextureImportance;
	Ar << ReductionSettings.ShadingImportance;
	Ar << ReductionSettings.BaseLODModel;
	FArchive_Serialize_BitfieldBool(Ar, ReductionSettings.bRecalculateNormals);
}
