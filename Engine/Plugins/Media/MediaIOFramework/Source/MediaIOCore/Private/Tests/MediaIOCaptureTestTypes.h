// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "MediaCapture.h"
#include "Misc/Optional.h"

#include "MediaIOCaptureTestTypes.generated.h"

/** How UMediaIOTestCapture answers a start. */
enum class EMediaIOTestCaptureStart : uint8
{
	/** Preparing until FinishPreparing is called. */
	Preparing,

	/** Capturing before the start returns. */
	Capturing,

	/** The start fails and nothing says why. */
	FailSilently,

	/** The start fails with a reported error. */
	FailWithError,
};

/**
 * A media capture that sends nothing anywhere: it is never ready to output, so no frame reaches an output. By default it
 * stays preparing once started, and its stop completes only when the test says so, as for a device that stops over several
 * frames.
 */
UCLASS(Transient, HideDropdown)
class UMediaIOTestCapture : public UMediaCapture
{
	GENERATED_BODY()

public:
	/** The message of the error a failed start or a failed preparation reports. */
	static const TCHAR* const DeviceBusyMessage;

	/** How the next start goes. */
	EMediaIOTestCaptureStart StartBehavior = EMediaIOTestCaptureStart::Preparing;

	/** Whether a stop completes only when FinishStopping is called. */
	bool bDeferStop = true;

	/** Ends a start left preparing: capturing if bInSucceeded, else the error state with a reported error. */
	void FinishPreparing(bool bInSucceeded);

	/** Completes the stop in progress, if any. */
	void FinishStopping();

	/** How many stops the base class has finished, cleanup included. */
	int32 GetNumCompletedStops() const { return NumCompletedStops; }

	//~ Begin UObject interface
	virtual void BeginDestroy() override;
	//~ End UObject interface

protected:
	//~ Begin UMediaCapture interface
	virtual bool InitializeCapture() override;
	virtual bool IsReadyToOutput() const override { return false; }
	virtual bool SupportsStopCapture_Future() const override { return bDeferStop; }
	virtual TFuture<void> StopCapture_Future() override;
	virtual void PostCaptureCleanupImpl() override { ++NumCompletedStops; }
	virtual void GetCaptureInfoSections(TArray<FMediaPlaybackInfoSection>& OutSections) const override;
	//~ End UMediaCapture interface

private:
	/** The stop in progress, if any. */
	TOptional<TPromise<void>> PendingStop;

	/** How many stops the base class has finished. */
	int32 NumCompletedStops = 0;
};
