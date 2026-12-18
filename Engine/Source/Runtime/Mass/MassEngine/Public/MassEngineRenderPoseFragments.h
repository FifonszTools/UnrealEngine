// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Mass/EntityElementTypes.h"
#include "Math/Quat.h"
#include "Math/Transform.h"
#include "Math/Vector.h"

#include "MassEngineRenderPoseFragments.generated.h"

struct FMassEntityView;

#define UE_API MASSENGINE_API

/**
 * How far from its simulated pose a client presents the entity.
 * The simulated pose is FTransformFragment, and the render pose is the simulated pose moved by this offset.
 * Meshes, lights, sounds and decals follow the render pose.
 * A mesh with FMassMeshRenderTransformOverrideFragment has a pose of its own.
 * Whatever simulates the entity reads FTransformFragment alone.
 * Present only while the two poses differ.
 * A change is followed by a UE::Mass::Signals::RenderTransformChanged signal.
 */
USTRUCT()
struct FMassRenderOffsetFragment : public FMassFragment
{
	GENERATED_BODY()

	/** World translation from the simulated pose to the render pose. */
	UPROPERTY(VisibleAnywhere, Category = Debug)
	FVector Translation = FVector::ZeroVector;

	/** Rotation applied about the simulated pose. */
	UPROPERTY(VisibleAnywhere, Category = Debug)
	FQuat Rotation = FQuat::Identity;

	/** Added to the simulated scale, so a pose simulated at a scale of zero can still be presented. */
	UPROPERTY(VisibleAnywhere, Category = Debug)
	FVector Scale = FVector::ZeroVector;
};

namespace UE::MassEngine::RenderPose
{
	/** The render pose of the entity behind View, which must carry FTransformFragment. */
	UE_API FTransform GetRenderTransform(const FMassEntityView& View);
} // UE::MassEngine::RenderPose

#undef UE_API
