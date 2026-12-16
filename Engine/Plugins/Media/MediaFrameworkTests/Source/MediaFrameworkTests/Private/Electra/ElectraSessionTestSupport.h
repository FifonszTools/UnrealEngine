// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "HAL/CriticalSection.h"
#include "HAL/Runnable.h"
#include "IElectraPlayerInterface.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaOptions.h"
#include "IMediaPlayer.h"
#include "MediaPlayerOptions.h"
#include "Templates/Function.h"
#include <atomic>
#include <initializer_list>

class FRunnableThread;
class FSocket;

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraSessionTests
{
	/** One resource the loopback server can serve. */
	struct FRoute
	{
		int32 Status = 200;
		FString ContentType;
		TArray<uint8> Body;
		/** Time the server waits before it sends the response head. */
		double DelaySeconds = 0.0;
	};

	/**
	 * HTTP/1.1 server on 127.0.0.1 for player session tests. Every connection is handled on its own thread so a
	 * delayed response does not block other requests. Supports GET, HEAD and single byte ranges. Unknown paths get 404.
	 * The connection is always closed after the response.
	 */
	class FLoopbackServer : public FRunnable
	{
	public:
		FLoopbackServer() = default;
		virtual ~FLoopbackServer();

		bool Start();
		void StopServer();
		FString URL(const FString& InPath) const;

		void SetRoute(const FString& InPath, const FRoute& InRoute);
		void SetRoute(const FString& InPath, const FString& InContentType, const TArray<uint8>& InBody, double InDelaySeconds = 0.0);
		void SetRoute(const FString& InPath, const FString& InContentType, const FString& InText, double InDelaySeconds = 0.0);

		/** Returns the paths of all GET requests received so far, oldest first. */
		TArray<FString> GetRequestedPaths() const;
		int32 CountRequests(const FString& InPathSubstring) const;

		virtual uint32 Run() override;

	private:
		class FConnection;
		void HandleConnection(FSocket* InSocket);

		FSocket* ListenSocket = nullptr;
		FRunnableThread* AcceptThread = nullptr;
		int32 Port = 0;
		std::atomic<bool> bStopRequested { false };
		mutable FCriticalSection Lock;
		TMap<FString, FRoute> Routes;
		TArray<FString> RequestedPaths;
		TArray<FConnection*> Connections;
	};

	/** Builders for small, valid media built in code. All audio is silent MPEG-1 Layer III, 48 kHz, mono, 128 kbit/s. */
	namespace Content
	{
		/** Bytes in one MP3 frame and samples per frame at the format above. */
		constexpr int32 FrameBytes = 384;
		constexpr int32 SamplesPerFrame = 1152;
		constexpr int32 SampleRate = 48000;
		/** Frames per fragmented MP4 segment (1.2 seconds). */
		constexpr int32 FramesPerSegment = 50;

		TArray<uint8> MakeMP3Frames(int32 InNumFrames);
		TArray<uint8> MakeInitSegment(const char* InLanguage3 = "und");
		TArray<uint8> MakeMediaSegment(int32 InSegmentIndex);
		TArray<uint8> MakeProgressiveMP4(int32 InNumFrames);
		TArray<uint8> MakeFtypOnly();
		FString MakeHLSMediaPlaylist(int32 InNumSegments, const FString& InPrefix = FString());
		FString MakeDASHManifest(int32 InNumSegments, const TArray<FString>& InLanguages);
		/** Adds init.mp4 and seg1.m4s .. segN.m4s under the prefix. */
		void AddSegments(FLoopbackServer& InServer, const FString& InPrefix, int32 InNumSegments, const char* InLanguage3 = "und");
		double SegmentSeconds();
	}

	/** Media options that return defaults, except a few values a test sets. */
	class FTestMediaOptions : public IMediaOptions
	{
	public:
		FTestMediaOptions();
		virtual ~FTestMediaOptions();
		virtual FName GetDesiredPlayerName() const override { return NAME_None; }
		virtual bool GetMediaOption(const FName& Key, bool DefaultValue) const override;
		virtual double GetMediaOption(const FName& Key, double DefaultValue) const override { return DefaultValue; }
		virtual int64 GetMediaOption(const FName& Key, int64 DefaultValue) const override { return DefaultValue; }
		virtual FString GetMediaOption(const FName& Key, const FString& DefaultValue) const override;
		virtual FText GetMediaOption(const FName& Key, const FText& DefaultValue) const override { return DefaultValue; }
		virtual TSharedPtr<FDataContainer, ESPMode::ThreadSafe> GetMediaOption(const FName& Key, const TSharedPtr<FDataContainer, ESPMode::ThreadSafe>& DefaultValue) const override;
		virtual bool HasMediaOption(const FName& Key) const override;
		virtual const UObject* ToUObject() const override { return nullptr; }

		TMap<FName, bool> BoolOptions;
		TMap<FName, FString> StringOptions;

	private:
		TSharedPtr<FElectraSafeMediaOptionInterface, ESPMode::ThreadSafe> SafeOptions;
	};

	/**
	 * One Electra player created through the runtime factory, driven like the media player facade drives it:
	 * TickInput on the game thread, audio samples fetched and released so the render clock advances.
	 */
	class FSession : public IMediaEventSink
	{
	public:
		FSession();
		virtual ~FSession();

		virtual void ReceiveMediaEvent(EMediaEvent InEvent) override;

		bool Open(const FString& InURL, const FMediaPlayerOptions* InPlayerOptions = nullptr);
		/** Ticks the player until the predicate is true or the timeout passes. Returns the predicate result. */
		bool PumpUntil(TFunctionRef<bool()> InDone, double InTimeoutSeconds);
		bool WaitForEvent(EMediaEvent InEvent, double InTimeoutSeconds);
		bool WaitForAnyEvent(std::initializer_list<EMediaEvent> InEvents, double InTimeoutSeconds);
		void Pump(double InSeconds);
		/** Closes the player, waits for MediaClosed and for the asynchronous release of the internal player. */
		bool CloseAndWait(double InTimeoutSeconds = 3.0);
		bool Seek(double InSeconds);

		int32 CountEvents(EMediaEvent InEvent) const;
		bool HasEvent(EMediaEvent InEvent) const { return CountEvents(InEvent) > 0; }
		int32 IndexOfEvent(EMediaEvent InEvent, int32 InStartIndex = 0) const;
		void ClearEvents() { Events.Empty(); }

		double TimeSeconds() const { return Player.IsValid() ? Player->GetControls().GetTime().GetTotalSeconds() : 0.0; }
		double DurationSeconds() const { return Player.IsValid() ? Player->GetControls().GetDuration().GetTotalSeconds() : 0.0; }
		EMediaState State() const { return Player.IsValid() ? Player->GetControls().GetState() : EMediaState::Closed; }

		IMediaPlayer& Get() { return *Player; }

		FTestMediaOptions Options;
		TArray<EMediaEvent> Events;
		bool bConsumeAudio = true;
		int32 NumAudioSamplesFetched = 0;
		double MaxSampleTimeSeconds = -1.0;
		double MinSampleTimeSecondsSinceClear = -1.0;

	private:
		class FReleaseNotification;

		FElectraPlayerSendAnalyticMetricsDelegate SendAnalyticMetricsDelegate;
		FElectraPlayerSendAnalyticMetricsPerMinuteDelegate SendAnalyticMetricsPerMinuteDelegate;
		FElectraPlayerReportVideoStreamingErrorDelegate ReportVideoStreamingErrorDelegate;
		FElectraPlayerReportSubtitlesMetricsDelegate ReportSubtitlesMetricsDelegate;
		TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> Player;
		TSharedPtr<FReleaseNotification, ESPMode::ThreadSafe> ReleaseNotification;
		FTimespan Timecode;
		int32 SeekSequenceIndex = 0;
		int32 NumInternalPlayers = 0;
	public:
		void ResetSampleStats() { MinSampleTimeSecondsSinceClear = -1.0; }
	};
}

#endif
