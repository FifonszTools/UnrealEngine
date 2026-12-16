// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "EditorSubsystem.h"
#include "Math/Vector2D.h"
#include "SoundControlBusMix.h"

#include "AudioModulationEditorSubsystem.generated.h"

#define UE_API AUDIOMODULATIONEDITOR_API

class USoundModulationParameter;
class USoundModulationPatch;

/** Scriptable Audio Modulation authoring. Edits run the same edit path as the Audio Modulation details panels and asset editors. */
UCLASS(MinimalAPI)
class UAudioModulationEditorSubsystem : public UEditorSubsystem
{
	GENERATED_BODY()

public:
	/** Converts UnitValue, in Parameter's units (e.g. dB, Hz), to Parameter's normalized value. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API float ConvertUnitToNormalized(USoundModulationParameter* Parameter, float UnitValue);

	/** Converts NormalizedValue to Parameter's units (e.g. dB, Hz). */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API float ConvertNormalizedToUnit(USoundModulationParameter* Parameter, float NormalizedValue);

	/** Sets Parameter's default value in its units and updates the normalized default to match, clamping as the details panel does. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SetParameterDefaultUnitValue(USoundModulationParameter* Parameter, float UnitValue);

	/** Sets the target value of Mix's stage at StageIndex in the units of the stage bus's parameter, clamping as the details panel does. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SetMixStageUnitValue(USoundControlBusMix* Mix, int32 StageIndex, float UnitValue);

	/** Activates Mix in all active worlds, like the details panel button. Requires an audio device with Audio Modulation enabled. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void ActivateMix(USoundControlBusMix* Mix);

	/** Deactivates Mix in all active worlds, like the details panel button. Its stages finish their release times first. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void DeactivateMix(USoundControlBusMix* Mix);

	/** Debug solos or unsolos Mix for auditioning, muting every other mix, like the details panel's Solo button. Mix must be active to solo it. Not available in shipping builds. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SetMixDebugSoloed(USoundControlBusMix* Mix, bool bSoloed);

	/** Debug mutes or unmutes Mix for auditioning, like the details panel's Mute button. Mix must be active to mute it. Not available in shipping builds. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SetMixDebugMuted(USoundControlBusMix* Mix, bool bMuted);

	/** Returns whether Mix is debug soloed. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API bool IsMixDebugSoloed(USoundControlBusMix* Mix);

	/** Returns whether Mix is debug muted, either explicitly or because another mix is soloed. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API bool IsMixDebugMuted(USoundControlBusMix* Mix);

	/** Returns whether Mix is explicitly debug muted (SetMixDebugMuted), regardless of solos. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API bool IsMixDebugExplicitlyMuted(USoundControlBusMix* Mix);

	/** Writes Mix's stages to profile ProfileIndex immediately. Profile 0 is the default profile. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SaveMixToProfile(USoundControlBusMix* Mix, int32 ProfileIndex);

	/** Replaces Mix's stages with those saved in profile ProfileIndex and returns them. Like the details panel button, also activates Mix in active worlds. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API TArray<FSoundControlBusMixStage> LoadMixFromProfile(USoundControlBusMix* Mix, int32 ProfileIndex);

	/** Replaces the Custom curve keys of Patch's input at InputIndex with the given (time, value) keys, and selects the Custom curve unless bSelectCustomCurve is false. Times must be unique and in [0, 1]. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void SetPatchInputCurveKeys(USoundModulationPatch* Patch, int32 InputIndex, const TArray<FVector2D>& Keys, bool bCubicInterpolation = false, bool bSelectCustomCurve = true);

	/** Returns the (time, value) keys of the Custom curve on Patch's input at InputIndex. The keys are kept even while another curve type is selected. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API TArray<FVector2D> GetPatchInputCurveKeys(USoundModulationPatch* Patch, int32 InputIndex);

	/** Returns the parameters listed in Project Settings > Audio Modulation, skipping entries that fail to load or are not accessible. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API TArray<USoundModulationParameter*> GetProjectModulationParameters();

	/** Adds Parameter to Project Settings > Audio Modulation, registers it, and writes the project's default config file. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void AddProjectModulationParameter(USoundModulationParameter* Parameter);

	/** Removes Parameter from Project Settings > Audio Modulation, re-registers the remaining parameters, and writes the project's default config file. */
	UFUNCTION(meta = (PythonCallable), Category = "Audio|Modulation")
	UE_API void RemoveProjectModulationParameter(USoundModulationParameter* Parameter);
};

#undef UE_API
