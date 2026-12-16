// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/PlatformProperties.h"
#include "HAL/PlatformTime.h"
#include "IMediaCaptureSupport.h"
#include "IMediaClock.h"
#include "IMediaClockDriver.h"
#include "IMediaClockSink.h"
#include "IMediaModule.h"
#include "IMediaOptions.h"
#include "IMediaPlayerFactory.h"
#include "IMediaSamples.h"
#include "IMediaTextureSample.h"
#include "IMediaTimeSource.h"
#include "Math/IntPoint.h"
#include "Math/Matrix.h"
#include "Math/Vector.h"
#include "MediaShaders.h"
#include "Misc/DataDrivenPlatformInfoRegistry.h"
#include "Misc/Guid.h"
#include "Misc/Timespan.h"
#include "Modules/ModuleManager.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"

namespace UE::Media::CoreInterfaceTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/** A texture sample that implements only the required methods, with a format, sizes and sRGB flag chosen by the test. */
	class FConfigurableTextureSample : public IMediaTextureSample
	{
	public:
		FConfigurableTextureSample(EMediaTextureSampleFormat InFormat, const FIntPoint& InBufferDim, const FIntPoint& InOutputDim, bool bInSrgb)
			: Format(InFormat)
			, BufferDim(InBufferDim)
			, OutputDim(InOutputDim)
			, bSrgb(bInSrgb)
		{
		}

		virtual const void* GetBuffer() override { return nullptr; }
		virtual FIntPoint GetDim() const override { return BufferDim; }
		virtual FTimespan GetDuration() const override { return FTimespan::FromSeconds(1.0 / 25.0); }
		virtual EMediaTextureSampleFormat GetFormat() const override { return Format; }
		virtual FIntPoint GetOutputDim() const override { return OutputDim; }
		virtual uint32 GetStride() const override { return static_cast<uint32>(BufferDim.X) * 4u; }
		virtual FRHITexture* GetTexture() const override { return nullptr; }
		virtual FMediaTimeStamp GetTime() const override { return FMediaTimeStamp(FTimespan::FromSeconds(2.0)); }
		virtual bool IsCacheable() const override { return true; }
		virtual bool IsOutputSrgb() const override { return bSrgb; }

	private:
		EMediaTextureSampleFormat Format;
		FIntPoint BufferDim;
		FIntPoint OutputDim;
		bool bSrgb;
	};

	/** A sample container that implements only the one required method, so the interface defaults show. */
	class FMinimalSamples : public IMediaSamples
	{
	public:
		virtual bool PeekVideoSampleTime(FMediaTimeStamp& TimeStamp) override
		{
			return false;
		}
	};

	/** Media options that implement only the required methods, so the default of the data container getter shows. */
	class FMinimalOptions : public IMediaOptions
	{
	public:
		virtual FName GetDesiredPlayerName() const override { return NAME_None; }
		virtual bool GetMediaOption(const FName& Key, bool DefaultValue) const override { return DefaultValue; }
		virtual double GetMediaOption(const FName& Key, double DefaultValue) const override { return DefaultValue; }
		virtual int64 GetMediaOption(const FName& Key, int64 DefaultValue) const override { return DefaultValue; }
		virtual FString GetMediaOption(const FName& Key, const FString& DefaultValue) const override { return DefaultValue; }
		virtual FText GetMediaOption(const FName& Key, const FText& DefaultValue) const override { return DefaultValue; }
		// The data container getter keeps the interface default.
		using IMediaOptions::GetMediaOption;
		virtual bool HasMediaOption(const FName& Key) const override { return false; }
		virtual const UObject* ToUObject() const override { return nullptr; }
	};

	/** An option payload, to see which container the getter hands back. */
	class FTestDataContainer : public IMediaOptions::FDataContainer
	{
	};

	/** A player factory that implements only the required methods and accepts URLs with one prefix. */
	class FMinimalPlayerFactory : public IMediaPlayerFactory
	{
	public:
		FMinimalPlayerFactory(FName InName, const FString& InPrefix)
			: Name(InName)
			, Prefix(InPrefix)
			, Guid(FGuid::NewGuid())
		{
			Platforms.Add(FString(FPlatformProperties::IniPlatformName()));
		}

		virtual bool CanPlayUrl(const FString& Url, const IMediaOptions* Options, TArray<FText>* OutWarnings, TArray<FText>* OutErrors) const override
		{
			return Url.StartsWith(Prefix);
		}
		virtual TSharedPtr<IMediaPlayer, ESPMode::ThreadSafe> CreatePlayer(IMediaEventSink& EventSink) override { return nullptr; }
		virtual FText GetDisplayName() const override { return FText::FromName(Name); }
		virtual FName GetPlayerName() const override { return Name; }
		virtual FGuid GetPlayerPluginGUID() const override { return Guid; }
		virtual const TArray<FString>& GetSupportedPlatforms() const override { return Platforms; }
		virtual bool SupportsFeature(EMediaFeature Feature) const override { return false; }

		FName Name;
		FString Prefix;
		FGuid Guid;
		TArray<FString> Platforms;
	};

	/** A capture support object that reports one named device of each kind. */
	class FTestCaptureSupport : public IMediaCaptureSupport
	{
	public:
		virtual void EnumerateAudioCaptureDevices(TArray<FMediaCaptureDeviceInfo>& OutDeviceInfos) override
		{
			FMediaCaptureDeviceInfo& Info = OutDeviceInfos.AddDefaulted_GetRef();
			Info.DisplayName = FText::FromString(TEXT("Test microphone"));
		}
		virtual void EnumerateVideoCaptureDevices(TArray<FMediaCaptureDeviceInfo>& OutDeviceInfos) override
		{
			FMediaCaptureDeviceInfo& Info = OutDeviceInfos.AddDefaulted_GetRef();
			Info.DisplayName = FText::FromString(TEXT("Test camera"));
		}
	};

	/** A time source that returns the time code the test sets. */
	class FFixedTimeSource : public IMediaTimeSource
	{
	public:
		virtual FTimespan GetTimecode() override { return Timecode; }
		FTimespan Timecode;
	};

	/** A clock sink that records each stage it is ticked in, with the time code it got. */
	class FStageRecorder : public IMediaClockSink
	{
	public:
		virtual void TickInput(FTimespan DeltaTime, FTimespan Timecode) override { Record(TEXT("Input"), Timecode); }
		virtual void TickFetch(FTimespan DeltaTime, FTimespan Timecode) override { Record(TEXT("Fetch"), Timecode); }
		virtual void TickRender(FTimespan DeltaTime, FTimespan Timecode) override { Record(TEXT("Render"), Timecode); }
		virtual void TickOutput(FTimespan DeltaTime, FTimespan Timecode) override { Record(TEXT("Output"), Timecode); }

		TArray<FString> Stages;
		TArray<FTimespan> Timecodes;

	private:
		void Record(const TCHAR* InStage, FTimespan InTimecode)
		{
			Stages.Add(InStage);
			Timecodes.Add(InTimecode);
		}
	};

	/**
	 * The factories below hand out the test objects through their interfaces, the way players, sample queues and media textures
	 * hold them. They are not inlined, so calls on the results go through the interfaces and reach their default implementations.
	 */
	FORCENOINLINE TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> MakeSample(EMediaTextureSampleFormat InFormat, const FIntPoint& InBufferDim, const FIntPoint& InOutputDim, bool bInSrgb)
	{
		return MakeShared<FConfigurableTextureSample, ESPMode::ThreadSafe>(InFormat, InBufferDim, InOutputDim, bInSrgb);
	}

	FORCENOINLINE TSharedRef<IMediaSamples, ESPMode::ThreadSafe> MakeMinimalSamples()
	{
		return MakeShared<FMinimalSamples, ESPMode::ThreadSafe>();
	}

	FORCENOINLINE TSharedRef<const IMediaOptions, ESPMode::ThreadSafe> MakeMinimalOptions()
	{
		return MakeShared<FMinimalOptions, ESPMode::ThreadSafe>();
	}

	IMediaModule* GetMediaModule(FAutomationTestBase& Test)
	{
		IMediaModule* MediaModule = FModuleManager::LoadModulePtr<IMediaModule>("Media");
		if (MediaModule == nullptr)
		{
			Test.AddError(TEXT("The Media module is not loaded."));
		}
		return MediaModule;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleColorDefaultsTest, "Media.Core.Contract.TextureSampleDefaults.ColorDefaultsDescribeSdrSrgb", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreSampleColorDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	// A sample that says nothing about its color is an SDR frame in sRGB / Rec.709 primaries with a D65 white point.
	const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> SrgbRef = MakeSample(EMediaTextureSampleFormat::CharBGRA, FIntPoint(64, 32), FIntPoint(64, 32), true);
	const IMediaTextureSample& Srgb = *SrgbRef;
	TestTrue(TEXT("Source color space is sRGB"), Srgb.GetSourceColorSpace() == UE::Color::FColorSpace::GetSRGB());
	// The deprecated color getters must keep their old values until they are removed.
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	TestTrue(TEXT("Gamut matrix is the sRGB D65 matrix"), Srgb.GetGamutToXYZMatrix().Equals(FMatrix44d(GamutToXYZMatrix(EDisplayColorGamut::sRGB_D65))));
	TestTrue(TEXT("White point is D65"), Srgb.GetWhitePoint().Equals(UE::Color::GetWhitePoint(UE::Color::EWhitePoint::CIE1931_D65), 1e-6));
	TestTrue(TEXT("Red primary is Rec.709 red"), Srgb.GetDisplayPrimaryRed().Equals(FVector2d(0.64, 0.33), 1e-9));
	TestTrue(TEXT("Green primary is Rec.709 green"), Srgb.GetDisplayPrimaryGreen().Equals(FVector2d(0.30, 0.60), 1e-9));
	TestTrue(TEXT("Blue primary is Rec.709 blue"), Srgb.GetDisplayPrimaryBlue().Equals(FVector2d(0.15, 0.06), 1e-9));
	PRAGMA_ENABLE_DEPRECATION_WARNINGS
	TestTrue(TEXT("Chromatic adaptation is the engine default"), Srgb.GetChromaticAdapationMethod() == UE::Color::DEFAULT_CHROMATIC_ADAPTATION_METHOD);
	TestTrue(TEXT("An sRGB sample is sRGB encoded"), Srgb.GetEncodingType() == UE::Color::EEncoding::sRGB);
	TestEqual(TEXT("No HDR normalization"), Srgb.GetHDRNitsNormalizationFactor(), 1.0f);
	TestFalse(TEXT("No mastering color space"), Srgb.GetDisplayMasteringColorSpace().IsSet());
	uint16 MaxCll = 7;
	uint16 MaxFall = 9;
	TestFalse(TEXT("No content light levels"), Srgb.GetMaxLuminanceLevels(MaxCll, MaxFall));
	TestTrue(TEXT("No tone mapping"), Srgb.GetToneMapMethod() == MediaShaders::EToneMapMethod::None);
	TestTrue(TEXT("No output protection"), Srgb.GetOutputProtection() == EMediaTextureOutputProtection::None);
	TestTrue(TEXT("The YUV matrix is limited range Rec.709"), Srgb.GetYUVToRGBMatrix().Equals(MediaShaders::YuvToRgbRec709Scaled));

	// The encoding follows the sample's own sRGB flag.
	const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> Linear = MakeSample(EMediaTextureSampleFormat::FloatRGBA, FIntPoint(64, 32), FIntPoint(64, 32), false);
	TestTrue(TEXT("A linear sample is linear encoded"), Linear->GetEncodingType() == UE::Color::EEncoding::Linear);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleToRgbBlackLevelTest, "Media.Core.Contract.TextureSampleDefaults.SampleToRgbMapsTheFormatBlackLevelToBlack", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreSampleToRgbBlackLevelTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	// The default sample-to-RGB transform removes the black level and chroma midpoint of the sample's bit depth: the YUV value
	// of black for that depth must come out as RGB black, and white luma with neutral chroma must come out gray (R = G = B).
	struct FCase
	{
		EMediaTextureSampleFormat Format;
		FVector Offset;
		const TCHAR* Name;
	};
	const FCase Cases[] =
	{
		{ EMediaTextureSampleFormat::CharNV12, MediaShaders::YUVOffset8bits, TEXT("8-bit NV12") },
		{ EMediaTextureSampleFormat::CharUYVY, MediaShaders::YUVOffset8bits, TEXT("8-bit UYVY") },
		{ EMediaTextureSampleFormat::YUVv210, MediaShaders::YUVOffset10bits, TEXT("10-bit v210") },
		{ EMediaTextureSampleFormat::P010, MediaShaders::YUVOffset16bits, TEXT("16-bit P010") },
		{ EMediaTextureSampleFormat::Y416, MediaShaders::YUVOffset16bits, TEXT("16-bit Y416") },
		{ EMediaTextureSampleFormat::ShortYUY2, MediaShaders::YUVOffset16bits, TEXT("16-bit YUY2") },
		{ EMediaTextureSampleFormat::YUVv216, MediaShaders::YUVOffset16bits, TEXT("16-bit v216") },
		{ EMediaTextureSampleFormat::R4FL, MediaShaders::YUVOffsetFloat, TEXT("float R4FL") },
	};

	const FMatrix& YuvToRgb = MediaShaders::YuvToRgbRec709Scaled;
	for (const FCase& Case : Cases)
	{
		const FConfigurableTextureSample Sample(Case.Format, FIntPoint(16, 16), FIntPoint(16, 16), false);
		const FMatrix44f Matrix = Sample.GetSampleToRGBMatrix();

		// The 3x3 color part is the YUV matrix itself.
		bool bColorPartMatches = true;
		for (int32 Row = 0; Row < 3; ++Row)
		{
			for (int32 Column = 0; Column < 3; ++Column)
			{
				bColorPartMatches &= FMath::IsNearlyEqual(Matrix.M[Row][Column], static_cast<float>(YuvToRgb.M[Row][Column]), 1e-5f);
			}
		}
		TestTrue(FString::Printf(TEXT("%s: the color part is the Rec.709 matrix"), Case.Name), bColorPartMatches);

		// Applied to (Y, U, V, 1) as a column vector.
		auto Apply = [&Matrix](const FVector& InYuv, int32 InRow)
		{
			return Matrix.M[InRow][0] * InYuv.X + Matrix.M[InRow][1] * InYuv.Y + Matrix.M[InRow][2] * InYuv.Z + Matrix.M[InRow][3];
		};
		for (int32 Row = 0; Row < 3; ++Row)
		{
			TestTrue(FString::Printf(TEXT("%s: black level maps to 0 in channel %d (got %f)"), Case.Name, Row, Apply(Case.Offset, Row)),
				FMath::IsNearlyZero(Apply(Case.Offset, Row), 1e-4f));
		}
		const FVector Gray(Case.Offset.X + 0.5, Case.Offset.Y, Case.Offset.Z);
		TestTrue(FString::Printf(TEXT("%s: neutral chroma is gray"), Case.Name),
			FMath::IsNearlyEqual(Apply(Gray, 0), Apply(Gray, 1), 1e-4f) && FMath::IsNearlyEqual(Apply(Gray, 1), Apply(Gray, 2), 1e-4f));
		TestTrue(FString::Printf(TEXT("%s: brighter luma gives a brighter gray"), Case.Name), Apply(Gray, 1) > 0.0f);
	}

	// Different depths need different offsets: the 8-bit black level is not black for a 10-bit sample.
	const FConfigurableTextureSample TenBit(EMediaTextureSampleFormat::YUVv210, FIntPoint(16, 16), FIntPoint(16, 16), false);
	const FMatrix44f TenBitMatrix = TenBit.GetSampleToRGBMatrix();
	const FConfigurableTextureSample EightBit(EMediaTextureSampleFormat::CharNV12, FIntPoint(16, 16), FIntPoint(16, 16), false);
	const FMatrix44f EightBitMatrix = EightBit.GetSampleToRGBMatrix();
	if (!MediaShaders::YUVOffset10bits.Equals(MediaShaders::YUVOffset8bits))
	{
		TestFalse(TEXT("The 10-bit and 8-bit transforms differ in their offset"), FMath::IsNearlyEqual(TenBitMatrix.M[0][3], EightBitMatrix.M[0][3], 1e-7f));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleOptionalHooksTest, "Media.Core.Contract.TextureSampleDefaults.OptionalHooksAreEmptyAndAspectUsesOutputSize", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreSampleOptionalHooksTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	// A padded decoder buffer (2048 wide) with a 1440x1080 visible picture: the aspect ratio comes from the visible size.
	const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> SampleRef = MakeSample(EMediaTextureSampleFormat::CharNV12, FIntPoint(2048, 1088), FIntPoint(1440, 1080), true);
	IMediaTextureSample& Sample = *SampleRef;
	TestEqual(TEXT("Aspect ratio uses the output size, not the buffer size"), Sample.GetAspectRatio(), 1440.0 / 1080.0);

	const TSharedRef<IMediaTextureSample, ESPMode::ThreadSafe> Portrait = MakeSample(EMediaTextureSampleFormat::CharBGRA, FIntPoint(720, 1280), FIntPoint(720, 1280), true);
	TestEqual(TEXT("A portrait frame has an aspect ratio below one"), Portrait->GetAspectRatio(), 720.0 / 1280.0);

	TestFalse(TEXT("No tiling"), Sample.GetTilingDescription().IsValid());
	TestEqual(TEXT("No tiles across"), Sample.GetTilingDescription().TileNum, FIntPoint::ZeroValue);
	TestNull(TEXT("No custom converter"), Sample.GetMediaTextureSampleConverter());
	TestNull(TEXT("No custom color converter"), Sample.GetMediaTextureSampleColorConverter());
	TestTrue(TEXT("No extra intermediate target flags"), Sample.GetIntermediateTargetCreateFlagsHint() == static_cast<ETextureCreateFlags>(0));

	// Reset is a no-op by default: the sample still describes the same frame afterwards.
	Sample.Reset();
	TestEqual(TEXT("Reset keeps the output size"), Sample.GetOutputDim(), FIntPoint(1440, 1080));
	TestEqual(TEXT("Reset keeps the time"), Sample.GetTime().Time, FTimespan::FromSeconds(2.0));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleFormatClassesTest, "Media.Core.Contract.TextureSampleDefaults.FormatClassHelpersMatchTheirFormats", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreSampleFormatClassesTest::RunTest(const FString& Parameters)
{
	// Scalar float formats are exactly the single-channel float ones; block compressed formats are exactly the DXT / BC family.
	const EMediaTextureSampleFormat LastFormat = EMediaTextureSampleFormat::RGB10_LE;
	int32 NumScalar = 0;
	int32 NumBlock = 0;
	for (int32 Value = 0; Value <= static_cast<int32>(LastFormat); ++Value)
	{
		const EMediaTextureSampleFormat Format = static_cast<EMediaTextureSampleFormat>(Value);
		const bool bExpectScalar = (Format == EMediaTextureSampleFormat::FloatR16) || (Format == EMediaTextureSampleFormat::FloatR32);
		const bool bExpectBlock = (Format == EMediaTextureSampleFormat::DXT1) || (Format == EMediaTextureSampleFormat::DXT5)
			|| (Format == EMediaTextureSampleFormat::BC4) || (Format == EMediaTextureSampleFormat::BC6H)
			|| (Format == EMediaTextureSampleFormat::YCoCg_DXT5) || (Format == EMediaTextureSampleFormat::YCoCg_DXT5_Alpha_BC4);
		const bool bScalar = MediaTextureSampleFormat::IsScalarFloatFormat(Format);
		const bool bBlock = MediaTextureSampleFormat::IsBlockCompressedFormat(Format);
		TestEqual(FString::Printf(TEXT("Format %d scalar float"), Value), bScalar, bExpectScalar);
		TestEqual(FString::Printf(TEXT("Format %d block compressed"), Value), bBlock, bExpectBlock);
		TestFalse(FString::Printf(TEXT("Format %d is not both scalar and block compressed"), Value), bScalar && bBlock);
		NumScalar += bScalar ? 1 : 0;
		NumBlock += bBlock ? 1 : 0;
	}
	TestEqual(TEXT("Two scalar float formats"), NumScalar, 2);
	TestEqual(TEXT("Six block compressed formats"), NumBlock, 6);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreSampleQueueDefaultsTest, "Media.Core.Contract.TextureSampleDefaults.SampleQueueAndOptionDefaultsAreEmpty", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreSampleQueueDefaultsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	// A sample container that supports nothing hands out nothing, accepts everything and reports unknown counts as -1.
	const TSharedRef<IMediaSamples, ESPMode::ThreadSafe> SamplesRef = MakeMinimalSamples();
	IMediaSamples& Samples = *SamplesRef;
	const TRange<FMediaTimeStamp> Range(FMediaTimeStamp(FTimespan::Zero()), FMediaTimeStamp(FTimespan::FromSeconds(1.0)));
	const TRange<FTimespan> PlainRange(FTimespan::Zero(), FTimespan::FromSeconds(1.0));

	TSharedPtr<IMediaAudioSample, ESPMode::ThreadSafe> Audio;
	TSharedPtr<IMediaOverlaySample, ESPMode::ThreadSafe> Overlay;
	TSharedPtr<IMediaBinarySample, ESPMode::ThreadSafe> Binary;
	TSharedPtr<IMediaTextureSample, ESPMode::ThreadSafe> Video;
	TestFalse(TEXT("No audio by time"), Samples.FetchAudio(PlainRange, Audio));
	TestFalse(TEXT("No audio by stamp"), Samples.FetchAudio(Range, Audio));
	TestFalse(TEXT("No caption by time"), Samples.FetchCaption(PlainRange, Overlay));
	TestFalse(TEXT("No caption by stamp"), Samples.FetchCaption(Range, Overlay));
	TestFalse(TEXT("No metadata by time"), Samples.FetchMetadata(PlainRange, Binary));
	TestFalse(TEXT("No metadata by stamp"), Samples.FetchMetadata(Range, Binary));
	TestFalse(TEXT("No subtitle by time"), Samples.FetchSubtitle(PlainRange, Overlay));
	TestFalse(TEXT("No subtitle by stamp"), Samples.FetchSubtitle(Range, Overlay));
	TestFalse(TEXT("No video by time"), Samples.FetchVideo(PlainRange, Video));
	TestFalse(TEXT("No video by stamp"), Samples.FetchVideo(Range, Video));
	TestTrue(TEXT("Nothing was handed out"), !Audio.IsValid() && !Overlay.IsValid() && !Binary.IsValid() && !Video.IsValid());
	TestTrue(TEXT("Best sample is not supported"), Samples.FetchBestVideoSampleForTimeRange(Range, Video, false, true) == IMediaSamples::EFetchBestSampleResult::NotSupported);

	Samples.FlushSamples();
	Samples.SetSampleBufferSize(8);
	Samples.SetMinExpectedNextSequenceIndex(TOptional<int32>(3));
	TArray<TRange<FMediaTimeStamp>> Ranges;
	TestFalse(TEXT("Video ranges cannot be peeked"), Samples.PeekVideoSampleTimeRanges(Ranges));
	TestFalse(TEXT("Audio ranges cannot be peeked"), Samples.PeekAudioSampleTimeRanges(Ranges));
	TestEqual(TEXT("Peeking adds no ranges"), Ranges.Num(), 0);
	TestFalse(TEXT("Video discard is not supported"), Samples.DiscardVideoSamples(Range, false));
	TestFalse(TEXT("Audio discard is not supported"), Samples.DiscardAudioSamples(Range, false));
	TestFalse(TEXT("Caption discard is not supported"), Samples.DiscardCaptionSamples(Range, true));
	TestFalse(TEXT("Subtitle discard is not supported"), Samples.DiscardSubtitleSamples(Range, true));
	TestFalse(TEXT("Metadata discard is not supported"), Samples.DiscardMetadataSamples(Range, false));
	const FMediaTimeStamp Reference(FTimespan::FromSeconds(5.0));
	TestEqual(TEXT("No video purged"), Samples.PurgeOutdatedVideoSamples(Reference, false, FTimespan::Zero()), 0u);
	TestEqual(TEXT("No captions purged"), Samples.PurgeOutdatedCaptionSamples(Reference, false, FTimespan::Zero()), 0u);
	TestEqual(TEXT("No subtitles purged"), Samples.PurgeOutdatedSubtitleSamples(Reference, false, FTimespan::Zero()), 0u);
	TestEqual(TEXT("No metadata purged"), Samples.PurgeOutdatedMetadataSamples(Reference, false, FTimespan::Zero()), 0u);
	TestTrue(TEXT("Room for video, audio, subtitles, captions and metadata"), Samples.CanReceiveVideoSamples(100) && Samples.CanReceiveAudioSamples(100)
		&& Samples.CanReceiveSubtitleSamples(100) && Samples.CanReceiveCaptionSamples(100) && Samples.CanReceiveMetadataSamples(100));
	TestEqual(TEXT("Unknown audio count"), Samples.NumAudioSamples(), -1);
	TestEqual(TEXT("Unknown caption count"), Samples.NumCaptionSamples(), -1);
	TestEqual(TEXT("Unknown metadata count"), Samples.NumMetadataSamples(), -1);
	TestEqual(TEXT("Unknown subtitle count"), Samples.NumSubtitleSamples(), -1);
	TestEqual(TEXT("Unknown video count"), Samples.NumVideoSamples(), -1);
	TestEqual(TEXT("No dropped video"), Samples.GetNumDroppedVideoSamples(true), 0u);
	TestEqual(TEXT("No dropped audio"), Samples.GetNumDroppedAudioSamples(false), 0u);
	TestEqual(TEXT("No dropped subtitles"), Samples.GetNumDroppedSubtitleSamples(true), 0u);
	TestEqual(TEXT("No dropped captions"), Samples.GetNumDroppedCaptionSamples(false), 0u);
	TestEqual(TEXT("No dropped metadata"), Samples.GetNumDroppedMetadataSamples(true), 0u);
	TestFalse(TEXT("Shown frame count is unknown"), Samples.GetNumShownVideoFrames().IsSet());

	// The data container option getter returns the caller's default, whatever it is.
	const TSharedRef<const IMediaOptions, ESPMode::ThreadSafe> Options = MakeMinimalOptions();
	const TSharedPtr<IMediaOptions::FDataContainer, ESPMode::ThreadSafe> Default = MakeShared<FTestDataContainer, ESPMode::ThreadSafe>();
	TestTrue(TEXT("The default container comes back"), Options->GetMediaOption(FName(TEXT("AnyKey")), Default) == Default);
	TestFalse(TEXT("A null default comes back null"), Options->GetMediaOption(FName(TEXT("AnyKey")), TSharedPtr<IMediaOptions::FDataContainer, ESPMode::ThreadSafe>()).IsValid());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreModuleFactoryRegistryTest, "Media.Core.Contract.ModuleRegistry.PlayerFactoriesAreFoundByNameAndGuid", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreModuleFactoryRegistryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr)
	{
		return false;
	}

	FMinimalPlayerFactory First(FName(TEXT("CoreRegistryFirst")), TEXT("core-first://"));
	FMinimalPlayerFactory Second(FName(TEXT("CoreRegistrySecond")), TEXT("core-second://"));
	const int32 NumBefore = MediaModule->GetPlayerFactories().Num();

	MediaModule->RegisterPlayerFactory(First);
	MediaModule->RegisterPlayerFactory(Second);
	MediaModule->RegisterPlayerFactory(First);
	TestEqual(TEXT("Registering the same factory twice adds it once"), MediaModule->GetPlayerFactories().Num(), NumBefore + 2);
	TestTrue(TEXT("The list holds the first factory"), MediaModule->GetPlayerFactories().Contains(&First));
	TestTrue(TEXT("The list holds the second factory"), MediaModule->GetPlayerFactories().Contains(&Second));

	// Media.Player.Assumption.Plugins.RegisteredPlayersAreFoundByTheirOwnNameAndGuid covers lookup of registered factories.
	TestNull(TEXT("An unknown name finds nothing"), MediaModule->GetPlayerFactory(FName(TEXT("CoreRegistryNobody"))));
	TestNull(TEXT("An unknown GUID finds nothing"), MediaModule->GetPlayerFactory(FGuid::NewGuid()));

	// The factory defaults, queried through the registry as players do: confidence follows CanPlayUrl, no extensions or schemes are
	// advertised, the platform list decides support.
	IMediaPlayerFactory* const Registered = MediaModule->GetPlayerFactory(First.Name);
	TestTrue(TEXT("The registry hands back the registered factory"), Registered == &First);
	if (Registered != nullptr)
	{
		TestEqual(TEXT("A playable URL scores 100"), Registered->GetPlayabilityConfidenceScore(TEXT("core-first://clip"), nullptr, nullptr, nullptr), 100);
		TestEqual(TEXT("An unplayable URL scores 0"), Registered->GetPlayabilityConfidenceScore(TEXT("other://clip"), nullptr, nullptr, nullptr), 0);
		TestEqual(TEXT("No file extensions by default"), Registered->GetSupportedFileExtensions().Num(), 0);
		TestEqual(TEXT("No URI schemes by default"), Registered->GetSupportedUriSchemes().Num(), 0);
		TestTrue(TEXT("The running platform is supported"), Registered->SupportsPlatform(FString(FPlatformProperties::IniPlatformName())));
		TestFalse(TEXT("Another platform is not"), Registered->SupportsPlatform(TEXT("NoSuchPlatform")));
	}

	MediaModule->UnregisterPlayerFactory(First);
	TestNull(TEXT("An unregistered factory is not found by name"), MediaModule->GetPlayerFactory(FName(TEXT("CoreRegistryFirst"))));
	TestNull(TEXT("An unregistered factory is not found by GUID"), MediaModule->GetPlayerFactory(First.Guid));
	TestTrue(TEXT("The other factory stays"), MediaModule->GetPlayerFactory(Second.Guid) == &Second);
	MediaModule->UnregisterPlayerFactory(First);
	MediaModule->UnregisterPlayerFactory(Second);
	TestEqual(TEXT("Unregistering restores the list"), MediaModule->GetPlayerFactories().Num(), NumBefore);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreModuleCaptureRegistryTest, "Media.Core.Contract.ModuleRegistry.CaptureSupportAndLifecycleDelegateRoundTrip", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreModuleCaptureRegistryTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr)
	{
		return false;
	}

	FTestCaptureSupport Support;
	const int32 NumBefore = MediaModule->GetCaptureSupports().Num();
	MediaModule->RegisterCaptureSupport(Support);
	MediaModule->RegisterCaptureSupport(Support);
	TestEqual(TEXT("A capture support is registered once"), MediaModule->GetCaptureSupports().Num(), NumBefore + 1);
	TestTrue(TEXT("The list holds it"), MediaModule->GetCaptureSupports().Contains(&Support));

	TArray<FMediaCaptureDeviceInfo> Devices;
	for (IMediaCaptureSupport* Registered : MediaModule->GetCaptureSupports())
	{
		if (Registered == &Support)
		{
			Registered->EnumerateVideoCaptureDevices(Devices);
			Registered->EnumerateAudioCaptureDevices(Devices);
		}
	}
	TestEqual(TEXT("Devices are enumerated through the registered object"), Devices.Num(), 2);

	MediaModule->UnregisterCaptureSupport(Support);
	TestFalse(TEXT("An unregistered capture support is gone"), MediaModule->GetCaptureSupports().Contains(&Support));
	TestEqual(TEXT("The list is restored"), MediaModule->GetCaptureSupports().Num(), NumBefore);

	// The lifecycle manager delegate is stored as given, including null.
	IMediaPlayerLifecycleManagerDelegate* Saved = MediaModule->GetPlayerLifecycleManagerDelegate();
	MediaModule->SetPlayerLifecycleManagerDelegate(nullptr);
	TestNull(TEXT("A cleared lifecycle delegate reads back null"), MediaModule->GetPlayerLifecycleManagerDelegate());
	MediaModule->SetPlayerLifecycleManagerDelegate(Saved);
	TestTrue(TEXT("The saved lifecycle delegate reads back"), MediaModule->GetPlayerLifecycleManagerDelegate() == Saved);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreModuleInstanceIdTest, "Media.Core.Contract.ModuleRegistry.InstanceIdsAndPlatformLookups", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreModuleInstanceIdTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr)
	{
		return false;
	}

	// Instance IDs are unique and increase, and the reserved all-ones value is never handed out.
	uint64 Previous = MediaModule->CreateMediaPlayerInstanceID();
	bool bIncreasing = true;
	for (int32 Index = 0; Index < 256; ++Index)
	{
		const uint64 Next = MediaModule->CreateMediaPlayerInstanceID();
		bIncreasing &= (Next > Previous) && (Next != ~uint64(0));
		Previous = Next;
	}
	TestTrue(TEXT("Instance IDs increase and are never all ones"), bIncreasing);

	// Platform names and GUIDs from the data driven platform registry map to each other.
	int32 NumChecked = 0;
	for (const TPair<FName, FDataDrivenPlatformInfo>& Pair : FDataDrivenPlatformInfoRegistry::GetAllPlatformInfos())
	{
		if (!Pair.Value.GlobalIdentifier.IsValid())
		{
			continue;
		}
		TestEqual(FString::Printf(TEXT("GUID of %s"), *Pair.Key.ToString()), MediaModule->GetPlatformGuid(Pair.Key), Pair.Value.GlobalIdentifier);
		const FName Name = MediaModule->GetPlatformName(Pair.Value.GlobalIdentifier);
		TestEqual(FString::Printf(TEXT("GUID of %s maps to a platform with the same GUID"), *Pair.Key.ToString()),
			FDataDrivenPlatformInfoRegistry::GetPlatformInfo(Name).GlobalIdentifier, Pair.Value.GlobalIdentifier);
		++NumChecked;
	}
	TestTrue(TEXT("At least one platform has a GUID"), NumChecked > 0);
	TestEqual(TEXT("An unknown GUID has no platform"), MediaModule->GetPlatformName(FGuid::NewGuid()), FName());
	TestFalse(TEXT("An unknown platform has no GUID"), MediaModule->GetPlatformGuid(FName(TEXT("NoSuchMediaPlatform"))).IsValid());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreModuleTimeSourceTest, "Media.Core.Contract.ModuleRegistry.TimeSourceDrivesTheGlobalClockInEngineOrder", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreModuleTimeSourceTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	IMediaModule* MediaModule = GetMediaModule(*this);
	if (MediaModule == nullptr)
	{
		return false;
	}

	const TSharedPtr<IMediaTimeSource, ESPMode::ThreadSafe> SavedSource = MediaModule->GetTimeSource();
	const bool bSavedLocked = MediaModule->GetClock().IsTimecodeLocked();

	const TSharedRef<FFixedTimeSource, ESPMode::ThreadSafe> Source = MakeShared<FFixedTimeSource, ESPMode::ThreadSafe>();
	Source->Timecode = FTimespan::FromHours(10.0);
	const TSharedRef<FStageRecorder, ESPMode::ThreadSafe> Sink = MakeShared<FStageRecorder, ESPMode::ThreadSafe>();
	int32 NumPreEngineBroadcasts = 0;
	const FDelegateHandle Handle = MediaModule->GetOnTickPreEngineCompleted().AddLambda([&NumPreEngineBroadcasts]() { ++NumPreEngineBroadcasts; });

	MediaModule->SetTimeSource(Source);
	TestTrue(TEXT("The time source reads back"), MediaModule->GetTimeSource() == Source);
	MediaModule->LockToTimecode(true);
	MediaModule->GetClock().AddSink(Sink);

	const double Before = FPlatformTime::Seconds();
	MediaModule->TickPreEngine();
	MediaModule->TickPreSlate();
	MediaModule->TickPostEngine();
	MediaModule->TickPostRender();

	TestEqual(TEXT("The clock takes the time source's time code"), MediaModule->GetClock().GetTimecode(), FTimespan::FromHours(10.0));
	TestTrue(TEXT("The clock is locked to the time code"), MediaModule->GetClock().IsTimecodeLocked());
	TestTrue(TEXT("The frame start time is taken at TickPreEngine"), MediaModule->GetFrameStartTime() >= Before && MediaModule->GetFrameStartTime() <= FPlatformTime::Seconds());
	TestEqual(TEXT("Pre-engine completion is broadcast once"), NumPreEngineBroadcasts, 1);
	const TArray<FString> ExpectedStages = { TEXT("Input"), TEXT("Fetch"), TEXT("Render"), TEXT("Output") };
	TestTrue(TEXT("Stages run in engine order"), Sink->Stages == ExpectedStages);
	bool bAllAtSourceTime = Sink->Timecodes.Num() == 4;
	for (const FTimespan& Timecode : Sink->Timecodes)
	{
		bAllAtSourceTime &= (Timecode == FTimespan::FromHours(10.0));
	}
	TestTrue(TEXT("Every stage sees the time source's time code"), bAllAtSourceTime);

	// A null time source leaves the time code alone and unlocking applies on the next frame.
	MediaModule->SetTimeSource(nullptr);
	TestFalse(TEXT("A cleared time source reads back null"), MediaModule->GetTimeSource().IsValid());
	MediaModule->GetClock().RemoveSink(Sink);
	MediaModule->TickPreEngine();
	TestEqual(TEXT("Without a time source the time code stays"), MediaModule->GetClock().GetTimecode(), FTimespan::FromHours(10.0));
	TestEqual(TEXT("A removed sink is not ticked again"), Sink->Stages.Num(), 4);

	// Restore: the next pre-engine tick resynchronizes the global clock to the saved time source.
	MediaModule->GetOnTickPreEngineCompleted().Remove(Handle);
	MediaModule->LockToTimecode(bSavedLocked);
	MediaModule->SetTimeSource(SavedSource);
	if (SavedSource.IsValid())
	{
		MediaModule->TickPreEngine();
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCoreClockDriverSameClockTest, "Media.Core.Contract.ModuleRegistry.ClockDriverHandsOutOneClock", UE::Media::CoreInterfaceTests::TestFlags)
bool FMediaCoreClockDriverSameClockTest::RunTest(const FString& Parameters)
{
	using namespace UE::Media::CoreInterfaceTests;

	// Media.Core.Contract.Clock.* and System.Media.Clock.Driver cover the sink add and remove rules, the time code and the lock flag.
	const TSharedRef<IMediaClockDriver, ESPMode::ThreadSafe> Driver = UE::Media::CreateClock();
	const TSharedRef<IMediaClock, ESPMode::ThreadSafe> Clock = Driver->GetClock();
	TestTrue(TEXT("The driver hands out the same clock each time"), &Driver->GetClock().Get() == &Clock.Get());
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
