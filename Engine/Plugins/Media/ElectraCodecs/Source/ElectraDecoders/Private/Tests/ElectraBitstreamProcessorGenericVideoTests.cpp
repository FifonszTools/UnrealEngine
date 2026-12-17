// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "CodecTypeFormat.h"
#include "IElectraDecoder.h"
#include "IElectraDecoderFeaturesAndOptions.h"
#include "ElectraDecodersUtils.h"
#include "Utils/ElectraBitstreamProcessorGenericVideo.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Tests for the generic video bitstream processor. It takes the ISOBMFF colour boxes ('colr', 'mdcv', 'clli', 'coll')
	from the codec format, parses them once at construction and hands the results to the decoder output properties
	once, until Clear() is called. Fixtures are hand-made box payloads (ISO/IEC 14496-12 'colr' nclx, ISO/IEC 23001-8 /
	CTA-861.3 'mdcv' and 'clli', the version 0 'coll' full box). No decoder is created and nothing is decoded.
*/
namespace ElectraBitstreamProcessorGenericVideoTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	// 'colr' payload, type nclx: BT.2020 primaries (9), PQ transfer (16), BT.2020 NCL matrix (9), limited range.
	const TArray<uint8> ColrNclx = { 'n', 'c', 'l', 'x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x00 };
	// 'mdcv' payload: three primaries (x, y), white point (15635, 16450), max luminance 10000000, min luminance 50.
	const TArray<uint8> Mdcv = { 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96, 0x08, 0xfc, 0x8a, 0x48, 0x39, 0x08, 0x3d, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32 };
	// 'clli' payload: MaxCLL 1000, MaxFALL 400.
	const TArray<uint8> Clli = { 0x03, 0xe8, 0x01, 0x90 };
	// 'coll' payload, version 0, flags 0: MaxCLL 600, MaxFALL 200.
	const TArray<uint8> CollV0 = { 0x00, 0x00, 0x00, 0x00, 0x02, 0x58, 0x00, 0xc8 };

	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> MakeProcessor(const TMap<uint32, TArray<uint8>>& InBoxes)
	{
		Electra::FCodecTypeFormat Format;
		Format.ExtraBoxes = InBoxes;
		return FElectraDecoderBitstreamProcessorGenericVideo::Create(TMap<FString, FVariant>(), Format, TMap<FString, FVariant>());
	}

	TMap<FString, FVariant> GetOutputProperties(const TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe>& InProcessor)
	{
		TMap<FString, FVariant> Props;
		InProcessor->SetPropertiesOnOutput(Props, nullptr);
		return Props;
	}

	// Copies the byte array property into the structure. Returns false when it is missing or has the wrong size.
	template <typename T>
	bool GetStructProperty(T& OutValue, const TMap<FString, FVariant>& InProps, const TCHAR* InName)
	{
		const FVariant* Value = InProps.Find(InName);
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraGenericVideoBSPNoBoxesTest, "Media.ElectraCodecs.Contract.GenericVideoProcessor.NoColourBoxesAddNoPropertiesAndMarkInputProcessed", ElectraBitstreamProcessorGenericVideoTests::TestFlags)
bool FElectraGenericVideoBSPNoBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorGenericVideoTests;
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({});

	// Output properties that are already set must be kept, and nothing must be added without colour boxes.
	TMap<FString, FVariant> Props;
	Props.Emplace(TEXT("existing"), FVariant(int32(7)));
	Processor->SetPropertiesOnOutput(Props, nullptr);
	TestEqual(TEXT("Only the existing property is present"), Props.Num(), 1);
	TestTrue(TEXT("Existing property keeps its value"), Props.Contains(TEXT("existing")) && Props[TEXT("existing")].GetValue<int32>() == 7);
	TestTrue(TEXT("No error without boxes"), Processor->GetLastError().IsEmpty());

	// The access unit is passed through: data is not touched, existing flags stay, and the input is marked as processed.
	const uint8 Payload[4] = { 0x00, 0x00, 0x01, 0x65 };
	FElectraDecoderInputAccessUnit AU;
	AU.Data = Payload;
	AU.DataSize = sizeof(Payload);
	AU.Flags = EElectraDecoderFlags::IsSyncSample;
	TSharedPtr<IElectraDecoderBitstreamInfo, ESPMode::ThreadSafe> BSI;
	const IElectraDecoderBitstreamProcessor::EProcessResult Result = Processor->ProcessInputForDecoding(BSI, AU, TMap<FString, FVariant>());
	TestTrue(TEXT("Processing returns Ok"), Result == IElectraDecoderBitstreamProcessor::EProcessResult::Ok);
	TestTrue(TEXT("Input is flagged as processed"), EnumHasAnyFlags(AU.Flags, EElectraDecoderFlags::InputIsProcessed));
	TestTrue(TEXT("Sync sample flag is kept"), EnumHasAnyFlags(AU.Flags, EElectraDecoderFlags::IsSyncSample));
	TestTrue(TEXT("No other flag is set"), (AU.Flags & ~(EElectraDecoderFlags::InputIsProcessed | EElectraDecoderFlags::IsSyncSample)) == EElectraDecoderFlags::None);
	TestTrue(TEXT("Data pointer is unchanged"), AU.Data == Payload);
	TestEqual(TEXT("Data size is unchanged"), AU.DataSize, (int64)sizeof(Payload));
	TestFalse(TEXT("No bitstream info is produced"), BSI.IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraGenericVideoBSPColourOnceTest, "Media.ElectraCodecs.Contract.GenericVideoProcessor.ColourBoxesAreReportedOnceUntilClear", ElectraBitstreamProcessorGenericVideoTests::TestFlags)
bool FElectraGenericVideoBSPColourOnceTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorGenericVideoTests;
	using namespace ElectraDecodersUtil::MPEG;
	TMap<uint32, TArray<uint8>> Boxes;
	Boxes.Emplace(ElectraDecodersUtil::Make4CC('c', 'o', 'l', 'r'), ColrNclx);
	Boxes.Emplace(ElectraDecodersUtil::Make4CC('m', 'd', 'c', 'v'), Mdcv);
	Boxes.Emplace(ElectraDecodersUtil::Make4CC('c', 'l', 'l', 'i'), Clli);
	TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor(Boxes);
	TestTrue(TEXT("No error with valid boxes"), Processor->GetLastError().IsEmpty());

	FSEImastering_display_colour_volume ExpectedMDCV;
	TestTrue(TEXT("Reference mdcv parse succeeds"), ParseFromMDCVBox(ExpectedMDCV, Mdcv));

	// Runs the checks of one output pass that must carry all three values.
	auto CheckAllPresent = [&](const TCHAR* InPass, const TMap<FString, FVariant>& InProps)
	{
		TestEqual(FString::Printf(TEXT("%s: three properties"), InPass), InProps.Num(), 3);
		FCommonColorimetry Colorimetry;
		if (TestTrue(FString::Printf(TEXT("%s: colorimetry present with structure size"), InPass), GetStructProperty(Colorimetry, InProps, IElectraDecoderBitstreamProcessorInfo::CommonColorimetry)))
		{
			TestEqual(FString::Printf(TEXT("%s: colour_primaries"), InPass), (int32)Colorimetry.colour_primaries, 9);
			TestEqual(FString::Printf(TEXT("%s: transfer_characteristics"), InPass), (int32)Colorimetry.transfer_characteristics, 16);
			TestEqual(FString::Printf(TEXT("%s: matrix_coeffs"), InPass), (int32)Colorimetry.matrix_coeffs, 9);
			TestEqual(FString::Printf(TEXT("%s: video_full_range_flag"), InPass), (int32)Colorimetry.video_full_range_flag, 0);
		}
		FSEImastering_display_colour_volume MDCV;
		if (TestTrue(FString::Printf(TEXT("%s: mdcv present with structure size"), InPass), GetStructProperty(MDCV, InProps, IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume)))
		{
			TestEqual(FString::Printf(TEXT("%s: white_point_x"), InPass), (int32)MDCV.white_point_x, 15635);
			TestEqual(FString::Printf(TEXT("%s: white_point_y"), InPass), (int32)MDCV.white_point_y, 16450);
			TestEqual(FString::Printf(TEXT("%s: max luminance"), InPass), MDCV.max_display_mastering_luminance, 10000000u);
			TestEqual(FString::Printf(TEXT("%s: min luminance"), InPass), MDCV.min_display_mastering_luminance, 50u);
			TestTrue(FString::Printf(TEXT("%s: mdcv equals the box parser result"), InPass), MDCV == ExpectedMDCV);
		}
		FSEIcontent_light_level_info CLLI;
		if (TestTrue(FString::Printf(TEXT("%s: clli present with structure size"), InPass), GetStructProperty(CLLI, InProps, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo)))
		{
			TestEqual(FString::Printf(TEXT("%s: MaxCLL"), InPass), (int32)CLLI.max_content_light_level, 1000);
			TestEqual(FString::Printf(TEXT("%s: MaxFALL"), InPass), (int32)CLLI.max_pic_average_light_level, 400);
		}
	};

	CheckAllPresent(TEXT("first output"), GetOutputProperties(Processor));
	TestEqual(TEXT("Second output adds nothing"), GetOutputProperties(Processor).Num(), 0);

	// Clear() only resets the sent flags; the parsed values stay and are reported again.
	Processor->Clear();
	CheckAllPresent(TEXT("output after Clear"), GetOutputProperties(Processor));
	TestEqual(TEXT("Output after the repeat adds nothing"), GetOutputProperties(Processor).Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraGenericVideoBSPCollTest, "Media.ElectraCodecs.Contract.GenericVideoProcessor.CollBoxVersionZeroSuppliesLightLevelAndClliWins", ElectraBitstreamProcessorGenericVideoTests::TestFlags)
bool FElectraGenericVideoBSPCollTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorGenericVideoTests;
	using namespace ElectraDecodersUtil::MPEG;
	const uint32 CollType = ElectraDecodersUtil::Make4CC('c', 'o', 'l', 'l');
	const uint32 ClliType = ElectraDecodersUtil::Make4CC('c', 'l', 'l', 'i');

	// A version 0 'coll' box carries the 'clli' payload after its 4 byte version and flags.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({ { CollType, CollV0 } });
		const TMap<FString, FVariant> Props = GetOutputProperties(Processor);
		FSEIcontent_light_level_info CLLI;
		if (TestTrue(TEXT("coll v0: clli present"), GetStructProperty(CLLI, Props, IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo)))
		{
			TestEqual(TEXT("coll v0: MaxCLL"), (int32)CLLI.max_content_light_level, 600);
			TestEqual(TEXT("coll v0: MaxFALL"), (int32)CLLI.max_pic_average_light_level, 200);
		}
		TestEqual(TEXT("coll v0: only the light level is reported"), Props.Num(), 1);
		TestTrue(TEXT("coll v0: no error"), Processor->GetLastError().IsEmpty());
	}

	// When both boxes are present the 'clli' box is applied last and its values are reported.
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({ { CollType, CollV0 }, { ClliType, Clli } });
		FSEIcontent_light_level_info CLLI;
		if (TestTrue(TEXT("coll and clli: clli present"), GetStructProperty(CLLI, GetOutputProperties(Processor), IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo)))
		{
			TestEqual(TEXT("coll and clli: MaxCLL from clli"), (int32)CLLI.max_content_light_level, 1000);
			TestEqual(TEXT("coll and clli: MaxFALL from clli"), (int32)CLLI.max_pic_average_light_level, 400);
		}
	}

	// Unknown 'coll' versions, a 'coll' box without payload and empty boxes are ignored without an error.
	TArray<uint8> CollV1 = CollV0;
	CollV1[0] = 1;
	const TArray<uint8> CollHeaderOnly = { 0x00, 0x00, 0x00, 0x00 };
	const TArray<uint8> Empty;
	struct FIgnoredCase
	{
		const TCHAR* Name;
		uint32 Type;
		TArray<uint8> Box;
	};
	const FIgnoredCase IgnoredCases[] =
	{
		{ TEXT("coll version 1"), CollType, CollV1 },
		{ TEXT("coll header only"), CollType, CollHeaderOnly },
		{ TEXT("empty colr"), ElectraDecodersUtil::Make4CC('c', 'o', 'l', 'r'), Empty },
		{ TEXT("empty mdcv"), ElectraDecodersUtil::Make4CC('m', 'd', 'c', 'v'), Empty },
		{ TEXT("empty clli"), ClliType, Empty },
	};
	for (const FIgnoredCase& Case : IgnoredCases)
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({ { Case.Type, Case.Box } });
		TestEqual(FString::Printf(TEXT("%s: nothing reported"), Case.Name), GetOutputProperties(Processor).Num(), 0);
		TestTrue(FString::Printf(TEXT("%s: no error"), Case.Name), Processor->GetLastError().IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraGenericVideoBSPMalformedTest, "Media.ElectraCodecs.Contract.GenericVideoProcessor.MalformedBoxesSetErrorAndAreNotReported", ElectraBitstreamProcessorGenericVideoTests::TestFlags)
bool FElectraGenericVideoBSPMalformedTest::RunTest(const FString& Parameters)
{
	using namespace ElectraBitstreamProcessorGenericVideoTests;
	const uint32 ColrType = ElectraDecodersUtil::Make4CC('c', 'o', 'l', 'r');
	const uint32 MdcvType = ElectraDecodersUtil::Make4CC('m', 'd', 'c', 'v');
	const uint32 CollType = ElectraDecodersUtil::Make4CC('c', 'o', 'l', 'l');
	const uint32 ClliType = ElectraDecodersUtil::Make4CC('c', 'l', 'l', 'i');

	struct FMalformedCase
	{
		const TCHAR* Name;
		uint32 Type;
		TArray<uint8> Box;
		const TCHAR* ErrorBoxName;
		const TCHAR* PropertyName;
	};
	const FMalformedCase Cases[] =
	{
		// ICC profiles are not parsed.
		{ TEXT("colr rICC"), ColrType, { 'r', 'I', 'C', 'C', 0x00, 0x00, 0x00, 0x00 }, TEXT("`colr`"), IElectraDecoderBitstreamProcessorInfo::CommonColorimetry },
		// nclx without the full range byte.
		{ TEXT("colr nclx truncated"), ColrType, { 'n', 'c', 'l', 'x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09 }, TEXT("`colr`"), IElectraDecoderBitstreamProcessorInfo::CommonColorimetry },
		// Only the first primary and part of the second.
		{ TEXT("mdcv truncated"), MdcvType, { 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96 }, TEXT("`mdcv`"), IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume },
		// Only MaxCLL, no MaxFALL.
		{ TEXT("clli truncated"), ClliType, { 0x03, 0xe8 }, TEXT("`clli`"), IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo },
		// Version 0 'coll' with a single payload byte.
		{ TEXT("coll truncated"), CollType, { 0x00, 0x00, 0x00, 0x00, 0x03 }, TEXT("`clli`"), IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo },
	};
	for (const FMalformedCase& Case : Cases)
	{
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({ { Case.Type, Case.Box } });
		const FString Error = Processor->GetLastError();
		TestTrue(FString::Printf(TEXT("%s: error names the %s box (got '%s')"), Case.Name, Case.ErrorBoxName, *Error), Error.Contains(Case.ErrorBoxName));
		const TMap<FString, FVariant> Props = GetOutputProperties(Processor);
		TestFalse(FString::Printf(TEXT("%s: property is not reported"), Case.Name), Props.Contains(Case.PropertyName));
		TestEqual(FString::Printf(TEXT("%s: nothing reported"), Case.Name), Props.Num(), 0);
		// Clear() must keep the error message.
		Processor->Clear();
		TestEqual(FString::Printf(TEXT("%s: error survives Clear"), Case.Name), Processor->GetLastError(), Error);
	}

	// A malformed box does not stop a valid box of another kind from being reported.
	{
		const TArray<uint8> MdcvTooShort = { 0x21, 0x34 };
		TSharedPtr<IElectraDecoderBitstreamProcessor, ESPMode::ThreadSafe> Processor = MakeProcessor({ { MdcvType, MdcvTooShort }, { ClliType, Clli } });
		const TMap<FString, FVariant> Props = GetOutputProperties(Processor);
		TestTrue(TEXT("mixed: clli is reported"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::SeiContentLightLeveInfo));
		TestFalse(TEXT("mixed: mdcv is not reported"), Props.Contains(IElectraDecoderBitstreamProcessorInfo::SeiMasteringDisplayColorVolume));
		TestTrue(TEXT("mixed: error names the mdcv box"), Processor->GetLastError().Contains(TEXT("`mdcv`")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
