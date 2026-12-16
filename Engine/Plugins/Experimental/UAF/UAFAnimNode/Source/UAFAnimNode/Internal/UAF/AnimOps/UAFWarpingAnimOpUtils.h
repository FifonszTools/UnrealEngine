// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Animation/AnimRootMotionProvider.h"
#include "Animation/BuiltInAttributeTypes.h"
#include "Math/Transform.h"
#include "Math/UnrealMathUtility.h"
#include "Misc/MemStack.h"
#include "Misc/Optional.h"
#include "UAF/AnimNodeCore/UAFAnimNode.h"
#include "UAF/AnimNodeCore/UAFModifierAnimNode.h"
#include "UAF/AnimNodes/IUAFAnimNodeBlendSpacePlayer.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"
#include "UAF/Attributes/NamedSetSchema.h"
#include "UAF/Attributes/TypedSetSchema.h"
#include "UAF/ValueRuntime/BoundValueMap.h"
#include "UAF/ValueRuntime/PoseValueBundle.h"
#include "UObject/NameTypes.h"

// Helpers the warping AnimOps share across UAFAnimNode and UAFWarping.
namespace UE::UAF::Warping
{
/**
 * Returns the float attribute that drives an overlay alpha, clamped to [0, 1].
 * The Curve alpha input type only reaches an AnimOp as a pose attribute, so it is read during evaluation.
 * A missing or unnamed attribute gives 0, so the warp fades out rather than run at full strength off an unauthored value.
 */
[[nodiscard]] inline float ReadAlphaAttribute(const FPoseValueBundle& Pose, FName AlphaAttributeName)
{
	if (!AlphaAttributeName.IsNone())
	{
		if (const TBoundValueMap<FFloatAnimationAttribute>* FloatCurves = Pose.FindFloatCurves())
		{
			const FAttributeSetIndex Index = FloatCurves->GetTypedSet().FindIndex(AlphaAttributeName);
			if (Index.IsValid())
			{
				return FMath::Clamp(FloatCurves->GetValue(Index).Value, 0.0f, 1.0f);
			}
		}
	}

	return 0.0f;
}

/** Returns the index of the root motion attribute in the pose's named set, or an invalid index when the set has none. */
[[nodiscard]] inline FAttributeSetIndex FindRootMotionIndex(const FPoseValueBundle& Pose)
{
	if (const FTypedSetSchema* AttributeTypedSet = Pose.GetNamedSet().FindTypedSet<FTransformAnimationAttribute>())
	{
		return AttributeTypedSet->FindIndex(UE::Anim::IAnimRootMotionProvider::AttributeName);
	}
	return FAttributeSetIndex();
}

/** Returns the map that holds the root motion attribute, or null when the pose has no transform attributes. */
[[nodiscard]] inline const TBoundValueMap<FTransformAnimationAttribute>* FindRootMotionMap(const FPoseValueBundle& Pose)
{
	return Pose.GetBoundValueMaps().Find<FTransformAnimationAttribute>(FAttributeMappingKey::MakeFromTo<FTransformAnimationAttribute>());
}

/** Returns the map that holds the root motion attribute for writing, or null when the pose has no transform attributes. */
[[nodiscard]] inline TBoundValueMap<FTransformAnimationAttribute>* FindRootMotionMap(FPoseValueBundle& Pose)
{
	return Pose.GetBoundValueMaps().Find<FTransformAnimationAttribute>(FAttributeMappingKey::MakeFromTo<FTransformAnimationAttribute>());
}

/**
 * Returns the root motion delta the pose carries, or unset when it carries none.
 * Reads through a const pose, so a caller that ends up not writing forces no copy-on-write.
 */
[[nodiscard]] inline TOptional<FTransform> FindRootMotionDelta(const FPoseValueBundle& Pose)
{
	const FAttributeSetIndex RootMotionIndex = FindRootMotionIndex(Pose);
	if (RootMotionIndex.IsValid())
	{
		if (const TBoundValueMap<FTransformAnimationAttribute>* RootMotionMap = FindRootMotionMap(Pose))
		{
			return RootMotionMap->GetValue(RootMotionIndex).Value;
		}
	}
	return {};
}

/** Writes the root motion delta, and does nothing when the pose carries no root motion. */
inline void SetRootMotionDelta(FPoseValueBundle& Pose, const FTransform& RootMotionDelta)
{
	const FAttributeSetIndex RootMotionIndex = FindRootMotionIndex(Pose);
	if (RootMotionIndex.IsValid())
	{
		if (TBoundValueMap<FTransformAnimationAttribute>* RootMotionMap = FindRootMotionMap(Pose))
		{
			RootMotionMap->SetValue(RootMotionIndex, FTransformAnimationAttribute{ RootMotionDelta });
		}
	}
}

/**
 * Finds the first clip below StartNode that gives root motion, and that same clip's timeline.
 * FindInterface resolves each interface on its own, so a blend that reports its own combined timeline would be paired with one child's root motion.
 * A prediction window would then wrap at the blend's duration inside a longer clip.
 * A blend space stops the search, because its first sample stands for none of the blended motion whatever its weight.
 * A modifier that gives root motion, or a node that gives it but passes the timeline query to its children, wraps the clip.
 * The outermost wrapper's root motion then pairs with the clip's timeline below it.
 * Returns false, with both outputs null, at a blend space, when no clip gives root motion, or when the one that does has no timeline of its own.
 */
[[nodiscard]] inline bool FindPredictionSource(FUAFAnimNode& StartNode, const IUAFRootMotionProvider*& OutRootMotionProvider, const IUAFAnimNodeTimeline*& OutTimeline)
{
	OutRootMotionProvider = nullptr;
	OutTimeline = nullptr;

	FMemMark MemMark(FMemStack::Get());
	FUAFAnimNodeVisitorStack VisitorStack;
	VisitorStack.Add(&StartNode);
	const IUAFRootMotionProvider* WrapperRootMotionProvider = nullptr;
	while (!VisitorStack.IsEmpty())
	{
		FUAFAnimNode* AnimNode = VisitorStack.Pop(EAllowShrinking::No);
		if (AnimNode == nullptr)
		{
			continue;
		}

		FUAFAnimNodeVisitorStack UnusedChildren;
		if (AnimNode->GetInterface(IUAFAnimNodeBlendSpacePlayer::InterfaceId, UnusedChildren) != nullptr)
		{
			return false;
		}

		if (void* RootMotionProvider = AnimNode->GetInterface(IUAFRootMotionProvider::InterfaceId, VisitorStack))
		{
			// A modifier that gives root motion, such as Mirror, changes the root motion of the clip below and passes the clip's times through to it.
			// Its own timeline, when it has one, can be a blend's, so the search goes on below it alone for the clip's.
			UnusedChildren.Reset();
			const IUAFAnimNodeTimeline* Timeline = nullptr;
			if (const FUAFModifierAnimNode* Modifier = static_cast<const FUAFModifierAnimNode*>(AnimNode->GetInterface(FUAFModifierAnimNode::InterfaceId, UnusedChildren)))
			{
				UnusedChildren.Reset();
				UnusedChildren.Add(Modifier->GetChild());
			}
			else
			{
				UnusedChildren.Reset();
				Timeline = static_cast<const IUAFAnimNodeTimeline*>(AnimNode->GetInterface(IUAFAnimNodeTimeline::InterfaceId, UnusedChildren));
			}

			if (Timeline == nullptr)
			{
				if (UnusedChildren.IsEmpty())
				{
					return false;
				}

				// Any other node that passes the timeline query on wraps the clip the same way.
				// The outermost wrapper's root motion is kept, since it carries every wrapper's change below it.
				if (WrapperRootMotionProvider == nullptr)
				{
					WrapperRootMotionProvider = static_cast<const IUAFRootMotionProvider*>(RootMotionProvider);
				}
				VisitorStack.Reset();
				VisitorStack.Append(UnusedChildren);
				continue;
			}
			OutRootMotionProvider = WrapperRootMotionProvider != nullptr ? WrapperRootMotionProvider : static_cast<const IUAFRootMotionProvider*>(RootMotionProvider);
			OutTimeline = Timeline;
			return true;
		}
	}
	return false;
}
}
