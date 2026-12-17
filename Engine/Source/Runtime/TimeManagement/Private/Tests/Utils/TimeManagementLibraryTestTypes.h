// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Engine/EngineCustomTimeStep.h"
#include "Engine/TimecodeProvider.h"
#include "GenlockedCustomTimeStep.h"
#include "HAL/Platform.h"
#include "Misc/FrameRate.h"
#include "Misc/QualifiedFrameTime.h"

#include "TimeManagementLibraryTestTypes.generated.h"

class UEngine;

/** Timecode provider that counts how often the engine initializes it and shuts it down, and that can fail to initialize. */
UCLASS(Transient, HideDropdown)
class UTimeManagementLibraryTestTimecodeProvider : public UTimecodeProvider
{
	GENERATED_BODY()

public:
	bool bInitializeResult = true;
	int32 NumInitializeCalls = 0;
	int32 NumShutdownCalls = 0;

	//~ Begin UTimecodeProvider interface
	virtual FQualifiedFrameTime GetQualifiedFrameTime() const override { return FQualifiedFrameTime(); }
	virtual ETimecodeProviderSynchronizationState GetSynchronizationState() const override { return ETimecodeProviderSynchronizationState::Synchronized; }

	virtual bool Initialize(UEngine* InEngine) override
	{
		++NumInitializeCalls;
		return bInitializeResult;
	}

	virtual void Shutdown(UEngine* InEngine) override
	{
		++NumShutdownCalls;
	}
	//~ End UTimecodeProvider interface
};

/** Genlocked custom time step with fixed sync counts, that counts how often the engine initializes it and shuts it down, and that can fail to initialize. */
UCLASS(Transient, HideDropdown)
class UTimeManagementLibraryTestGenlockedTimeStep : public UGenlockedCustomTimeStep
{
	GENERATED_BODY()

public:
	static constexpr uint32 LastSyncCountDelta = 3;

	bool bInitializeResult = true;
	int32 NumInitializeCalls = 0;
	int32 NumShutdownCalls = 0;

	//~ Begin UEngineCustomTimeStep interface
	virtual bool Initialize(UEngine* InEngine) override
	{
		++NumInitializeCalls;
		State = bInitializeResult ? ECustomTimeStepSynchronizationState::Synchronized : ECustomTimeStepSynchronizationState::Error;
		return bInitializeResult;
	}

	virtual void Shutdown(UEngine* InEngine) override
	{
		++NumShutdownCalls;
		State = ECustomTimeStepSynchronizationState::Closed;
	}

	virtual bool UpdateTimeStep(UEngine* InEngine) override { return true; }
	virtual ECustomTimeStepSynchronizationState GetSynchronizationState() const override { return State; }
	//~ End UEngineCustomTimeStep interface

	//~ Begin UGenlockedCustomTimeStep interface
	virtual FFrameRate GetFixedFrameRate() const override { return FFrameRate(24, 1); }
	virtual FFrameRate GetSyncRate() const override { return FFrameRate(48, 1); }
	virtual uint32 GetLastSyncCountDelta() const override { return LastSyncCountDelta; }
	virtual bool IsLastSyncDataValid() const override { return true; }
	//~ End UGenlockedCustomTimeStep interface

protected:
	//~ Begin UGenlockedCustomTimeStep interface
	virtual bool WaitForSync() override { return true; }
	//~ End UGenlockedCustomTimeStep interface

private:
	ECustomTimeStepSynchronizationState State = ECustomTimeStepSynchronizationState::Closed;
};
