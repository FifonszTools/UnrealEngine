// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AndroidFetchBackgroundDownloadModule.h"

#include "AndroidDownloadBandwidthLimiter.h"


void FAndroidFetchBackgroundDownloadModule::StartupModule()
{
	UE::Online::Download::Android::BandwidthLimiter::Initialize();

	FeatureWrapper = MakeShared<FAndroidPlatformBackgroundHttpModularFeatureWrapper>();
	FeatureWrapper->RegisterAsModularFeature();
}

void FAndroidFetchBackgroundDownloadModule::ShutdownModule()
{
	UE::Online::Download::Android::BandwidthLimiter::Shutdown();

	if (FeatureWrapper.IsValid())
	{
		FeatureWrapper->UnregisterAsModularFeature();
	}

	FeatureWrapper.Reset();
}

IMPLEMENT_MODULE(FAndroidFetchBackgroundDownloadModule, AndroidFetchBackgroundDownload);