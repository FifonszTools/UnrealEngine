// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AjaMediaSubsystem.h"

#include "Aja/Aja.h"
#include "Blueprint/ScriptExceptionCapture.h"
#include "Engine/Engine.h"
#include "Misc/AutomationTest.h"
#include "Templates/Function.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AjaMedia::Private::SubsystemTests
{
	/** Runs InCall in a script frame, as a Python call does, and returns the errors it raised. */
	FString CaptureRaisedErrors(TFunction<void()>&& InCall)
	{
		FScopedScriptExceptionCapture Capture;
		FScopedScriptExceptionCapture::CallWithinScriptContext(MoveTemp(InCall));
		return Capture.GetCapturedMessage();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAjaMediaSubsystemRaisesTest,
		"Plugins.Media.Aja.Subsystem.Raises",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAjaMediaSubsystemRaisesTest::RunTest(const FString& Parameters)
	{
		UAjaMediaSubsystem* Subsystem = GEngine != nullptr ? GEngine->GetEngineSubsystem<UAjaMediaSubsystem>() : nullptr;
		if (Subsystem == nullptr)
		{
			AddError(TEXT("The AJA media subsystem does not exist."));
			return false;
		}

		// A device identifier no machine has, on a connection that is otherwise a valid AJA input.
		FMediaIOConnection NoSuchDevice;
		NoSuchDevice.Protocol = FAjaDeviceProvider::GetProtocolName();
		NoSuchDevice.Device.DeviceIdentifier = 9999;
		NoSuchDevice.TransportType = EMediaIOTransportType::SingleLink;
		NoSuchDevice.PortIdentifier = 1;

		// Without the AJA library every call that needs a device raises the same way, and that is all there is to check.
		const bool bCanUseCards = FAja::CanUseAJACard() && FAja::IsInitialized();
		const TCHAR* ExpectedForNoSuchDevice = TEXT("No AJA device has the identifier 9999.");
		if (!bCanUseCards)
		{
			ExpectedForNoSuchDevice = FAja::CanUseAJACard() ? TEXT("The AJA library was not initialized.") : TEXT("AJA cards cannot be used in this process");
			AddInfo(TEXT("AJA cards cannot be used in this process: only the refusals are checked."));
		}

		// A raised script error is also logged: one for each of the two calls below.
		AddExpectedErrorPlain(ExpectedForNoSuchDevice, EAutomationExpectedErrorFlags::Contains, 2);

		FAjaMediaDeviceInfo DeviceInfo;
		FString RaisedErrors = CaptureRaisedErrors([Subsystem, &NoSuchDevice, &DeviceInfo]()
		{
			DeviceInfo = Subsystem->GetDeviceInfo(NoSuchDevice.Device);
		});
		TestTrue(TEXT("Device information for an unknown device raises"), RaisedErrors.Contains(ExpectedForNoSuchDevice));
		TestFalse(TEXT("Device information for an unknown device is empty"), DeviceInfo.bIsSupported);

		UAjaMediaDetectedConfigurationResult* DetectionResult = nullptr;
		RaisedErrors = CaptureRaisedErrors([Subsystem, &NoSuchDevice, &DetectionResult]()
		{
			DetectionResult = Subsystem->DetectInputConfiguration(NoSuchDevice);
		});
		TestTrue(TEXT("A detection on an unknown device raises"), RaisedErrors.Contains(ExpectedForNoSuchDevice));
		TestTrue(TEXT("A detection on an unknown device returns no result"), DetectionResult == nullptr);

		if (bCanUseCards)
		{
			AddExpectedErrorPlain(TEXT("is not an AJA connection"), EAutomationExpectedErrorFlags::Contains, 1);

			FMediaIOConnection OtherProtocol = NoSuchDevice;
			OtherProtocol.Protocol = TEXT("file");
			RaisedErrors = CaptureRaisedErrors([Subsystem, &OtherProtocol, &DetectionResult]()
			{
				DetectionResult = Subsystem->DetectInputConfiguration(OtherProtocol);
			});
			TestTrue(TEXT("A detection on a connection of another protocol raises"), RaisedErrors.Contains(TEXT("is not an AJA connection")));
			TestTrue(TEXT("A detection on a connection of another protocol returns no result"), DetectionResult == nullptr);
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAjaMediaSubsystemListsTest,
		"Plugins.Media.Aja.Subsystem.Lists",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAjaMediaSubsystemListsTest::RunTest(const FString& Parameters)
	{
		const UAjaMediaSubsystem* Subsystem = GEngine != nullptr ? GEngine->GetEngineSubsystem<UAjaMediaSubsystem>() : nullptr;
		if (Subsystem == nullptr)
		{
			AddError(TEXT("The AJA media subsystem does not exist."));
			return false;
		}

		const FAjaDeviceProvider Provider;
		const TArray<FMediaIODevice> Devices = Provider.GetDevices();
		if (Devices.IsEmpty())
		{
			AddInfo(TEXT("No AJA device on this machine: the lists are checked empty."));
		}

		TestEqual(TEXT("Timecode references: as many as the device provider lists"), Subsystem->ListTimecodeReferences().Num(), Provider.GetTimecodeReferences().Num());
		if (!Devices.IsEmpty())
		{
			TestFalse(TEXT("Driver version: known when a device is present"), Subsystem->GetDriverVersion().IsEmpty());
		}

		// The devices the provider lists are the ones that can be used, and each has something to connect to.
		for (const FMediaIODevice& Device : Devices)
		{
			const FAjaMediaDeviceInfo DeviceInfo = Subsystem->GetDeviceInfo(Device);
			TestTrue(FString::Printf(TEXT("Device %d: supported"), Device.DeviceIdentifier), DeviceInfo.bIsSupported);
			TestTrue(FString::Printf(TEXT("Device %d: has inputs or outputs"), Device.DeviceIdentifier),
				DeviceInfo.NumSdiInputs + DeviceInfo.NumSdiOutputs + DeviceInfo.NumHdmiInputs + DeviceInfo.NumHdmiOutputs > 0);

			int32 NumLtcReferences = 0;
			for (const FAjaMediaTimecodeReference& Reference : Subsystem->ListTimecodeReferences())
			{
				if (Reference.Device.DeviceIdentifier == Device.DeviceIdentifier)
				{
					TestTrue(FString::Printf(TEXT("Device %d: LTC index of a timecode reference within its LTC inputs"), Device.DeviceIdentifier),
						Reference.LtcIndex >= 1 && Reference.LtcIndex <= DeviceInfo.NumLtcInputs);
					++NumLtcReferences;
				}
			}
			TestEqual(FString::Printf(TEXT("Device %d: has timecode references exactly when it has LTC inputs"), Device.DeviceIdentifier), NumLtcReferences > 0, DeviceInfo.NumLtcInputs > 0);
		}

		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
