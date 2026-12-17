// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Async/Future.h"
#include "MediaCapture.h"
#include "Misc/Optional.h"

#include "MediaIOCaptureTestTypes.generated.h"

/**
 * A media capture that sends nothing anywhere: it is never ready to output, so no frame reaches an output. It stays
 * preparing once started until the test says otherwise, and its stop completes only when the test says so, as for a device
 * that stops over several frames.
 */
UCLASS(Transient, HideDropdown)
class UMediaIOTestCapture : public UMediaCapture
{
	GENERATED_BODY()

public:
	/** Ends a start left preparing: the capture is capturing from then on. */
	void FinishPreparing() { SetState(EMediaCaptureState::Capturing); }

	/** Completes the stop in progress, if any. */
	void FinishStopping();

	/** How many stops the base class has finished, cleanup included. */
	int32 GetNumCompletedStops() const { return NumCompletedStops; }

	//~ Begin UObject interface
	virtual void BeginDestroy() override;
	//~ End UObject interface

protected:
	//~ Begin UMediaCapture interface
	virtual bool InitializeCapture() override { return true; }
	virtual bool IsReadyToOutput() const override { return false; }
	virtual bool SupportsStopCapture_Future() const override { return true; }
	virtual TFuture<void> StopCapture_Future() override;
	virtual void PostCaptureCleanupImpl() override { ++NumCompletedStops; }
	//~ End UMediaCapture interface

private:
	/** The stop in progress, if any. */
	TOptional<TPromise<void>> PendingStop;

	/** How many stops the base class has finished. */
	int32 NumCompletedStops = 0;
};
