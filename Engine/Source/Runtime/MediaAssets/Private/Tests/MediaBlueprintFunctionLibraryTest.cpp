// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "IMediaCaptureSupport.h"
#include "IMediaModule.h"
#include "Internationalization/Text.h"
#include "Misc/MediaBlueprintFunctionLibrary.h"
#include "Modules/ModuleManager.h"


namespace UE::MediaAssets::Tests::CaptureDeviceLibrary
{
	/** No real capture plug-in uses this scheme, so results from real devices can be told apart. */
	const FString UrlPrefix(TEXT("capturelibrarytest://"));

	/** Every capture device type, so each filter is checked against all of them. */
	const EMediaCaptureDeviceType AllTypes[] =
	{
		EMediaCaptureDeviceType::Audio,
		EMediaCaptureDeviceType::AudioCard,
		EMediaCaptureDeviceType::AudioSoftware,
		EMediaCaptureDeviceType::DepthSensor,
		EMediaCaptureDeviceType::Microphone,
		EMediaCaptureDeviceType::Video,
		EMediaCaptureDeviceType::VideoCard,
		EMediaCaptureDeviceType::VideoSoftware,
		EMediaCaptureDeviceType::Webcam,
		EMediaCaptureDeviceType::WebcamFront,
		EMediaCaptureDeviceType::WebcamRear,
	};

	FString MakeUrl(EMediaCaptureDeviceType Type)
	{
		return FString::Printf(TEXT("%sdevice%d"), *UrlPrefix, static_cast<int32>(Type));
	}

	FText MakeDisplayName(EMediaCaptureDeviceType Type)
	{
		return FText::FromString(FString::Printf(TEXT("Capture Library Test Device %d"), static_cast<int32>(Type)));
	}

	/**
	 * Fake capture support that reports one device of every type from both enumerations.
	 * Reporting video types from the audio enumeration (and the other way round) checks that
	 * the library filters on the device type and does not trust the enumeration it called.
	 */
	class FFakeCaptureSupport : public IMediaCaptureSupport
	{
	public:
		virtual void EnumerateAudioCaptureDevices(TArray<FMediaCaptureDeviceInfo>& OutDeviceInfos) override
		{
			AddAll(OutDeviceInfos);
		}

		virtual void EnumerateVideoCaptureDevices(TArray<FMediaCaptureDeviceInfo>& OutDeviceInfos) override
		{
			AddAll(OutDeviceInfos);
		}

	private:
		static void AddAll(TArray<FMediaCaptureDeviceInfo>& OutDeviceInfos)
		{
			for (EMediaCaptureDeviceType Type : AllTypes)
			{
				FMediaCaptureDeviceInfo& Info = OutDeviceInfos.AddDefaulted_GetRef();
				Info.DisplayName = MakeDisplayName(Type);
				Info.Info = TEXT("fake");
				Info.Type = Type;
				Info.Url = MakeUrl(Type);
			}
		}
	};

	/** Registers the fake support with the media module for the lifetime of the scope. */
	class FScopedFakeCaptureSupport
	{
	public:
		FScopedFakeCaptureSupport()
			: MediaModule(FModuleManager::LoadModulePtr<IMediaModule>(TEXT("Media")))
		{
			if (MediaModule != nullptr)
			{
				MediaModule->RegisterCaptureSupport(Support);
			}
		}

		~FScopedFakeCaptureSupport()
		{
			if (MediaModule != nullptr)
			{
				MediaModule->UnregisterCaptureSupport(Support);
			}
		}

		bool IsValid() const
		{
			return MediaModule != nullptr;
		}

	private:
		IMediaModule* MediaModule;
		FFakeCaptureSupport Support;
	};

	using FEnumerateFunc = void (*)(TArray<FMediaCaptureDevice>&, int32);

	/** Keeps only the fake devices so that real devices on the host do not change the result. */
	TArray<FMediaCaptureDevice> EnumerateFake(FEnumerateFunc Func, int32 Filter)
	{
		TArray<FMediaCaptureDevice> Devices;
		Func(Devices, Filter);
		Devices.RemoveAll([](const FMediaCaptureDevice& Device) { return !Device.Url.StartsWith(UrlPrefix); });
		return Devices;
	}

	/** Checks that the filter returns exactly the devices of the expected types, each once. */
	void TestFilter(FAutomationTestBase& Test, const TCHAR* What, FEnumerateFunc Func, int32 Filter, TArray<EMediaCaptureDeviceType> ExpectedTypes)
	{
		const TArray<FMediaCaptureDevice> Devices = EnumerateFake(Func, Filter);
		const FString Context = FString::Printf(TEXT("%s with filter 0x%x"), What, Filter);

		Test.TestEqual(*FString::Printf(TEXT("%s returns one device per expected type"), *Context), Devices.Num(), ExpectedTypes.Num());

		for (EMediaCaptureDeviceType Type : AllTypes)
		{
			const FString Url = MakeUrl(Type);
			const int32 Found = Devices.FilterByPredicate([&Url](const FMediaCaptureDevice& Device) { return Device.Url == Url; }).Num();
			const int32 Expected = ExpectedTypes.Contains(Type) ? 1 : 0;
			Test.TestEqual(*FString::Printf(TEXT("%s returns device type %d this many times"), *Context, static_cast<int32>(Type)), Found, Expected);
		}
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCaptureDeviceLibraryAudioFilterTest, "Media.Assets.Contract.CaptureDeviceLibrary.AudioFilterSelectsOnlyMatchingAudioTypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaCaptureDeviceLibraryAudioFilterTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::CaptureDeviceLibrary;

	FScopedFakeCaptureSupport Scope;
	if (!Scope.IsValid())
	{
		AddError(TEXT("The test setup failed: the media module is not available"));
		return false;
	}

	const FEnumerateFunc Func = &UMediaBlueprintFunctionLibrary::EnumerateAudioCaptureDevices;
	const TCHAR* What = TEXT("EnumerateAudioCaptureDevices");

	TestFilter(*this, What, Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Card), {EMediaCaptureDeviceType::AudioCard});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Microphone), {EMediaCaptureDeviceType::Microphone});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Software), {EMediaCaptureDeviceType::AudioSoftware});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Unknown), {EMediaCaptureDeviceType::Audio});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Card | EMediaAudioCaptureDeviceFilter::Microphone),
		{EMediaCaptureDeviceType::AudioCard, EMediaCaptureDeviceType::Microphone});

	// -1 means all audio types (header contract); video devices must still be left out.
	TestFilter(*this, What, Func, -1,
		{EMediaCaptureDeviceType::Audio, EMediaCaptureDeviceType::AudioCard, EMediaCaptureDeviceType::AudioSoftware, EMediaCaptureDeviceType::Microphone});

	// No flag set selects nothing.
	TestFilter(*this, What, Func, 0, {});

	// The returned entry carries the display name and URL of the device.
	const TArray<FMediaCaptureDevice> Devices = EnumerateFake(Func, static_cast<int32>(EMediaAudioCaptureDeviceFilter::Microphone));
	if (TestEqual(TEXT("Microphone filter returns one fake device"), Devices.Num(), 1))
	{
		TestEqual(TEXT("Display name is copied from the device info"), Devices[0].DisplayName.ToString(), MakeDisplayName(EMediaCaptureDeviceType::Microphone).ToString());
		TestEqual(TEXT("URL is copied from the device info"), Devices[0].Url, MakeUrl(EMediaCaptureDeviceType::Microphone));
	}

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCaptureDeviceLibraryVideoFilterTest, "Media.Assets.Contract.CaptureDeviceLibrary.VideoFilterSelectsOnlyMatchingVideoTypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaCaptureDeviceLibraryVideoFilterTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::CaptureDeviceLibrary;

	FScopedFakeCaptureSupport Scope;
	if (!Scope.IsValid())
	{
		AddError(TEXT("The test setup failed: the media module is not available"));
		return false;
	}

	const FEnumerateFunc Func = &UMediaBlueprintFunctionLibrary::EnumerateVideoCaptureDevices;
	const TCHAR* What = TEXT("EnumerateVideoCaptureDevices");

	const TArray<EMediaCaptureDeviceType> WebcamTypes =
	{
		EMediaCaptureDeviceType::DepthSensor,
		EMediaCaptureDeviceType::Webcam,
		EMediaCaptureDeviceType::WebcamFront,
		EMediaCaptureDeviceType::WebcamRear,
	};

	TestFilter(*this, What, Func, static_cast<int32>(EMediaVideoCaptureDeviceFilter::Card), {EMediaCaptureDeviceType::VideoCard});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaVideoCaptureDeviceFilter::Software), {EMediaCaptureDeviceType::VideoSoftware});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaVideoCaptureDeviceFilter::Unknown), {EMediaCaptureDeviceType::Video});

	// Every kind of web cam (unspecified, front, rear and depth sensor) counts as a web cam.
	TestFilter(*this, What, Func, static_cast<int32>(EMediaVideoCaptureDeviceFilter::Webcam), WebcamTypes);

	TArray<EMediaCaptureDeviceType> AllVideoTypes = WebcamTypes;
	AllVideoTypes.Append({EMediaCaptureDeviceType::Video, EMediaCaptureDeviceType::VideoCard, EMediaCaptureDeviceType::VideoSoftware});

	// -1 means all video types (header contract); audio devices must still be left out.
	TestFilter(*this, What, Func, -1, AllVideoTypes);
	TestFilter(*this, What, Func, 0, {});

	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaCaptureDeviceLibraryWebcamFilterTest, "Media.Assets.Contract.CaptureDeviceLibrary.WebcamFilterSelectsOnlyMatchingWebcamTypes", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FMediaCaptureDeviceLibraryWebcamFilterTest::RunTest(const FString& Parameters)
{
	using namespace UE::MediaAssets::Tests::CaptureDeviceLibrary;

	FScopedFakeCaptureSupport Scope;
	if (!Scope.IsValid())
	{
		AddError(TEXT("The test setup failed: the media module is not available"));
		return false;
	}

	const FEnumerateFunc Func = &UMediaBlueprintFunctionLibrary::EnumerateWebcamCaptureDevices;
	const TCHAR* What = TEXT("EnumerateWebcamCaptureDevices");

	TestFilter(*this, What, Func, static_cast<int32>(EMediaWebcamCaptureDeviceFilter::DepthSensor), {EMediaCaptureDeviceType::DepthSensor});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaWebcamCaptureDeviceFilter::Front), {EMediaCaptureDeviceType::WebcamFront});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaWebcamCaptureDeviceFilter::Rear), {EMediaCaptureDeviceType::WebcamRear});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaWebcamCaptureDeviceFilter::Unknown), {EMediaCaptureDeviceType::Webcam});
	TestFilter(*this, What, Func, static_cast<int32>(EMediaWebcamCaptureDeviceFilter::Front | EMediaWebcamCaptureDeviceFilter::Rear),
		{EMediaCaptureDeviceType::WebcamFront, EMediaCaptureDeviceType::WebcamRear});

	// -1 means all web cam types (header contract); other video and audio devices must still be left out.
	TestFilter(*this, What, Func, -1,
		{EMediaCaptureDeviceType::DepthSensor, EMediaCaptureDeviceType::Webcam, EMediaCaptureDeviceType::WebcamFront, EMediaCaptureDeviceType::WebcamRear});
	TestFilter(*this, What, Func, 0, {});

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
