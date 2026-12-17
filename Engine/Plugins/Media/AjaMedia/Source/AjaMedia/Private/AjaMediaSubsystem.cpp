// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AjaMediaSubsystem.h"

#include "Aja/Aja.h"
#include "AjaMediaPrivate.h"
#include "Async/Async.h"
#include "Kismet/KismetSystemLibrary.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/WeakObjectPtrTemplates.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(AjaMediaSubsystem)

namespace UE::AjaMedia::Private
{
	/** Raises a script error and returns false when the AJA library cannot be used in this process. */
	bool RaiseIfCardsCannotBeUsed()
	{
		if (!FAja::CanUseAJACard())
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("AJA cards cannot be used in this process, for example in a commandlet. Launching with -ForceAjaUsage overrides this."));
			return false;
		}
		if (!FAja::IsInitialized())
		{
			UKismetSystemLibrary::RaiseScriptError(TEXT("The AJA library was not initialized."));
			return false;
		}
		return true;
	}

	/** Reads what the driver reports about a device. Raises a script error and returns false when no device has this identifier. */
	bool GetDeviceInfoOrRaise(int32 InDeviceIdentifier, AJA::AJADeviceScanner::DeviceInfo& OutDeviceInfo)
	{
		const AJA::AJADeviceScanner DeviceScanner;
		if (InDeviceIdentifier < 0 || InDeviceIdentifier >= DeviceScanner.GetNumDevices() || !DeviceScanner.GetDeviceInfo(InDeviceIdentifier, OutDeviceInfo))
		{
			UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("No AJA device has the identifier %d."), InDeviceIdentifier));
			return false;
		}
		return true;
	}
}

bool UAjaMediaDetectedConfigurationResult::SetValue(const FMediaIOConfiguration& InValue, EMediaIOTimecodeFormat InTimecodeFormat)
{
	check(IsInGameThread());
	return MaybeBroadcastCompletion([this, InValue, InTimecodeFormat]()
	{
		Value = InValue;
		TimecodeFormat = InTimecodeFormat;
	});
}

/** One detection in progress: the AJA channel that looks at the input, and the result to complete when it is done. */
class UAjaMediaSubsystem::FPendingDetection : public AJA::IAJAAutoDetectCallbackInterface, public TSharedFromThis<UAjaMediaSubsystem::FPendingDetection>
{
public:
	FPendingDetection(UAjaMediaSubsystem& InSubsystem, UAjaMediaDetectedConfigurationResult& InResult, const FMediaIOConnection& InConnection)
		: Subsystem(&InSubsystem)
		, Result(&InResult)
		, Connection(InConnection)
	{
	}

	virtual ~FPendingDetection() override
	{
		Channel.Uninitialize();
	}

	/** Starts looking at the input. The completion comes later, from an AJA thread. */
	bool Start()
	{
		return Channel.Initialize(this, Connection.Device.DeviceIdentifier, Connection.PortIdentifier - 1);
	}

	/** Fails the result if it is still pending. */
	void Cancel(const TCHAR* InReason)
	{
		Channel.Uninitialize();
		Result->SetError(InReason);
	}

	//~ Begin AJA::IAJAAutoDetectCallbackInterface interface
	virtual void OnCompletion(bool bSucceed) override
	{
		AsyncTask(ENamedThreads::GameThread, [WeakThis = AsWeak(), bSucceed]()
		{
			if (const TSharedPtr<FPendingDetection> This = WeakThis.Pin())
			{
				This->Complete_GameThread(bSucceed);
			}
		});
	}
	//~ End AJA::IAJAAutoDetectCallbackInterface interface

private:
	void Complete_GameThread(bool bSucceed)
	{
		const FString ConnectionText = FAjaDeviceProvider().ToText(Connection).ToString();
		if (!bSucceed)
		{
			Result->SetError(FString::Printf(TEXT("The AJA device could not be asked for the signal on %s."), *ConnectionText));
		}
		else if (Channel.GetNumOfChannelData() == 0)
		{
			Result->SetError(FString::Printf(TEXT("No signal was detected on %s."), *ConnectionText));
		}
		else
		{
			const AJA::AJAAutoDetectChannel::AutoDetectChannelData Data = Channel.GetChannelData(0);

			// The configuration as the device provider lists it for this input, which is what a media source accepts.
			const TArray<FMediaIOConfiguration> Configurations = FAjaDeviceProvider().GetConfigurations(true, false);
			const FMediaIOConfiguration* Configuration = Configurations.FindByPredicate([this, &Data](const FMediaIOConfiguration& InConfiguration)
			{
				return InConfiguration.bIsInput
					&& InConfiguration.MediaConnection.Device.DeviceIdentifier == Connection.Device.DeviceIdentifier
					&& InConfiguration.MediaConnection.TransportType == Connection.TransportType
					&& InConfiguration.MediaConnection.PortIdentifier == Connection.PortIdentifier
					&& InConfiguration.MediaMode.DeviceModeIdentifier == static_cast<int32>(Data.DetectedVideoFormat);
			});

			if (Configuration == nullptr)
			{
				const AJA::AJAVideoFormats::VideoFormatDescriptor Descriptor = AJA::AJAVideoFormats::GetVideoFormat(Data.DetectedVideoFormat);
				Result->SetError(FString::Printf(TEXT("The signal on %s (%ux%u, AJA video format %u) is not in a configuration the device lists for this input."),
					*ConnectionText, Descriptor.ResolutionWidth, Descriptor.ResolutionHeight, Data.DetectedVideoFormat));
			}
			else
			{
				EMediaIOTimecodeFormat TimecodeFormat = EMediaIOTimecodeFormat::None;
				if (Data.TimecodeFormat == AJA::ETimecodeFormat::TCF_LTC)
				{
					TimecodeFormat = EMediaIOTimecodeFormat::LTC;
				}
				else if (Data.TimecodeFormat == AJA::ETimecodeFormat::TCF_VITC1)
				{
					TimecodeFormat = EMediaIOTimecodeFormat::VITC;
				}

				Result->SetValue(*Configuration, TimecodeFormat);
			}
		}

		Channel.Uninitialize();
		if (UAjaMediaSubsystem* OwningSubsystem = Subsystem.Get())
		{
			OwningSubsystem->PendingDetections.RemoveSingleSwap(AsShared());
		}
	}

	/** The subsystem that keeps this detection alive. */
	TWeakObjectPtr<UAjaMediaSubsystem> Subsystem;

	/** The result to complete, kept alive until then. */
	TStrongObjectPtr<UAjaMediaDetectedConfigurationResult> Result;

	/** The input to look at. */
	FMediaIOConnection Connection;

	/** Looks at the input on an AJA thread. */
	AJA::AJAAutoDetectChannel Channel;
};

void UAjaMediaSubsystem::Deinitialize()
{
	for (const TSharedPtr<FPendingDetection>& Detection : PendingDetections)
	{
		Detection->Cancel(TEXT("The engine is shutting down."));
	}
	PendingDetections.Reset();

	Super::Deinitialize();
}

FString UAjaMediaSubsystem::GetDriverVersion() const
{
	if (!FAja::CanUseAJACard() || !FAja::IsInitialized())
	{
		return FString();
	}

	AJA::AJADeviceScanner::FormatedTextType Version;
	const AJA::AJADeviceScanner DeviceScanner;
	return DeviceScanner.GetDriverVersion(Version) ? FString(Version) : FString();
}

FAjaMediaDeviceInfo UAjaMediaSubsystem::GetDeviceInfo(const FMediaIODevice& InDevice) const
{
	using namespace UE::AjaMedia::Private;

	FAjaMediaDeviceInfo Result;
	AJA::AJADeviceScanner::DeviceInfo DeviceInfo;
	if (!RaiseIfCardsCannotBeUsed() || !GetDeviceInfoOrRaise(InDevice.DeviceIdentifier, DeviceInfo))
	{
		return Result;
	}

	Result.bIsSupported = DeviceInfo.bIsSupported;
	if (DeviceInfo.bIsSupported)
	{
		Result.NumSdiInputs = DeviceInfo.NumSdiInput;
		Result.NumSdiOutputs = DeviceInfo.NumSdiOutput;
		Result.NumHdmiInputs = DeviceInfo.NumHdmiInput;
		Result.NumHdmiOutputs = DeviceInfo.NumHdmiOutput;
		Result.NumLtcInputs = static_cast<int32>(DeviceInfo.NumberOfLtcInput);
		Result.NumLtcOutputs = static_cast<int32>(DeviceInfo.NumberOfLtcOutput);
		Result.bCanReadLtcOnReferenceInput = DeviceInfo.bCanDoLtcInRefPort;
	}
	return Result;
}

TArray<FAjaMediaTimecodeReference> UAjaMediaSubsystem::ListTimecodeReferences() const
{
	return FAjaDeviceProvider().GetTimecodeReferences();
}

UAjaMediaDetectedConfigurationResult* UAjaMediaSubsystem::DetectInputConfiguration(const FMediaIOConnection& InConnection)
{
	using namespace UE::AjaMedia::Private;

	if (!RaiseIfCardsCannotBeUsed())
	{
		return nullptr;
	}

	if (InConnection.Protocol != FAjaDeviceProvider::GetProtocolName())
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The connection is not an AJA connection: its protocol is '%s'."), *InConnection.Protocol.ToString()));
		return nullptr;
	}

	AJA::AJADeviceScanner::DeviceInfo DeviceInfo;
	if (!GetDeviceInfoOrRaise(InConnection.Device.DeviceIdentifier, DeviceInfo))
	{
		return nullptr;
	}

	if (!DeviceInfo.bIsSupported)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("The AJA device %d is not supported."), InConnection.Device.DeviceIdentifier));
		return nullptr;
	}

	if (InConnection.TransportType != EMediaIOTransportType::SingleLink || InConnection.PortIdentifier < 1 || InConnection.PortIdentifier > DeviceInfo.NumSdiInput)
	{
		UKismetSystemLibrary::RaiseScriptError(FString::Printf(TEXT("%s is not a single-link SDI input of the device, which has %d."),
			*FAjaDeviceProvider().ToText(InConnection).ToString(), DeviceInfo.NumSdiInput));
		return nullptr;
	}

	UAjaMediaDetectedConfigurationResult* Result = NewObject<UAjaMediaDetectedConfigurationResult>();
	const TSharedRef<FPendingDetection> Detection = MakeShared<FPendingDetection>(*this, *Result, InConnection);
	PendingDetections.Add(Detection);
	if (!Detection->Start())
	{
		PendingDetections.RemoveSingleSwap(Detection);
		Result->SetError(TEXT("The AJA device could not be asked for the signal."));
	}
	return Result;
}
