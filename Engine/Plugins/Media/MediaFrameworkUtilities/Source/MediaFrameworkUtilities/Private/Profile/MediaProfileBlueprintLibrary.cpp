// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Profile/MediaProfileBlueprintLibrary.h"

#include "Profile/IMediaProfileManager.h"
#include "Profile/MediaProfile.h"

#if WITH_EDITOR
#include "CoreGlobals.h"
#include "Editor.h"
#include "Profile/MediaProfileSettings.h"
#endif


UMediaProfile* UMediaProfileBlueprintLibrary::GetMediaProfile()
{
	return IMediaProfileManager::Get().GetCurrentMediaProfile();
}


void UMediaProfileBlueprintLibrary::SetMediaProfile(UMediaProfile* MediaProfile)
{
#if WITH_EDITOR
	// Applying a media profile cuts it to the project's number of proxies. In the editor the proxies follow the profile
	// that becomes the current one, as when the Media Profile editor opens it. A play session and a commandlet take the
	// project's proxies as a game does.
	// The settings hold the number of proxies; the list the manager keeps can be behind them.
	const UMediaProfileSettings* Settings = GetDefault<UMediaProfileSettings>();
	const bool bIsEditing = GIsEditor && !IsRunningCommandlet() && GEditor != nullptr && !GEditor->IsPlaySessionInProgress();
	if (bIsEditing && MediaProfile != nullptr
		&& (Settings->LoadMediaSourceProxies().Num() != MediaProfile->NumMediaSources() || Settings->LoadMediaOutputProxies().Num() != MediaProfile->NumMediaOutputs()))
	{
		// Clear the current media profile first, so that the change in proxy count does not propagate to it
		IMediaProfileManager::Get().SetCurrentMediaProfile(nullptr);
		GetMutableDefault<UMediaProfileSettings>()->FillDefaultMediaSourceProxies(MediaProfile->NumMediaSources());
		GetMutableDefault<UMediaProfileSettings>()->FillDefaultMediaOutputProxies(MediaProfile->NumMediaOutputs());
	}
#endif

	IMediaProfileManager::Get().SetCurrentMediaProfile(MediaProfile);
}


TArray<UProxyMediaSource*> UMediaProfileBlueprintLibrary::GetAllMediaSourceProxy()
{
	return IMediaProfileManager::Get().GetAllMediaSourceProxy();
}


TArray<UProxyMediaOutput*> UMediaProfileBlueprintLibrary::GetAllMediaOutputProxy()
{
	return IMediaProfileManager::Get().GetAllMediaOutputProxy();
}
