// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Math/Transform.h"
#include "Templates/Function.h"
#include "UAF/AnimNodes/IUAFAnimNodeTimeline.h"
#include "UAF/AnimNodes/IUAFRootMotionProvider.h"
#include "UAFWarpingTestFixtures.h"

namespace UE::UAF::WarpingClipTests
{
// A clip that reports its own time and root motion, with no anim node behind it.
// Extract returns the root motion over a segment, and every segment asked for is recorded.
struct FTestClip : public IUAFRootMotionProvider, public IUAFAnimNodeTimeline
{
	float Duration = 1.0f;
	float CurrentTime = 0.0f;
	bool bIsLooping = true;
	TFunction<FTransform(float StartTime, float DeltaTime)> Extract = [](float, float) { return FTransform::Identity; };

	mutable TArray<float> RequestedStartTimes;
	mutable TArray<float> RequestedDeltaTimes;

	// IUAFRootMotionProvider impl
	virtual FTransform ExtractRootMotion(float StartTime, float DeltaTime, bool bAllowLooping) const override
	{
		RequestedStartTimes.Add(StartTime);
		RequestedDeltaTimes.Add(DeltaTime);
		return Extract(StartTime, DeltaTime);
	}

	// IUAFAnimNodeTimeline impl
	virtual void GetTimelineState(FUAFAnimNodeTimelineState& OutTimelineState) const override
	{
		OutTimelineState.CurrentTime = CurrentTime;
		OutTimelineState.Duration = Duration;
		OutTimelineState.bIsLooping = bIsLooping;
	}
};

// Makes Clip travel 300 cm/s along X, then a quarter turn along Y from half a second, with its time just before the turn.
inline void MakeQuarterTurnClip(FTestClip& Clip)
{
	Clip.CurrentTime = 0.45f;
	Clip.Extract = [](float StartTime, float DeltaTime)
	{
		// A segment across the turn travels along X up to it, then along Y.
		const float TimeAlongX = FMath::Clamp(0.5f - StartTime, 0.0f, DeltaTime);
		return FTransform(FVector(300.0 * TimeAlongX, 300.0 * (DeltaTime - TimeAlongX), 0.0));
	};
}

// Makes Clip move forward and turn by InPredictedYaw degrees over any segment it is asked for.
inline void SetPredictedYaw(FTestClip& Clip, float InPredictedYaw)
{
	Clip.CurrentTime = 0.25f;
	Clip.Extract = [InPredictedYaw](float, float)
	{
		return FTransform(FQuat(FVector::UpVector, FMath::DegreesToRadians(InPredictedYaw)), FVector(60.0, 0.0, 0.0));
	};
}

// Owns a modifier node over a child, with the desc it reads.
template<typename DescType, typename NodeType, typename AnimOpType>
struct TModifierNodeTestGraph
{
	DescType Desc;
	WarpingTests::FNodeTestGraph Graph{ false };

	template<typename ChildType>
	void Build()
	{
		Graph.Build([this](FUAFAnimGraphUpdateContext& Context)
		{
			FUAFAnimNodePtr Child = MakeAnimNode<ChildType>(Context);
			return MakeAnimNode<NodeType>(Context, Desc, Child);
		});
	}

	[[nodiscard]] AnimOpType* GetAnimOp()
	{
		return WarpingTests::GetInstalledAnimOp<AnimOpType>(Graph.Root);
	}
};
}
