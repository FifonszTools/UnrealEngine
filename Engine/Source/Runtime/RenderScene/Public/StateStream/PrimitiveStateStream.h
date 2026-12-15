// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CustomPrimitiveData.h"
#include "EntityStateStream.h"
#include "Math/BoxSphereBounds.h"
#include "Math/Matrix.h"
#include "PrimitiveComponentId.h"
#include "Templates/SharedPointer.h"

class FGPUSceneWriteDelegate;
class FPrimitiveSceneProxy;

/**
 * The primitive state stream: its entity and the components the primitive producers publish on it.
 * Each component carries what FPrimitiveSceneExtension and the scene extensions apply to the primitive when the component changes.
 */
namespace UE::StateStream::Primitive
{
	/** A primitive in a scene: created with its proxy, the renderer adds the primitive when it consumes the entity and removes it when it consumes its release. */
	struct FEntity
	{
		/** The primitive's component id, which identifies it across a recreation of its proxy (velocity history, lighting attachment). */
		FPrimitiveComponentId PrimitiveComponentId;

		DECLARE_ENTITY_REGISTERED_NAME(PrimitiveEntity);
	};

	/** The primitive's proxy: the renderer adds the primitive it carries, and the scene deletes it once the renderer removed the primitive. */
	struct FProxyComponent
	{
		/** The proxy the scene added, set when the entity is created and never changed: a new proxy gets a new entity. */
		FPrimitiveSceneProxy* SceneProxy = nullptr;
	};

	/**
	 * One-shot tag for a write in which the primitive teleported: the renderer resets its motion vector history
	 * rather than deriving a velocity from the jump.
	 */
	struct FTeleportTag
	{
	};

	/**
	 * One-shot tag for a transform write the renderer must not blend toward, as for a teleport, keeping the motion vector history: the
	 * primitive follows a source pose (a render-only pose override), which doesn't blend.
	 */
	struct FSnapTransformTag
	{
	};

	/** One-shot tag asking the distance field scene to re-read the primitive's distance field data. */
	struct FDistanceFieldTag
	{
	};

	/** The primitive's transform and bounds: the scene moves the primitive when this changes. */
	struct FTransformComponent
	{
		/** The primitive's bounds in world space. */
		FBoxSphereBounds WorldBounds = FBoxSphereBounds(ForceInit);

		/** The primitive's bounds in local space. */
		FBoxSphereBounds LocalBounds = FBoxSphereBounds(ForceInit);

		/** The primitive's render matrix. */
		FMatrix LocalToWorld = FMatrix::Identity;

		/** The position of the primitive's attachment root (its actor), which the renderer uses for per-actor effects. */
		FVector AttachmentRootPosition = FVector::ZeroVector;

		DECLARE_COMPONENT_INTERPOLATED_MEMBERS(WorldBounds, LocalBounds, LocalToWorld, AttachmentRootPosition);
	};

	/**
	 * Between ticks, the world bounds blend with the matrix through InterpolateBoundedMatrix, which keeps them covering the
	 * primitive under a large rotation within the tick, or when its local bounds change with the matrix. A teleport or a snapped write is not
	 * blended: FPrimitiveSceneExtension shows the tick's transform as written (FTeleportTag, FSnapTransformTag).
	 */
	FORCEINLINE void StateStreamInterpolate(const FStateStreamInterpolateContext& InterpolateContext, FTransformComponent& OutComponent,
		const FTransformComponent& FromComponent, const FTransformComponent& ToComponent)
	{
		OutComponent = ToComponent;
		if (InterpolateContext.Factor >= 1.0)
		{
			return;
		}
		if (InterpolateContext.Factor <= 0.0)
		{
			OutComponent = FromComponent;
			return;
		}

		// The proxy shows one tick's geometry or the other, never a blend of them: the local bounds cover both
		OutComponent.LocalBounds = HaveBoundsChanged(FromComponent.LocalBounds, ToComponent.LocalBounds)
			? FromComponent.LocalBounds + ToComponent.LocalBounds : ToComponent.LocalBounds;
		StateStreamInterpolate(InterpolateContext, OutComponent.AttachmentRootPosition, FromComponent.AttachmentRootPosition,
			ToComponent.AttachmentRootPosition);
		InterpolateBoundedMatrix(InterpolateContext, OutComponent.LocalToWorld, OutComponent.WorldBounds, FromComponent.LocalToWorld, ToComponent.LocalToWorld,
			FromComponent.WorldBounds, ToComponent.WorldBounds, FromComponent.LocalBounds, ToComponent.LocalBounds);
	}

	/** Overrides the previous local to world the velocity pass uses (motion vector simulation). */
	struct FPreviousTransformComponent
	{
		/** The render matrix the velocity pass uses as the primitive's previous one. */
		FMatrix PreviousLocalToWorld = FMatrix::Identity;
	};

	/** The bounds sent with an instance update: the proxy re-reads its instances when this changes. */
	struct FInstanceBoundsComponent
	{
		/** The primitive's bounds in world space, covering its instances. */
		FBoxSphereBounds WorldBounds = FBoxSphereBounds(ForceInit);

		/** The primitive's bounds in local space, covering its instances. */
		FBoxSphereBounds LocalBounds = FBoxSphereBounds(ForceInit);
	};

	/** A GPU scene writer filling the primitive's instance data on the GPU, run once by the GPU scene update that consumes the write. */
	struct FInstanceComputeComponent
	{
		/** The writer, shared since a component value is copied along the stream. */
		TSharedPtr<FGPUSceneWriteDelegate> GPUSceneWriter;
	};

	/** The distances between which the primitive's instances are drawn. */
	struct FInstanceCullDistanceComponent
	{
		/** The distance at which instances start fading out. */
		float StartCullDistance = 0.0f;

		/** The distance past which instances are culled. */
		float EndCullDistance = 0.0f;
	};

	/** The distances between which the primitive is drawn. */
	struct FDrawDistanceComponent
	{
		/** The distance under which the primitive is culled. */
		float MinDrawDistance = 0.0f;

		/** The distance past which the primitive is culled, or 0 when it is never culled by distance. */
		float MaxDrawDistance = 0.0f;

		/** The distance past which the primitive is culled from runtime virtual textures. */
		float VirtualTextureMaxDrawDistance = 0.0f;
	};

	/** How much the bounds used for the primitive's occlusion queries are enlarged. */
	struct FOcclusionBoundsComponent
	{
		/** The slack added to the occlusion bounds, so the bounds of a moving primitive stay valid for a few frames. */
		float OcclusionBoundsSlack = 0.0f;
	};

	/** The custom primitive data the primitive's materials read. */
	struct FCustomDataComponent
	{
		/** The primitive's custom data values. */
		FCustomPrimitiveData CustomPrimitiveData;
	};

	/** The primitive's lighting attachment group: primitives sharing a root are lit as one. */
	struct FLightingAttachmentComponent
	{
		/** The primitive's lighting attachment root, or an invalid id when it is its own root. */
		FPrimitiveComponentId LightingAttachmentRoot;
	};
}
