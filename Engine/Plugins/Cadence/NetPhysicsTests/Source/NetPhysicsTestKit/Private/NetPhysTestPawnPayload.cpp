// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "NetPhysTestPawnPayload.h"

#include "Math/UnrealMathUtility.h"
#include "Math/Vector2D.h"
#include "Misc/ScopeLock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(NetPhysTestPawnPayload)

namespace UE::NetPhysics::Tests::Private
{
	static uint8 GetPayloadFlags(const FNetworkPhysicsPayload& Data)
	{
		return (Data.bReceivedData ? 1 : 0) | (Data.bDataAltered ? 2 : 0) | (Data.bImportant ? 4 : 0) | FNetPhysPawnCallbackRow::PayloadModelFlag;
	}
}

void FNetPhysTestPawnPayloadInput::InterpolateData(const FNetworkPhysicsPayload& MinData, const FNetworkPhysicsPayload& MaxData, float LerpAlpha)
{
	const FNetPhysTestPawnPayloadInput& MinInput = static_cast<const FNetPhysTestPawnPayloadInput&>(MinData);
	const FNetPhysTestPawnPayloadInput& MaxInput = static_cast<const FNetPhysTestPawnPayloadInput&>(MaxData);
	MoveX = FMath::Lerp(MinInput.MoveX, MaxInput.MoveX, LerpAlpha);
	MoveY = FMath::Lerp(MinInput.MoveY, MaxInput.MoveY, LerpAlpha);
	Marks = FNetPhysPawnDataMarks();
	Marks.NumInterpolated = 1;
}

void FNetPhysTestPawnPayloadInput::MergeData(const FNetworkPhysicsPayload& FromData)
{
	const FNetPhysTestPawnPayloadInput& FromInput = static_cast<const FNetPhysTestPawnPayloadInput&>(FromData);
	const bool bFromIsLarger = FVector2f(FromInput.MoveX, FromInput.MoveY).SizeSquared() > FVector2f(MoveX, MoveY).SizeSquared();
	MoveX = bFromIsLarger ? FromInput.MoveX : MoveX;
	MoveY = bFromIsLarger ? FromInput.MoveY : MoveY;
	Marks.NumMerged += 1 + FromInput.Marks.NumMerged;
}

void FNetPhysTestPawnPayloadInput::DecayData(float DecayAmount)
{
	MoveX *= (1.0f - DecayAmount);
	MoveY *= (1.0f - DecayAmount);
	Marks.DecayAmount = DecayAmount;
}

bool FNetPhysTestPawnPayloadInput::CompareData(const FNetworkPhysicsPayload& PredictedData) const
{
	const FNetPhysTestPawnPayloadInput& PredictedInput = static_cast<const FNetPhysTestPawnPayloadInput&>(PredictedData);
	return FVector2f(MoveX, MoveY).Equals(FVector2f(PredictedInput.MoveX, PredictedInput.MoveY));
}

bool FNetPhysTestPawnPayloadState::CompareData(const FNetworkPhysicsPayload& PredictedData) const
{
	return FMath::IsNearlyEqual(Charge, static_cast<const FNetPhysTestPawnPayloadState&>(PredictedData).Charge);
}

FNetPhysTestDrivePayloadHandler::FNetPhysTestDrivePayloadHandler(const TSharedRef<FNetPhysPawnCallbackLog, ESPMode::ThreadSafe>& InCallbackLog)
	: CallbackLog(InCallbackLog)
	, Async(nullptr)
	, bIsShutDown(false)
{
}

void FNetPhysTestDrivePayloadHandler::SetAsync(FNetPhysTestDriveAsync* InAsync)
{
	Async.store(InAsync);
}

void FNetPhysTestDrivePayloadHandler::Shutdown()
{
	bIsShutDown.store(true);
	Async.store(nullptr);
}

FNetPhysTestDriveAsync* FNetPhysTestDrivePayloadHandler::GetAsyncOrCount() const
{
	FNetPhysTestDriveAsync* CurrentAsync = Async.load();
	if (bIsShutDown.load())
	{
		FScopeLock ScopeLock(&CallbackLog->Lock);
		++CallbackLog->NumCallbacksAfterShutdown;
	}
	return CurrentAsync;
}

void FNetPhysTestDrivePayloadHandler::BuildInput_Internal(FNetPhysTestPawnPayloadInput& Input) const
{
	if (FNetPhysTestDriveAsync* CurrentAsync = GetAsyncOrCount())
	{
		Input.MoveX = CurrentAsync->Move.X;
		Input.MoveY = CurrentAsync->Move.Y;
		Input.Marks = FNetPhysPawnDataMarks();
		Input.ServerFrame += CallbackLog->NumFramesToStampAhead.exchange(0);
		CurrentAsync->LogCallback(ENetPhysPawnCallback::BuildInput, UE::NetPhysics::Tests::Private::GetPayloadFlags(Input), Input.MoveX, Input.ServerFrame);
	}
}

void FNetPhysTestDrivePayloadHandler::ValidateInput_Internal(FNetPhysTestPawnPayloadInput& Input) const
{
	if (FNetPhysTestDriveAsync* CurrentAsync = GetAsyncOrCount())
	{
		CurrentAsync->LogCallback(ENetPhysPawnCallback::ValidateInput, UE::NetPhysics::Tests::Private::GetPayloadFlags(Input), Input.MoveX, Input.ServerFrame, Input.Marks);
		const float Clamp = CallbackLog->ValidationClamp.load();
		if (Clamp > 0.0f)
		{
			Input.MoveX = FMath::IsFinite(Input.MoveX) ? FMath::Clamp(Input.MoveX, -Clamp, Clamp) : 0.0f;
			Input.MoveY = FMath::IsFinite(Input.MoveY) ? FMath::Clamp(Input.MoveY, -Clamp, Clamp) : 0.0f;
		}
	}
}

void FNetPhysTestDrivePayloadHandler::ApplyInput_Internal(const FNetPhysTestPawnPayloadInput& Input)
{
	if (FNetPhysTestDriveAsync* CurrentAsync = GetAsyncOrCount())
	{
		CurrentAsync->Move = FVector2f(Input.MoveX, Input.MoveY);
		CurrentAsync->LogCallback(ENetPhysPawnCallback::ApplyInput, UE::NetPhysics::Tests::Private::GetPayloadFlags(Input), Input.MoveX, Input.ServerFrame, Input.Marks);
	}
}

void FNetPhysTestDrivePayloadHandler::BuildState_Internal(FNetPhysTestPawnPayloadState& State) const
{
	if (FNetPhysTestDriveAsync* CurrentAsync = GetAsyncOrCount())
	{
		State.Charge = CurrentAsync->Charge;
		CurrentAsync->LogCallback(ENetPhysPawnCallback::BuildState, UE::NetPhysics::Tests::Private::GetPayloadFlags(State), State.Charge, State.ServerFrame);
	}
}

void FNetPhysTestDrivePayloadHandler::ApplyState_Internal(const FNetPhysTestPawnPayloadState& State)
{
	if (FNetPhysTestDriveAsync* CurrentAsync = GetAsyncOrCount())
	{
		CurrentAsync->Charge = State.Charge;
		CurrentAsync->LogCallback(ENetPhysPawnCallback::ApplyState, UE::NetPhysics::Tests::Private::GetPayloadFlags(State), State.Charge, State.ServerFrame);
	}
}
