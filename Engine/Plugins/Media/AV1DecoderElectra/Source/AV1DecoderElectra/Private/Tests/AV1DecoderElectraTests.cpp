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
#include "ElectraTextureSampleYUVAPlanes.h"
#include "Features/IModularFeatures.h"
#include "HAL/PlatformProcess.h"
#include "IElectraCodecFactory.h"
#include "IElectraCodecFactoryModule.h"
#include "IElectraCodecRegistry.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "IElectraDecoderOutputVideo.h"
#include "Math/IntPoint.h"
#include "Misc/FrameRate.h"
#include "Misc/Timespan.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"

#include <type_traits>
#ifndef WITH_LIBDAV1D_AV1_DECODER
#define WITH_LIBDAV1D_AV1_DECODER 0
#endif

#if WITH_LIBDAV1D_AV1_DECODER
#include <dav1d.h>

namespace AV1DecoderElectraTests
{
// Bitstreams produced once with the reference encoders (libvpx, libaom, libopus) from synthetic 16x16 or 18x14 images and a sine tone.

// AV1Key16x16: 169 bytes
static const uint8 AV1Key16x16[] =
{
	0x12, 0x00, 0x0a, 0x0a, 0x00, 0x00, 0x00, 0x01, 0x9f, 0xf9, 0xb5, 0xf2, 0x00, 0x80, 0x32, 0x98,
	0x01, 0x10, 0x00, 0x80, 0x00, 0xc6, 0xb7, 0xf3, 0x9f, 0x2d, 0xb1, 0x0a, 0xb7, 0xda, 0x3b, 0x23,
	0xb0, 0xee, 0xf6, 0x12, 0x31, 0xa6, 0xb7, 0x42, 0x37, 0xe5, 0x03, 0x5f, 0x68, 0x1e, 0xcc, 0x72,
	0xbc, 0x75, 0xf8, 0x96, 0xd2, 0xe1, 0x91, 0x12, 0x10, 0x91, 0x77, 0x56, 0x26, 0xfb, 0xb2, 0xde,
	0x53, 0x5c, 0x08, 0x98, 0x2d, 0x5e, 0xfc, 0xf4, 0x93, 0xd6, 0x4b, 0x1c, 0xe9, 0x81, 0x7f, 0x4e,
	0xb6, 0xd0, 0x56, 0x46, 0xe8, 0x89, 0x90, 0x9e, 0xae, 0xde, 0x3f, 0x51, 0x5f, 0x47, 0x38, 0x68,
	0x04, 0x2f, 0x20, 0xd1, 0x07, 0x54, 0x6e, 0xdd, 0x19, 0x16, 0x75, 0xb8, 0x6f, 0xf8, 0x9f, 0xd2,
	0xed, 0xce, 0x5f, 0xfb, 0x73, 0x4e, 0x12, 0xb0, 0x20, 0x6b, 0x10, 0xf0, 0x31, 0xfb, 0xfe, 0x25,
	0xbc, 0xa2, 0x4e, 0x02, 0x9e, 0x2a, 0x15, 0x96, 0x97, 0xb9, 0x37, 0x24, 0x42, 0xc0, 0x2c, 0xce,
	0xeb, 0x28, 0xcc, 0xf1, 0xb0, 0x6e, 0x16, 0x5e, 0x90, 0xcf, 0x33, 0x52, 0x35, 0x32, 0xf5, 0x56,
	0x17, 0x41, 0x83, 0xf1, 0x18, 0xfb, 0xbc, 0xc8, 0x90,
};

// AV1Inter16x16: 41 bytes
static const uint8 AV1Inter16x16[] =
{
	0x12, 0x00, 0x32, 0x25, 0x30, 0x03, 0x80, 0x80, 0xfd, 0xf8, 0x06, 0xd1, 0x80, 0x8a, 0x28, 0xa2,
	0x28, 0x20, 0x4a, 0x00, 0x14, 0xeb, 0x40, 0x16, 0x01, 0x79, 0xa8, 0xbb, 0x76, 0x1b, 0x43, 0x9e,
	0xc5, 0x4e, 0xfa, 0x03, 0x93, 0x39, 0x47, 0x31, 0x98,
};

using FDecoderPtr = TSharedPtr<IElectraDecoder, ESPMode::ThreadSafe>;
using FVideoOutputPtr = TSharedPtr<IElectraDecoderVideoOutput, ESPMode::ThreadSafe>;

constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

template <typename ValueType>
bool CheckEqual(FAutomationTestBase& InTest, const TCHAR* InWhat, const ValueType& InActual, const ValueType& InExpected)
{
	if constexpr (std::is_enum_v<ValueType> || std::is_integral_v<ValueType>)
	{
		return InTest.TestEqual(InWhat, static_cast<int64>(InActual), static_cast<int64>(InExpected));
	}
	else
	{
		return InTest.TestEqual(InWhat, InActual, InExpected);
	}
}

inline bool CheckEqual(FAutomationTestBase& InTest, const TCHAR* InWhat, const FTimespan& InActual, const FTimespan& InExpected)
{
	return InTest.TestEqual(InWhat, InActual.GetTicks(), InExpected.GetTicks());
}

inline bool CheckEqual(FAutomationTestBase& InTest, const TCHAR* InWhat, const FIntPoint& InActual, const FIntPoint& InExpected)
{
	return InTest.TestTrue(*FString::Printf(TEXT("%s (got %dx%d, expected %dx%d)"), InWhat, InActual.X, InActual.Y, InExpected.X, InExpected.Y), InActual == InExpected);
}

TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> FindFactory(const FString& InProviderName)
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
			if (Factory.IsValid() && Factory->GetProviderInformation().GetName() == InProviderName)
			{
				return Factory;
			}
		}
	}
	return nullptr;
}

Electra::FCodecTypeFormat MakeVideoFormat(const TCHAR* InRFC6381, uint32 InFourCC, uint32 InWidth, uint32 InHeight, uint32 InBitDepth)
{
	Electra::FCodecTypeFormat Format;
	Format.Type = Electra::FCodecTypeFormat::EType::Video;
	Format.RFC6381 = InRFC6381;
	Format.FourCC = InFourCC;
	Electra::FCodecTypeFormat::FVideo Video;
	Video.Width = InWidth;
	Video.Height = InHeight;
	Video.BitDepth = InBitDepth;
	Video.FrameRate = FFrameRate(30, 1);
	Format.Properties.Set<Electra::FCodecTypeFormat::FVideo>(Video);
	return Format;
}

Electra::FCodecTypeFormat MakeAV1Format(uint32 InWidth, uint32 InHeight, uint32 InBitDepth)
{
	return MakeVideoFormat(TEXT("av01.0.04M.08"), ElectraDecodersUtil::Make4CC('a','v','0','1'), InWidth, InHeight, InBitDepth);
}

FDecoderPtr CreateDecoder(const Electra::FCodecTypeFormat& InFormat)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libdav1d"));
	return Factory.IsValid() ? Factory->CreateDecoder(InFormat, TMap<FString, FVariant>()) : nullptr;
}

IElectraDecoder::FInputAccessUnit MakeAccessUnit(const uint8* InData, int32 InSize, int64 InPTSTicks, uint64 InUserValue)
{
	IElectraDecoder::FInputAccessUnit AccessUnit;
	AccessUnit.Data = InData;
	AccessUnit.DataSize = InSize;
	AccessUnit.PTS = FTimespan(InPTSTicks);
	AccessUnit.DTS = AccessUnit.PTS;
	AccessUnit.Duration = FTimespan(333333);
	AccessUnit.UserValue = InUserValue;
	AccessUnit.Flags = EElectraDecoderFlags::IsSyncSample;
	return AccessUnit;
}

struct FCollected
{
	TArray<FVideoOutputPtr> Outputs;
	bool bEndOfData = false;
	bool bError = false;
};

/** Pulls every ready output. Stops when the decoder needs input, reports end of data or fails. */
void CollectOutput(IElectraDecoder& InDecoder, FCollected& InOutCollected)
{
	for (int32 Attempt = 0; Attempt < 500; ++Attempt)
	{
		const IElectraDecoder::EOutputStatus Status = InDecoder.HaveOutput();
		if (Status == IElectraDecoder::EOutputStatus::Available)
		{
			InOutCollected.Outputs.Add(StaticCastSharedPtr<IElectraDecoderVideoOutput>(InDecoder.GetOutput()));
		}
		else if (Status == IElectraDecoder::EOutputStatus::TryAgainLater)
		{
			FPlatformProcess::SleepNoStats(0.001f);
		}
		else
		{
			InOutCollected.bEndOfData = Status == IElectraDecoder::EOutputStatus::EndOfData;
			InOutCollected.bError = Status == IElectraDecoder::EOutputStatus::Error;
			return;
		}
	}
}

/** Feeds the access units in order, drains the decoder and returns all output. */
FCollected DecodeAll(IElectraDecoder& InDecoder, const TArray<IElectraDecoder::FInputAccessUnit>& InAccessUnits, const TMap<FString, FVariant>& InOptions = TMap<FString, FVariant>())
{
	FCollected Collected;
	for (const IElectraDecoder::FInputAccessUnit& AccessUnit : InAccessUnits)
	{
		IElectraDecoder::EDecoderError Result = IElectraDecoder::EDecoderError::NoBuffer;
		for (int32 Attempt = 0; Attempt < 50 && Result == IElectraDecoder::EDecoderError::NoBuffer; ++Attempt)
		{
			Result = InDecoder.DecodeAccessUnit(AccessUnit, InOptions);
			if (Result == IElectraDecoder::EDecoderError::NoBuffer)
			{
				CollectOutput(InDecoder, Collected);
			}
		}
		if (Result != IElectraDecoder::EDecoderError::None)
		{
			Collected.bError = true;
			return Collected;
		}
		CollectOutput(InDecoder, Collected);
		if (Collected.bError)
		{
			return Collected;
		}
	}
	if (InDecoder.SendEndOfData() != IElectraDecoder::EDecoderError::None)
	{
		Collected.bError = true;
		return Collected;
	}
	CollectOutput(InDecoder, Collected);
	return Collected;
}

FElectraTextureSampleYUVAPlaneDesc GetPlanes(const FVideoOutputPtr& InOutput)
{
	IElectraDecoderVideoOutputYUVAPlanes* PlaneAccess = static_cast<IElectraDecoderVideoOutputYUVAPlanes*>(InOutput->GetPlatformOutputHandle(EElectraDecoderPlatformOutputHandleType::YUVAPlanes));
	if (PlaneAccess)
	{
		TOptional<FElectraTextureSampleYUVAPlaneDesc> Desc = PlaneAccess->GetYUVAPlaneDesc();
		if (Desc.IsSet())
		{
			return Desc.GetValue();
		}
	}
	return FElectraTextureSampleYUVAPlaneDesc();
}

FString GetExtraString(const FVideoOutputPtr& InOutput, const TCHAR* InKey)
{
	TMap<FString, FVariant> Extra;
	InOutput->GetExtraValues(Extra);
	const FVariant* Value = Extra.Find(InKey);
	return Value && Value->GetType() == EVariantTypes::String ? Value->GetValue<FString>() : FString();
}

/** Checks the frame geometry and the 8 bit planar layout of one decoded output. */
void CheckFrame(FAutomationTestBase& InTest, const FVideoOutputPtr& InOutput, int32 InWidth, int32 InHeight, const TCHAR* InCodec)
{
	if (!InTest.TestTrue(TEXT("Output is valid"), InOutput.IsValid()))
	{
		return;
	}
	CheckEqual(InTest, TEXT("Output type"), InOutput->GetOutputType(), IElectraDecoderVideoOutput::EOutputType::Output);
	CheckEqual(InTest, TEXT("Width"), InOutput->GetWidth(), InWidth);
	CheckEqual(InTest, TEXT("Height"), InOutput->GetHeight(), InHeight);
	CheckEqual(InTest, TEXT("Decoded width"), InOutput->GetDecodedWidth(), InWidth);
	CheckEqual(InTest, TEXT("Decoded height"), InOutput->GetDecodedHeight(), InHeight);
	CheckEqual(InTest, TEXT("Bit depth"), InOutput->GetNumberOfBits(), 8);
	CheckEqual(InTest, TEXT("Aspect ratio"), InOutput->GetAspectRatioW() * 100 + InOutput->GetAspectRatioH(), 101);
	CheckEqual(InTest, TEXT("Codec name"), GetExtraString(InOutput, TEXT("codec")), FString(InCodec));
	CheckEqual(InTest, TEXT("Platform name"), GetExtraString(InOutput, TEXT("platform")), FString(TEXT("generic")));
	InTest.TestTrue(TEXT("Copy to a platform image is not supported"), InOutput->CopyPlatformImage(nullptr) == IElectraDecoderVideoOutput::EImageCopyResult::NotSupported);

	FElectraTextureSampleYUVAPlaneDesc Planes = GetPlanes(InOutput);
	const FElectraTextureSampleYUVAPlaneDesc::FPlane& Y = Planes.Planes[FElectraTextureSampleYUVAPlaneDesc::EPlaneIndex::Y];
	const FElectraTextureSampleYUVAPlaneDesc::FPlane& U = Planes.Planes[FElectraTextureSampleYUVAPlaneDesc::EPlaneIndex::U];
	const FElectraTextureSampleYUVAPlaneDesc::FPlane& V = Planes.Planes[FElectraTextureSampleYUVAPlaneDesc::EPlaneIndex::V];
	CheckEqual(InTest, TEXT("Y plane size"), Y.Dimension, FIntPoint(InWidth, InHeight));
	CheckEqual(InTest, TEXT("U plane size"), U.Dimension, FIntPoint((InWidth + 1) / 2, (InHeight + 1) / 2));
	CheckEqual(InTest, TEXT("V plane size"), V.Dimension, FIntPoint((InWidth + 1) / 2, (InHeight + 1) / 2));
	CheckEqual(InTest, TEXT("Y bytes per row"), (int32)Y.BytesPerRow, InWidth);
	CheckEqual(InTest, TEXT("U bytes per row"), (int32)U.BytesPerRow, (InWidth + 1) / 2);
	InTest.TestTrue(TEXT("Y buffer holds the full plane"), Y.Buffer.IsValid() && Y.Buffer->Num() == (int64)InWidth * InHeight && Y.Address == Y.Buffer->GetData());
	InTest.TestTrue(TEXT("U and V buffers are set"), U.Buffer.IsValid() && V.Buffer.IsValid() && U.Address != nullptr && V.Address != nullptr);
	InTest.TestNull(TEXT("No alpha plane"), Planes.Planes[FElectraTextureSampleYUVAPlaneDesc::EPlaneIndex::A].Address);
}

}

using namespace AV1DecoderElectraTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderFactoryRegisteredTest, "Media.ElectraCodecs.Contract.AV1Decoder.FactoryRegisteredWithLibraryInfo", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderFactoryRegisteredTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libdav1d"));
	if (!TestTrue(TEXT("libdav1d factory is registered with the codec factory feature"), Factory.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Version is the dav1d version string"), Factory->GetProviderInformation().GetVersion(), FString(ANSI_TO_TCHAR(dav1d_version())));
	TMap<FString, FVariant> Options;
	Factory->GetConfigurationOptions(Options);
	CheckEqual(*this, TEXT("Minimum output frames"), ElectraDecodersUtil::GetVariantValueSafeI64(Options, IElectraDecoderFeature::MinimumNumberOfOutputFrames, -1), (int64)5);
	TestTrue(TEXT("Decoder is not adaptive"), Options.Contains(IElectraDecoderFeature::IsAdaptive) && !Options[IElectraDecoderFeature::IsAdaptive].GetValue<bool>());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderSupportsTest, "Media.ElectraCodecs.Contract.AV1Decoder.SupportAnswersPerFourCCAndBitDepth", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderSupportsTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libdav1d"));
	if (!TestTrue(TEXT("Factory found"), Factory.IsValid()))
	{
		return false;
	}
	TMap<FString, FVariant> Info;
	const TMap<FString, FVariant> NoOptions;
	CheckEqual(*this, TEXT("8 bit is supported"), Factory->SupportsDecoding(Info, MakeAV1Format(16, 16, 8), NoOptions), 1);
	CheckEqual(*this, TEXT("10 bit is supported"), Factory->SupportsDecoding(Info, MakeAV1Format(16, 16, 10), NoOptions), 1);
	CheckEqual(*this, TEXT("12 bit is supported"), Factory->SupportsDecoding(Info, MakeAV1Format(16, 16, 12), NoOptions), 1);
	CheckEqual(*this, TEXT("9 bit is not a valid AV1 depth"), Factory->SupportsDecoding(Info, MakeAV1Format(16, 16, 9), NoOptions), 0);
	CheckEqual(*this, TEXT("Unknown bit depth is rejected"), Factory->SupportsDecoding(Info, MakeAV1Format(16, 16, 0), NoOptions), 0);
	CheckEqual(*this, TEXT("Support is decided by the four character code, not the codec string"), Factory->SupportsDecoding(Info, MakeVideoFormat(TEXT("av01.0.04M.08"), ElectraDecodersUtil::Make4CC('v','p','0','9'), 16, 16, 8), NoOptions), 0);

	Electra::FCodecTypeFormat Audio;
	Audio.Type = Electra::FCodecTypeFormat::EType::Audio;
	Audio.FourCC = ElectraDecodersUtil::Make4CC('a','v','0','1');
	Audio.Properties.Set<Electra::FCodecTypeFormat::FAudio>(Electra::FCodecTypeFormat::FAudio());
	CheckEqual(*this, TEXT("Audio type is rejected"), Factory->SupportsDecoding(Info, Audio, NoOptions), 0);
	TestNull(TEXT("No decoder is created for non-video properties"), Factory->CreateDecoder(Audio, NoOptions).Get());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderCreateStateTest, "Media.ElectraCodecs.Contract.AV1Decoder.NewDecoderStateAndFeatures", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderCreateStateTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Type is video"), Decoder->GetType(), IElectraDecoder::EType::Video);
	TestFalse(TEXT("No error on a new decoder"), Decoder->GetError().IsSet());
	TMap<FString, FVariant> Features;
	Decoder->GetFeatures(Features);
	CheckEqual(*this, TEXT("Features report minimum output frames"), ElectraDecodersUtil::GetVariantValueSafeI64(Features, IElectraDecoderFeature::MinimumNumberOfOutputFrames, -1), (int64)5);
	TestTrue(TEXT("A bitstream processor is provided"), Decoder->CreateBitstreamProcessor().IsValid());
	CheckEqual(*this, TEXT("Before decoding any CSD change is compatible"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Compatible);
	CheckEqual(*this, TEXT("New decoder needs input"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Flush on an idle decoder is accepted"), Decoder->Flush(), IElectraDecoder::EDecoderError::None);

	IElectraDecoder::FInputAccessUnit Empty = MakeAccessUnit(nullptr, 0, 0, 0);
	CheckEqual(*this, TEXT("Empty access unit is accepted"), Decoder->DecodeAccessUnit(Empty, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("After the decoder instance exists a CSD change needs a drain"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Drain);
	CheckEqual(*this, TEXT("End of data on an empty decoder is accepted"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Second end of data while draining"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::EndOfData);
	CheckEqual(*this, TEXT("Draining an empty decoder ends at once"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::EndOfData);
	CheckEqual(*this, TEXT("End of data is reported only once"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	TestTrue(TEXT("Reset to clean start succeeds"), Decoder->ResetToCleanStart());
	CheckEqual(*this, TEXT("Reset drops the decoder instance"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Compatible);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderKeyInterTest, "Media.ElectraCodecs.Contract.AV1Decoder.KeyAndInterFrameDecode", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderKeyInterTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(AV1Key16x16, UE_ARRAY_COUNT(AV1Key16x16), 2000000, 21));
	AccessUnits.Add(MakeAccessUnit(AV1Inter16x16, UE_ARRAY_COUNT(AV1Inter16x16), 2333333, 22));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestFalse(TEXT("No decode error"), Collected.bError);
	TestTrue(TEXT("Drain ends with end of data"), Collected.bEndOfData);
	if (CheckEqual(*this, TEXT("One output per temporal unit"), Collected.Outputs.Num(), 2))
	{
		CheckFrame(*this, Collected.Outputs[0], 16, 16, TEXT("av1"));
		CheckFrame(*this, Collected.Outputs[1], 16, 16, TEXT("av1"));
		CheckEqual(*this, TEXT("First PTS"), Collected.Outputs[0]->GetPTS(), FTimespan(2000000));
		CheckEqual(*this, TEXT("Second PTS"), Collected.Outputs[1]->GetPTS(), FTimespan(2333333));
		CheckEqual(*this, TEXT("First user value"), Collected.Outputs[0]->GetUserValue(), (uint64)21);
		CheckEqual(*this, TEXT("Second user value"), Collected.Outputs[1]->GetUserValue(), (uint64)22);
		TMap<FString, FVariant> Extra;
		Collected.Outputs[0]->GetExtraValues(Extra);
		CheckEqual(*this, TEXT("8 bit data scale is 1"), ElectraDecodersUtil::GetVariantValueSafeDouble(Extra, TEXT("pix_datascale"), 0.0), 1.0);
	}
	CheckEqual(*this, TEXT("After end of data the decoder needs input again"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderFlushTest, "Media.ElectraCodecs.Contract.AV1Decoder.FlushDiscardsOutputAndRestarts", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderFlushTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(AV1Key16x16, UE_ARRAY_COUNT(AV1Key16x16), 100, 1);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush succeeds"), Decoder->Flush(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush discarded everything"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Flush dropped the decoder instance"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Compatible);

	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(AV1Key16x16, UE_ARRAY_COUNT(AV1Key16x16), 900, 2));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestFalse(TEXT("No error after flush"), Collected.bError);
	if (CheckEqual(*this, TEXT("Exactly the new frame is output"), Collected.Outputs.Num(), 1))
	{
		CheckEqual(*this, TEXT("PTS of the frame after flush"), Collected.Outputs[0]->GetPTS(), FTimespan(900));
		CheckEqual(*this, TEXT("User value of the frame after flush"), Collected.Outputs[0]->GetUserValue(), (uint64)2);
	}
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderNoBufferTest, "Media.ElectraCodecs.Contract.AV1Decoder.PendingOutputRefusesNewInput", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderNoBufferTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(AV1Key16x16, UE_ARRAY_COUNT(AV1Key16x16), 0, 0);
	IElectraDecoder::FInputAccessUnit Inter = MakeAccessUnit(AV1Inter16x16, UE_ARRAY_COUNT(AV1Inter16x16), 333333, 0);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	IElectraDecoder::EOutputStatus Status = IElectraDecoder::EOutputStatus::TryAgainLater;
	for (int32 Attempt = 0; Attempt < 500 && Status == IElectraDecoder::EOutputStatus::TryAgainLater; ++Attempt)
	{
		Status = Decoder->HaveOutput();
	}
	CheckEqual(*this, TEXT("Output of the key frame becomes available"), Status, IElectraDecoder::EOutputStatus::Available);
	CheckEqual(*this, TEXT("Input is refused while output is pending"), Decoder->DecodeAccessUnit(Inter, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::NoBuffer);
	TestTrue(TEXT("Pending output is returned"), Decoder->GetOutput().IsValid());
	TestFalse(TEXT("Output is handed out only once"), Decoder->GetOutput().IsValid());
	CheckEqual(*this, TEXT("Input accepted after the output was taken"), Decoder->DecodeAccessUnit(Inter, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderCloseTest, "Media.ElectraCodecs.Contract.AV1Decoder.CloseFailsAllLaterCalls", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderCloseTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(AV1Key16x16, UE_ARRAY_COUNT(AV1Key16x16), 0, 0);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	Decoder->Close();
	TestTrue(TEXT("Closed decoder reports an error"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Decode after close"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("HaveOutput after close"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
	CheckEqual(*this, TEXT("End of data after close"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("Flush after close"), Decoder->Flush(), IElectraDecoder::EDecoderError::Error);
	TestFalse(TEXT("Reset after close reports failure"), Decoder->ResetToCleanStart());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAV1DecoderGarbageTest, "Media.ElectraCodecs.Contract.AV1Decoder.GarbageInputFailsWithError", AV1DecoderElectraTests::TestFlags)
bool FAV1DecoderGarbageTest::RunTest(const FString& Parameters)
{
	// Every OBU header here has the forbidden bit set, which AV1 section 6.2.2 requires to be 0.
	static const uint8 Garbage[] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	FDecoderPtr Decoder = CreateDecoder(MakeAV1Format(16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(Garbage, UE_ARRAY_COUNT(Garbage), 0, 0));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestTrue(TEXT("Garbage fails the decode"), Collected.bError);
	TestEqual(TEXT("No picture from garbage"), Collected.Outputs.Num(), 0);
	TestTrue(TEXT("Failure is reported through GetError"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Error state sticks"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
	Decoder->Close();
	return true;
}

#endif // WITH_LIBDAV1D_AV1_DECODER
#endif // WITH_DEV_AUTOMATION_TESTS
