// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MeshPartitionTangents.h"

#include "Math/UnrealMathUtility.h"
#include "Math/Vector.h"
#include "MeshPartitionDependencyInterface.h"
#include "UObject/NameTypes.h"

namespace UE::MeshPartition
{

namespace MeshPartitionTangentsLocals
{
	using FTangentFunction = FVector3f (*)(const FVector3f& InPosition, const FVector3f& InNormal);

	// For normals that point up or sideways, the tangent is the X axis rotated by the shortest rotation that takes +Z to the normal.
	// For normals that point down, the tangent blends to the same construction from -Z.
	// The tangent varies smoothly with the normal, except near two fixed directions on steep overhangs.
	FVector3f MeshAxisAlignedTangent(const FVector3f& InPosition, const FVector3f& InNormal)
	{
		// Normal Z range over which the tangent blends from the up tangent to the down tangent
		constexpr float BlendStartNormalZ = -0.3f;
		constexpr float BlendEndNormalZ = -0.7f;
		// Cosine and sine of the down tangent's turn about the normal, 0.7 radians
		constexpr float DownTangentCos = 0.764842f;
		constexpr float DownTangentSin = 0.644218f;

		// Tangent for normals that point up or sideways. Undefined for a normal that points straight down.
		const float UpScale = 1.0f / (1.0f + FMath::Max(InNormal.Z, -1.0f + UE_KINDA_SMALL_NUMBER));
		const FVector3f UpTangent(1.0f - InNormal.X * InNormal.X * UpScale, -InNormal.X * InNormal.Y * UpScale, -InNormal.X);

		// Tangent for normals that point down, turned about the normal by a fixed angle.
		// The blended tangent vanishes at two normals. With this angle, both are 30 degrees past vertical, about 20 degrees off the X axis.
		const float DownScale = 1.0f / (1.0f - FMath::Min(InNormal.Z, 1.0f - UE_KINDA_SMALL_NUMBER));
		FVector3f DownTangent(1.0f - InNormal.X * InNormal.X * DownScale, -InNormal.X * InNormal.Y * DownScale, InNormal.X);
		DownTangent = DownTangentCos * DownTangent + DownTangentSin * InNormal.Cross(DownTangent);

		const float UpWeight = FMath::SmoothStep(BlendEndNormalZ, BlendStartNormalZ, InNormal.Z);
		const FVector3f Tangent = FMath::Lerp(DownTangent, UpTangent, UpWeight);
		return Tangent.GetSafeNormal(UE_SMALL_NUMBER, UpTangent);
	}

	struct FTangentModeInfo
	{
		// Returns a unit tangent for a position and unit normal. Null if the mode sets no per-vertex tangent.
		FTangentFunction Function = nullptr;
		// Change when the function's results change
		int32 Version = 0;
	};

	FTangentModeInfo FindTangentModeInfo(const FMeshPartitionTangentSettings& InSettings)
	{
		switch (InSettings.Mode)
		{
		case EMeshPartitionTangentMode::MeshAxisAligned:
			return FTangentModeInfo{&MeshAxisAlignedTangent, 1};
		default:
			return FTangentModeInfo();
		}
	}
} // namespace MeshPartitionTangentsLocals

void FMeshPartitionTangentSettings::GatherDependencies(IDependencyInterface& InDependencies) const
{
	const MeshPartitionTangentsLocals::FTangentModeInfo ModeInfo = MeshPartitionTangentsLocals::FindTangentModeInfo(*this);
	if (ModeInfo.Function != nullptr)
	{
		InDependencies += FName("TangentMode");
		InDependencies += static_cast<uint8>(Mode);
		InDependencies += ModeInfo.Version;
	}
}

bool SetsPerVertexTangents(const FMeshPartitionTangentSettings& InSettings)
{
	return MeshPartitionTangentsLocals::FindTangentModeInfo(InSettings).Function != nullptr;
}

bool TryComputeTangentFrame(const FMeshPartitionTangentSettings& InSettings, const FVector3f& InPosition, const FVector3f& InNormal, FMeshPartitionTangentFrame& OutFrame)
{
	const MeshPartitionTangentsLocals::FTangentModeInfo ModeInfo = MeshPartitionTangentsLocals::FindTangentModeInfo(InSettings);
	if (ModeInfo.Function == nullptr)
	{
		return false;
	}

	const FVector3f UnitNormal = InNormal.GetSafeNormal(UE_SMALL_NUMBER, FVector3f::ZAxisVector);
	OutFrame.Tangent = ModeInfo.Function(InPosition, UnitNormal);
	OutFrame.BinormalSign = 1.0f;
	OutFrame.Binormal = UnitNormal.Cross(OutFrame.Tangent) * OutFrame.BinormalSign;
	return true;
}

} // namespace UE::MeshPartition
