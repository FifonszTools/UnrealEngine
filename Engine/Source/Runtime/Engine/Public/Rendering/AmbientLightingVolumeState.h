// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Hash/xxhash.h"
#include "Math/Color.h"
#include "Math/Vector.h"
#include "Templates/RefCounting.h"

#include <atomic>

class UAmbientLightingVolumeComponent;
enum class UAmbientLightingVolumeComponentShape : uint8;
enum class UAmbientLightingVolumeComponentBlendMode : uint8;

enum class EAmbientLightingVolumeShape : uint8
{
	Box = 0,
	Sphere = 1,
};

enum class EAmbientLightingVolumeBlendMode : uint8
{
	Multiply = 0,
	AlphaBlend = 1,
};

/**
 * The subset of component state the render thread mirrors and that a live proxy can absorb without being rebuilt.
 * Deliberately excludes anything a live proxy cannot absorb (FAmbientLightingVolumeBuildSettings) and anything the
 * render thread owns (PackedIndex, SortedCaptureIndex, the mobile uniform buffer).
 */
struct FAmbientLightingVolumeRenderData
{
	/** Matches the component's SoftTransitionDistance ClampMin, and the lower bound the shader assumes. */
	static constexpr float MinSoftTransitionDistance		= 0.1f;

	/** Inclusive bound on the component's VolumeSortPriority, matching its ClampMin/ClampMax metadata. */
	static constexpr int32 MaxAbsVolumeSortPriority			= 127;

	FLinearColor					DiffuseTint				= FLinearColor::White;
	FLinearColor					SpecularTint			= FLinearColor::White;
	float							SoftTransitionDistance	= MinSoftTransitionDistance;

	/** The component's cull distance and fade range. */
	float							CullDistance			= 0.0f;
	float							CullDistanceFadeRange	= 0.0f;

	EAmbientLightingVolumeShape		VolumeShape				= EAmbientLightingVolumeShape::Box;

	/** The component's VolumeSortPriority, sanitized by SanitizeVolumeSortPriority. */
	int8							VolumeSortPriority		= 0;

	bool							bTintEnabled			= false;
	EAmbientLightingVolumeBlendMode	BlendMode				= EAmbientLightingVolumeBlendMode::Multiply;

	static ENGINE_API FAmbientLightingVolumeRenderData FromComponent(const UAmbientLightingVolumeComponent& Component);

	static ENGINE_API FLinearColor SanitizeTint(const FLinearColor& In);
	static ENGINE_API float SanitizeSoftTransitionDistance(float In);
	static ENGINE_API float SanitizeCullDistance(float In);

	/**
	 * Distance fade of a volume whose center is Distance away from the view. See GetReflectionCaptureViewDistanceFade.
	 */
	static ENGINE_API float ComputeCullDistanceFade(float Distance, float CullDistance, float FadeRange);

	static ENGINE_API int32 SanitizeVolumeSortPriority(int32 In);
	static ENGINE_API bool IsValidVolumeShape(UAmbientLightingVolumeComponentShape In);
	static ENGINE_API bool IsValidVolumeBlendMode(UAmbientLightingVolumeComponentBlendMode In);
};

/** The proxy state only a new proxy takes: changing it recreates the render state. Holds no texture, only the hash of the source cubemap. */
struct FAmbientLightingVolumeBuildSettings
{
	bool		bCopiesSourceCubemap				= false;
	bool		bSceneCaptureContributesSpecular	= false;
	bool		bSceneCaptureContributesDiffuse		= false;
	float		Brightness							= 1.0f;
	FVector3f	CaptureOffset						= FVector3f::ZeroVector;
	float		SourceCubemapRotation				= 0.0f;

	/** Volumes with equal hashes can share one cubemap array slot and one fill. Zero if ineligible for sharing. */
	FXxHash64	SharedCubemapHash;
	FXxHash64	Guid;

	static ENGINE_API FAmbientLightingVolumeBuildSettings FromComponent(const UAmbientLightingVolumeComponent& Component);
};

/** Render-to-game feedback of one render state, held by the component and by its proxy. */
class FAmbientLightingVolumeViewFeedback : public FRefCountedObject
{
public:
	/**
	 * Game thread GFrameCounter of the last view family with a view (non reflection capture) within CullDistance of the volume.
	 * Written on the render thread, read on the game thread to skip runtime capture updates of volumes culled for every view.
	 * Not GFrameNumberRenderThread: render frames without a game tick (high-res screenshots, cubemap captures) advance it alone.
	 */
	std::atomic<uint64> LastFrameWithinCullDistance = 0;

	/** True if a view rendered in the last few frames was within CullDistance, or CullDistance is disabled. Game thread. */
	ENGINE_API bool IsWithinCullDistanceOfAnyViewGT(float CullDistance) const;
};
