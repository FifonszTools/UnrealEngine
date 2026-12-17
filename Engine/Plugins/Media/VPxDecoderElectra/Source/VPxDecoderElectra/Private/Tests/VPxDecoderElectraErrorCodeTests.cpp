// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "CodecTypeFormat.h"
#include "ElectraDecodersUtils.h"
#include "Features/IModularFeatures.h"
#include "IElectraCodecFactory.h"
#include "IElectraCodecFactoryModule.h"
#include "IElectraCodecRegistry.h"
#include "IElectraDecoder.h"
#include "Misc/FrameRate.h"
#include "Misc/Timespan.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"

/*
	Error reporting of the libvpx based Electra decoder. IElectraDecoder.h tells callers to "Call GetError() to get the
	error code" whenever a method returns Error, so the code (not only the message) must identify the failure.
	No picture is decoded: the decoder fails on a malformed header or after Close().
*/
namespace VPxDecoderErrorCodeTests
{
	using FDecoderPtr = TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe>;

	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> FindLibVpxFactory()
	{
		IModularFeatures::FScopedLockModularFeatureList ScopedLock;
		TArray<IElectraCodecModularFeature*> Features = IModularFeatures::Get().GetModularFeatureImplementations<IElectraCodecModularFeature>(IElectraCodecFactoryModule::GetModularFeatureName());
		for (IElectraCodecModularFeature* Feature : Features)
		{
			TArray<TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>> Factories;
			Feature->GetListOfFactories(Factories);
			for (const TWeakPtr<IElectraCodecFactory, ESPMode::ThreadSafe>& WeakFactory : Factories)
			{
				TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = WeakFactory.Pin();
				if (Factory.IsValid() && Factory->GetProviderInformation().GetName() == TEXT("libvpx"))
				{
					return Factory;
				}
			}
		}
		return nullptr;
	}

	FDecoderPtr CreateVP8Decoder()
	{
		Electra::FCodecTypeFormat Format;
		Format.Type = Electra::FCodecTypeFormat::EType::Video;
		Format.RFC6381 = TEXT("vp08.00.10.08");
		Format.FourCC = ElectraDecodersUtil::Make4CC('v','p','0','8');
		Electra::FCodecTypeFormat::FVideo Video;
		Video.Width = 16;
		Video.Height = 16;
		Video.BitDepth = 8;
		Video.FrameRate = FFrameRate(30, 1);
		Format.Properties.Set<Electra::FCodecTypeFormat::FVideo>(Video);
		TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindLibVpxFactory();
		return Factory.IsValid() ? Factory->CreateDecoder(Format, TMap<FString, FVariant>()) : nullptr;
	}

	IElectraDecoder::FInputAccessUnit MakeSyncAccessUnit(const uint8* InData, int32 InSize)
	{
		IElectraDecoder::FInputAccessUnit AccessUnit;
		AccessUnit.Data = InData;
		AccessUnit.DataSize = InSize;
		AccessUnit.Duration = FTimespan(333333);
		AccessUnit.Flags = EElectraDecoderFlags::IsSyncSample;
		return AccessUnit;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderErrorCodeTest, "Media.ElectraCodecs.Contract.VPxDecoder.ErrorCodeIdentifiesTheFailure", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVPxDecoderErrorCodeTest::RunTest(const FString& Parameters)
{
	using namespace VPxDecoderErrorCodeTests;

	// A VP8 key frame tag (RFC 6386 section 9.1) whose start code is not 9d 01 2a.
	static const uint8 BadVP8Key[] = { 0x50, 0x02, 0x00, 0x11, 0x22, 0x33, 0x10, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

	int32 DecodeFailureCode = 0;
	{
		FDecoderPtr Decoder = CreateVP8Decoder();
		if (!TestTrue(TEXT("VP8 decoder created"), Decoder.IsValid()))
		{
			return false;
		}
		TestEqual(TEXT("A new decoder has no error code"), Decoder->GetError().GetCode(), 0);
		TestEqual(TEXT("Bad key frame header fails"), (int32)Decoder->DecodeAccessUnit(MakeSyncAccessUnit(BadVP8Key, UE_ARRAY_COUNT(BadVP8Key)), TMap<FString, FVariant>()), (int32)IElectraDecoder::EDecoderError::Error);
		const IElectraDecoder::FError Error = Decoder->GetError();
		DecodeFailureCode = Error.GetCode();
		TestNotEqual(TEXT("The header failure carries an error code"), DecodeFailureCode, 0);
		TestFalse(TEXT("The header failure carries a message"), Error.GetMessage().IsEmpty());
		Decoder->Close();
		TestNotEqual(TEXT("Closing after a failure replaces the code with the closed code"), Decoder->GetError().GetCode(), DecodeFailureCode);
	}
	{
		FDecoderPtr Decoder = CreateVP8Decoder();
		if (!TestTrue(TEXT("Second VP8 decoder created"), Decoder.IsValid()))
		{
			return false;
		}
		Decoder->Close();
		const int32 ClosedCode = Decoder->GetError().GetCode();
		TestNotEqual(TEXT("A closed decoder carries an error code"), ClosedCode, 0);
		TestNotEqual(TEXT("Closed and malformed input use different codes"), ClosedCode, DecodeFailureCode);
		TestEqual(TEXT("Decoding after close fails"), (int32)Decoder->DecodeAccessUnit(MakeSyncAccessUnit(BadVP8Key, UE_ARRAY_COUNT(BadVP8Key)), TMap<FString, FVariant>()), (int32)IElectraDecoder::EDecoderError::Error);
		TestEqual(TEXT("The closed code stays after a refused call"), Decoder->GetError().GetCode(), ClosedCode);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
