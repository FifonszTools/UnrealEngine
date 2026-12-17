// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Blueprint/ScriptExceptionCapture.h"
#include "Containers/Array.h"
#include "Engine/Engine.h"
#include "IMediaIOCoreDeviceProvider.h"
#include "IMediaIOCoreModule.h"
#include "MediaIOCoreSubsystem.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"
#include "Templates/Tuple.h"

namespace UE::MediaIOTests
{
	/**
	 * A provider with two devices of two ports each and three video modes. Every device, port and mode is listed for input,
	 * for output as fill and as fill and key, and for timecode.
	 */
	class FTestListingDeviceProvider : public IMediaIOCoreDeviceProvider
	{
	public:
		static constexpr int32 NumDevices = 2;
		static constexpr int32 NumPorts = 2;
		static constexpr int32 NumModes = 3;
		/** GetModes lists fewer modes for output, so that a test can tell which list was asked for. */
		static constexpr int32 NumOutputModes = 2;
		static constexpr int32 NumConfigurationsPerDirection = NumDevices * NumPorts * NumModes;

		/** Mode 1 is 1080p30, mode 2 is 1080i29.97, mode 3 is 2160p60. */
		static FMediaIOMode MakeMode(int32 InIdentifier)
		{
			FMediaIOMode Mode;
			Mode.DeviceModeIdentifier = InIdentifier;
			Mode.Resolution = InIdentifier == 3 ? FIntPoint(3840, 2160) : FIntPoint(1920, 1080);
			Mode.Standard = InIdentifier == 2 ? EMediaIOStandardType::Interlaced : EMediaIOStandardType::Progressive;
			Mode.FrameRate = InIdentifier == 1 ? FFrameRate(30, 1) : (InIdentifier == 2 ? FFrameRate(30000, 1001) : FFrameRate(60, 1));
			return Mode;
		}

		virtual FName GetFName() override { return TEXT("MediaIOListingTest"); }
		virtual TArray<FMediaIOConnection> GetConnections() const override
		{
			TArray<FMediaIOConnection> Connections;
			for (const FMediaIODevice& Device : GetDevices())
			{
				for (int32 Port = 1; Port <= NumPorts; ++Port)
				{
					FMediaIOConnection& Connection = Connections.AddDefaulted_GetRef();
					Connection.Device = Device;
					Connection.Protocol = TEXT("test");
					Connection.TransportType = EMediaIOTransportType::SingleLink;
					Connection.PortIdentifier = Port;
				}
			}
			return Connections;
		}
		virtual TArray<FMediaIOConfiguration> GetConfigurations() const override { return GetConfigurations(true, true); }
		virtual TArray<FMediaIOConfiguration> GetConfigurations(bool bAllowInput, bool bAllowOutput) const override
		{
			TArray<FMediaIOConfiguration> Configurations;
			for (const FMediaIOConnection& Connection : GetConnections())
			{
				for (int32 ModeIdentifier = 1; ModeIdentifier <= NumModes; ++ModeIdentifier)
				{
					for (const bool bIsInput : { true, false })
					{
						if (bIsInput ? bAllowInput : bAllowOutput)
						{
							FMediaIOConfiguration& Configuration = Configurations.AddDefaulted_GetRef();
							Configuration.bIsInput = bIsInput;
							Configuration.MediaConnection = Connection;
							Configuration.MediaMode = MakeMode(ModeIdentifier);
						}
					}
				}
			}
			return Configurations;
		}
		virtual TArray<FMediaIODevice> GetDevices() const override
		{
			FMediaIODevice CardA;
			CardA.DeviceName = TEXT("Card A");
			CardA.DeviceIdentifier = 1;
			FMediaIODevice CardB;
			CardB.DeviceName = TEXT("Card B");
			CardB.DeviceIdentifier = 2;
			return { CardA, CardB };
		}
		virtual TArray<FMediaIOMode> GetModes(const FMediaIODevice& InDevice, bool bInOutput) const override
		{
			TArray<FMediaIOMode> Modes;
			if (GetDevices().Contains(InDevice))
			{
				const int32 NumListed = bInOutput ? NumOutputModes : NumModes;
				for (int32 ModeIdentifier = 1; ModeIdentifier <= NumListed; ++ModeIdentifier)
				{
					Modes.Add(MakeMode(ModeIdentifier));
				}
			}
			return Modes;
		}
		virtual TArray<FMediaIOInputConfiguration> GetInputConfigurations() const override { return {}; }
		virtual TArray<FMediaIOOutputConfiguration> GetOutputConfigurations() const override
		{
			TArray<FMediaIOOutputConfiguration> OutputConfigurations;
			for (const FMediaIOConfiguration& Configuration : GetConfigurations(false, true))
			{
				for (const EMediaIOOutputType OutputType : { EMediaIOOutputType::Fill, EMediaIOOutputType::FillAndKey })
				{
					FMediaIOOutputConfiguration& OutputConfiguration = OutputConfigurations.AddDefaulted_GetRef();
					OutputConfiguration.MediaConfiguration = Configuration;
					OutputConfiguration.OutputType = OutputType;
				}
			}
			return OutputConfigurations;
		}
		virtual TArray<FMediaIOVideoTimecodeConfiguration> GetTimecodeConfigurations() const override
		{
			TArray<FMediaIOVideoTimecodeConfiguration> TimecodeConfigurations;
			for (const FMediaIOConfiguration& Configuration : GetConfigurations(true, false))
			{
				FMediaIOVideoTimecodeConfiguration& TimecodeConfiguration = TimecodeConfigurations.AddDefaulted_GetRef();
				TimecodeConfiguration.MediaConfiguration = Configuration;
				TimecodeConfiguration.TimecodeFormat = EMediaIOAutoDetectableTimecodeFormat::LTC;
			}
			return TimecodeConfigurations;
		}
		virtual FMediaIOConfiguration GetDefaultConfiguration() const override { return {}; }
		virtual FMediaIOMode GetDefaultMode() const override { return {}; }
		virtual FMediaIOInputConfiguration GetDefaultInputConfiguration() const override { return {}; }
		virtual FMediaIOOutputConfiguration GetDefaultOutputConfiguration() const override { return {}; }
		virtual FMediaIOVideoTimecodeConfiguration GetDefaultTimecodeConfiguration() const override { return {}; }
		virtual FMediaIOProviderStatus GetProviderStatus() const override
		{
			FMediaIOProviderStatus Status;
			Status.bIsReady = bIsReady;
			if (!bIsReady)
			{
				Status.Reason = FText::FromString(TEXT("The test library is not loaded."));
				Status.LibraryPath = TEXT("Test.dll");
			}
			return Status;
		}

		bool bIsReady = true;
	};

	/** Keeps a listing provider registered for the life of a test. */
	struct FScopedListingDeviceProvider
	{
		FScopedListingDeviceProvider()
		{
			IMediaIOCoreModule::Get().RegisterDeviceProvider(&Provider);
		}

		~FScopedListingDeviceProvider()
		{
			IMediaIOCoreModule::Get().UnregisterDeviceProvider(&Provider);
		}

		FTestListingDeviceProvider Provider;
	};

	static const UMediaIOCoreSubsystem* GetMediaIOSubsystem()
	{
		return GEngine ? GEngine->GetEngineSubsystem<UMediaIOCoreSubsystem>() : nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSubsystemDeviceListTest, "Plugins.MediaIO.Subsystem.DeviceList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSubsystemDeviceListTest::RunTest(const FString&)
{
	using UE::MediaIOTests::FTestListingDeviceProvider;

	const UMediaIOCoreSubsystem* Subsystem = UE::MediaIOTests::GetMediaIOSubsystem();
	if (Subsystem == nullptr)
	{
		AddError(TEXT("The Media IO subsystem is not available."));
		return false;
	}

	FTestListingDeviceProvider Provider;
	const FName ProviderName = Provider.GetFName();
	IMediaIOCoreModule& Module = IMediaIOCoreModule::Get();

	TestFalse(TEXT("a provider that is not registered is not listed"), Subsystem->ListDeviceProviders().Contains(ProviderName));

	Module.RegisterDeviceProvider(&Provider);
	ON_SCOPE_EXIT
	{
		Module.UnregisterDeviceProvider(&Provider);
	};

	TestTrue(TEXT("a registered provider is listed"), Subsystem->ListDeviceProviders().Contains(ProviderName));

	const TArray<FMediaIODevice> Devices = Subsystem->ListDevices(ProviderName);
	TestEqual(TEXT("number of devices"), Devices.Num(), FTestListingDeviceProvider::NumDevices);
	if (Devices.Num() == FTestListingDeviceProvider::NumDevices)
	{
		TestEqual(TEXT("first device name"), Devices[0].DeviceName, FName(TEXT("Card A")));
		TestEqual(TEXT("second device identifier"), Devices[1].DeviceIdentifier, 2);
		TestEqual(TEXT("input modes of a device"), Subsystem->ListDeviceModes(ProviderName, Devices[0], false).Num(), FTestListingDeviceProvider::NumModes);
		TestEqual(TEXT("output modes of a device"), Subsystem->ListDeviceModes(ProviderName, Devices[1], true).Num(), FTestListingDeviceProvider::NumOutputModes);
	}
	TestEqual(TEXT("modes of a device the provider does not list"), Subsystem->ListDeviceModes(ProviderName, FMediaIODevice(), false).Num(), 0);

	const TArray<FMediaIOConnection> Connections = Subsystem->ListConnections(ProviderName);
	TestEqual(TEXT("number of connections"), Connections.Num(), FTestListingDeviceProvider::NumDevices * FTestListingDeviceProvider::NumPorts);
	if (Connections.Num() > 1)
	{
		TestEqual(TEXT("device of the first connection"), Connections[0].Device.DeviceIdentifier, 1);
		TestEqual(TEXT("port of the second connection"), Connections[1].PortIdentifier, 2);
	}

	TestTrue(TEXT("a provider is ready unless it says otherwise"), Provider.IMediaIOCoreDeviceProvider::GetProviderStatus().bIsReady);
	TestTrue(TEXT("a ready provider is reported ready"), Subsystem->GetProviderStatus(ProviderName).bIsReady);
	Provider.bIsReady = false;
	const FMediaIOProviderStatus Status = Subsystem->GetProviderStatus(ProviderName);
	TestFalse(TEXT("the provider's own status is returned"), Status.bIsReady);
	TestEqual(TEXT("status reason"), Status.Reason.ToString(), FString(TEXT("The test library is not loaded.")));
	TestEqual(TEXT("status library path"), Status.LibraryPath, FString(TEXT("Test.dll")));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSubsystemConfigurationsTest, "Plugins.MediaIO.Subsystem.Configurations",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSubsystemConfigurationsTest::RunTest(const FString&)
{
	using UE::MediaIOTests::FTestListingDeviceProvider;

	const UMediaIOCoreSubsystem* Subsystem = UE::MediaIOTests::GetMediaIOSubsystem();
	if (Subsystem == nullptr)
	{
		AddError(TEXT("The Media IO subsystem is not available."));
		return false;
	}

	UE::MediaIOTests::FScopedListingDeviceProvider ScopedProvider;
	const FName ProviderName = ScopedProvider.Provider.GetFName();
	const int32 NumPerDirection = FTestListingDeviceProvider::NumConfigurationsPerDirection;

	const TArray<FMediaIOConfiguration> InputConfigurations = Subsystem->ListInputConfigurations(ProviderName);
	TestEqual(TEXT("number of input configurations"), InputConfigurations.Num(), NumPerDirection);
	for (const FMediaIOConfiguration& Configuration : InputConfigurations)
	{
		TestTrue(TEXT("an input configuration"), Configuration.bIsInput);
	}

	const TArray<FMediaIOOutputConfiguration> OutputConfigurations = Subsystem->ListOutputConfigurations(ProviderName);
	TestEqual(TEXT("output configurations, as fill and as fill and key"), OutputConfigurations.Num(), NumPerDirection * 2);
	for (const FMediaIOOutputConfiguration& Configuration : OutputConfigurations)
	{
		TestFalse(TEXT("an output configuration"), Configuration.MediaConfiguration.bIsInput);
	}

	TestEqual(TEXT("number of timecode configurations"), Subsystem->ListTimecodeConfigurations(ProviderName).Num(), NumPerDirection);

	const auto NumInputs = [Subsystem, ProviderName](const FMediaIOConfigurationFilter& Filter)
	{
		return Subsystem->FindInputConfigurations(ProviderName, Filter).Num();
	};

	TestEqual(TEXT("a filter with no criterion keeps everything"), NumInputs(FMediaIOConfigurationFilter()), NumPerDirection);

	FMediaIOConfigurationFilter NameFilter;
	NameFilter.DeviceName = FName(TEXT("Card B"));
	TestEqual(TEXT("filter on the device name"), NumInputs(NameFilter), NumPerDirection / FTestListingDeviceProvider::NumDevices);

	FMediaIOConfigurationFilter PortFilter;
	PortFilter.DeviceIdentifier = 1;
	PortFilter.PortIdentifier = 2;
	TestEqual(TEXT("filter on the device identifier and the port"), NumInputs(PortFilter), FTestListingDeviceProvider::NumModes);

	const int32 NumPerMode = FTestListingDeviceProvider::NumDevices * FTestListingDeviceProvider::NumPorts;

	FMediaIOConfigurationFilter ResolutionFilter;
	ResolutionFilter.Resolution = FIntPoint(3840, 2160);
	TestEqual(TEXT("filter on the resolution"), NumInputs(ResolutionFilter), NumPerMode);

	FMediaIOConfigurationFilter StandardFilter;
	StandardFilter.Standard = EMediaIOStandardType::Interlaced;
	TestEqual(TEXT("filter on the scanning type"), NumInputs(StandardFilter), NumPerMode);

	FMediaIOConfigurationFilter RateFilter;
	RateFilter.FrameRate = FFrameRate(30000, 1000);
	TestEqual(TEXT("a frame rate of equal value matches, a fractional one does not"), NumInputs(RateFilter), NumPerMode);
	RateFilter.FrameRate = FFrameRate(0, 0);
	TestEqual(TEXT("an invalid frame rate matches nothing"), NumInputs(RateFilter), 0);

	FMediaIOConfigurationFilter TransportFilter;
	TransportFilter.TransportType = EMediaIOTransportType::DualLink;
	TestEqual(TEXT("a filter nothing meets gives an empty list"), NumInputs(TransportFilter), 0);

	FMediaIOConfigurationFilter QuadFilter;
	QuadFilter.QuadTransportType = EMediaIOQuadLinkTransportType::TwoSampleInterleave;
	TestEqual(TEXT("the quad link criterion ignores other link types"), NumInputs(QuadFilter), NumPerDirection);

	FMediaIOConfigurationFilter ExactFilter;
	ExactFilter.DeviceName = FName(TEXT("Card A"));
	ExactFilter.PortIdentifier = 1;
	ExactFilter.Resolution = FIntPoint(1920, 1080);
	ExactFilter.Standard = EMediaIOStandardType::Progressive;

	const TArray<FMediaIOConfiguration> ExactInputs = Subsystem->FindInputConfigurations(ProviderName, ExactFilter);
	TestEqual(TEXT("criteria combine"), ExactInputs.Num(), 1);
	if (ExactInputs.Num() == 1)
	{
		TestTrue(TEXT("the input found is an input"), ExactInputs[0].bIsInput);
		TestEqual(TEXT("mode of the input found"), ExactInputs[0].MediaMode.DeviceModeIdentifier, 1);

		const FString Text = Subsystem->GetConfigurationText(ProviderName, ExactInputs[0]).ToString();
		TestTrue(TEXT("the configuration text names the device"), Text.Contains(TEXT("Card A")));
	}

	const TArray<FMediaIOOutputConfiguration> ExactOutputs = Subsystem->FindOutputConfigurations(ProviderName, ExactFilter);
	TestEqual(TEXT("an output is found once per key choice"), ExactOutputs.Num(), 2);
	if (ExactOutputs.Num() == 2)
	{
		TestFalse(TEXT("the output found is an output"), ExactOutputs[0].MediaConfiguration.bIsInput);
		TestTrue(TEXT("the two outputs differ by their key choice"), ExactOutputs[0].OutputType != ExactOutputs[1].OutputType);
	}

	const TArray<FMediaIOVideoTimecodeConfiguration> ExactTimecodes = Subsystem->FindTimecodeConfigurations(ProviderName, ExactFilter);
	TestEqual(TEXT("timecode configurations are filtered on their video configuration"), ExactTimecodes.Num(), 1);
	if (ExactTimecodes.Num() == 1)
	{
		TestEqual(TEXT("port of the timecode configuration found"), ExactTimecodes[0].MediaConfiguration.MediaConnection.PortIdentifier, 1);
	}

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FMediaIOSubsystemUnknownProviderTest, "Plugins.MediaIO.Subsystem.UnknownProvider",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FMediaIOSubsystemUnknownProviderTest::RunTest(const FString&)
{
	const UMediaIOCoreSubsystem* Subsystem = UE::MediaIOTests::GetMediaIOSubsystem();
	if (Subsystem == nullptr)
	{
		AddError(TEXT("The Media IO subsystem is not available."));
		return false;
	}

	const FName UnknownName = TEXT("NoSuchProvider");
	const FMediaIOConfigurationFilter Filter;

	const TArray<TPair<const TCHAR*, TFunction<void()>>> Calls =
	{
		{ TEXT("GetProviderStatus"), [Subsystem, UnknownName]() { Subsystem->GetProviderStatus(UnknownName); } },
		{ TEXT("ListDevices"), [Subsystem, UnknownName]() { Subsystem->ListDevices(UnknownName); } },
		{ TEXT("ListDeviceModes"), [Subsystem, UnknownName]() { Subsystem->ListDeviceModes(UnknownName, FMediaIODevice(), false); } },
		{ TEXT("ListConnections"), [Subsystem, UnknownName]() { Subsystem->ListConnections(UnknownName); } },
		{ TEXT("ListInputConfigurations"), [Subsystem, UnknownName]() { Subsystem->ListInputConfigurations(UnknownName); } },
		{ TEXT("FindInputConfigurations"), [Subsystem, UnknownName, Filter]() { Subsystem->FindInputConfigurations(UnknownName, Filter); } },
		{ TEXT("ListOutputConfigurations"), [Subsystem, UnknownName]() { Subsystem->ListOutputConfigurations(UnknownName); } },
		{ TEXT("FindOutputConfigurations"), [Subsystem, UnknownName, Filter]() { Subsystem->FindOutputConfigurations(UnknownName, Filter); } },
		{ TEXT("ListTimecodeConfigurations"), [Subsystem, UnknownName]() { Subsystem->ListTimecodeConfigurations(UnknownName); } },
		{ TEXT("FindTimecodeConfigurations"), [Subsystem, UnknownName, Filter]() { Subsystem->FindTimecodeConfigurations(UnknownName, Filter); } },
		{ TEXT("GetConfigurationText"), [Subsystem, UnknownName]() { Subsystem->GetConfigurationText(UnknownName, FMediaIOConfiguration()); } },
	};

	// A raise is also logged, so it is declared to keep the run free of unexpected errors.
	AddExpectedErrorPlain(TEXT("No Media IO device provider is named 'NoSuchProvider'."), EAutomationExpectedErrorFlags::Contains, Calls.Num());

	for (const TPair<const TCHAR*, TFunction<void()>>& Call : Calls)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(TFunction<void()>(Call.Value));
		TestTrue(FString::Printf(TEXT("%s raises for an unknown provider"), Call.Key), Capture.GetCapturedMessage().Contains(TEXT("NoSuchProvider")));
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
