// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "Misc/FrameRate.h"
#include "Misc/Timecode.h"
#include "Subsystems/EngineSubsystem.h"
#include "Templates/Function.h"
#include "UObject/ObjectKey.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include "NDIMediaSubsystem.generated.h"

class UMediaPlayer;
class UNDIMediaCapture;
class UNDIMediaOutput;

/** State of the NDI runtime library. */
USTRUCT(meta = (PythonType))
struct FNDIMediaRuntimeLibraryStatus
{
	GENERATED_BODY()

	/** Whether the library is loaded. Without it nothing can be sent, received or listed. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsLoaded = false;

	/** File the library was loaded from, or that could not be loaded. */
	UPROPERTY(meta = (PythonReadOnly))
	FString LibraryPath;

	/** Version the library reports. Empty when it is not loaded. */
	UPROPERTY(meta = (PythonReadOnly))
	FString Version;

	/** Why the library is not loaded. Empty when it is. */
	UPROPERTY(meta = (PythonReadOnly))
	FString FailureReason;
};

/**
 * Frames the NDI receiver of a media player has received and dropped since it connected. The counts are read from NDI when
 * the receiver fetches video, so they stay at zero for a player that does not capture video.
 */
USTRUCT(meta = (PythonType))
struct FNDIMediaReceiverStats
{
	GENERATED_BODY()

	/** Whether the receiver is connected to its sender now. */
	UPROPERTY(meta = (PythonReadOnly))
	bool bIsConnected = false;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumVideoFrames = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumDroppedVideoFrames = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumAudioFrames = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumDroppedAudioFrames = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumMetadataFrames = 0;

	UPROPERTY(meta = (PythonReadOnly))
	int64 NumDroppedMetadataFrames = 0;
};

DECLARE_DYNAMIC_MULTICAST_DELEGATE_ThreeParams(FOnNDIMetadataFromReceivers, UNDIMediaOutput*, MediaOutput, const FString&, Data, const FTimecode&, Timecode);

/**
 * Sends and receives NDI metadata outside the media player API: from a media player upstream to its sender, which NDI
 * uses for messages such as tally and PTZ control, and in both directions on the captures of NDI Media Outputs.
 */
UCLASS(MinimalAPI, meta = (DisplayName = "NDI Media Subsystem"))
class UNDIMediaSubsystem : public UEngineSubsystem
{
	GENERATED_BODY()

public:
	//~ Begin USubsystem
	NDIMEDIA_API virtual void Initialize(FSubsystemCollectionBase& Collection) override;
	NDIMEDIA_API virtual void Deinitialize() override;
	//~ End USubsystem

	/**
	 * Sends an XML metadata frame to the NDI sender the media player is connected to, stamped with the
	 * engine's current timecode.
	 * @param MediaPlayer Player opened on an NDI source.
	 * @param Data Sent verbatim, so it must be well-formed XML.
	 * @return false if the player is not playing an NDI source or is not connected to its sender.
	 */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Send Metadata To Sender"))
	NDIMEDIA_API bool SendMetadataToSender(UMediaPlayer* MediaPlayer, const FString& Data);

	/**
	 * Sends an XML metadata frame to the NDI sender the media player is connected to, stamped with the given timecode.
	 * @param MediaPlayer Player opened on an NDI source.
	 * @param Data Sent verbatim, so it must be well-formed XML.
	 * @param Timecode Timecode to stamp the frame with.
	 * @param FrameRate Frame rate the timecode is expressed in.
	 * @return false if the frame rate is not valid for the timecode, or the player is not playing an NDI source or is not connected to its sender.
	 */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Send Metadata To Sender At Timecode"))
	NDIMEDIA_API bool SendMetadataToSenderAtTimecode(UMediaPlayer* MediaPlayer, const FString& Data, const FTimecode& Timecode, const FFrameRate& FrameRate);

	/**
	 * Sends an XML metadata frame to the receivers of an NDI Media Output, stamped with the engine's current timecode.
	 * @param MediaOutput NDI Media Output being captured.
	 * @param Data Sent verbatim, so it must be well-formed XML.
	 * @return false if the output is not being captured, or too many frames are already waiting to be sent.
	 */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Send Metadata To Receivers"))
	NDIMEDIA_API bool SendMetadataToReceivers(UNDIMediaOutput* MediaOutput, const FString& Data);

	/**
	 * Sends an XML metadata frame to the receivers of an NDI Media Output, stamped with the given timecode.
	 * @param MediaOutput NDI Media Output being captured.
	 * @param Data Sent verbatim, so it must be well-formed XML.
	 * @param Timecode Timecode to stamp the frame with.
	 * @param FrameRate Frame rate the timecode is expressed in.
	 * @return false if the frame rate is not valid for the timecode, the output is not being captured, or too many frames are already waiting to be sent.
	 */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Send Metadata To Receivers At Timecode"))
	NDIMEDIA_API bool SendMetadataToReceiversAtTimecode(UNDIMediaOutput* MediaOutput, const FString& Data, const FTimecode& Timecode, const FFrameRate& FrameRate);

	/**
	 * Attaches XML metadata to every video frame an NDI Media Output sends, until it is set again or cleared, so
	 * receivers get it with the frame's timecode. It applies from the next frame captured, including in captures
	 * started later.
	 * @param MediaOutput NDI Media Output to attach the metadata to.
	 * @param Data Sent verbatim, so it must be well-formed XML.
	 */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Set Frame Metadata"))
	NDIMEDIA_API void SetFrameMetadata(UNDIMediaOutput* MediaOutput, const FString& Data);

	/**
	 * Gets the metadata SetFrameMetadata attached to the video frames of an NDI Media Output.
	 *
	 * @return The metadata, or an empty string if none is set.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "NDI Media|Metadata")
	NDIMEDIA_API FString GetFrameMetadata(const UNDIMediaOutput* MediaOutput) const;

	/** Stops attaching metadata to the video frames an NDI Media Output sends. */
	UFUNCTION(BlueprintCallable, Category = "NDI Media|Metadata", meta = (DisplayName = "Clear Frame Metadata"))
	NDIMEDIA_API void ClearFrameMetadata(UNDIMediaOutput* MediaOutput);

	/**
	 * Gets whether the receivers of an NDI Media Output show it on program or preview, updated once per frame.
	 * @return false if the output is not being captured.
	 */
	UFUNCTION(BlueprintPure, Category = "NDI Media|Metadata", meta = (DisplayName = "Get NDI Tally"))
	NDIMEDIA_API bool GetTally(UNDIMediaOutput* MediaOutput, bool& bOnProgram, bool& bOnPreview) const;

	/** Returns the number of receivers connected to an NDI Media Output, updated once per frame. */
	UFUNCTION(BlueprintPure, Category = "NDI Media|Metadata", meta = (DisplayName = "Get NDI Number Of Connections"))
	NDIMEDIA_API int32 GetNumberOfConnections(UNDIMediaOutput* MediaOutput) const;

	/** Gets the NDI Media Outputs that are being sent now, whoever started their capture. */
	UFUNCTION(meta = (PythonCallable), Category = "NDI Media")
	NDIMEDIA_API TArray<UNDIMediaOutput*> ListActiveOutputs() const;

	/**
	 * Gets the frames the NDI receiver of a media player has received and dropped, and whether it is connected to its sender.
	 * A script error is raised when the player is not open on an NDI source.
	 *
	 * @param MediaPlayer Player opened on an NDI source.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "NDI Media")
	NDIMEDIA_API FNDIMediaReceiverStats GetReceiverStats(const UMediaPlayer* MediaPlayer) const;

	/** Gets whether the NDI runtime library is loaded, from which file, its version, and why a load failed. */
	UFUNCTION(meta = (PythonCallable), Category = "NDI Media")
	NDIMEDIA_API FNDIMediaRuntimeLibraryStatus GetRuntimeLibraryStatus() const;

	/**
	 * Loads the NDI runtime library from the path the NDI settings give, for example once the NDI runtime has been installed.
	 * Does nothing when it is already loaded from there. A script error is raised with the reason when it cannot be loaded;
	 * a library that was loaded stays in use then. Players, captures and timecode providers started before the library was
	 * loaded keep the state they had, and have to be started again.
	 */
	UFUNCTION(meta = (PythonCallable), Category = "NDI Media")
	NDIMEDIA_API void ReloadRuntimeLibrary();

	/**
	 * Broadcast on the game thread for each metadata frame a receiver sends to an NDI Media Output.
	 * Timecode is the one the receiver sent, expressed at the output's frame rate, or the engine's timecode if the
	 * receiver sent none.
	 */
	UPROPERTY(BlueprintAssignable, Category = "NDI Media|Metadata")
	FOnNDIMetadataFromReceivers OnMetadataFromReceivers;

	/**
	 * Builds <Element>ElementData</Element>.
	 * ElementData is XML escaped. Element is used verbatim and must be a valid XML name.
	 */
	UFUNCTION(BlueprintPure, Category = "NDI Media|Metadata", meta = (DisplayName = "Make NDI Metadata Element"))
	static NDIMEDIA_API FString MakeMetadataElement(const FString& Element, const FString& ElementData);

	/**
	 * Builds <Element Key0="Value0" Keyn="Valuen"/>.
	 * Attribute values are XML escaped. Element and the keys are used verbatim and must be valid XML names.
	 */
	UFUNCTION(BlueprintPure, Category = "NDI Media|Metadata", meta = (DisplayName = "Make NDI Metadata Element With Attributes"))
	static NDIMEDIA_API FString MakeMetadataElementWithAttributes(const FString& Element, const TMap<FString, FString>& Attributes);

private:
	friend UNDIMediaCapture;

	/** Returns the frame metadata set for the output, or null if there is none. */
	const FString* FindFrameMetadata(const UNDIMediaOutput* MediaOutput) const;

	/** Calls InFunction for each started capture, of InMediaOutput if not null. */
	void ForEachCapture(const UNDIMediaOutput* InMediaOutput, TFunctionRef<void(UNDIMediaCapture&)> InFunction) const;

	/** Called by a capture when it starts and stops sending. */
	void AddCapture(UNDIMediaCapture* InCapture);
	void RemoveCapture(UNDIMediaCapture* InCapture);

	/** Called by a capture that stops, with the metadata its receivers sent that was not broadcast yet. */
	void AddReceivedMetadata(UNDIMediaOutput* InMediaOutput, TArray<TPair<FString, int64>>&& InMetadata);

	/** Broadcasts the metadata the receivers of every capture sent. */
	bool HandleTicker(float DeltaTime);

	TMap<TObjectKey<UNDIMediaOutput>, FString> FrameMetadata;

	/** Started captures, held weakly so the subsystem does not keep them alive. */
	TArray<TWeakObjectPtr<UNDIMediaCapture>> Captures;

	/** Metadata from the receivers of captures that stopped, broadcast on the next tick. */
	TArray<TPair<TWeakObjectPtr<UNDIMediaOutput>, TPair<FString, int64>>> ReceivedFromStoppedCaptures;

	FTSTicker::FDelegateHandle TickerHandle;
};
