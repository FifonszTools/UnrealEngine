// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "HAL/IConsoleManager.h"
#include "Misc/Optional.h"
#include "PhysicsEngine/PhysicsSettings.h"

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

/**
 * The settings a networked physics test runs on, owned by the test and not by the host project's ini: the physics
 * settings object, console variables and the client physics frame ratio, set before the worlds exist and put back after.
 */
namespace UE::NetPhysics::Tests
{

/** The physics settings object as a fixture wants it: the engine's constructor defaults, with async fixed-step physics and Physics Prediction on. */
struct FNetPhysPhysicsSettings
{
	NETPHYSICSTESTKIT_API FNetPhysPhysicsSettings();

	bool bTickPhysicsAsync = true;
	float AsyncFixedTimeStepSize = 1.0f / 30.0f;
	float MaxPhysicsDeltaTime = 1.0f / 30.0f;
	bool bSubstepping = false;
	bool bSubsteppingAsync = false;
	FPhysicsPredictionSettings PhysicsPrediction;
	FChaosPhysicsSettings ChaosSettings;
};

/** One console variable of the baseline every fixture pins, with the value the engine initialises it to unless the fixture needs another. */
struct FNetPhysBaselineCVar
{
	const TCHAR* Name = nullptr;
	const TCHAR* Value = nullptr;
	/** True for a variable of a plugin the kit does not depend on: skipped and logged when the plugin is not loaded. */
	bool bOptional = false;
};

/** The console variables a host ini or an earlier test could leave in a state a case does not expect. */
NETPHYSICSTESTKIT_API TConstArrayView<FNetPhysBaselineCVar> GetBaselineCVars();

/** The other async physics pacing games ship with, set over the baseline: the game thread waits for the forward steps of a tick, so no step is dropped, and a resimulation runs after the last of them. */
NETPHYSICSTESTKIT_API TConstArrayView<FNetPhysBaselineCVar> GetBlockingPacingCVars();

/** Sets physics settings and console variables and puts every one back, newest first; a second live scope on a variable is refused, because two restore wrongly out of order. */
class FScopedNetPhysicsSettings
{
public:
	FScopedNetPhysicsSettings() = default;
	NETPHYSICSTESTKIT_API ~FScopedNetPhysicsSettings();

	FScopedNetPhysicsSettings(const FScopedNetPhysicsSettings&) = delete;
	FScopedNetPhysicsSettings& operator=(const FScopedNetPhysicsSettings&) = delete;

	/** Writes Settings into the physics settings object. A world reads it when it initialises, so this comes before the worlds. */
	NETPHYSICSTESTKIT_API void ApplyPhysicsSettings(const FNetPhysPhysicsSettings& Settings);

	/** Sets the client physics frame ratio, a process-wide value. */
	NETPHYSICSTESTKIT_API void SetFrameRatio(int32 Ratio);

	/** Sets the length of one server physics step the engine holds beside the ratio, a process-wide value; 0 is unknown. */
	NETPHYSICSTESTKIT_API void SetServerDeltaTime(float Seconds);

	/** Sets every variable of GetBaselineCVars(). False when a variable that is not optional could not be set. */
	NETPHYSICSTESTKIT_API bool ApplyBaselineCVars();

	/** Strict: an unknown name is an error, kept in GetErrors(), and sets nothing. */
	NETPHYSICSTESTKIT_API bool SetInt(const TCHAR* Name, int32 Value);
	NETPHYSICSTESTKIT_API bool SetFloat(const TCHAR* Name, float Value);
	NETPHYSICSTESTKIT_API bool SetString(const TCHAR* Name, const TCHAR* Value);

	/** For a variable of a plugin the kit does not depend on: an absent variable is skipped and logged, not an error. */
	NETPHYSICSTESTKIT_API bool SetStringIfPresent(const TCHAR* Name, const TCHAR* Value);

	NETPHYSICSTESTKIT_API void RestoreAll();

	TConstArrayView<FString> GetErrors() const
	{
		return Errors;
	}

private:
	enum class EMissing : uint8
	{
		IsError,
		IsSkipped,
	};

	bool Set(const TCHAR* Name, const TCHAR* Value, EMissing Missing);

	struct FSavedCVar
	{
		FString Name;
		FString Value;
		/** Kept beside the string: a float written back from its printed form loses digits. */
		float FloatValue = 0.0f;
		bool bIsFloat = false;
		EConsoleVariableFlags Priority = ECVF_SetByConstructor;
		EConsoleVariableFlags SetPriority = ECVF_SetByCode;
	};

	TArray<FSavedCVar> SavedCVars;
	TOptional<FNetPhysPhysicsSettings> SavedPhysicsSettings;
	TOptional<int32> SavedFrameRatio;
	TOptional<float> SavedServerDeltaTime;
	TArray<FString> Errors;
};

} // namespace UE::NetPhysics::Tests

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
