// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "HAL/UnrealMemory.h"
#include "IImageWrapper.h"
#include "IImageWrapperModule.h"
#include "IMediaCache.h"
#include "IMediaClock.h"
#include "IMediaClockSink.h"
#include "IMediaControls.h"
#include "IMediaEventSink.h"
#include "IMediaModule.h"
#include "IMediaPlayer.h"
#include "IMediaPlayerFactory.h"
#include "IMediaTicker.h"
#include "IMediaTextureSample.h"
#include "IMediaTracks.h"
#include "IMediaView.h"
#include "HAL/PlatformProperties.h"
#include "Internationalization/Text.h"
#include "Math/Range.h"
#include "Math/RangeSet.h"
#include "MediaSamples.h"
#include "Misc/Guid.h"
#include "Math/Color.h"
#include "Math/Float16.h"
#include "Math/Float16Color.h"
#include "Math/IntPoint.h"
#include "MediaPlayerFacade.h"
#include "MediaRecorder.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "Math/UnrealMathUtility.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/WeakObjectPtrTemplates.h"

namespace UE::MediaRecorderTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** Clock that only ticks when the test says so, and counts the sinks registered on it. */
	class FManualClock : public IMediaClock
	{
	public:

		virtual FTimespan GetTimecode() const override
		{
			return FTimespan::Zero();
		}

		virtual bool IsTimecodeLocked() const override
		{
			return false;
		}

		virtual void AddSink(const TSharedRef<IMediaClockSink, ESPMode::ThreadSafe>& Sink) override
		{
			Sinks.Add(Sink);
		}

		virtual void RemoveSink(const TSharedRef<IMediaClockSink, ESPMode::ThreadSafe>& Sink) override
		{
			Sinks.RemoveAll([&Sink](const TWeakPtr<IMediaClockSink, ESPMode::ThreadSafe>& Entry)
			{
				return Entry.Pin() == Sink;
			});
		}

		/**
		 * Runs the output tick on every live sink, last added first. The clock holds all sinks for the whole tick, so a
		 * sink that is removed by an earlier sink in the same tick is still ticked once.
		 */
		void TickOutput()
		{
			TArray<TSharedPtr<IMediaClockSink, ESPMode::ThreadSafe>> LiveSinks;
			for (const TWeakPtr<IMediaClockSink, ESPMode::ThreadSafe>& Entry : Sinks)
			{
				if (TSharedPtr<IMediaClockSink, ESPMode::ThreadSafe> Sink = Entry.Pin())
				{
					LiveSinks.Add(Sink);
				}
			}
			for (int32 Index = LiveSinks.Num() - 1; Index >= 0; --Index)
			{
				LiveSinks[Index]->TickOutput(FTimespan::Zero(), FTimespan::Zero());
			}
		}

		int32 NumLiveSinks() const
		{
			int32 Count = 0;
			for (const TWeakPtr<IMediaClockSink, ESPMode::ThreadSafe>& Entry : Sinks)
			{
				Count += Entry.IsValid() ? 1 : 0;
			}
			return Count;
		}

	private:

		TArray<TWeakPtr<IMediaClockSink, ESPMode::ThreadSafe>> Sinks;
	};

	/** Clock sink that stops a recorder from its own output tick, as another media object on the same clock may do. */
	class FStopRecorderSink : public IMediaClockSink
	{
	public:

		explicit FStopRecorderSink(FMediaRecorder& InRecorder)
			: Recorder(InRecorder)
		{
		}

		virtual void TickOutput(FTimespan DeltaTime, FTimespan Timecode) override
		{
			Recorder.StopRecording();
		}

	private:

		FMediaRecorder& Recorder;
	};

	/** A frame in a CPU buffer with a free choice of format, size, row stride and time. */
	class FBufferSample : public IMediaTextureSample
	{
	public:

		FBufferSample(EMediaTextureSampleFormat InFormat, const FIntPoint& InDim, uint32 InStride, const FTimespan& InTime, bool bInHasBuffer = true)
			: Format(InFormat)
			, Dim(InDim)
			, Stride(InStride)
			, Time(InTime)
			, bHasBuffer(bInHasBuffer)
		{
			// Padding bytes get a value no test writes into a pixel, so a reader that ignores the stride shows up.
			Buffer.Init(0xEE, FMath::Max<int32>(int32(InStride) * InDim.Y, 16));
		}

		void SetColor(int32 X, int32 Y, const FColor& Color)
		{
			FMemory::Memcpy(&Buffer[Y * Stride + X * sizeof(FColor)], &Color, sizeof(FColor));
		}

		void SetHalfColor(int32 X, int32 Y, const FFloat16Color& Color)
		{
			FMemory::Memcpy(&Buffer[Y * Stride + X * sizeof(FFloat16Color)], &Color, sizeof(FFloat16Color));
		}

		virtual const void* GetBuffer() override
		{
			return bHasBuffer ? Buffer.GetData() : nullptr;
		}

		virtual FIntPoint GetDim() const override
		{
			return Dim;
		}

		virtual FTimespan GetDuration() const override
		{
			return FTimespan::FromMilliseconds(33.0);
		}

		virtual EMediaTextureSampleFormat GetFormat() const override
		{
			return Format;
		}

		virtual FIntPoint GetOutputDim() const override
		{
			return Dim;
		}

		virtual uint32 GetStride() const override
		{
			return Stride;
		}

#if WITH_ENGINE
		virtual FRHITexture* GetTexture() const override
		{
			return nullptr;
		}
#endif

		virtual FMediaTimeStamp GetTime() const override
		{
			return FMediaTimeStamp(Time);
		}

		virtual bool IsCacheable() const override
		{
			return false;
		}

		virtual bool IsOutputSrgb() const override
		{
			return true;
		}

	private:

		TArray<uint8> Buffer;
		EMediaTextureSampleFormat Format;
		FIntPoint Dim;
		uint32 Stride;
		FTimespan Time;
		bool bHasBuffer;
	};

	/**
	 * Player that plays the frames the test gives it. It uses the V2 timing and asks for the newest frame on every input
	 * tick, so the facade forwards the frame pushed before each tick to its video sinks.
	 */
	class FFramePushPlayer
		: public IMediaPlayer
		, public IMediaCache
		, public IMediaControls
		, public IMediaTracks
		, public IMediaView
	{
	public:

		FFramePushPlayer(IMediaEventSink& InEventSink, const FGuid& InPluginGuid)
			: EventSink(InEventSink)
			, PluginGuid(InPluginGuid)
		{
		}

		void AddVideoFrame(const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe>& Sample)
		{
			Samples.AddVideo(Sample);
		}

		using IMediaPlayer::Open;

		virtual void Close() override
		{
			if (!Url.IsEmpty())
			{
				Url.Empty();
				EventSink.ReceiveMediaEvent(EMediaEvent::MediaClosed);
			}
		}

		virtual IMediaCache& GetCache() override { return *this; }
		virtual IMediaControls& GetControls() override { return *this; }
		virtual FString GetInfo() const override { return FString(); }
		virtual FGuid GetPlayerPluginGUID() const override { return PluginGuid; }
		virtual IMediaSamples& GetSamples() override { return Samples; }
		virtual IMediaTracks& GetTracks() override { return *this; }
		virtual FString GetUrl() const override { return Url; }
		virtual IMediaView& GetView() override { return *this; }

		virtual bool Open(const FString& InUrl, const IMediaOptions* Options) override
		{
			Url = InUrl;
			EventSink.ReceiveMediaEvent(EMediaEvent::TracksChanged);
			EventSink.ReceiveMediaEvent(EMediaEvent::MediaOpened);
			return true;
		}

		virtual bool Open(const TSharedRef<FArchive, ESPMode::ThreadSafe>& Archive, const FString& OriginalUrl, const IMediaOptions* Options) override
		{
			return false;
		}

		virtual bool GetPlayerFeatureFlag(EFeatureFlag Flag) const override
		{
			return Flag == EFeatureFlag::UsePlaybackTimingV2 || Flag == EFeatureFlag::AlwaysPullNewestVideoFrame || Flag == EFeatureFlag::AllowShutdownOnClose;
		}

		virtual bool CanControl(EMediaControl Control) const override { return false; }
		virtual FTimespan GetDuration() const override { return FTimespan::FromSeconds(10.0); }
		virtual float GetRate() const override { return Rate; }
		virtual EMediaState GetState() const override { return Url.IsEmpty() ? EMediaState::Closed : (Rate != 0.0f ? EMediaState::Playing : EMediaState::Paused); }
		virtual EMediaStatus GetStatus() const override { return EMediaStatus::None; }
		virtual TRangeSet<float> GetSupportedRates(EMediaRateThinning Thinning) const override
		{
			TRangeSet<float> Rates;
			Rates.Add(TRange<float>::Inclusive(0.0f, 1.0f));
			return Rates;
		}
		virtual FTimespan GetTime() const override { return FTimespan::Zero(); }
		virtual bool IsLooping() const override { return false; }
		virtual bool Seek(const FTimespan& Time) override { return false; }
		virtual bool SetLooping(bool Looping) override { return false; }
		virtual bool SetRate(float InRate) override
		{
			Rate = InRate;
			return true;
		}

		virtual bool GetAudioTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaAudioTrackFormat& OutFormat) const override { return false; }
		virtual int32 GetNumTracks(EMediaTrackType TrackType) const override { return TrackType == EMediaTrackType::Video ? 1 : 0; }
		virtual int32 GetNumTrackFormats(EMediaTrackType TrackType, int32 TrackIndex) const override { return 0; }
		virtual int32 GetSelectedTrack(EMediaTrackType TrackType) const override { return TrackType == EMediaTrackType::Video ? SelectedVideoTrack : INDEX_NONE; }
		virtual FText GetTrackDisplayName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FText::GetEmpty(); }
		virtual int32 GetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex) const override { return INDEX_NONE; }
		virtual FString GetTrackLanguage(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual FString GetTrackName(EMediaTrackType TrackType, int32 TrackIndex) const override { return FString(); }
		virtual bool GetVideoTrackFormat(int32 TrackIndex, int32 FormatIndex, FMediaVideoTrackFormat& OutFormat) const override { return false; }
		virtual bool SelectTrack(EMediaTrackType TrackType, int32 TrackIndex) override
		{
			if (TrackType == EMediaTrackType::Video && (TrackIndex == 0 || TrackIndex == INDEX_NONE))
			{
				SelectedVideoTrack = TrackIndex;
				return true;
			}
			return false;
		}
		virtual bool SetTrackFormat(EMediaTrackType TrackType, int32 TrackIndex, int32 FormatIndex) override { return false; }

	private:

		IMediaEventSink& EventSink;
		FGuid PluginGuid;
		FMediaSamples Samples;
		FString Url;
		int32 SelectedVideoTrack = INDEX_NONE;
		float Rate = 0.0f;
	};

	const FName FramePushPlayerName(TEXT("MediaRecorderTestPlayer"));
	const TCHAR* const FramePushUrl = TEXT("mediarecordertest://frames");

	/** Creates FFramePushPlayer for FramePushUrl only. Keeps the last player it created. */
	class FFramePushPlayerFactory : public IMediaPlayerFactory
	{
	public:

		FFramePushPlayerFactory()
			: Guid(FGuid::NewGuid())
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url == FramePushUrl;
		}

		virtual int32 GetPlayabilityConfidenceScore(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url == FramePushUrl ? 100 : 0;
		}

		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override
		{
			LastPlayer = MakeShared<FFramePushPlayer, ESPMode::ThreadSafe>(EventSink, Guid);
			return LastPlayer;
		}

		virtual FText GetDisplayName() const override { return FText::FromName(FramePushPlayerName); }
		virtual FName GetPlayerName() const override { return FramePushPlayerName; }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

		TSharedPtr<FFramePushPlayer, ESPMode::ThreadSafe> LastPlayer;

	private:

		FGuid Guid;
		TArray<FString> Platforms;
	};
	/**
	 * Facade without a UMediaPlayer, opened on the frame push player and set to a manual clock, plus a recorder and an
	 * empty output folder. Everything is torn down again at the end.
	 */
	struct FRecorderRig
	{
		IMediaModule* MediaModule = nullptr;
		IMediaPlayerLifecycleManagerDelegate* SavedLifecycleDelegate = nullptr;
		FFramePushPlayerFactory Factory;
		TSharedPtr<FMediaPlayerFacade, ESPMode::ThreadSafe> Facade = MakeShared<FMediaPlayerFacade, ESPMode::ThreadSafe>(TWeakObjectPtr<UMediaPlayer>());
		TSharedRef<FManualClock, ESPMode::ThreadSafe> Clock = MakeShared<FManualClock, ESPMode::ThreadSafe>();
		FMediaRecorder Recorder;
		FString Dir;
		bool bIsOpen = false;

		/** Facade tick length; a non-zero frame time gives the facade a non-empty range to forward samples in. */
		const FTimespan FrameTime = FTimespan::FromSeconds(1.0 / 30.0);

		FRecorderRig(FAutomationTestBase& Test, const TCHAR* CaseName)
			: Dir(FPaths::Combine(FPaths::AutomationTransientDir(), TEXT("MediaRecorderTests"), CaseName))
		{
			IFileManager::Get().DeleteDirectory(*Dir, false, true);
			IFileManager::Get().MakeDirectory(*Dir, true);
			Facade->SetMediaClock(Clock);

			MediaModule = FModuleManager::LoadModulePtr<IMediaModule>(TEXT("Media"));
			if (MediaModule == nullptr)
			{
				Test.AddError(TEXT("The Media module is not loaded."));
				return;
			}

			// A player lifecycle manager may defer the open. It is detached while this facade lives and restored after.
			SavedLifecycleDelegate = MediaModule->GetPlayerLifecycleManagerDelegate();
			MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
			MediaModule->RegisterPlayerFactory(Factory);
			Facade->DesiredPlayerName = FramePushPlayerName;
			bIsOpen = Facade->Open(FramePushUrl, nullptr) && Factory.LastPlayer.IsValid();
			if (!bIsOpen)
			{
				Test.AddError(TEXT("The facade could not open the frame push player."));
			}

			// Process the open events, then play at normal speed so the facade forwards a frame on every tick.
			Facade->TickInput(FrameTime, FTimespan::Zero());
			if (bIsOpen && !Facade->SetRate(1.0f))
			{
				Test.AddError(TEXT("The facade could not play the frame push player at rate 1."));
			}
		}

		~FRecorderRig()
		{
			Recorder.StopRecording();
			Recorder.WaitPendingTasks(FTimespan::FromSeconds(10.0));
			Facade->Close();
			if (MediaModule != nullptr)
			{
				// The media ticker thread pins the facade while it ticks it. Leave the ticker first and wait until this
				// thread holds the only reference, so the facade is destroyed here on the game thread, not on the ticker.
				MediaModule->GetTicker().RemoveTickable(Facade.ToSharedRef());
				const double WaitEnd = FPlatformTime::Seconds() + 2.0;
				while (FPlatformTime::Seconds() < WaitEnd)
				{
					if (Facade.GetSharedReferenceCount() == 1)
					{
						FPlatformProcess::Sleep(0.01f);
						if (Facade.GetSharedReferenceCount() == 1)
						{
							break;
						}
					}
					FPlatformProcess::Sleep(0.001f);
				}
			}
			Facade.Reset();
			if (MediaModule != nullptr)
			{
				MediaModule->UnregisterPlayerFactory(Factory);
				MediaModule->SetPlayerLifecycleManagerDelegate(SavedLifecycleDelegate);
			}
			IFileManager::Get().DeleteDirectory(*Dir, false, true);
		}

		/**
		 * Starts the recorder, then ticks the facade once without a frame: the new video sink makes the facade select the
		 * video track, which flushes the player's queued frames, so that must happen before the test pushes frames.
		 */
		void Start(const FMediaRecorder::FMediaRecorderData& Data)
		{
			Recorder.StartRecording(Data);
			if (bIsOpen)
			{
				Facade->TickInput(FrameTime, FTimespan::Zero());
			}
		}

		/** The player gives the facade this frame and the facade forwards it to its video sinks, as during playback. */
		void PushVideoSample(const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe>& Sample)
		{
			if (bIsOpen)
			{
				Factory.LastPlayer->AddVideoFrame(Sample);

				// The facade starts its frame time estimate on the first tick that sees a frame; the second tick forwards
				// the frame if the first did not. The player has no other frames, so nothing is forwarded twice.
				Facade->TickInput(FrameTime, FTimespan::Zero());
				Facade->TickInput(FrameTime, FTimespan::Zero());
			}
		}

		FMediaRecorder::FMediaRecorderData MakeData(const TCHAR* BaseName, FMediaRecorder::EMediaRecorderNumerationStyle Style, EImageFormat Format, bool bResetAlpha) const
		{
			FMediaRecorder::FMediaRecorderData Data(Facade.ToSharedRef(), FPaths::Combine(Dir, BaseName));
			Data.NumerationStyle = Style;
			Data.TargetImageFormat = Format;
			Data.bResetAlpha = bResetAlpha;
			return Data;
		}

		FString File(const TCHAR* Name) const
		{
			return FPaths::Combine(Dir, Name);
		}

		int32 NumFiles() const
		{
			TArray<FString> Found;
			IFileManager::Get().FindFiles(Found, *FPaths::Combine(Dir, TEXT("*")), true, false);
			return Found.Num();
		}

		/** Stops the recorder and waits until the write queue has written every frame. */
		bool StopAndFlush()
		{
			Recorder.StopRecording();
			return Recorder.WaitPendingTasks(FTimespan::FromSeconds(10.0));
		}
	};
	/** Decodes an image file into raw pixels of the given layout. Returns false when the file is missing or unreadable. */
	bool DecodeImage(const FString& Path, EImageFormat Format, ERGBFormat RawFormat, int32 BitDepth, TArray64<uint8>& OutRaw, FIntPoint& OutSize)
	{
		TArray64<uint8> Bytes;
		if (!FFileHelper::LoadFileToArray(Bytes, *Path))
		{
			return false;
		}
		IImageWrapperModule& ImageWrapperModule = FModuleManager::LoadModuleChecked<IImageWrapperModule>(TEXT("ImageWrapper"));
		TSharedPtr<IImageWrapper> Wrapper = ImageWrapperModule.CreateImageWrapper(Format);
		if (!Wrapper.IsValid() || !Wrapper->SetCompressed(Bytes.GetData(), Bytes.Num()))
		{
			return false;
		}
		OutSize = FIntPoint(int32(Wrapper->GetWidth()), int32(Wrapper->GetHeight()));
		return Wrapper->GetRaw(RawFormat, BitDepth, OutRaw);
	}

	FColor PixelAt(const TArray64<uint8>& Raw, const FIntPoint& Size, int32 X, int32 Y)
	{
		FColor Color;
		FMemory::Memcpy(&Color, &Raw[(int64(Y) * Size.X + X) * sizeof(FColor)], sizeof(FColor));
		return Color;
	}

	FFloat16Color HalfPixelAt(const TArray64<uint8>& Raw, const FIntPoint& Size, int32 X, int32 Y)
	{
		FFloat16Color Color;
		FMemory::Memcpy(&Color, &Raw[(int64(Y) * Size.X + X) * sizeof(FFloat16Color)], sizeof(FFloat16Color));
		return Color;
	}

	FFloat16Color MakeHalf(float R, float G, float B, float A)
	{
		FFloat16Color Color;
		Color.R = FFloat16(R);
		Color.G = FFloat16(G);
		Color.B = FFloat16(B);
		Color.A = FFloat16(A);
		return Color;
	}

	/** Checks a decoded 8-bit image pixel by pixel against the colors the sample carried. */
	void TestBgraImage(FAutomationTestBase& Test, const FString& What, const FString& Path, const FIntPoint& ExpectedSize, TFunctionRef<FColor(int32, int32)> Expected)
	{
		TArray64<uint8> Raw;
		FIntPoint Size;
		if (!Test.TestTrue(What + TEXT(": file exists and decodes as PNG"), DecodeImage(Path, EImageFormat::PNG, ERGBFormat::BGRA, 8, Raw, Size)))
		{
			return;
		}
		if (!Test.TestEqual(What + TEXT(": image size"), Size, ExpectedSize))
		{
			return;
		}
		for (int32 Y = 0; Y < Size.Y; ++Y)
		{
			for (int32 X = 0; X < Size.X; ++X)
			{
				Test.TestEqual(FString::Printf(TEXT("%s: pixel %d,%d"), *What, X, Y), PixelAt(Raw, Size, X, Y), Expected(X, Y));
			}
		}
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaRecorderResetAlphaStrideTest, "Media.Samples.Contract.Recorder.ResetAlphaHonorsStrideAndNamesBySampleTime", UE::MediaRecorderTests::TestFlags)

bool FMediaRecorderResetAlphaStrideTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaRecorderTests;

	FRecorderRig Rig(*this, TEXT("ResetAlpha"));
	Rig.Start(Rig.MakeData(TEXT("Rec"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendSampleTime, EImageFormat::PNG, true));

	// Row stride with 8 bytes of padding: row 1 must start at the stride, not right after the last pixel of row 0.
	const FIntPoint PaddedDim(3, 2);
	auto PaddedColor = [](int32 X, int32 Y) { return FColor(uint8(50 + X), uint8(100 + 50 * Y), uint8(7 * X + Y), 10); };
	TSharedRef<FBufferSample, ESPMode::ThreadSafe> Padded = MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, PaddedDim, PaddedDim.X * 4 + 8, FTimespan(12345));

	// Packed rows: the alpha reset still needs a copy, made in one block.
	const FIntPoint PackedDim(2, 2);
	auto PackedColor = [](int32 X, int32 Y) { return FColor(uint8(1 + X), uint8(2 + Y), 3, 0); };
	TSharedRef<FBufferSample, ESPMode::ThreadSafe> Packed = MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, PackedDim, PackedDim.X * 4, FTimespan(67890));

	for (int32 Y = 0; Y < 2; ++Y)
	{
		for (int32 X = 0; X < PaddedDim.X; ++X)
		{
			Padded->SetColor(X, Y, PaddedColor(X, Y));
		}
		for (int32 X = 0; X < PackedDim.X; ++X)
		{
			Packed->SetColor(X, Y, PackedColor(X, Y));
		}
	}

	Rig.PushVideoSample(Padded);
	Rig.PushVideoSample(Packed);
	Rig.Clock->TickOutput();
	TestTrue(TEXT("All frames are written before the wait times out"), Rig.StopAndFlush());

	// File names carry the sample time in ticks, zero padded to 16 digits.
	TestBgraImage(*this, TEXT("Padded frame"), Rig.File(TEXT("Rec_0000000000012345.png")), PaddedDim, [&PaddedColor](int32 X, int32 Y)
	{
		FColor Color = PaddedColor(X, Y);
		Color.A = 255;
		return Color;
	});
	TestBgraImage(*this, TEXT("Packed frame"), Rig.File(TEXT("Rec_0000000000067890.png")), PackedDim, [&PackedColor](int32 X, int32 Y)
	{
		FColor Color = PackedColor(X, Y);
		Color.A = 255;
		return Color;
	});
	TestEqual(TEXT("One file per recorded frame"), Rig.NumFiles(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaRecorderHalfFloatExrTest, "Media.Samples.Contract.Recorder.HalfFloatFramesWriteExr", UE::MediaRecorderTests::TestFlags)

bool FMediaRecorderHalfFloatExrTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaRecorderTests;

	FRecorderRig Rig(*this, TEXT("HalfFloat"));
	Rig.Start(Rig.MakeData(TEXT("Rec"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendFrameNumber, EImageFormat::EXR, false));

	// Values that are exact in half precision, different per pixel.
	auto ColorAt = [](int32 X, int32 Y) { return MakeHalf(0.5f + 0.25f * X, 0.125f * (Y + 1), 1.0f, 0.75f - 0.25f * Y); };
	const FIntPoint Dim(2, 2);
	const uint32 HalfPixelBytes = sizeof(FFloat16Color);

	// Frame 0 has packed rows (written straight from the sample), frame 1 has padded rows (copied row by row).
	TSharedRef<FBufferSample, ESPMode::ThreadSafe> Packed = MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::FloatRGBA, Dim, Dim.X * HalfPixelBytes, FTimespan::FromSeconds(1.0));
	TSharedRef<FBufferSample, ESPMode::ThreadSafe> Padded = MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::FloatRGBA, Dim, Dim.X * HalfPixelBytes + 8, FTimespan::FromSeconds(2.0));
	for (int32 Y = 0; Y < Dim.Y; ++Y)
	{
		for (int32 X = 0; X < Dim.X; ++X)
		{
			Packed->SetHalfColor(X, Y, ColorAt(X, Y));
			Padded->SetHalfColor(X, Y, ColorAt(X, Y));
		}
	}

	Rig.PushVideoSample(Packed);
	Rig.PushVideoSample(Padded);
	Rig.Clock->TickOutput();
	TestTrue(TEXT("All frames are written before the wait times out"), Rig.StopAndFlush());

	const TCHAR* Files[] = { TEXT("Rec_00000000.exr"), TEXT("Rec_00000001.exr") };
	for (const TCHAR* Name : Files)
	{
		TArray64<uint8> Raw;
		FIntPoint Size;
		if (!TestTrue(FString::Printf(TEXT("%s exists and decodes as EXR"), Name), DecodeImage(Rig.File(Name), EImageFormat::EXR, ERGBFormat::RGBAF, 16, Raw, Size)))
		{
			continue;
		}
		if (!TestEqual(FString::Printf(TEXT("%s size"), Name), Size, Dim))
		{
			continue;
		}
		for (int32 Y = 0; Y < Dim.Y; ++Y)
		{
			for (int32 X = 0; X < Dim.X; ++X)
			{
				const FFloat16Color Got = HalfPixelAt(Raw, Size, X, Y);
				const FFloat16Color Want = ColorAt(X, Y);
				const FString Where = FString::Printf(TEXT("%s pixel %d,%d"), Name, X, Y);
				TestEqual(Where + TEXT(" R"), Got.R.GetFloat(), Want.R.GetFloat());
				TestEqual(Where + TEXT(" G"), Got.G.GetFloat(), Want.G.GetFloat());
				TestEqual(Where + TEXT(" B"), Got.B.GetFloat(), Want.B.GetFloat());
				TestEqual(Where + TEXT(" A"), Got.A.GetFloat(), Want.A.GetFloat());
			}
		}
	}
	TestEqual(TEXT("One file per recorded frame"), Rig.NumFiles(), 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaRecorderSkipUnusableTest, "Media.Samples.Contract.Recorder.SkipsUnusableSamplesAndWarnsOnce", UE::MediaRecorderTests::TestFlags)

bool FMediaRecorderSkipUnusableTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaRecorderTests;

	// Two unsupported samples in one recording give exactly one warning.
	AddExpectedMessagePlain(TEXT("is not supported by Media Recorder"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);

	FRecorderRig Rig(*this, TEXT("SkipUnusable"));
	Rig.Start(Rig.MakeData(TEXT("Rec"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendFrameNumber, EImageFormat::PNG, false));

	const FIntPoint Dim(2, 1);
	const FColor Valid(9, 8, 7, 255);
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, Dim, Dim.X * 4, FTimespan(1), false));
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, FIntPoint(0, 4), 0, FTimespan(2)));
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharYUY2, Dim, Dim.X * 2, FTimespan(3)));
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharYUY2, Dim, Dim.X * 2, FTimespan(4)));
	TSharedRef<FBufferSample, ESPMode::ThreadSafe> Good = MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, Dim, Dim.X * 4, FTimespan(5));
	Good->SetColor(0, 0, Valid);
	Good->SetColor(1, 0, Valid);
	Rig.PushVideoSample(Good);
	Rig.Clock->TickOutput();
	TestTrue(TEXT("All frames are written before the wait times out"), Rig.StopAndFlush());

	// Skipped samples do not use up frame numbers: the only usable sample is frame 0.
	TestBgraImage(*this, TEXT("Usable frame"), Rig.File(TEXT("Rec_00000000.png")), Dim, [&Valid](int32, int32) { return Valid; });
	TestEqual(TEXT("Only the usable sample is written"), Rig.NumFiles(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaRecorderRestartStopTest, "Media.Samples.Contract.Recorder.RestartRebindsAndStopDetaches", UE::MediaRecorderTests::TestFlags)

bool FMediaRecorderRestartStopTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaRecorderTests;

	FRecorderRig Rig(*this, TEXT("RestartStop"));
	const FIntPoint Dim(1, 1);

	Rig.Start(Rig.MakeData(TEXT("First"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendFrameNumber, EImageFormat::PNG, false));
	TestEqual(TEXT("Recorder listens on the facade's own clock"), Rig.Clock->NumLiveSinks(), 1);

	// Starting again while recording replaces the first session: one clock sink, new file name.
	Rig.Start(Rig.MakeData(TEXT("Second"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendFrameNumber, EImageFormat::PNG, false));
	TestTrue(TEXT("Recorder is recording after the restart"), Rig.Recorder.IsRecording());
	TestEqual(TEXT("Restart leaves exactly one sink on the clock"), Rig.Clock->NumLiveSinks(), 1);

	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, Dim, 4, FTimespan(1)));
	Rig.Clock->TickOutput();
	TestTrue(TEXT("Frame of the second session is written before the wait times out"), Rig.StopAndFlush());
	TestFalse(TEXT("Recorder is not recording after stop"), Rig.Recorder.IsRecording());
	TestEqual(TEXT("Stop removes the sink from the clock"), Rig.Clock->NumLiveSinks(), 0);
	TestTrue(TEXT("The frame uses the base name of the second session"), IFileManager::Get().FileExists(*Rig.File(TEXT("Second_00000000.png"))));
	TestFalse(TEXT("Nothing is written under the first session's name"), IFileManager::Get().FileExists(*Rig.File(TEXT("First_00000000.png"))));

	// After stop, frames from the player and clock ticks write nothing.
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, Dim, 4, FTimespan(2)));
	Rig.Clock->TickOutput();
	TestEqual(TEXT("No file is written after stop"), Rig.NumFiles(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaRecorderStopInClockTickTest, "Media.Samples.Contract.Recorder.StopByOtherSinkInSameTickWritesNothing", UE::MediaRecorderTests::TestFlags)

bool FMediaRecorderStopInClockTickTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaRecorderTests;

	FRecorderRig Rig(*this, TEXT("StopInClockTick"));
	Rig.Start(Rig.MakeData(TEXT("Rec"), FMediaRecorder::EMediaRecorderNumerationStyle::AppendFrameNumber, EImageFormat::PNG, false));
	Rig.PushVideoSample(MakeShared<FBufferSample, ESPMode::ThreadSafe>(EMediaTextureSampleFormat::CharBGRA, FIntPoint(1, 1), 4, FTimespan(1)));

	// The stopping sink was added last, so it ticks before the recorder's own sink in the same clock tick. The recorder
	// is then ticked after stop, with its queue already released: it must ignore that tick and write nothing.
	TSharedRef<FStopRecorderSink, ESPMode::ThreadSafe> StopSink = MakeShared<FStopRecorderSink, ESPMode::ThreadSafe>(Rig.Recorder);
	Rig.Clock->AddSink(StopSink);
	Rig.Clock->TickOutput();
	Rig.Clock->RemoveSink(StopSink);

	TestFalse(TEXT("The recorder is stopped by the other sink"), Rig.Recorder.IsRecording());
	TestTrue(TEXT("Pending writes finish before the wait times out"), Rig.Recorder.WaitPendingTasks(FTimespan::FromSeconds(10.0)));
	TestEqual(TEXT("A frame still queued at stop is not written"), Rig.NumFiles(), 0);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
