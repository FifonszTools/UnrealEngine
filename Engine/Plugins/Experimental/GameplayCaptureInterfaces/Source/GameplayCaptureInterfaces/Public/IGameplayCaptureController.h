// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Set.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Delegates/DelegateCombinations.h"
#include "Features/IModularFeature.h"
#include "Features/IModularFeatures.h"
#include "Misc/Optional.h"
#include "UObject/NameTypes.h"
#include "UObject/SoftObjectPtr.h"

/** Fired when a gameplay-capture recording starts; carries the replay/take name. */
DECLARE_MULTICAST_DELEGATE_OneParam(FOnGameplayCaptureRecordingStarted, const FString& /* ReplayName */);

/** Fired when a gameplay-capture recording stops. */
DECLARE_MULTICAST_DELEGATE(FOnGameplayCaptureRecordingStopped);

class AActor;

/**
 * Modular feature: the control surface for driving gameplay capture, including start/stop recording, take naming, timing controls, etc.
 */
class IGameplayCaptureController : public IModularFeature
{
public:
	virtual ~IGameplayCaptureController() = default;

	/** Stable name used to register and look up this modular feature. */
	static FName GetFeatureName()
	{
		static const FName Name("GameplayCaptureController");
		return Name;
	}

	/** Returns the registered implementation, or nullptr when no capture implementation is present */
	static IGameplayCaptureController* Get()
	{
		IModularFeatures& Features = IModularFeatures::Get();
		const FName FeatureName = GetFeatureName();
		return Features.IsModularFeatureAvailable(FeatureName) ? &Features.GetModularFeature<IGameplayCaptureController>(FeatureName) : nullptr;
	}

	/**
	 * Start a gameplay capture using the current slate + take number, composed as "<Slate>_<NNN>" (e.g. "Take_001").
	 * On success the take number auto-increments so the next take is unique.
	 */
	virtual void StartRecording() = 0;

	/** Start a gameplay capture using the input take name. */
	virtual void StartRecording(const FString& TakeName) = 0;

	/** Stop the active gameplay capture. */
	virtual void StopRecording() = 0;

	/**
	 * Cancel the active gameplay capture or camera move without saving it: nothing is published, what was written to disk for
	 * the take is deleted, and the take number goes back to the one the take was started with. No-op when nothing is recording.
	 */
	virtual void CancelRecording() = 0;

	/** Whether a gameplay capture recording is currently in progress. */
	virtual bool IsRecording() const = 0;

	/** Returns the current length of the in-progress gameplay capture (in seconds), or 0 when not recording. */
	virtual float GetRecordingTimeSeconds() const = 0;

	/** Whether a camera move can be recorded right now, which takes a replay that is playing back. */
	virtual bool CanRecordCameraMove() const = 0;

	/**
	 * Start recording a camera move over the replay being played back, named from the current slate + take number like
	 * StartRecording. Unpauses the replay if it is paused. On success the take number auto-increments.
	 */
	virtual void StartCameraMoveRecording() = 0;

	/** Stop the camera move being recorded by pausing the replay. */
	virtual void StopCameraMoveRecording() = 0;

	/** Whether a camera move is being recorded, or is about to be once the replay unpauses. */
	virtual bool IsCameraMoveRecordingActive() const = 0;

	/** Returns the current length of the camera move being recorded (in seconds), or 0 when not recording one. */
	virtual float GetCameraMoveRecordingTimeSeconds() const = 0;

	/** Get the slate name used to compose the take name. */
	virtual FString GetSlateName() const = 0;

	/** Set the slate name. Changing it resets the take number back to 1. */
	virtual void SetSlateName(const FString& InSlateName) = 0;

	/** Get the current take number.  */
	virtual int32 GetTakeNumber() const = 0;

	/** Set the take number directly. */
	virtual void SetTakeNumber(int32 InTakeNumber) = 0;

	/** Toggle global TimeDilation on/off. */
	virtual void ToggleTimeDilation() = 0;

	/** Whether global TimeDilation is currently applied. */
	virtual bool IsTimeDilationActive() const = 0;

	/** Get the global TimeDilation value that the toggle applies. */
	virtual float GetTimeDilationValue() const = 0;

	/** Set the global TimeDilation value that the toggle applies. */
	virtual void SetTimeDilationValue(float Value) = 0;

	/** Toggle the engine fixed frame rate on/off. */
	virtual void ToggleFixedFrameRate() = 0;

	/** Whether a fixed frame rate is currently applied. */
	virtual bool IsFixedFrameRateActive() const = 0;

	/** Get the fixed frame rate (fps) that the toggle applies. */
	virtual float GetFixedFrameRate() const = 0;

	/** Set the fixed frame rate (fps) that the toggle applies. */
	virtual void SetFixedFrameRate(float Fps) = 0;

	/** Get the preferred import destination for gameplay captures, which will get written to the recorded manifest */
	virtual FString GetPreferredImportDestination() const = 0;

	/** Set the preferred import destination for gameplay captures, which will get written to the recorded manifest */
	virtual void SetPreferredImportDestination(const FString& InImportDestination) = 0;

	/**
	 * Get the session name: the folder under the import destination's content root that gameplay captures are imported into.
	 * Empty for the content root itself. Takes are recorded in a folder of the same name, so take numbers are per session.
	 */
	virtual FString GetSessionName() const = 0;

	/** Set the session name. Applies to takes started afterwards. Changing it resets the take number to the next unused one for the current slate. */
	virtual void SetSessionName(const FString& InSessionName) = 0;

	/**
	 * The import folder of the most recently started take, which will get written to the recorded manifest: the session name
	 * it was started with. Unset when that take has none, in which case its import mirrors the path it was recorded to.
	 */
	virtual TOptional<FString> GetTakeImportFolder() const = 0;

	/** Delegate broadcast when a recording starts. */
	virtual FOnGameplayCaptureRecordingStarted& OnRecordingStarted() = 0;

	/** Delegate broadcast when a recording stops. */
	virtual FOnGameplayCaptureRecordingStopped& OnRecordingStopped() = 0;

	/** The user's removed classes plus any contributed live by record-class providers. Subtracted from the recorded set. */
	virtual TSet<TSoftClassPtr<AActor>> GetExcludedClasses() const = 0;

	/** The active record set of classes. */
	virtual TSet<TSoftClassPtr<AActor>> GetActiveActorClassesToRecord() const = 0;
};
