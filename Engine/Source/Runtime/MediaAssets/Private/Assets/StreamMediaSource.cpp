// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "StreamMediaSource.h"

#include "MediaErrorInfo.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(StreamMediaSource)


/* UMediaSource overrides
 *****************************************************************************/

FString UStreamMediaSource::GetUrl() const
{
	return StreamUrl;
}


bool UStreamMediaSource::ValidateWithErrors(TArray<FMediaErrorInfo>& OutErrors) const
{
	if (StreamUrl.IsEmpty())
	{
		OutErrors.Emplace(EMediaErrorCode::InvalidSettings, TEXT("No stream URL is set."));
		return false;
	}
	if (!StreamUrl.Contains(TEXT("://")))
	{
		OutErrors.Emplace(EMediaErrorCode::InvalidSettings, TEXT("The stream URL has no scheme, such as https://."));
		return false;
	}
	return true;
}

#if WITH_EDITOR

void UStreamMediaSource::PostEditChangeProperty(FPropertyChangedEvent& PropertyChangedEvent)
{
	Super::PostEditChangeProperty(PropertyChangedEvent);

	if (PropertyChangedEvent.GetPropertyName() == GET_MEMBER_NAME_CHECKED(UStreamMediaSource, StreamUrl))
	{
		GenerateThumbnail();
	}
}

#endif
