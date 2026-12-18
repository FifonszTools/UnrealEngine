// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/SharedPointer.h"
#include "UObject/Interface.h"

#include "IAudioToolkitUMGWidgetDataReceiver.generated.h"

namespace UE::Audio::WidgetToolkit
{
	class IAudioDataProviderHandle;
}

UINTERFACE(MinimalAPI, meta = (CannotImplementInterfaceInBlueprint))
class UAudioToolkitUMGWidgetDataReceiver : public UInterface
{
	GENERATED_BODY()
};

/**
 * Implemented by UMG audio widgets that can be driven by a data provider.
 * Lets generic tooling attach a provider to any such widget without knowing its concrete type.
 */
class IAudioToolkitUMGWidgetDataReceiver
{
	GENERATED_BODY()

public:
	// Attaches a provider whose generated views drive this widget.
	// The widget registers inline, so the provider must deliver on the game thread.
	// Hand data from another thread over to the game thread with a core ticker or AsyncTask.
	// Feed audio from another thread through an IAudioSampleSource in an FAudioToolkitSamplesDataProvider.
	virtual void AttachToProvider(const TSharedRef<UE::Audio::WidgetToolkit::IAudioDataProviderHandle>& InProvider) = 0;

	// Detaches the current provider.
	virtual void DetachProvider() = 0;
};
