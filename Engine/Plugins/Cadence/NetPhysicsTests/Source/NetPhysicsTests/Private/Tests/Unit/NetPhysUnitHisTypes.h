// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Math/UnrealMathUtility.h"
#include "Physics/NetworkPhysicsComponent.h"
#include "NetPhysUnitHisTypes.generated.h"

/**
 * The reflected data and action types of the Unit.History and Unit.Actions specs.
 * A data entry keeps a trail of what a history did to it, so a case reads merges and interpolations off the entry itself.
 */

/** An entry of the payload data model. */
USTRUCT()
struct FNetPhysUnitHisPayload : public FNetworkPhysicsPayload
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;

	/** The frame for a source entry, "(Newer<Older)" for a merge, "I<Frame>" for an interpolation. */
	FString Trail;
	int32 NumInterpolations = 0;
	int32 InterpolatedMinFrame = INDEX_NONE;
	int32 InterpolatedMaxFrame = INDEX_NONE;
	float InterpolatedAlpha = -1.0f;

	virtual void InterpolateData(const FNetworkPhysicsPayload& MinData, const FNetworkPhysicsPayload& MaxData, float LerpAlpha) override
	{
		const FNetPhysUnitHisPayload& Min = static_cast<const FNetPhysUnitHisPayload&>(MinData);
		const FNetPhysUnitHisPayload& Max = static_cast<const FNetPhysUnitHisPayload&>(MaxData);
		Value = FMath::Lerp(Min.Value, Max.Value, LerpAlpha);
		Trail = FString::Printf(TEXT("I%d"), LocalFrame);
		++NumInterpolations;
		InterpolatedMinFrame = Min.LocalFrame;
		InterpolatedMaxFrame = Max.LocalFrame;
		InterpolatedAlpha = LerpAlpha;
	}

	virtual void MergeData(const FNetworkPhysicsPayload& FromData) override
	{
		const FNetPhysUnitHisPayload& From = static_cast<const FNetPhysUnitHisPayload&>(FromData);
		Value = (Value + From.Value) * 0.5f;
		Trail = FString::Printf(TEXT("(%s<%s)"), *Trail, *From.Trail);
	}

	virtual bool CompareData(const FNetworkPhysicsPayload& PredictedData) const override
	{
		return FMath::IsNearlyEqual(Value, static_cast<const FNetPhysUnitHisPayload&>(PredictedData).Value);
	}
};

/** An entry of the legacy data model, counting the calls only that model makes. */
USTRUCT()
struct FNetPhysUnitHisLegacyData : public FNetworkPhysicsData
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;

	mutable int32 NumApplyCalls = 0;
	int32 NumValidateCalls = 0;
	int32 NumInterpolations = 0;
	int32 InterpolatedMinFrame = INDEX_NONE;
	int32 InterpolatedMaxFrame = INDEX_NONE;

	virtual void ApplyData(UActorComponent* NetworkComponent) const override
	{
		++NumApplyCalls;
	}

	virtual void ValidateData(const UActorComponent* NetworkComponent) override
	{
		++NumValidateCalls;
	}

	virtual void InterpolateData(const FNetworkPhysicsData& MinData, const FNetworkPhysicsData& MaxData) override
	{
		const FNetPhysUnitHisLegacyData& Min = static_cast<const FNetPhysUnitHisLegacyData&>(MinData);
		const FNetPhysUnitHisLegacyData& Max = static_cast<const FNetPhysUnitHisLegacyData&>(MaxData);
		Value = (Min.Value + Max.Value) * 0.5f;
		++NumInterpolations;
		InterpolatedMinFrame = Min.LocalFrame;
		InterpolatedMaxFrame = Max.LocalFrame;
	}

	virtual void MergeData(const FNetworkPhysicsData& FromData) override
	{
		Value = (Value + static_cast<const FNetPhysUnitHisLegacyData&>(FromData).Value) * 0.5f;
	}

	virtual bool CompareData(const FNetworkPhysicsData& PredictedData) override
	{
		return FMath::IsNearlyEqual(Value, static_cast<const FNetPhysUnitHisLegacyData&>(PredictedData).Value);
	}
};

/** An action with a settable author style and a value compared within half a unit. */
USTRUCT()
struct FNetPhysUnitActAction : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	UPROPERTY()
	float Value = 0.0f;

	UPROPERTY()
	uint8 AuthorStyle = 0;

	virtual const EActionAuthorStyle GetAuthorStyle() const override
	{
		return static_cast<EActionAuthorStyle>(AuthorStyle);
	}

	virtual bool IsNearlyEqual(const FNetworkPhysicsActionPayload& Other) const override
	{
		return FMath::IsNearlyEqual(Value, static_cast<const FNetPhysUnitActAction&>(Other).Value, 0.5f);
	}
};

/** The same action, opted in to replaying while the server has not confirmed it. */
USTRUCT()
struct FNetPhysUnitActReplayAction : public FNetPhysUnitActAction
{
	GENERATED_BODY()

	virtual bool ShouldReplayUnconfirmedPrediction() const override
	{
		return true;
	}
};

/** A second concrete action type, to tell a match by type from a match by value. */
USTRUCT()
struct FNetPhysUnitActOtherAction : public FNetworkPhysicsActionPayload
{
	GENERATED_BODY()

	virtual bool IsNearlyEqual(const FNetworkPhysicsActionPayload& Other) const override
	{
		return true;
	}
};
