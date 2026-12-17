// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CaptureCardMediaSource.h"

#include "MediaIOSourceTestTypes.generated.h"

/** A capture card media source that names no device, for tests of what the base class holds. */
UCLASS(Transient, HideDropdown)
class UMediaIOTestCaptureCardSource : public UCaptureCardMediaSource
{
	GENERATED_BODY()

public:
	//~ Begin UMediaSource interface
	virtual FString GetUrl() const override { return FString(TEXT("test://capturecard")); }
	virtual bool ValidateWithErrors(TArray<FMediaErrorInfo>& OutErrors) const override { return false; }
	//~ End UMediaSource interface
};
