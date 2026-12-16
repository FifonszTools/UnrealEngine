// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "UObject/ObjectMacros.h"

#include "OnlineDocColumns.generated.h"

/** Column with information about an online article. */
USTRUCT(meta = (DisplayName = "Online documentation link"))
struct FOnlineDocLinkColumn final : public FEditorDataStorageColumn
{
	GENERATED_BODY()

	/** Name of the article. */
	UPROPERTY()
	FString Title;

	/** A brief summary of the article. */
	UPROPERTY()
	FString Excerpt;
	
	/** The link to the full article. */
	UPROPERTY()
	FString Url;
};

/** Tag to indicate the row is used for online documentation data only. */
USTRUCT(meta = (DisplayName = "Online documentation"))
struct FOnlineDocTag final : public FEditorDataStorageTag 
{
	GENERATED_BODY()
};
