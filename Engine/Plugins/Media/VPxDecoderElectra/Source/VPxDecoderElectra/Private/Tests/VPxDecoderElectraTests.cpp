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
#include <vpx_decoder.h>
#include <vp8dx.h>

namespace VPxDecoderElectraTests
{
// Bitstreams produced once with the reference encoders (libvpx, libaom, libopus) from synthetic 16x16 or 18x14 images and a sine tone.

// VP8Frame16x16Key: 177 bytes
static const uint8 VP8Frame16x16Key[] =
{
	0xf0, 0x06, 0x00, 0x9d, 0x01, 0x2a, 0x10, 0x00, 0x10, 0x00, 0x10, 0xc7, 0x08, 0x85, 0x85, 0x88,
	0x99, 0x84, 0x88, 0x02, 0x02, 0x02, 0x75, 0xaa, 0x03, 0xf8, 0x03, 0xf8, 0x02, 0x57, 0x01, 0xae,
	0x07, 0xf8, 0x0b, 0xbc, 0x07, 0xf0, 0x07, 0x5c, 0x0f, 0xf8, 0x0f, 0x32, 0xcf, 0xc3, 0xff, 0x30,
	0x3f, 0xd5, 0xf4, 0x20, 0x7e, 0x2a, 0xf0, 0x80, 0xfb, 0x63, 0xb4, 0xf7, 0x75, 0xa5, 0xb5, 0xc3,
	0xc0, 0xfe, 0xff, 0xfe, 0xc8, 0x9b, 0x45, 0x45, 0x05, 0xde, 0xd8, 0xef, 0xf1, 0xd3, 0x0c, 0x44,
	0xf6, 0xc0, 0x0a, 0x0f, 0xf1, 0x7f, 0x18, 0x27, 0xcf, 0xab, 0x30, 0xfa, 0x8f, 0xc0, 0xb3, 0x8f,
	0x0d, 0x97, 0x7a, 0x02, 0xba, 0x1f, 0xf4, 0x11, 0xfd, 0x74, 0x15, 0x74, 0x04, 0x23, 0x5d, 0x3e,
	0x6e, 0xcf, 0xb3, 0x44, 0xb3, 0x1d, 0x8a, 0xf9, 0x0e, 0xa9, 0xdb, 0x8c, 0xac, 0x58, 0x4e, 0x5f,
	0x3e, 0xac, 0xc3, 0xea, 0x3f, 0x02, 0xce, 0xbf, 0xc9, 0xdc, 0xb4, 0x3f, 0x83, 0xec, 0xbb, 0x3e,
	0x1e, 0xdf, 0xfc, 0x78, 0xe4, 0xdb, 0x06, 0xcb, 0x63, 0x51, 0x63, 0x9e, 0xfa, 0x01, 0x4c, 0xae,
	0x4f, 0xff, 0x6e, 0xcd, 0x31, 0x8f, 0xdf, 0xde, 0x27, 0xff, 0xad, 0xff, 0xd4, 0x10, 0x1f, 0xa4,
	0x00,
};

// VP8Frame16x16Inter: 111 bytes
static const uint8 VP8Frame16x16Inter[] =
{
	0x11, 0x03, 0x00, 0x42, 0x10, 0x10, 0x00, 0x1d, 0x4c, 0xaa, 0x03, 0x1a, 0x03, 0xfd, 0x3c, 0x5b,
	0x40, 0x65, 0xa0, 0x02, 0xbf, 0x81, 0xdf, 0x82, 0x8b, 0x58, 0x00, 0xe4, 0x3e, 0xfd, 0xff, 0xfe,
	0x64, 0x31, 0x83, 0xff, 0xf7, 0x54, 0x78, 0x47, 0x2c, 0x13, 0x18, 0x58, 0x5e, 0xc7, 0xfe, 0xc0,
	0x3f, 0xf4, 0xe7, 0xfe, 0x6d, 0xc7, 0x4f, 0x3e, 0x77, 0x9f, 0xf2, 0xdd, 0xa3, 0xa0, 0xff, 0x67,
	0x6b, 0x75, 0xe4, 0xcf, 0xfa, 0x1a, 0x68, 0xff, 0xc0, 0x5f, 0xff, 0xff, 0xd0, 0xff, 0x7d, 0x7d,
	0x54, 0xcf, 0xfe, 0x80, 0x7e, 0xfe, 0xd1, 0x4a, 0x21, 0x8d, 0x62, 0xe9, 0xa2, 0x9f, 0xfe, 0x64,
	0x24, 0x4f, 0xf6, 0x53, 0xa7, 0x47, 0xfe, 0xdd, 0x47, 0xe6, 0x78, 0xfc, 0xda, 0x9a, 0x00,
};

// VP9Frame16x16Key: 131 bytes
static const uint8 VP9Frame16x16Key[] =
{
	0x82, 0x49, 0x83, 0x42, 0x00, 0x00, 0xf0, 0x00, 0xf6, 0x06, 0x38, 0x24, 0x1c, 0x18, 0x42, 0x00,
	0x00, 0x20, 0x40, 0x00, 0x7b, 0x1c, 0x7f, 0xff, 0xfd, 0x2d, 0x35, 0xbd, 0xff, 0xc1, 0x4c, 0x87,
	0xfc, 0x56, 0xa0, 0x3b, 0xb6, 0x01, 0x7f, 0xff, 0xff, 0x72, 0xb7, 0xff, 0xff, 0xf1, 0x70, 0xb7,
	0x8f, 0xe4, 0x90, 0x1f, 0x6b, 0x9f, 0x59, 0x68, 0xd9, 0x7d, 0xfd, 0xe7, 0xff, 0x1f, 0x91, 0xed,
	0xe5, 0x35, 0xf3, 0xb7, 0xff, 0x85, 0xb3, 0xbe, 0x34, 0xb2, 0x7d, 0x40, 0x1e, 0x83, 0x20, 0x0b,
	0x2a, 0xad, 0xed, 0x5f, 0x45, 0x41, 0xdd, 0xb0, 0x0b, 0xfc, 0x56, 0xa0, 0x3b, 0xb6, 0x01, 0x64,
	0x8d, 0x8e, 0xca, 0xde, 0x71, 0xb2, 0xfb, 0xfb, 0xcf, 0xfe, 0x3f, 0x23, 0xdb, 0xca, 0xb9, 0x94,
	0xe3, 0xbf, 0xe9, 0x10, 0x7a, 0xf7, 0x0b, 0xef, 0x7a, 0xfc, 0x8e, 0xad, 0x24, 0xae, 0xf2, 0x91,
	0xcd, 0x00, 0x00,
};

// VP9Frame16x16Inter: 84 bytes
static const uint8 VP9Frame16x16Inter[] =
{
	0x86, 0x00, 0x40, 0x92, 0x8c, 0x28, 0x49, 0x40, 0x00, 0x03, 0x70, 0x00, 0x00, 0x73, 0xf2, 0xce,
	0x7f, 0xf1, 0xcf, 0xff, 0xe3, 0x1c, 0xd7, 0xc3, 0xc0, 0x13, 0x65, 0x7d, 0x27, 0x3b, 0x6a, 0x52,
	0xeb, 0xe8, 0x7a, 0x51, 0xf9, 0x56, 0x47, 0xd5, 0x43, 0xba, 0x37, 0x1e, 0xaf, 0xf7, 0x16, 0xf3,
	0x1b, 0x85, 0xff, 0x31, 0x51, 0x8d, 0xc4, 0x26, 0xee, 0x51, 0x85, 0x2e, 0xe1, 0x5e, 0xf5, 0x6e,
	0x69, 0x94, 0xc4, 0x08, 0xa3, 0x35, 0x4d, 0xf0, 0xdb, 0x07, 0xea, 0x99, 0x28, 0x2d, 0x76, 0x6e,
	0x43, 0xa6, 0x00, 0x00,
};

// VP9Frame18x14Key: 152 bytes
static const uint8 VP9Frame18x14Key[] =
{
	0x82, 0x49, 0x83, 0x42, 0x00, 0x01, 0x10, 0x00, 0xd6, 0x06, 0x38, 0x24, 0x1c, 0x18, 0x42, 0x00,
	0x00, 0x20, 0x40, 0x00, 0x7b, 0xed, 0x7f, 0xff, 0xfe, 0x96, 0x9a, 0xde, 0xff, 0xe0, 0xa6, 0x43,
	0xfe, 0x2b, 0x50, 0x1d, 0xdb, 0x00, 0xbf, 0xff, 0xff, 0xb9, 0x5b, 0xff, 0xff, 0xf8, 0xb8, 0x5b,
	0xc7, 0xf2, 0x48, 0x0f, 0xb5, 0xcf, 0xac, 0xb4, 0x6c, 0xbe, 0xfe, 0xf3, 0xff, 0x8f, 0xc8, 0xf6,
	0xf2, 0x9a, 0xf9, 0xdb, 0xff, 0xc2, 0xd9, 0xdf, 0x1a, 0x59, 0x3e, 0xa0, 0x0f, 0x41, 0x90, 0x05,
	0x95, 0x56, 0xf6, 0xaf, 0xa2, 0xa0, 0xee, 0xd8, 0x05, 0xf9, 0x6f, 0x9b, 0x07, 0x2d, 0x8a, 0x9f,
	0x92, 0x36, 0x3b, 0x2b, 0x79, 0xc6, 0xcb, 0xef, 0xef, 0x3f, 0xf8, 0xfc, 0x8f, 0x6f, 0x2a, 0xe6,
	0x53, 0x8e, 0xfe, 0xc7, 0x78, 0x4b, 0x2a, 0xbf, 0xff, 0x91, 0xf3, 0xe3, 0x62, 0x22, 0x7b, 0xcf,
	0xfc, 0xbc, 0xa3, 0x34, 0x5b, 0x04, 0xd5, 0x43, 0xf2, 0xcc, 0xdb, 0xc0, 0xc7, 0xa2, 0xcc, 0x66,
	0x39, 0x3d, 0xfe, 0xe5, 0x81, 0x9b, 0x02, 0x80,
};

// VP9Frame18x14Inter: 49 bytes
static const uint8 VP9Frame18x14Inter[] =
{
	0x86, 0x00, 0x40, 0x92, 0x8c, 0x28, 0x49, 0x40, 0x00, 0x03, 0x70, 0x00, 0x00, 0x76, 0xa1, 0x21,
	0xff, 0xf1, 0xcf, 0xff, 0xe3, 0x1c, 0x9c, 0x75, 0xfa, 0xe6, 0xc6, 0x7b, 0xd0, 0xdf, 0x38, 0x8f,
	0x3d, 0x3b, 0x15, 0x0e, 0x82, 0x18, 0x89, 0xe6, 0x07, 0xe6, 0x0f, 0x3f, 0xf7, 0x00, 0x7e, 0x58,
	0x00,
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

Electra::FCodecTypeFormat MakeVP8Format()
{
	return MakeVideoFormat(TEXT("vp08.00.10.08"), ElectraDecodersUtil::Make4CC('v','p','0','8'), 16, 16, 8);
}

Electra::FCodecTypeFormat MakeVP9Format(uint32 InWidth = 16, uint32 InHeight = 16)
{
	return MakeVideoFormat(TEXT("vp09.00.10.08"), ElectraDecodersUtil::Make4CC('v','p','0','9'), InWidth, InHeight, 8);
}

FDecoderPtr CreateDecoder(const Electra::FCodecTypeFormat& InFormat)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libvpx"));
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
			FVideoOutputPtr Output = StaticCastSharedPtr<IElectraDecoderVideoOutput>(InDecoder.GetOutput());
			if (!Output.IsValid())
			{
				InOutCollected.bError = true;
				return;
			}
			InOutCollected.Outputs.Add(Output);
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

/** Builds a VP9 superframe from complete frames with a 2 byte size index (VP9 bitstream spec, Annex B). */
TArray<uint8> MakeSuperframe(const TArray<TArrayView<const uint8>>& InFrames)
{
	TArray<uint8> Data;
	const uint8 Marker = (uint8)(0xc0 | (1 << 3) | (InFrames.Num() - 1));
	for (const TArrayView<const uint8>& Frame : InFrames)
	{
		Data.Append(Frame.GetData(), Frame.Num());
	}
	Data.Add(Marker);
	for (const TArrayView<const uint8>& Frame : InFrames)
	{
		Data.Add((uint8)(Frame.Num() & 0xff));
		Data.Add((uint8)((Frame.Num() >> 8) & 0xff));
	}
	Data.Add(Marker);
	return Data;
}

}

using namespace VPxDecoderElectraTests;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderFactoryRegisteredTest, "Media.ElectraCodecs.Contract.VPxDecoder.FactoryRegisteredWithLibraryInfo", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderFactoryRegisteredTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libvpx"));
	if (!TestTrue(TEXT("libvpx factory is registered with the codec factory feature"), Factory.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Version is the libvpx version string"), Factory->GetProviderInformation().GetVersion(), FString(ANSI_TO_TCHAR(vpx_codec_version_str())));
	TestTrue(TEXT("Implementation and vendor are empty"), Factory->GetProviderInformation().GetImplementation().IsEmpty() && Factory->GetProviderInformation().GetVendor().IsEmpty());

	TMap<FString, FVariant> Options;
	Factory->GetConfigurationOptions(Options);
	CheckEqual(*this, TEXT("Minimum output frames"), ElectraDecodersUtil::GetVariantValueSafeI64(Options, IElectraDecoderFeature::MinimumNumberOfOutputFrames, -1), (int64)5);
	TestTrue(TEXT("Decoder is not adaptive"), Options.Contains(IElectraDecoderFeature::IsAdaptive) && !Options[IElectraDecoderFeature::IsAdaptive].GetValue<bool>());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderSupportsCodecsTest, "Media.ElectraCodecs.Contract.VPxDecoder.SupportAnswersPerCodecString", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderSupportsCodecsTest::RunTest(const FString& Parameters)
{
	TSharedPtr<IElectraCodecFactory, ESPMode::ThreadSafe> Factory = FindFactory(TEXT("libvpx"));
	if (!TestTrue(TEXT("Factory found"), Factory.IsValid()))
	{
		return false;
	}
	TMap<FString, FVariant> Info;
	const TMap<FString, FVariant> NoOptions;
	CheckEqual(*this, TEXT("vp08 is supported"), Factory->SupportsDecoding(Info, MakeVP8Format(), NoOptions), 1);
	CheckEqual(*this, TEXT("VP08 match ignores case"), Factory->SupportsDecoding(Info, MakeVideoFormat(TEXT("VP08"), 0, 64, 64, 8), NoOptions), 1);
	CheckEqual(*this, TEXT("vp09 profile 0 is supported"), Factory->SupportsDecoding(Info, MakeVP9Format(), NoOptions), 1);

	Electra::FCodecTypeFormat Alpha = MakeVP9Format();
	Electra::FCodecTypeFormat::FVideo::FAlphaInfo AlphaInfo;
	AlphaInfo.numBits = 8;
	Alpha.Properties.Get<Electra::FCodecTypeFormat::FVideo>().OptAlphaInfo = AlphaInfo;
	CheckEqual(*this, TEXT("vp09 with alpha gets the higher preference"), Factory->SupportsDecoding(Info, Alpha, NoOptions), 50);
	Alpha.Properties.Get<Electra::FCodecTypeFormat::FVideo>().OptAlphaInfo.GetValue().numBits = 0;
	CheckEqual(*this, TEXT("Alpha info with zero bits does not count as alpha"), Factory->SupportsDecoding(Info, Alpha, NoOptions), 1);

	const int32 Expected10Bit = (vpx_codec_get_caps(vpx_codec_vp9_dx()) & VPX_CODEC_CAP_HIGHBITDEPTH) ? 1 : 0;
	CheckEqual(*this, TEXT("vp09 profile 2 follows the library high bit depth capability"), Factory->SupportsDecoding(Info, MakeVideoFormat(TEXT("vp09.02.10.10"), 0, 64, 64, 10), NoOptions), Expected10Bit);

	CheckEqual(*this, TEXT("avc1 is not supported"), Factory->SupportsDecoding(Info, MakeVideoFormat(TEXT("avc1.640028"), 0, 64, 64, 8), NoOptions), 0);
	CheckEqual(*this, TEXT("av01 is not supported"), Factory->SupportsDecoding(Info, MakeVideoFormat(TEXT("av01.0.04M.08"), 0, 64, 64, 8), NoOptions), 0);

	Electra::FCodecTypeFormat Audio;
	Audio.Type = Electra::FCodecTypeFormat::EType::Audio;
	Audio.RFC6381 = TEXT("vp08");
	Audio.Properties.Set<Electra::FCodecTypeFormat::FAudio>(Electra::FCodecTypeFormat::FAudio());
	CheckEqual(*this, TEXT("Audio type is rejected"), Factory->SupportsDecoding(Info, Audio, NoOptions), 0);

	Electra::FCodecTypeFormat NoProperties;
	NoProperties.Type = Electra::FCodecTypeFormat::EType::Video;
	NoProperties.RFC6381 = TEXT("vp09");
	CheckEqual(*this, TEXT("Video without video properties is rejected"), Factory->SupportsDecoding(Info, NoProperties, NoOptions), 0);
	TestNull(TEXT("No decoder is created for non-video properties"), Factory->CreateDecoder(Audio, NoOptions).Get());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderCreateStateTest, "Media.ElectraCodecs.Contract.VPxDecoder.NewDecoderStateAndFeatures", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderCreateStateTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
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
	CheckEqual(*this, TEXT("End of data without a decoder instance is accepted"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush on an idle decoder is accepted"), Decoder->Flush(), IElectraDecoder::EDecoderError::None);

	IElectraDecoder::FInputAccessUnit Empty = MakeAccessUnit(nullptr, 0, 0, 0);
	CheckEqual(*this, TEXT("Empty access unit is accepted"), Decoder->DecodeAccessUnit(Empty, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("After the decoder instance exists a CSD change needs a drain"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Drain);
	CheckEqual(*this, TEXT("Empty access unit produces no output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	TestTrue(TEXT("Reset to clean start succeeds"), Decoder->ResetToCleanStart());
	CheckEqual(*this, TEXT("Reset drops the decoder instance"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Compatible);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderVP8KeyInterTest, "Media.ElectraCodecs.Contract.VPxDecoder.VP8KeyAndInterFrameDecode", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderVP8KeyInterTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP8Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(VP8Frame16x16Key, UE_ARRAY_COUNT(VP8Frame16x16Key), 1000000, 11));
	AccessUnits.Add(MakeAccessUnit(VP8Frame16x16Inter, UE_ARRAY_COUNT(VP8Frame16x16Inter), 1333333, 12));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestFalse(TEXT("No decode error"), Collected.bError);
	TestTrue(TEXT("Drain ends with end of data"), Collected.bEndOfData);
	if (CheckEqual(*this, TEXT("One output per frame"), Collected.Outputs.Num(), 2))
	{
		CheckFrame(*this, Collected.Outputs[0], 16, 16, TEXT("vp8"));
		CheckFrame(*this, Collected.Outputs[1], 16, 16, TEXT("vp8"));
		CheckEqual(*this, TEXT("First PTS"), Collected.Outputs[0]->GetPTS(), FTimespan(1000000));
		CheckEqual(*this, TEXT("Second PTS"), Collected.Outputs[1]->GetPTS(), FTimespan(1333333));
		CheckEqual(*this, TEXT("First user value"), Collected.Outputs[0]->GetUserValue(), (uint64)11);
		CheckEqual(*this, TEXT("Second user value"), Collected.Outputs[1]->GetUserValue(), (uint64)12);
	}
	CheckEqual(*this, TEXT("After end of data the decoder needs input again"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderVP9KeyInterTest, "Media.ElectraCodecs.Contract.VPxDecoder.VP9KeyAndInterFrameDecode", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderVP9KeyInterTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key), 0, 1));
	AccessUnits.Add(MakeAccessUnit(VP9Frame16x16Inter, UE_ARRAY_COUNT(VP9Frame16x16Inter), 333333, 2));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestFalse(TEXT("No decode error"), Collected.bError);
	TestTrue(TEXT("Drain ends with end of data"), Collected.bEndOfData);
	if (CheckEqual(*this, TEXT("One output per frame"), Collected.Outputs.Num(), 2))
	{
		CheckFrame(*this, Collected.Outputs[0], 16, 16, TEXT("vp9"));
		CheckFrame(*this, Collected.Outputs[1], 16, 16, TEXT("vp9"));
		CheckEqual(*this, TEXT("Second PTS"), Collected.Outputs[1]->GetPTS(), FTimespan(333333));
		TMap<FString, FVariant> Extra;
		Collected.Outputs[0]->GetExtraValues(Extra);
		CheckEqual(*this, TEXT("8 bit data scale is 1"), ElectraDecodersUtil::GetVariantValueSafeDouble(Extra, TEXT("pix_datascale"), 0.0), 1.0);
	}
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderVP9OddSizeTest, "Media.ElectraCodecs.Contract.VPxDecoder.VP9OddSizeChromaRoundsUp", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderVP9OddSizeTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format(18, 14));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(VP9Frame18x14Key, UE_ARRAY_COUNT(VP9Frame18x14Key), 0, 0));
	AccessUnits.Add(MakeAccessUnit(VP9Frame18x14Inter, UE_ARRAY_COUNT(VP9Frame18x14Inter), 333333, 0));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits);
	TestFalse(TEXT("No decode error"), Collected.bError);
	if (CheckEqual(*this, TEXT("One output per frame"), Collected.Outputs.Num(), 2))
	{
		CheckFrame(*this, Collected.Outputs[0], 18, 14, TEXT("vp9"));
		CheckFrame(*this, Collected.Outputs[1], 18, 14, TEXT("vp9"));
	}
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderVP9SuperframeTest, "Media.ElectraCodecs.Contract.VPxDecoder.VP9SuperframeSplitsIntoFrames", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderVP9SuperframeTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TArray<TArrayView<const uint8>> Frames;
	Frames.Add(TArrayView<const uint8>(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key)));
	Frames.Add(TArrayView<const uint8>(VP9Frame16x16Inter, UE_ARRAY_COUNT(VP9Frame16x16Inter)));
	TArray<uint8> Superframe = MakeSuperframe(Frames);

	IElectraDecoder::FInputAccessUnit AccessUnit = MakeAccessUnit(Superframe.GetData(), Superframe.Num(), 5000000, 7);
	CheckEqual(*this, TEXT("Superframe accepted"), Decoder->DecodeAccessUnit(AccessUnit, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Second frame of the superframe is still pending, new input is refused"), Decoder->DecodeAccessUnit(AccessUnit, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::NoBuffer);

	FCollected Collected;
	CollectOutput(*Decoder, Collected);
	CheckEqual(*this, TEXT("End of data"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("A second end of data while draining reports end of data"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::EndOfData);
	CheckEqual(*this, TEXT("Input while draining reports end of data"), Decoder->DecodeAccessUnit(AccessUnit, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::EndOfData);
	CollectOutput(*Decoder, Collected);
	TestFalse(TEXT("No error"), Collected.bError);
	TestTrue(TEXT("Drain completes"), Collected.bEndOfData);
	if (CheckEqual(*this, TEXT("Both frames of the superframe are output"), Collected.Outputs.Num(), 2))
	{
		CheckFrame(*this, Collected.Outputs[1], 16, 16, TEXT("vp9"));
		CheckEqual(*this, TEXT("Frames of one superframe carry the access unit PTS"), Collected.Outputs[1]->GetPTS(), FTimespan(5000000));
		CheckEqual(*this, TEXT("Frames of one superframe carry the access unit user value"), Collected.Outputs[0]->GetUserValue(), (uint64)7);
	}
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderVP9AlphaTest, "Media.ElectraCodecs.Contract.VPxDecoder.VP9AlphaSidebandAddsAlphaPlane", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderVP9AlphaTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	TMap<FString, FVariant> Options;
	Options.Emplace(TEXT("vpx-alpha"), FVariant(TArray<uint8>(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key))));
	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key), 0, 0));
	FCollected Collected = DecodeAll(*Decoder, AccessUnits, Options);
	TestFalse(TEXT("No decode error"), Collected.bError);
	if (CheckEqual(*this, TEXT("One output"), Collected.Outputs.Num(), 1))
	{
		FElectraTextureSampleYUVAPlaneDesc Planes = GetPlanes(Collected.Outputs[0]);
		const FElectraTextureSampleYUVAPlaneDesc::FPlane& A = Planes.Planes[FElectraTextureSampleYUVAPlaneDesc::EPlaneIndex::A];
		CheckEqual(*this, TEXT("Alpha plane has the luma size"), A.Dimension, FIntPoint(16, 16));
		CheckEqual(*this, TEXT("Alpha bytes per row"), (int32)A.BytesPerRow, 16);
		TestTrue(TEXT("Alpha buffer holds the full plane"), A.Buffer.IsValid() && A.Buffer->Num() == 256 && A.Address != nullptr);
		CheckEqual(*this, TEXT("Alpha bit depth"), (int32)A.BitDepth, 8);
	}
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderNoBufferTest, "Media.ElectraCodecs.Contract.VPxDecoder.PendingOutputRefusesNewInput", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderNoBufferTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP8Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(VP8Frame16x16Key, UE_ARRAY_COUNT(VP8Frame16x16Key), 0, 0);
	IElectraDecoder::FInputAccessUnit Inter = MakeAccessUnit(VP8Frame16x16Inter, UE_ARRAY_COUNT(VP8Frame16x16Inter), 333333, 0);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Output is available right away"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Available);
	CheckEqual(*this, TEXT("Input is refused while output is pending"), Decoder->DecodeAccessUnit(Inter, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::NoBuffer);
	TestTrue(TEXT("Pending output is returned"), Decoder->GetOutput().IsValid());
	TestFalse(TEXT("Output is handed out only once"), Decoder->GetOutput().IsValid());
	CheckEqual(*this, TEXT("No further output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Input accepted after the output was taken"), Decoder->DecodeAccessUnit(Inter, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	Decoder->Close();
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderFlushTest, "Media.ElectraCodecs.Contract.VPxDecoder.FlushDiscardsOutputAndRestarts", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderFlushTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key), 100, 1);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush succeeds"), Decoder->Flush(), IElectraDecoder::EDecoderError::None);
	CheckEqual(*this, TEXT("Flush discarded the pending output"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::NeedInput);
	CheckEqual(*this, TEXT("Flush dropped the decoder instance"), Decoder->IsCompatibleWith(TMap<FString, FVariant>()), IElectraDecoder::ECSDCompatibility::Compatible);

	TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
	AccessUnits.Add(MakeAccessUnit(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key), 900, 2));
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderCloseTest, "Media.ElectraCodecs.Contract.VPxDecoder.CloseFailsAllLaterCalls", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderCloseTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVP8Format());
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	IElectraDecoder::FInputAccessUnit Key = MakeAccessUnit(VP8Frame16x16Key, UE_ARRAY_COUNT(VP8Frame16x16Key), 0, 0);
	CheckEqual(*this, TEXT("Key frame accepted"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::None);
	Decoder->Close();
	TestTrue(TEXT("Closed decoder reports an error"), Decoder->GetError().IsSet());
	CheckEqual(*this, TEXT("Decode after close"), Decoder->DecodeAccessUnit(Key, TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("HaveOutput after close"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
	CheckEqual(*this, TEXT("End of data after close"), Decoder->SendEndOfData(), IElectraDecoder::EDecoderError::Error);
	CheckEqual(*this, TEXT("Flush after close"), Decoder->Flush(), IElectraDecoder::EDecoderError::Error);
	TestFalse(TEXT("Reset after close reports failure"), Decoder->ResetToCleanStart());
	TestFalse(TEXT("Close released the pending output"), Decoder->GetOutput().IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderGarbageTest, "Media.ElectraCodecs.Contract.VPxDecoder.GarbageInputFailsWithError", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderGarbageTest::RunTest(const FString& Parameters)
{
	// A VP8 key frame tag without the 9d 01 2a start code, and a VP9 frame whose frame marker is not 2.
	static const uint8 BadVP8[] = { 0x50, 0x02, 0x00, 0x11, 0x22, 0x33, 0x10, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const uint8 BadVP9[] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	{
		FDecoderPtr Decoder = CreateDecoder(MakeVP8Format());
		if (TestTrue(TEXT("VP8 decoder created"), Decoder.IsValid()))
		{
			CheckEqual(*this, TEXT("Bad VP8 frame fails"), Decoder->DecodeAccessUnit(MakeAccessUnit(BadVP8, UE_ARRAY_COUNT(BadVP8), 0, 0), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
			TestTrue(TEXT("Bad VP8 frame sets the error"), Decoder->GetError().IsSet());
			CheckEqual(*this, TEXT("Error state sticks"), Decoder->HaveOutput(), IElectraDecoder::EOutputStatus::Error);
			CheckEqual(*this, TEXT("Later input fails too"), Decoder->DecodeAccessUnit(MakeAccessUnit(VP8Frame16x16Key, UE_ARRAY_COUNT(VP8Frame16x16Key), 0, 0), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
			Decoder->Close();
		}
	}
	{
		FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
		if (TestTrue(TEXT("VP9 decoder created"), Decoder.IsValid()))
		{
			CheckEqual(*this, TEXT("Bad VP9 frame fails"), Decoder->DecodeAccessUnit(MakeAccessUnit(BadVP9, UE_ARRAY_COUNT(BadVP9), 0, 0), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
			TestTrue(TEXT("Bad VP9 frame sets the error"), Decoder->GetError().IsSet());
			Decoder->Close();
		}
	}
	{
		// An inter frame without a preceding key frame is valid syntax that the library refuses to decode.
		FDecoderPtr Decoder = CreateDecoder(MakeVP9Format());
		if (TestTrue(TEXT("VP9 decoder created"), Decoder.IsValid()))
		{
			TArray<IElectraDecoder::FInputAccessUnit> AccessUnits;
			AccessUnits.Add(MakeAccessUnit(VP9Frame16x16Inter, UE_ARRAY_COUNT(VP9Frame16x16Inter), 0, 0));
			FCollected Collected = DecodeAll(*Decoder, AccessUnits);
			CheckEqual(*this, TEXT("Inter frame without key frame gives no picture"), Collected.Outputs.Num(), 0);
			CheckEqual(*this, TEXT("Failure and error state agree"), Collected.bError, Decoder->GetError().IsSet());
			Decoder->Close();
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVPxDecoderUnknownFourCCTest, "Media.ElectraCodecs.Contract.VPxDecoder.UnknownFourCCFailsWithError", VPxDecoderElectraTests::TestFlags)
bool FVPxDecoderUnknownFourCCTest::RunTest(const FString& Parameters)
{
	FDecoderPtr Decoder = CreateDecoder(MakeVideoFormat(TEXT("vp09.00.10.08"), ElectraDecodersUtil::Make4CC('v','p','1','0'), 16, 16, 8));
	if (!TestTrue(TEXT("Decoder created"), Decoder.IsValid()))
	{
		return false;
	}
	CheckEqual(*this, TEXT("Decoding with an unknown four character code fails"), Decoder->DecodeAccessUnit(MakeAccessUnit(VP9Frame16x16Key, UE_ARRAY_COUNT(VP9Frame16x16Key), 0, 0), TMap<FString, FVariant>()), IElectraDecoder::EDecoderError::Error);
	TestTrue(TEXT("Failure is reported through GetError"), Decoder->GetError().IsSet());
	Decoder->Close();
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
