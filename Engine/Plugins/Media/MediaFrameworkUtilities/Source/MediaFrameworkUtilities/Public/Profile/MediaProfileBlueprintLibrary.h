// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "MediaProfileBlueprintLibrary.generated.h"

class UMediaProfile;
class UProxyMediaOutput;
class UProxyMediaSource;

UCLASS(meta=(ScriptName="MediaProfileLibrary"))
class MEDIAFRAMEWORKUTILITIES_API UMediaProfileBlueprintLibrary : public UBlueprintFunctionLibrary
{
	GENERATED_BODY()

public:
	UFUNCTION(BlueprintPure, Category = "MediaProfile")
	static UMediaProfile* GetMediaProfile();

	/**
	 * Makes a media profile the current one, or none. In the editor, outside a play session, the project's media proxies
	 * first take the profile's number of media sources and media outputs, so that applying the profile does not cut it to
	 * the number the project had. The project settings are not saved then: the project's file keeps its number of proxies
	 * until a media source or output is added to or removed from the current profile, and a game started before that cuts
	 * the profile to it.
	 */
	UFUNCTION(BlueprintCallable, Category = "MediaProfile")
	static void SetMediaProfile(UMediaProfile* MediaProfile);

	UFUNCTION(BlueprintCallable, Category = "MediaProfile")
	static TArray<UProxyMediaSource*> GetAllMediaSourceProxy();

	UFUNCTION(BlueprintCallable, Category = "MediaProfile")
	static TArray<UProxyMediaOutput*> GetAllMediaOutputProxy();
};
