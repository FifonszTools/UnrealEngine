// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "CodecTypeFormat.h"
#include "ElectraDecodersUtils.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "Utils/Google/ElectraBitstreamProcessorVPx.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	VP8 / VP9 bitstream processor tests. The processor only reads the uncompressed frame header
	(RFC 6386 section 9.1 for VP8, VP9 bitstream specification section 6.2 for VP9) and the colour boxes
	of the sample description (ISO/IEC 14496-12 'colr', 'mdcv', 'clli' and the VP codec ISOBMFF binding 'coll').
	All fixtures are small byte strings written by hand. No decoder is created and nothing is decoded.
*/
namespace ElectraBitstreamProcessorVPxTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// VP8 key frame: frame tag (key_frame=0, version 0, show_frame 1, first partition size 0), start code 9d 01 2a, 64x48.
	const uint8 VP8KeyFrame[] = { 0x10, 0x00, 0x00, 0x9d, 0x01, 0x2a, 0x40, 0x00, 0x30, 0x00 };
	// VP8 inter frame: frame tag with key_frame=1 (not a key frame) and show_frame 1.
	const uint8 VP8InterFrame[] = { 0x11, 0x00, 0x00 };
	// VP8 frame tag with the experimental bit set; not a valid bitstream.
	const uint8 VP8Experimental[] = { 0x18, 0x00, 0x00, 0x9d, 0x01, 0x2a, 0x40, 0x00, 0x30, 0x00 };
	// VP8 key frame with a wrong start code.
	const uint8 VP8BadStartCode[] = { 0x10, 0x00, 0x00, 0x9d, 0x01, 0x2b, 0x40, 0x00, 0x30, 0x00 };
	// VP8 key frame that ends inside the start code.
	const uint8 VP8Truncated[] = { 0x10, 0x00, 0x00, 0x9d };

	// VP9 profile 0 key frame, shown, BT.709 studio range, 64x48, render size equal to frame size.
	const uint8 VP9Key64x48[] = { 0x82, 0x49, 0x83, 0x42, 0x40, 0x03, 0xf0, 0x02, 0xf0, 0x00, 0x00, 0x00, 0x00 };
	// Same, 128x96.
	const uint8 VP9Key128x96[] = { 0x82, 0x49, 0x83, 0x42, 0x40, 0x07, 0xf0, 0x05, 0xf0, 0x00, 0x00, 0x00, 0x00 };
	// Same as the 64x48 key frame with color_range 1 (full range).
	const uint8 VP9Key64x48FullRange[] = { 0x82, 0x49, 0x83, 0x42, 0x50, 0x03, 0xf0, 0x02, 0xf0, 0x00, 0x00, 0x00, 0x00 };
	// VP9 profile 0 inter frame, shown, not error resilient.
	const uint8 VP9Inter[] = { 0x86, 0x00, 0x00, 0x00, 0x00, 0x00 };
	// VP9 key frame with a wrong frame sync code (49 00 42 instead of 49 83 42).
	const uint8 VP9BadSync[] = { 0x82, 0x49, 0x00, 0x42, 0x00, 0x00, 0x00, 0x00 };
	// VP9 frame_marker 0 instead of 2.
	const uint8 VP9BadMarker[] = { 0x02, 0x49, 0x83, 0x42, 0x40, 0x03, 0xf0, 0x02, 0xf0, 0x00, 0x00, 0x00, 0x00 };

	// 'colr' payload: 'nclx', primaries 9 (BT.2020), transfer 16 (PQ), matrix 9 (BT.2020 NCL), full_range_flag 0.
	const uint8 ColrNclx[] = { 'n', 'c', 'l', 'x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x00 };
	// 'colr' payload that ends after the colour primaries.
	const uint8 ColrTruncated[] = { 'n', 'c', 'l', 'x', 0x00, 0x09 };
	// 'mdcv' payload: three primaries (x,y), white point (x,y) as 16 bit values, max and min luminance as 32 bit values.
	const uint8 MdcvBox[] = { 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96, 0x08, 0xfc, 0x8a, 0x48, 0x39, 0x08, 0x3d, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32 };
	// 'mdcv' payload that ends after the first primary.
	const uint8 MdcvTruncated[] = { 0x21, 0x34, 0x9b, 0xaa };
	// 'clli' payload: MaxCLL 1000, MaxFALL 400.
	const uint8 ClliBox[] = { 0x03, 0xe8, 0x01, 0x90 };
	// 'clli' payload of one byte.
	const uint8 ClliTruncated[] = { 0x03 };
	// 'coll' payload, version 0, flags 0, MaxCLL 4000, MaxFALL 1200.
	const uint8 CollV0[] = { 0x00, 0x00, 0x00, 0x00, 0x0f, 0xa0, 0x04, 0xb0 };
	// 'coll' payload, version 1 (unknown layout).
	const uint8 CollV1[] = { 0x01, 0x00, 0x00, 0x00, 0x0f, 0xa0, 0x04, 0xb0 };

	template <SIZE_T N>
	TArray<uint8> ToArray(const uint8 (&InBytes)[N])
	{
		return TArray<uint8>(InBytes, (int32)N);
	}

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> MakeProcessor(bool bIsVP9, const TMap<uint32, TArray<uint8>>& InExtraBoxes = TMap<uint32, TArray<uint8>>())
	{
		Electra::FCodecTypeFormat Format;
		Format.FourCC = bIsVP9 ? ElectraDecodersUtil::Make4CC('v','p','0','9') : ElectraDecodersUtil::Make4CC('v','p','0','8');
		Format.ExtraBoxes = InExtraBoxes;
		TMap<FString, FVariant> DecoderParams;
		TMap<FString, FVariant> AdditionalParams;
		return FElectraDecoderBitstreamProcessorVPx::Create(DecoderParams, Format, AdditionalParams);
	}

	struct FProcessed
	{
		IElectraDecoderBitstreamProcessor::EProcessResult Result = IElectraDecoderBitstreamProcessor::EProcessResult::Error;
		EElectraDecoderFlags Flags = EElectraDecoderFlags::None;
	};

	// Runs one access unit through the processor. The flags start with the given value.
	template <SIZE_T N>
	FProcessed Process(IElectraDecoderBitstreamProcessor& InProcessor, const uint8 (&InBytes)[N], EElectraDecoderFlags InFlags = EElectraDecoderFlags::None)
	{
		FElectraDecoderInputAccessUnit AU;
		AU.Data = InBytes;
		AU.DataSize = (int64)N;
		AU.Flags = InFlags;
		TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe> BSI;
		TMap<FString, FVariant> Sideband;
		FProcessed Out;
		Out.Result = InProcessor.ProcessInputForDecoding(BSI, AU, Sideband);
		Out.Flags = AU.Flags;
		return Out;
	}

	TMap<FString, FVariant> GetProperties(IElectraDecoderBitstreamProcessor& InProcessor)
	{
		TMap<FString, FVariant> Properties;
		InProcessor.SetPropertiesOnOutput(Properties, nullptr);
		return Properties;
	}

	// Copies a property that holds the raw bytes of a struct into that struct. False if the property is missing or has the wrong size.
	template <typename T>
	bool GetStructProperty(const TMap<FString, FVariant>& InProperties, const TCHAR* InName, T& OutValue)
	{
		const FVariant* Value = InProperties.Find(InName);
		if (!Value || Value->GetType() != EVariantTypes::ByteArray)
		{
			return false;
		}
		const TArray<uint8> Bytes = Value->GetValue<TArray<uint8>>();
		if (Bytes.Num() != sizeof(T))
		{
			return false;
		}
		FMemory::Memcpy(&OutValue, Bytes.GetData(), sizeof(T));
		return true;
	}
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorVP8SyncFlagsTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.VP8FrameTagSetsSyncFlag", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorVP8SyncFlagsTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(false);
	if (!Processor.IsValid())
	{
		AddError(TEXT("The VPx bitstream processor could not be created"));
		return false;
	}

	// A key frame becomes a sync sample. A discardable flag from the container is removed and the unit is marked processed.
	FProcessed Key = Process(*Processor, VP8KeyFrame, EElectraDecoderFlags::IsDiscardable);
	TestTrue(TEXT("Key frame is accepted"), Key.Result == EProcessResult::Ok);
	TestTrue(TEXT("Key frame is a sync sample"), EnumHasAnyFlags(Key.Flags, EElectraDecoderFlags::IsSyncSample));
	TestFalse(TEXT("Discardable flag is cleared"), EnumHasAnyFlags(Key.Flags, EElectraDecoderFlags::IsDiscardable));
	TestTrue(TEXT("Unit is marked as processed"), EnumHasAnyFlags(Key.Flags, EElectraDecoderFlags::InputIsProcessed));

	// An inter frame that the container wrongly flagged as sync sample loses the flag.
	FProcessed Inter = Process(*Processor, VP8InterFrame, EElectraDecoderFlags::IsSyncSample);
	TestTrue(TEXT("Inter frame is accepted"), Inter.Result == EProcessResult::Ok);
	TestFalse(TEXT("Inter frame is not a sync sample"), EnumHasAnyFlags(Inter.Flags, EElectraDecoderFlags::IsSyncSample));

	// A unit that was already processed is passed through untouched, even with data that does not parse.
	const EElectraDecoderFlags DoneFlags = EElectraDecoderFlags::InputIsProcessed | EElectraDecoderFlags::IsDiscardable;
	FProcessed Again = Process(*Processor, VP8Experimental, DoneFlags);
	TestTrue(TEXT("Processed unit returns Ok"), Again.Result == EProcessResult::Ok);
	TestTrue(TEXT("Processed unit keeps its flags"), Again.Flags == DoneFlags);
	TestTrue(TEXT("No error is recorded"), Processor->GetLastError().IsEmpty());

	// Without colour boxes nothing is added to the output properties.
	TestEqual(TEXT("No output properties without colour boxes"), GetProperties(*Processor).Num(), 0);
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorVP8MalformedTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.VP8MalformedFrameRejected", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorVP8MalformedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;

	auto Check = [this](const TCHAR* InWhat, const FProcessed& InProcessed, IElectraDecoderBitstreamProcessor& InProcessor)
	{
		TestTrue(FString::Printf(TEXT("%s: result is Error"), InWhat), InProcessed.Result == EProcessResult::Error);
		TestTrue(FString::Printf(TEXT("%s: error names VP8"), InWhat), InProcessor.GetLastError().Contains(TEXT("VP8")));
	};
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(false);
		Check(TEXT("Experimental bit"), Process(*Processor, VP8Experimental), *Processor);
	}
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(false);
		Check(TEXT("Wrong start code"), Process(*Processor, VP8BadStartCode), *Processor);
	}
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(false);
		Check(TEXT("Truncated key frame"), Process(*Processor, VP8Truncated), *Processor);
		// The error message stays after Clear() and a later good frame is accepted again.
		Processor->Clear();
		TestFalse(TEXT("Clear keeps the last error"), Processor->GetLastError().IsEmpty());
		TestTrue(TEXT("Good key frame after an error is accepted"), Process(*Processor, VP8KeyFrame).Result == EProcessResult::Ok);
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorVP9CSDChangeTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.VP9KeyFrameFormatChangeSignalsCSD", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorVP9CSDChangeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true);
	if (!Processor.IsValid())
	{
		AddError(TEXT("The VPx bitstream processor could not be created"));
		return false;
	}

	FProcessed First = Process(*Processor, VP9Key64x48, EElectraDecoderFlags::IsDiscardable);
	TestTrue(TEXT("First key frame is Ok (nothing to compare with)"), First.Result == EProcessResult::Ok);
	TestTrue(TEXT("Key frame is a sync sample"), EnumHasAnyFlags(First.Flags, EElectraDecoderFlags::IsSyncSample));
	TestFalse(TEXT("Discardable flag is cleared"), EnumHasAnyFlags(First.Flags, EElectraDecoderFlags::IsDiscardable));

	TestTrue(TEXT("Same key frame again is Ok"), Process(*Processor, VP9Key64x48).Result == EProcessResult::Ok);

	FProcessed Inter = Process(*Processor, VP9Inter, EElectraDecoderFlags::IsSyncSample);
	TestTrue(TEXT("Inter frame is Ok"), Inter.Result == EProcessResult::Ok);
	TestFalse(TEXT("Inter frame is not a sync sample"), EnumHasAnyFlags(Inter.Flags, EElectraDecoderFlags::IsSyncSample));

	TestTrue(TEXT("Key frame with a new size signals a CSD change"), Process(*Processor, VP9Key128x96).Result == EProcessResult::CSDChanged);
	TestTrue(TEXT("Next key frame with the same size is Ok"), Process(*Processor, VP9Key128x96).Result == EProcessResult::Ok);
	TestTrue(TEXT("Key frame back to the first size signals a CSD change"), Process(*Processor, VP9Key64x48).Result == EProcessResult::CSDChanged);
	TestTrue(TEXT("Key frame with a new colour range signals a CSD change"), Process(*Processor, VP9Key64x48FullRange).Result == EProcessResult::CSDChanged);

	// Clear() forgets the previous key frame, so a different size is not reported as a change.
	Processor->Clear();
	TestTrue(TEXT("First key frame after Clear is Ok"), Process(*Processor, VP9Key128x96).Result == EProcessResult::Ok);
	TestTrue(TEXT("No error is recorded"), Processor->GetLastError().IsEmpty());
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorVP9MalformedTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.VP9MalformedFrameRejected", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorVP9MalformedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using EProcessResult = IElectraDecoderBitstreamProcessor::EProcessResult;
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true);
		TestTrue(TEXT("Wrong frame marker: Error"), Process(*Processor, VP9BadMarker).Result == EProcessResult::Error);
		TestTrue(TEXT("Wrong frame marker: error names VP9"), Processor->GetLastError().Contains(TEXT("VP9")));
	}
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true);
		TestTrue(TEXT("Wrong sync code: Error"), Process(*Processor, VP9BadSync).Result == EProcessResult::Error);
		TestTrue(TEXT("Wrong sync code: error names VP9"), Processor->GetLastError().Contains(TEXT("VP9")));
	}
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true);
		FElectraDecoderInputAccessUnit Empty;
		TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe> BSI;
		TMap<FString, FVariant> Sideband;
		TestTrue(TEXT("Empty access unit: Error"), Processor->ProcessInputForDecoding(BSI, Empty, Sideband) == EProcessResult::Error);
		TestTrue(TEXT("Empty access unit: error names VP9"), Processor->GetLastError().Contains(TEXT("VP9")));
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorColourBoxesTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.ColourBoxesReportedOncePerClear", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorColourBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using namespace ElectraDecodersUtil;
	TMap<uint32, TArray<uint8>> Boxes;
	Boxes.Add(Make4CC('c','o','l','r'), ToArray(ColrNclx));
	Boxes.Add(Make4CC('m','d','c','v'), ToArray(MdcvBox));
	Boxes.Add(Make4CC('c','l','l','i'), ToArray(ClliBox));
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true, Boxes);
	TestTrue(TEXT("Valid boxes record no error"), Processor->GetLastError().IsEmpty());

	TMap<FString, FVariant> First = GetProperties(*Processor);
	TestEqual(TEXT("Three colour properties on the first output"), First.Num(), 3);

	MPEG::FCommonColorimetry Colorimetry;
	if (TestTrue(TEXT("Colorimetry property present"), GetStructProperty(First, IElectraDecoderBitstreamProcessorInfo::CommonColorimetry, Colorimetry)))
	{
		TestEqual(TEXT("colour_primaries"), (int32)Colorimetry.colour_primaries, 9);
		TestEqual(TEXT("transfer_characteristics"), (int32)Colorimetry.transfer_characteristics, 16);
		TestEqual(TEXT("matrix_coeffs"), (int32)Colorimetry.matrix_coeffs, 9);
		TestEqual(TEXT("video_full_range_flag"), (int32)Colorimetry.video_full_range_flag, 0);
	}
	MPEG::FSEImastering_display_colour_volume MDCV;
	if (TestTrue(TEXT("Mastering display property present"), GetStructProperty(First, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume, MDCV)))
	{
		// The 'mdcv' box lists the primaries in the same order as the SEI message; they are copied in that order.
		TestEqual(TEXT("First primary x"), (int32)MDCV.display_primaries_x[0], 0x2134);
		TestEqual(TEXT("First primary y"), (int32)MDCV.display_primaries_y[0], 0x9baa);
		TestEqual(TEXT("White point x"), (int32)MDCV.white_point_x, 0x3d13);
		TestEqual(TEXT("White point y"), (int32)MDCV.white_point_y, 0x4042);
		TestEqual(TEXT("Max luminance"), (int64)MDCV.max_display_mastering_luminance, (int64)10000000);
		TestEqual(TEXT("Min luminance"), (int64)MDCV.min_display_mastering_luminance, (int64)50);
	}
	MPEG::FSEIcontent_light_level_info CLLI;
	if (TestTrue(TEXT("Content light level property present"), GetStructProperty(First, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo, CLLI)))
	{
		TestEqual(TEXT("MaxCLL"), (int32)CLLI.max_content_light_level, 1000);
		TestEqual(TEXT("MaxFALL"), (int32)CLLI.max_pic_average_light_level, 400);
	}

	TestEqual(TEXT("Nothing is repeated on the next output"), GetProperties(*Processor).Num(), 0);

	// Clear() keeps the parsed values but sends them again on the next output.
	Processor->Clear();
	TMap<FString, FVariant> AfterClear = GetProperties(*Processor);
	TestEqual(TEXT("All three properties are sent again after Clear"), AfterClear.Num(), 3);
	TestTrue(TEXT("Colorimetry is the same after Clear"), AfterClear.Contains(IElectraDecoderBitstreamProcessorInfo::CommonColorimetry));
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorCollBoxTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.CollBoxVersion0GivesLightLevel", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorCollBoxTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using namespace ElectraDecodersUtil;
	{
		TMap<uint32, TArray<uint8>> Boxes;
		Boxes.Add(Make4CC('c','o','l','l'), ToArray(CollV0));
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true, Boxes);
		TMap<FString, FVariant> Properties = GetProperties(*Processor);
		TestEqual(TEXT("coll v0: only the light level property"), Properties.Num(), 1);
		MPEG::FSEIcontent_light_level_info CLLI;
		if (TestTrue(TEXT("coll v0: light level present"), GetStructProperty(Properties, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo, CLLI)))
		{
			TestEqual(TEXT("coll v0: MaxCLL"), (int32)CLLI.max_content_light_level, 4000);
			TestEqual(TEXT("coll v0: MaxFALL"), (int32)CLLI.max_pic_average_light_level, 1200);
		}
	}
	{
		TMap<uint32, TArray<uint8>> Boxes;
		Boxes.Add(Make4CC('c','o','l','l'), ToArray(CollV1));
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(false, Boxes);
		TestEqual(TEXT("coll v1 is ignored"), GetProperties(*Processor).Num(), 0);
		TestTrue(TEXT("coll v1 records no error"), Processor->GetLastError().IsEmpty());
	}
	{
		// With both boxes the 'clli' box is applied last and wins.
		TMap<uint32, TArray<uint8>> Boxes;
		Boxes.Add(Make4CC('c','o','l','l'), ToArray(CollV0));
		Boxes.Add(Make4CC('c','l','l','i'), ToArray(ClliBox));
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true, Boxes);
		MPEG::FSEIcontent_light_level_info CLLI;
		if (TestTrue(TEXT("coll + clli: light level present"), GetStructProperty(GetProperties(*Processor), IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo, CLLI)))
		{
			TestEqual(TEXT("coll + clli: MaxCLL from clli"), (int32)CLLI.max_content_light_level, 1000);
			TestEqual(TEXT("coll + clli: MaxFALL from clli"), (int32)CLLI.max_pic_average_light_level, 400);
		}
	}
	return true;
}


IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVPxProcessorBadColourBoxesTest, "Media.ElectraCodecs.Contract.VPxBitstreamProcessor.MalformedColourBoxesReportError", ElectraBitstreamProcessorVPxTests::TestFlags)
bool FElectraVPxProcessorBadColourBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorVPxTests;
	using namespace ElectraDecodersUtil;

	auto CheckRejected = [this](const TCHAR* InWhat, uint32 InBoxType, const TArray<uint8>& InPayload, const TCHAR* InExpectedErrorPart)
	{
		TMap<uint32, TArray<uint8>> Boxes;
		Boxes.Add(InBoxType, InPayload);
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(true, Boxes);
		TestEqual(FString::Printf(TEXT("%s: no output property"), InWhat), GetProperties(*Processor).Num(), 0);
		if (InExpectedErrorPart)
		{
			TestTrue(FString::Printf(TEXT("%s: error names the box"), InWhat), Processor->GetLastError().Contains(InExpectedErrorPart));
		}
		else
		{
			TestTrue(FString::Printf(TEXT("%s: no error"), InWhat), Processor->GetLastError().IsEmpty());
		}
		// The bitstream itself is still processed normally.
		TestTrue(FString::Printf(TEXT("%s: frames still accepted"), InWhat), Process(*Processor, VP9Key64x48).Result == IElectraDecoderBitstreamProcessor::EProcessResult::Ok);
	};
	CheckRejected(TEXT("Truncated colr"), Make4CC('c','o','l','r'), ToArray(ColrTruncated), TEXT("colr"));
	CheckRejected(TEXT("Truncated mdcv"), Make4CC('m','d','c','v'), ToArray(MdcvTruncated), TEXT("mdcv"));
	CheckRejected(TEXT("Truncated clli"), Make4CC('c','l','l','i'), ToArray(ClliTruncated), TEXT("clli"));
	// Empty boxes are treated as absent.
	CheckRejected(TEXT("Empty colr"), Make4CC('c','o','l','r'), TArray<uint8>(), nullptr);
	CheckRejected(TEXT("Empty mdcv"), Make4CC('m','d','c','v'), TArray<uint8>(), nullptr);
	CheckRejected(TEXT("Empty clli"), Make4CC('c','l','l','i'), TArray<uint8>(), nullptr);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
