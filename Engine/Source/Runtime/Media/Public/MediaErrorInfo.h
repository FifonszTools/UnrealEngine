// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "UObject/NameTypes.h"
#include "UObject/ObjectMacros.h"

#include "MediaErrorInfo.generated.h"

/** What kind of problem a media error reports, so that callers can act on it or show it without parsing its message. */
UENUM(meta = (PythonType))
enum class EMediaErrorCode : uint8
{
	/** The player gave no code. */
	Unknown,

	/** The file does not exist, or the URL or live source cannot be reached. */
	SourceNotFound,

	/** The player cannot play the container, codec or track. */
	UnsupportedMedia,

	/** The media data cannot be parsed or decoded. */
	CorruptMedia,

	/** A capture card, port or network adapter the media needs is missing or busy. */
	DeviceUnavailable,

	/** A runtime library or driver the player needs is not installed or not loaded. */
	MissingRuntime,

	/** Nothing was received from the source in time. */
	Timeout,

	/** The media source or the player options are not valid. */
	InvalidSettings,

	/** No player can play the URL, the requested player does not exist, or it could not be created. */
	NoPlayer,

	/** The player lifecycle manager did not let the open start. */
	OpenDenied,
};

/** An error a media player ran into, for example why it could not open the media. */
USTRUCT(meta = (PythonType))
struct FMediaErrorInfo
{
	GENERATED_BODY()

	FMediaErrorInfo() = default;

	/** Creates an error with no player name or URL. */
	FMediaErrorInfo(EMediaErrorCode InCode, const FString& InMessage)
		: Code(InCode)
		, Message(InMessage)
	{
	}

	/** What kind of problem it is. */
	UPROPERTY(meta = (PythonReadOnly))
	EMediaErrorCode Code = EMediaErrorCode::Unknown;

	/** The player that reported the error, or None for an error found before a player was chosen. */
	UPROPERTY(meta = (PythonReadOnly))
	FName PlayerName;

	/** URL of the media the error is about. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Url;

	/** What went wrong, in English. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Message;
};
