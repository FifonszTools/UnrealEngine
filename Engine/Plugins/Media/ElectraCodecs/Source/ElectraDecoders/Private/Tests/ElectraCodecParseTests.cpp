// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "CodecTypeFormat.h"
#include "ParameterDictionary.h"
#include "MediaDecoderOutput.h"
#include "MediaVideoDecoderOutput.h"
#include "IElectraDecoderOutputAudio.h"
#include "Utils/ElectraCodecFormatUtils.h"
#include "Utils/VideoDecoderHelpers.h"
#include "Utils/AudioChannelMapper.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H264.h"
#include "Utils/MPEG/ElectraUtilsMPEGVideo_H265.h"
#include "Utils/Google/ElectraUtilsVPxVideo.h"

#if WITH_DEV_AUTOMATION_TESTS

/*
	Parse-only tests for the Electra codec helpers: codec string (RFC 6381) and MIME type parsing, codec format
	setup from sample description boxes, SEI message extraction, HDR metadata boxes, colorimetry / HDR type
	decisions, the audio channel mapper and the VP8 / VP9 frame headers.
	All fixtures are small byte strings written by hand from the specifications. Nothing is decoded.
*/
namespace ElectraCodecParseTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	using FFormat = Electra::FCodecTypeFormat;

	constexpr uint32 Make4CC(uint8 A, uint8 B, uint8 C, uint8 D)
	{
		return ((uint32)A << 24) | ((uint32)B << 16) | ((uint32)C << 8) | (uint32)D;
	}

	void Append(TArray<uint8>& Out, std::initializer_list<uint8> Bytes)
	{
		Out.Append(Bytes.begin(), (int32)Bytes.size());
	}
	void Append(TArray<uint8>& Out, const uint8* Data, int32 Num)
	{
		Out.Append(Data, Num);
	}
	void AppendLen16(TArray<uint8>& Out, const uint8* Data, int32 Num)
	{
		Out.Add((uint8)(Num >> 8));
		Out.Add((uint8)(Num & 255));
		Out.Append(Data, Num);
	}
	void AppendBE32(TArray<uint8>& Out, uint32 Value)
	{
		Out.Add((uint8)(Value >> 24));
		Out.Add((uint8)((Value >> 16) & 255));
		Out.Add((uint8)((Value >> 8) & 255));
		Out.Add((uint8)(Value & 255));
	}
	void AppendStartCode(TArray<uint8>& Out, const uint8* Data, int32 Num)
	{
		Append(Out, { 0x00, 0x00, 0x00, 0x01 });
		Out.Append(Data, Num);
	}

	// H.264 High profile, level 4.0, 1920x1088 coded with 8 lines bottom crop, VUI timing 60000/1001 (field rate).
	const uint8 SPS_High1080p[] = { 0x67, 0x64, 0x00, 0x28, 0xac, 0xd9, 0x40, 0x78, 0x02, 0x27, 0xe5, 0xc0, 0x5a, 0x80, 0x80, 0x80, 0xa0, 0x00, 0x00, 0x7d, 0x20, 0x00, 0x1d, 0x4c, 0x11, 0xe3, 0x86, 0x32, 0xc0 };
	const uint8 PPS_High[] = { 0x68, 0xeb, 0xe3, 0xcb, 0x22, 0xc0 };
	// H.264 constrained baseline (constraint_set0 and set1), level 3.0, 640x368 coded with 8 lines bottom crop.
	const uint8 SPS_Baseline640[] = { 0x67, 0x42, 0xc0, 0x1e, 0xec, 0xa0, 0x50, 0x17, 0xfc, 0xa8 };
	const uint8 PPS_Baseline[] = { 0x68, 0xce, 0x3c, 0x80 };

	// H.265 Main, level 4.0, 1920x1088 coded with an 8 line conformance window, VUI timing 60000/1001.
	const uint8 VPS_Main[] = { 0x40, 0x01, 0x0c, 0x01, 0xff, 0xff, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0x95, 0xc0, 0x90 };
	const uint8 SPS_Main[] = { 0x42, 0x01, 0x01, 0x01, 0x60, 0x00, 0x00, 0x03, 0x00, 0x90, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00, 0x78, 0xa0, 0x03, 0xc0, 0x80, 0x11, 0x07, 0xcb, 0x96, 0x57, 0x92, 0x4d, 0xaf, 0x01, 0x6a, 0x02, 0x02, 0x02, 0x08, 0x00, 0x00, 0x1f, 0x48, 0x00, 0x07, 0x53, 0x00, 0x40 };
	const uint8 PPS_Main[] = { 0x44, 0x01, 0xc1, 0x72, 0xb4, 0x62, 0x40 };

	// AV1 sequence header OBU with size field, 1920x1080.
	const uint8 AV1_SequenceHeaderOBU[] = { 0x0a, 0x0e, 0x00, 0x00, 0x00, 0x42, 0xab, 0xbf, 0xc3, 0x73, 0xff, 0xe7, 0x42, 0x44, 0x02, 0x41 };

	// ES_Descriptor (ISO/IEC 14496-1 7.2.6.5), MPEG-4 audio, 128 kbps, AudioSpecificConfig AAC-LC 44.1 kHz stereo.
	const uint8 Esds_AACLC[] = { 0x03, 0x19, 0x00, 0x01, 0x00, 0x04, 0x11, 0x40, 0x15, 0x00, 0x18, 0x00, 0x00, 0x01, 0xf4, 0x00, 0x00, 0x01, 0xf4, 0x00, 0x05, 0x02, 0x12, 0x10, 0x06, 0x01, 0x02 };

	TArray<uint8> MakeAvcC(const uint8* SPS, int32 SPSLen, const uint8* PPS, int32 PPSLen, bool bWithHighProfileFields)
	{
		TArray<uint8> R;
		Append(R, { 0x01, SPS[1], SPS[2], SPS[3], 0xff, 0xe1 });
		AppendLen16(R, SPS, SPSLen);
		Append(R, { 0x01 });
		AppendLen16(R, PPS, PPSLen);
		if (bWithHighProfileFields)
		{
			Append(R, { 0xfd, 0xf8, 0xf8, 0x00 });
		}
		return R;
	}

	TArray<uint8> MakeHvcC()
	{
		TArray<uint8> R;
		Append(R, { 0x01, 0x01, 0x60, 0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0xf0, 0x00, 0xfc, 0xfd, 0xf8, 0xf8, 0x00, 0x00, 0x0f, 0x03 });
		Append(R, { 0xa0, 0x00, 0x01 });
		AppendLen16(R, VPS_Main, sizeof(VPS_Main));
		Append(R, { 0xa1, 0x00, 0x01 });
		AppendLen16(R, SPS_Main, sizeof(SPS_Main));
		Append(R, { 0xa2, 0x00, 0x01 });
		AppendLen16(R, PPS_Main, sizeof(PPS_Main));
		return R;
	}

	// Full box payload: 4 bytes version and flags followed by the given data.
	TArray<uint8> FullBox(const uint8* Data, int32 Num)
	{
		TArray<uint8> R;
		Append(R, { 0x00, 0x00, 0x00, 0x00 });
		R.Append(Data, Num);
		return R;
	}

	// A complete ISO/IEC 14496-12 box (size, type, payload).
	TArray<uint8> MakeBox(uint32 InType, const TArray<uint8>& InPayload)
	{
		TArray<uint8> R;
		AppendBE32(R, (uint32)(8 + InPayload.Num()));
		AppendBE32(R, InType);
		R.Append(InPayload);
		return R;
	}

	bool Setup(FFormat& InOut)
	{
		return FElectraCodecFormatUtilsModularFeature::SetupCodecTypeFormat(InOut);
	}

	bool SetupFromRFC(FFormat& Out, const TCHAR* InRFC)
	{
		Out = FFormat();
		Out.RFC6381 = InRFC;
		return Setup(Out);
	}

	const FFormat::FVideo* Video(const FFormat& In)
	{
		return In.Properties.IsType<FFormat::FVideo>() ? &In.Properties.Get<FFormat::FVideo>() : nullptr;
	}
	const FFormat::FAudio* Audio(const FFormat& In)
	{
		return In.Properties.IsType<FFormat::FAudio>() ? &In.Properties.Get<FFormat::FAudio>() : nullptr;
	}
	const FFormat::FAudio::FMPEGObjectType* AudioObjectType(const FFormat& In)
	{
		const FFormat::FAudio* Aud = Audio(In);
		return Aud && Aud->ObjectType.IsType<FFormat::FAudio::FMPEGObjectType>() ? &Aud->ObjectType.Get<FFormat::FAudio::FMPEGObjectType>() : nullptr;
	}

	/*
		SEI rbsp (ISO/IEC 23008-2 7.3.5, D.2.1) with three messages and rbsp trailing bits, as an encoder writes it
		(with emulation prevention): mastering display colour volume (137, primaries in G,B,R order, BT.2020,
		1000 / 0.005 cd/m2), content light level (144, MaxCLL 1000, MaxFALL 400), alternative transfer (147, HLG).
		The min luminance 0x00000032 follows 0x80 so the encoder inserts 0x03 after the first two zero bytes.
	*/
	const uint8 SEI_HDR[] = {
		0x89, 0x18,
			0x21, 0x34, 0x9b, 0xaa,		// G x=8500 y=39850
			0x19, 0x96, 0x08, 0xfc,		// B x=6550 y=2300
			0x8a, 0x48, 0x39, 0x08,		// R x=35400 y=14600
			0x3d, 0x13, 0x40, 0x42,		// white x=15635 y=16450
			0x00, 0x98, 0x96, 0x80,		// max 10000000
			0x00, 0x00, 0x03, 0x00, 0x32,	// min 50 with emulation prevention byte
		0x90, 0x04, 0x03, 0xe8, 0x01, 0x90,
		0x93, 0x01, 0x12,
		0x80 };
}

namespace ElectraCodecParseTests
{

/* ---------------------------------------------------------------- Codec strings (RFC 6381) ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringAvcTest, "Media.ElectraCodecs.Contract.CodecString.AvcProfileLevel", TestFlags)
bool FElectraCodecStringAvcTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-15 Annex E: avc1.PPCCLL with profile_idc, constraint flags and level_idc in hex.
	FFormat F;
	TestTrue(TEXT("avc1.640028 accepted"), SetupFromRFC(F, TEXT("avc1.640028")));
	TestTrue(TEXT("Type is video"), F.Type == FFormat::EType::Video);
	TestEqual(TEXT("FourCC avc1"), F.FourCC, Make4CC('a','v','c','1'));
	TestEqual(TEXT("Default MIME type"), F.MimeType, FString(TEXT("video/H264")));
	TestTrue(TEXT("Delta frames"), F.KeyframeMode == FFormat::EKeyframeMode::DeltaFrames);
	TestTrue(TEXT("Human readable info names AVC"), F.HumanReadableFormatInfo.StartsWith(TEXT("AVC, ")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Profile 100"), V->Profile.Profile, 100u);
		TestEqual(TEXT("Level 40"), V->Profile.Level, 40u);
		TestEqual(TEXT("No constraint flags"), V->Profile.Constraints, (uint64)0);
	}
	else
	{
		AddError(TEXT("No video properties"));
	}

	TestTrue(TEXT("avc3.42E01E accepted"), SetupFromRFC(F, TEXT("avc3.42E01E")));
	TestEqual(TEXT("FourCC avc3"), F.FourCC, Make4CC('a','v','c','3'));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Baseline profile"), V->Profile.Profile, 66u);
		TestEqual(TEXT("Constraint flags 0xE0"), V->Profile.Constraints, (uint64)0xe0);
		TestEqual(TEXT("Level 30"), V->Profile.Level, 30u);
	}

	// Legacy decimal form avc1.<profile>.<level> still seen in older playlists.
	TestTrue(TEXT("Legacy avc1.66.30 accepted"), SetupFromRFC(F, TEXT("avc1.66.30")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Legacy profile"), V->Profile.Profile, 66u);
		TestEqual(TEXT("Legacy level"), V->Profile.Level, 30u);
	}

	TestTrue(TEXT("Bare avc1 accepted"), SetupFromRFC(F, TEXT("avc1")));
	TestEqual(TEXT("Bare avc1 info"), F.HumanReadableFormatInfo, FString(TEXT("AVC")));

	// Only avc1 and avc3 are supported sample entries.
	TestFalse(TEXT("avc2 rejected"), SetupFromRFC(F, TEXT("avc2.640028")));
	TestFalse(TEXT("Too short avc rejected"), SetupFromRFC(F, TEXT("avc")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringHevcTest, "Media.ElectraCodecs.Contract.CodecString.HevcProfileTierLevel", TestFlags)
bool FElectraCodecStringHevcTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 14496-15 Annex E.3: <4cc>.[A|B|C]<profile_idc>.<compatibility flags, hex, bit reversed>.<L|H><level_idc>.<constraint bytes>
	FFormat F;
	TestTrue(TEXT("hvc1.1.6.L93.B0 accepted"), SetupFromRFC(F, TEXT("hvc1.1.6.L93.B0")));
	TestEqual(TEXT("FourCC hvc1"), F.FourCC, Make4CC('h','v','c','1'));
	TestEqual(TEXT("Default MIME type"), F.MimeType, FString(TEXT("video/H265")));
	TestTrue(TEXT("Human readable info names HEVC"), F.HumanReadableFormatInfo.StartsWith(TEXT("HEVC, ")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Profile space 0"), V->Profile.ProfileSpace, 0u);
		TestEqual(TEXT("Main profile"), V->Profile.Profile, 1u);
		TestEqual(TEXT("Main tier"), V->Profile.Tier, 0u);
		TestEqual(TEXT("Level 93"), V->Profile.Level, 93u);
		TestEqual(TEXT("Compatibility flags 1 and 2 in record order"), V->Profile.CompatibilityFlags, (uint64)0x60000000u);
		TestEqual(TEXT("Constraint byte B0 is the first of six"), V->Profile.Constraints, (uint64)0xb00000000000ULL);
	}

	TestTrue(TEXT("hev1.A2.4.H153.90 accepted"), SetupFromRFC(F, TEXT("hev1.A2.4.H153.90")));
	TestEqual(TEXT("FourCC hev1"), F.FourCC, Make4CC('h','e','v','1'));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Profile space A is 1"), V->Profile.ProfileSpace, 1u);
		TestEqual(TEXT("Main 10 profile"), V->Profile.Profile, 2u);
		TestEqual(TEXT("High tier"), V->Profile.Tier, 1u);
		TestEqual(TEXT("Level 153"), V->Profile.Level, 153u);
		TestEqual(TEXT("Compatibility flag 2"), V->Profile.CompatibilityFlags, (uint64)0x20000000u);
		TestEqual(TEXT("Constraint byte 90"), V->Profile.Constraints, (uint64)0x900000000000ULL);
	}

	// The codec string made from an hvcC record parses back to the same profile information.
	{
		FFormat FromBox;
		FromBox.FourCC = Make4CC('h','v','c','1');
		FromBox.ExtraBoxes.Emplace(Make4CC('h','v','c','C'), MakeHvcC());
		TestTrue(TEXT("hvcC setup"), Setup(FromBox));
		FFormat FromString;
		TestTrue(TEXT("Codec string from hvcC parses"), SetupFromRFC(FromString, *FromBox.RFC6381));
		const FFormat::FVideo* A = Video(FromBox);
		const FFormat::FVideo* B = Video(FromString);
		if (A && B)
		{
			TestEqual(TEXT("Round trip profile"), B->Profile.Profile, A->Profile.Profile);
			TestEqual(TEXT("Round trip level"), B->Profile.Level, A->Profile.Level);
			TestEqual(TEXT("Round trip compatibility flags"), B->Profile.CompatibilityFlags, A->Profile.CompatibilityFlags);
			TestEqual(TEXT("Round trip constraint flags"), B->Profile.Constraints, A->Profile.Constraints);
		}
		else
		{
			AddError(TEXT("Missing video properties"));
		}
	}

	TestFalse(TEXT("Tier letter other than L or H rejected"), SetupFromRFC(F, TEXT("hvc1.1.6.X93.B0")));
	TestFalse(TEXT("Missing tier and level rejected"), SetupFromRFC(F, TEXT("hvc1.1.6")));
	TestTrue(TEXT("Bare hev1 accepted"), SetupFromRFC(F, TEXT("hev1")));
	TestEqual(TEXT("Bare hev1 info"), F.HumanReadableFormatInfo, FString(TEXT("HEVC")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringHevcHexTest, "Media.ElectraCodecs.Contract.CodecString.HevcCompatibilityFlagsAreHex", TestFlags)
bool FElectraCodecStringHevcHexTest::RunTest(const FString& Parameters)
{
	/*
		ISO/IEC 14496-15 E.3: the general_profile_compatibility_flags element is "encoded in hexadecimal (leading zeroes may be omitted)".
		A format range extensions stream (profile 4) sets general_profile_compatibility_flag[4], written as "10" (hex 0x10).
		In record order (flag[0] is the most significant bit, as returned for an hvcC) that is 0x08000000.
	*/
	FFormat F;
	TestTrue(TEXT("hvc1.4.10.L120.B0 accepted"), SetupFromRFC(F, TEXT("hvc1.4.10.L120.B0")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Compatibility flag 4 from hex 10"), V->Profile.CompatibilityFlags, (uint64)0x08000000u);
	}
	TestTrue(TEXT("hvc1.1.6E.L93 accepted"), SetupFromRFC(F, TEXT("hvc1.1.6E.L93")));
	if (const FFormat::FVideo* V = Video(F))
	{
		// 0x6E has flags 1, 2, 3, 5 and 6 set.
		TestEqual(TEXT("Compatibility flags from hex 6E"), V->Profile.CompatibilityFlags, (uint64)0x76000000u);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringVPxTest, "Media.ElectraCodecs.Contract.CodecString.VPxParameters", TestFlags)
bool FElectraCodecStringVPxTest::RunTest(const FString& Parameters)
{
	// VP Codec ISO Media File Format Binding, "Codecs Parameter String": vp09.PP.LL.DD[.CC.cp.tc.mc.FF]
	FFormat F;
	TestTrue(TEXT("Full VP9 string accepted"), SetupFromRFC(F, TEXT("vp09.02.10.10.01.09.16.09.00")));
	TestEqual(TEXT("FourCC vp09"), F.FourCC, Make4CC('v','p','0','9'));
	TestEqual(TEXT("VP9 MIME type"), F.MimeType, FString(TEXT("video/VP9")));
	TestEqual(TEXT("VP9 info"), F.HumanReadableFormatInfo, FString(TEXT("VP9, Profile 2, level 1.0")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Profile"), V->Profile.Profile, 2u);
		TestEqual(TEXT("Level"), V->Profile.Level, 10u);
		TestEqual(TEXT("Bit depth"), V->BitDepth, 10u);
		TestTrue(TEXT("Colour info set"), V->OptColorInfo.IsSet());
		if (V->OptColorInfo.IsSet())
		{
			TestEqual(TEXT("Chroma subsampling"), (int32)V->OptColorInfo->chromaSubsampling, 1);
			TestEqual(TEXT("Colour primaries BT.2020"), (int32)V->OptColorInfo->colourPrimaries, 9);
			TestEqual(TEXT("Transfer PQ"), (int32)V->OptColorInfo->transferCharacteristics, 16);
			TestEqual(TEXT("Matrix BT.2020 NCL"), (int32)V->OptColorInfo->matrixCoefficients, 9);
			TestEqual(TEXT("Limited range"), (int32)V->OptColorInfo->videoFullRangeFlag, 0);
		}
	}

	// Only the mandatory fields: the optional fields take their documented defaults 1, 1, 1, 1, 0.
	TestTrue(TEXT("VP8 mandatory fields accepted"), SetupFromRFC(F, TEXT("vp08.00.10.08")));
	TestEqual(TEXT("FourCC vp08"), F.FourCC, Make4CC('v','p','0','8'));
	TestEqual(TEXT("VP8 MIME type"), F.MimeType, FString(TEXT("video/VP8")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("VP8 bit depth"), V->BitDepth, 8u);
		if (V->OptColorInfo.IsSet())
		{
			TestEqual(TEXT("Default chroma subsampling"), (int32)V->OptColorInfo->chromaSubsampling, 1);
			TestEqual(TEXT("Default primaries"), (int32)V->OptColorInfo->colourPrimaries, 1);
			TestEqual(TEXT("Default transfer"), (int32)V->OptColorInfo->transferCharacteristics, 1);
			TestEqual(TEXT("Default matrix"), (int32)V->OptColorInfo->matrixCoefficients, 1);
			TestEqual(TEXT("Default range"), (int32)V->OptColorInfo->videoFullRangeFlag, 0);
		}
		else
		{
			AddError(TEXT("Default colour info not set"));
		}
	}

	// The short legacy names are rewritten to the four character form.
	TestTrue(TEXT("vp9 accepted"), SetupFromRFC(F, TEXT("vp9")));
	TestEqual(TEXT("vp9 rewritten to vp09"), F.RFC6381, FString(TEXT("vp09")));
	TestEqual(TEXT("vp9 info"), F.HumanReadableFormatInfo, FString(TEXT("VP9")));
	TestTrue(TEXT("vp8 accepted"), SetupFromRFC(F, TEXT("vp8")));
	TestEqual(TEXT("vp8 rewritten to vp08"), F.RFC6381, FString(TEXT("vp08")));

	// "If any of these fields are empty, or not within their allowed range, the processing device SHOULD treat it as an error."
	TestFalse(TEXT("Missing bit depth rejected"), SetupFromRFC(F, TEXT("vp09.00.10")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringAV1Test, "Media.ElectraCodecs.Contract.CodecString.AV1Parameters", TestFlags)
bool FElectraCodecStringAV1Test::RunTest(const FString& Parameters)
{
	// AV1 Codec ISO Media File Format Binding, "Codecs Parameter String": av01.P.LLT.DD[.M.CCC.cp.tc.mc.F]
	FFormat F;
	TestTrue(TEXT("Full AV1 string accepted"), SetupFromRFC(F, TEXT("av01.0.04M.10.0.112.09.16.09.0")));
	TestEqual(TEXT("FourCC av01"), F.FourCC, Make4CC('a','v','0','1'));
	TestEqual(TEXT("AV1 MIME type"), F.MimeType, FString(TEXT("video/AV1")));
	TestTrue(TEXT("Delta frames"), F.KeyframeMode == FFormat::EKeyframeMode::DeltaFrames);
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Profile"), V->Profile.Profile, 0u);
		TestEqual(TEXT("Level"), V->Profile.Level, 4u);
		TestEqual(TEXT("Main tier"), V->Profile.Tier, 0u);
		TestEqual(TEXT("Bit depth"), V->BitDepth, 10u);
		if (V->OptColorInfo.IsSet() && V->OptColorInfo->ChromaInfo.IsSet())
		{
			TestEqual(TEXT("Primaries"), (int32)V->OptColorInfo->colourPrimaries, 9);
			TestEqual(TEXT("Transfer"), (int32)V->OptColorInfo->transferCharacteristics, 16);
			TestEqual(TEXT("Matrix"), (int32)V->OptColorInfo->matrixCoefficients, 9);
			TestEqual(TEXT("Range"), (int32)V->OptColorInfo->videoFullRangeFlag, 0);
			TestEqual(TEXT("Not monochrome"), (int32)V->OptColorInfo->ChromaInfo->monochrome, 0);
			TestEqual(TEXT("Subsampling x"), (int32)V->OptColorInfo->ChromaInfo->chromaSubsamplingX, 1);
			TestEqual(TEXT("Subsampling y"), (int32)V->OptColorInfo->ChromaInfo->chromaSubsamplingY, 1);
			TestEqual(TEXT("Chroma sample position"), (int32)V->OptColorInfo->ChromaInfo->chromaSamplingPosition, 2);
		}
		else
		{
			AddError(TEXT("Colour info not set"));
		}
	}

	TestTrue(TEXT("High tier accepted"), SetupFromRFC(F, TEXT("av01.1.13H.12")));
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("High tier"), V->Profile.Tier, 1u);
		TestEqual(TEXT("Level 13"), V->Profile.Level, 13u);
		TestEqual(TEXT("12 bit"), V->BitDepth, 12u);
	}

	// "If any character that is not '.', digits, part of the AV1 4CC, or a tier value is encountered, the string SHALL be
	// interpreted ignoring all the characters starting from that character."
	TestTrue(TEXT("Malformed optional chroma field is ignored"), SetupFromRFC(F, TEXT("av01.0.04M.08.0.1x0")));

	TestFalse(TEXT("Missing bit depth rejected"), SetupFromRFC(F, TEXT("av01.0.04M")));
	TestFalse(TEXT("Single digit level rejected"), SetupFromRFC(F, TEXT("av01.0.4M.10")));
	TestFalse(TEXT("Unknown tier letter rejected"), SetupFromRFC(F, TEXT("av01.0.04X.10")));
	TestFalse(TEXT("Two digit profile rejected"), SetupFromRFC(F, TEXT("av01.10.04M.10")));
	TestFalse(TEXT("Three digit bit depth rejected"), SetupFromRFC(F, TEXT("av01.0.04M.100")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringMP4ATest, "Media.ElectraCodecs.Contract.CodecString.MP4AObjectTypes", TestFlags)
bool FElectraCodecStringMP4ATest::RunTest(const FString& Parameters)
{
	// RFC 6381 3.3: mp4a.<objectTypeIndication in hex>[.<audioObjectType in decimal>]
	FFormat F;
	TestTrue(TEXT("mp4a.40.2 accepted"), SetupFromRFC(F, TEXT("mp4a.40.2")));
	TestTrue(TEXT("Audio"), F.Type == FFormat::EType::Audio);
	TestEqual(TEXT("FourCC mp4a"), F.FourCC, Make4CC('m','p','4','a'));
	TestEqual(TEXT("MIME type"), F.MimeType, FString(TEXT("audio/mp4")));
	TestEqual(TEXT("LC info"), F.HumanReadableFormatInfo, FString(TEXT("AAC (LC)")));
	TestTrue(TEXT("Audio is keyframe only"), F.KeyframeMode == FFormat::EKeyframeMode::OnlyKeyframes);
	if (const FFormat::FAudio* A = Audio(F))
	{
		TestEqual(TEXT("1024 samples per AAC-LC frame"), A->SamplesPerBlock, 1024u);
	}
	if (const FFormat::FAudio::FMPEGObjectType* OT = AudioObjectType(F))
	{
		TestEqual(TEXT("OTI 0x40"), OT->ObjectType, 0x40u);
		TestEqual(TEXT("AOT 2"), OT->AudioObjectType, 2u);
	}
	else
	{
		AddError(TEXT("No object type"));
	}

	TestTrue(TEXT("mp4a.40.5 accepted"), SetupFromRFC(F, TEXT("mp4a.40.5")));
	TestEqual(TEXT("SBR info"), F.HumanReadableFormatInfo, FString(TEXT("AAC (SBR)")));
	if (const FFormat::FAudio* A = Audio(F))
	{
		TestEqual(TEXT("2048 output samples per HE-AAC frame"), A->SamplesPerBlock, 2048u);
	}
	TestTrue(TEXT("mp4a.40.29 accepted"), SetupFromRFC(F, TEXT("mp4a.40.29")));
	TestEqual(TEXT("PS info"), F.HumanReadableFormatInfo, FString(TEXT("AAC (PS)")));

	// ISO/IEC 14496-3 audio object type 34 is MPEG-1 layer 3.
	TestTrue(TEXT("mp4a.40.34 accepted"), SetupFromRFC(F, TEXT("mp4a.40.34")));
	TestEqual(TEXT("Layer 3 FourCC mpga"), F.FourCC, Make4CC('m','p','g','a'));
	TestEqual(TEXT("Layer 3 MIME type"), F.MimeType, FString(TEXT("audio/mpeg")));
	TestEqual(TEXT("Layer 3 info"), F.HumanReadableFormatInfo, FString(TEXT("MPEG1 layer 3")));
	if (const FFormat::FAudio* A = Audio(F))
	{
		TestEqual(TEXT("1152 samples per layer 3 frame"), A->SamplesPerBlock, 1152u);
	}
	TestTrue(TEXT("mp4a.40.32 accepted"), SetupFromRFC(F, TEXT("mp4a.40.32")));
	if (const FFormat::FAudio* A = Audio(F))
	{
		TestEqual(TEXT("384 samples per layer 1 frame"), A->SamplesPerBlock, 384u);
	}

	// ISO/IEC 13818-3 and 13818-7 object type indications.
	TestTrue(TEXT("mp4a.69 accepted"), SetupFromRFC(F, TEXT("mp4a.69")));
	TestEqual(TEXT("MPEG-2 audio FourCC"), F.FourCC, Make4CC('m','p','g','a'));
	TestEqual(TEXT("MPEG-2 audio info"), F.HumanReadableFormatInfo, FString(TEXT("MPEG2 audio")));
	TestTrue(TEXT("mp4a.6B accepted"), SetupFromRFC(F, TEXT("mp4a.6B")));
	TestEqual(TEXT("MPEG-1 audio info"), F.HumanReadableFormatInfo, FString(TEXT("MPEG1 audio")));
	TestTrue(TEXT("mp4a.67 accepted"), SetupFromRFC(F, TEXT("mp4a.67")));
	TestEqual(TEXT("MPEG-2 AAC LC FourCC"), F.FourCC, Make4CC('m','p','4','a'));
	if (const FFormat::FAudio::FMPEGObjectType* OT = AudioObjectType(F))
	{
		TestEqual(TEXT("MPEG-2 AAC LC is AOT 2"), OT->AudioObjectType, 2u);
	}

	TestFalse(TEXT("MPEG-4 audio without AOT rejected"), SetupFromRFC(F, TEXT("mp4a.40")));
	TestFalse(TEXT("Unsupported AOT 1 rejected"), SetupFromRFC(F, TEXT("mp4a.40.1")));
	TestFalse(TEXT("Unsupported object type indication rejected"), SetupFromRFC(F, TEXT("mp4a.A5")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringOtherTest, "Media.ElectraCodecs.Contract.CodecString.AudioAndSubtitleCodecs", TestFlags)
bool FElectraCodecStringOtherTest::RunTest(const FString& Parameters)
{
	FFormat F;
	TestTrue(TEXT("opus accepted"), SetupFromRFC(F, TEXT("opus")));
	TestEqual(TEXT("Opus FourCC"), F.FourCC, Make4CC('O','p','u','s'));
	TestTrue(TEXT("Opus is audio"), F.Type == FFormat::EType::Audio && Audio(F) != nullptr);

	TestTrue(TEXT("flac accepted"), SetupFromRFC(F, TEXT("flac")));
	TestEqual(TEXT("FLAC FourCC"), F.FourCC, Make4CC('f','L','a','C'));

	TestTrue(TEXT("wvtt accepted"), SetupFromRFC(F, TEXT("wvtt")));
	TestTrue(TEXT("WebVTT is a subtitle"), F.Type == FFormat::EType::Subtitle);
	TestEqual(TEXT("WebVTT MIME type"), F.MimeType, FString(TEXT("text/vtt")));
	TestTrue(TEXT("Subtitles are keyframe only"), F.KeyframeMode == FFormat::EKeyframeMode::OnlyKeyframes);

	TestTrue(TEXT("stpp accepted"), SetupFromRFC(F, TEXT("stpp.ttml.im1t")));
	TestEqual(TEXT("TTML FourCC"), F.FourCC, Make4CC('s','t','p','p'));
	TestEqual(TEXT("TTML MIME type"), F.MimeType, FString(TEXT("application/ttml+xml")));

	TestTrue(TEXT("tx3g accepted"), SetupFromRFC(F, TEXT("tx3g")));
	TestEqual(TEXT("TX3G FourCC"), F.FourCC, Make4CC('t','x','3','g'));
	TestEqual(TEXT("TX3G MIME type"), F.MimeType, FString(TEXT("application/mp4")));

	// An unknown codec is not an error but leaves the type undetermined.
	TestTrue(TEXT("Unknown codec is not an error"), SetupFromRFC(F, TEXT("zzz1.2.3")));
	TestTrue(TEXT("Unknown codec has no type"), F.Type == FFormat::EType::Invalid);
	TestTrue(TEXT("Unknown codec has no keyframe mode"), F.KeyframeMode == FFormat::EKeyframeMode::Unknown);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringMimeTest, "Media.ElectraCodecs.Contract.CodecString.MimeTypeAndFourCCDefaults", TestFlags)
bool FElectraCodecStringMimeTest::RunTest(const FString& Parameters)
{
	// IElectraCodecFormatUtils.h: "set at least the .FourCC member OR the mime type with a codecs parameter".
	{
		// A list of codecs cannot describe one track: all of them are ignored.
		FFormat F;
		F.MimeType = TEXT("audio/mp4; codecs=\"avc1.640028, mp4a.40.2\"");
		TestTrue(TEXT("MIME with codec list accepted"), Setup(F));
		TestFalse(TEXT("Codec list ignored"), F.RFC6381.Contains(TEXT("avc1")) || F.RFC6381.Contains(TEXT("mp4a")));
		TestTrue(TEXT("Type from the MIME type"), F.Type == FFormat::EType::Audio);
		TestEqual(TEXT("No FourCC"), F.FourCC, 0u);
	}
	{
		// An explicitly given codec string wins over the MIME codecs parameter.
		FFormat F;
		F.MimeType = TEXT("video/mp4; codecs=avc1.42E01E");
		F.RFC6381 = TEXT("avc1.640028");
		TestTrue(TEXT("Both given accepted"), Setup(F));
		TestEqual(TEXT("Explicit codec kept"), F.RFC6381, FString(TEXT("avc1.640028")));
	}
	{
		// Audio subtypes wrongly sent with the video type are classified as audio.
		FFormat F;
		F.MimeType = TEXT("video/mp4a");
		TestTrue(TEXT("video/mp4a accepted"), Setup(F));
		TestTrue(TEXT("video/mp4a is audio"), F.Type == FFormat::EType::Audio);
	}
	{
		FFormat F;
		F.MimeType = TEXT("application/ttml+xml");
		Setup(F);
		TestTrue(TEXT("TTML MIME is subtitle"), F.Type == FFormat::EType::Subtitle);
		FFormat G;
		G.MimeType = TEXT("text/vtt");
		Setup(G);
		TestTrue(TEXT("WebVTT MIME is subtitle"), G.Type == FFormat::EType::Subtitle);
	}
	{
		// A type the user set is not overwritten by the MIME type.
		FFormat F;
		F.Type = FFormat::EType::Video;
		F.MimeType = TEXT("audio/mp4");
		Setup(F);
		TestTrue(TEXT("User set type kept"), F.Type == FFormat::EType::Video);
	}
	{
		FFormat F;
		F.MimeType = TEXT("nonsense");
		TestTrue(TEXT("MIME type without slash is ignored"), Setup(F));
		TestTrue(TEXT("No type from it"), F.Type == FFormat::EType::Invalid);
	}
	{
		// The legacy '.mp3' sample entry is remapped to 'mpga' and gets the layer 3 defaults.
		FFormat F;
		F.FourCC = Make4CC('.','m','p','3');
		TestTrue(TEXT(".mp3 accepted"), Setup(F));
		TestEqual(TEXT("Remapped to mpga"), F.FourCC, Make4CC('m','p','g','a'));
		TestEqual(TEXT("Default codec string"), F.RFC6381, FString(TEXT("mp4a.40.34")));
		TestEqual(TEXT("Default MIME type"), F.MimeType, FString(TEXT("audio/mpeg")));
		if (const FFormat::FAudio::FMPEGObjectType* OT = AudioObjectType(F))
		{
			TestEqual(TEXT("Layer 3"), (int32)OT->Layer, 3);
			TestEqual(TEXT("MPEG-1"), (int32)OT->MPEG, 1);
		}
	}
	{
		FFormat F;
		F.FourCC = Make4CC('f','L','a','C');
		Setup(F);
		TestEqual(TEXT("FLAC default MIME"), F.MimeType, FString(TEXT("audio/flac")));
		TestEqual(TEXT("FLAC default codec"), F.RFC6381, FString(TEXT("flac")));
	}
	{
		// Other sample entries get their printable FourCC as codec string. A video format that is not a
		// known inter-frame codec is treated as intra only.
		FFormat F;
		F.FourCC = Make4CC('a','p','c','n');
		F.Type = FFormat::EType::Video;
		TestTrue(TEXT("Intra codec accepted"), Setup(F));
		TestEqual(TEXT("Printable FourCC"), F.RFC6381, FString(TEXT("apcn")));
		TestTrue(TEXT("Only keyframes"), F.KeyframeMode == FFormat::EKeyframeMode::OnlyKeyframes);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecStringMimeCodecsTest, "Media.ElectraCodecs.Contract.CodecString.MimeCodecsParameterIsUsed", TestFlags)
bool FElectraCodecStringMimeCodecsTest::RunTest(const FString& Parameters)
{
	/*
		IElectraCodecFormatUtils.h, PrepareCodecTypeFormat(): "On input: set at least the .FourCC member OR the mime type with a
		codecs parameter". DetermineCodecTypeFromMimeType() takes the codecs parameter only while RFC6381 is still empty.
		A format given only by its MIME type must therefore get its codec string from the codecs parameter.
	*/
	FFormat F;
	F.MimeType = TEXT("video/mp4; codecs=\"avc1.64001F\"");
	TestTrue(TEXT("MIME with codecs accepted"), Setup(F));
	TestEqual(TEXT("Codec taken from the MIME type"), F.RFC6381, FString(TEXT("avc1.64001F")));
	TestTrue(TEXT("Video"), F.Type == FFormat::EType::Video);
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Level 31 from MIME codec"), V->Profile.Level, 31u);
	}
	return true;
}

/* ---------------------------------------------------------------- Codec format from sample description boxes ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatAvcCTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.AvcCDescribesTrack", TestFlags)
bool FElectraCodecFormatAvcCTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> AvcC = MakeAvcC(SPS_High1080p, sizeof(SPS_High1080p), PPS_High, sizeof(PPS_High), true);
	{
		FFormat F;
		F.FourCC = Make4CC('a','v','c','1');
		F.ExtraBoxes.Emplace(Make4CC('a','v','c','C'), AvcC);
		TestTrue(TEXT("avcC accepted"), Setup(F));
		TestTrue(TEXT("Video"), F.Type == FFormat::EType::Video);
		TestEqual(TEXT("FourCC avc1 (parameter sets in the record)"), F.FourCC, Make4CC('a','v','c','1'));
		TestEqual(TEXT("Codec string from record"), F.RFC6381, FString(TEXT("avc1.640028")));
		TestEqual(TEXT("MIME type"), F.MimeType, FString(TEXT("video/H264")));
		TestTrue(TEXT("DCR is the record"), F.DCR == AvcC);
		TestTrue(TEXT("CSD is Annex B"), F.CSD.Num() > 8 && F.CSD[0] == 0 && F.CSD[1] == 0 && F.CSD[2] == 0 && F.CSD[3] == 1);
		if (const FFormat::FVideo* V = Video(F))
		{
			TestEqual(TEXT("Display width"), V->Width, 1920u);
			TestEqual(TEXT("Display height (cropped)"), V->Height, 1080u);
			TestEqual(TEXT("Bit depth"), V->BitDepth, 8u);
			TestEqual(TEXT("Profile"), V->Profile.Profile, 100u);
			TestEqual(TEXT("Level"), V->Profile.Level, 40u);
			TestEqual(TEXT("Frame rate numerator from VUI"), V->FrameRate.Numerator, 60000);
			TestEqual(TEXT("Frame rate denominator from VUI"), V->FrameRate.Denominator, 2002);
		}
	}
	{
		// The SPS dimensions replace wrong container dimensions; a record given only as DCR is used as well.
		FFormat F;
		F.FourCC = Make4CC('a','v','c','3');
		F.DCR = MakeAvcC(SPS_Baseline640, sizeof(SPS_Baseline640), PPS_Baseline, sizeof(PPS_Baseline), false);
		F.Properties.Emplace<FFormat::FVideo>();
		FFormat::FVideo& V = F.Properties.Get<FFormat::FVideo>();
		V.Width = 320;
		V.Height = 240;
		V.FrameRate = FFrameRate(25, 1);
		TestTrue(TEXT("DCR accepted"), Setup(F));
		const FFormat::FVideo* Out = Video(F);
		if (Out)
		{
			TestEqual(TEXT("Width from SPS"), Out->Width, 640u);
			TestEqual(TEXT("Height from SPS"), Out->Height, 360u);
			TestEqual(TEXT("Container frame rate kept without VUI timing"), Out->FrameRate.Numerator, 25);
			TestEqual(TEXT("Constraint flags from record"), Out->Profile.Constraints, (uint64)0xc0);
		}
		TestEqual(TEXT("Baseline codec string"), F.RFC6381, FString(TEXT("avc1.42c01e")));
	}
	{
		// A malformed avcC box (configurationVersion 0) makes the setup fail.
		TArray<uint8> Bad = AvcC;
		Bad[0] = 0;
		FFormat F;
		F.FourCC = Make4CC('a','v','c','1');
		F.ExtraBoxes.Emplace(Make4CC('a','v','c','C'), Bad);
		TestFalse(TEXT("Malformed avcC box rejected"), Setup(F));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatHvcCTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.HvcCDescribesTrack", TestFlags)
bool FElectraCodecFormatHvcCTest::RunTest(const FString& Parameters)
{
	const TArray<uint8> HvcC = MakeHvcC();
	FFormat F;
	F.FourCC = Make4CC('h','v','c','1');
	F.ExtraBoxes.Emplace(Make4CC('h','v','c','C'), HvcC);
	TestTrue(TEXT("hvcC accepted"), Setup(F));
	TestEqual(TEXT("Codec string"), F.RFC6381, FString(TEXT("hvc1.1.6.L120.90")));
	TestEqual(TEXT("MIME type"), F.MimeType, FString(TEXT("video/H265")));
	TestTrue(TEXT("Delta frames"), F.KeyframeMode == FFormat::EKeyframeMode::DeltaFrames);
	if (const FFormat::FVideo* V = Video(F))
	{
		TestEqual(TEXT("Width"), V->Width, 1920u);
		TestEqual(TEXT("Height"), V->Height, 1080u);
		TestEqual(TEXT("Bit depth"), V->BitDepth, 8u);
		TestEqual(TEXT("Profile"), V->Profile.Profile, 1u);
		TestEqual(TEXT("Level"), V->Profile.Level, 120u);
		TestEqual(TEXT("Compatibility flags"), V->Profile.CompatibilityFlags, (uint64)0x60000000u);
		TestEqual(TEXT("Constraint flags"), V->Profile.Constraints, (uint64)0x900000000000ULL);
		TestEqual(TEXT("Frame rate numerator"), V->FrameRate.Numerator, 60000);
		TestEqual(TEXT("Frame rate denominator"), V->FrameRate.Denominator, 1001);
	}

	TArray<uint8> Bad = HvcC;
	Bad[0] = 0;
	FFormat G;
	G.FourCC = Make4CC('h','v','c','1');
	G.ExtraBoxes.Emplace(Make4CC('h','v','c','C'), Bad);
	TestFalse(TEXT("Malformed hvcC box rejected"), Setup(G));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatVpcCAv1CTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.VpcCAndAv1C", TestFlags)
bool FElectraCodecFormatVpcCAv1CTest::RunTest(const FString& Parameters)
{
	// VPCodecConfigurationRecord: profile 2, level 1.0, 10 bit, 4:2:0 colocated, BT.2020 / PQ / BT.2020 NCL.
	const uint8 VpcC[] = { 0x02, 0x0a, 0xa2, 0x09, 0x10, 0x09, 0x00, 0x00 };
	{
		FFormat F;
		F.FourCC = Make4CC('v','p','0','9');
		F.ExtraBoxes.Emplace(Make4CC('v','p','c','C'), FullBox(VpcC, sizeof(VpcC)));
		TestTrue(TEXT("vpcC box accepted"), Setup(F));
		TestEqual(TEXT("Codec string from vpcC"), F.RFC6381, FString(TEXT("vp09.02.10.10.01.09.16.09.00")));
		TestTrue(TEXT("DCR without the full box header"), F.DCR == TArray<uint8>(VpcC, sizeof(VpcC)));
		if (const FFormat::FVideo* V = Video(F))
		{
			TestEqual(TEXT("Bit depth"), V->BitDepth, 10u);
			TestTrue(TEXT("Colour info"), V->OptColorInfo.IsSet() && V->OptColorInfo->transferCharacteristics == 16);
		}
	}
	{
		// The same record given as DCR without the full box header.
		FFormat F;
		F.FourCC = Make4CC('v','p','0','9');
		F.DCR = TArray<uint8>(VpcC, sizeof(VpcC));
		TestTrue(TEXT("vpcC DCR accepted"), Setup(F));
		TestEqual(TEXT("Codec string from DCR"), F.RFC6381, FString(TEXT("vp09.02.10.10.01.09.16.09.00")));
	}
	{
		// Profile 4 does not exist.
		uint8 BadVpcC[sizeof(VpcC)];
		FMemory::Memcpy(BadVpcC, VpcC, sizeof(VpcC));
		BadVpcC[0] = 4;
		FFormat F;
		F.FourCC = Make4CC('v','p','0','9');
		F.ExtraBoxes.Emplace(Make4CC('v','p','c','C'), FullBox(BadVpcC, sizeof(BadVpcC)));
		TestFalse(TEXT("vpcC with profile 4 rejected"), Setup(F));
	}
	{
		// AV1CodecConfigurationRecord with a sequence header OBU in configOBUs.
		TArray<uint8> Av1C;
		Append(Av1C, { 0x81, 0x08, 0x0c, 0x00 });
		Append(Av1C, AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU));
		FFormat F;
		F.FourCC = Make4CC('a','v','0','1');
		F.ExtraBoxes.Emplace(Make4CC('a','v','1','C'), Av1C);
		TestTrue(TEXT("av1C accepted"), Setup(F));
		TestEqual(TEXT("AV1 codec string"), F.RFC6381, FString(TEXT("av01.0.08M.08")));
		TestEqual(TEXT("AV1 MIME type"), F.MimeType, FString(TEXT("video/AV1")));
		if (const FFormat::FVideo* V = Video(F))
		{
			TestEqual(TEXT("Width from sequence header"), V->Width, 1920u);
			TestEqual(TEXT("Height from sequence header"), V->Height, 1080u);
			TestEqual(TEXT("Level"), V->Profile.Level, 8u);
			TestTrue(TEXT("Chroma info"), V->OptColorInfo.IsSet() && V->OptColorInfo->ChromaInfo.IsSet());
		}
	}
	{
		// AV1 spec 6.2.2: obu_forbidden_bit must be 0.
		TArray<uint8> Av1C;
		Append(Av1C, { 0x81, 0x08, 0x0c, 0x00 });
		Append(Av1C, AV1_SequenceHeaderOBU, sizeof(AV1_SequenceHeaderOBU));
		Av1C[4] |= 0x80;
		FFormat F;
		F.FourCC = Make4CC('a','v','0','1');
		F.ExtraBoxes.Emplace(Make4CC('a','v','1','C'), Av1C);
		TestFalse(TEXT("configOBU with forbidden bit rejected"), Setup(F));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatEsdsTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.EsdsAudio", TestFlags)
bool FElectraCodecFormatEsdsTest::RunTest(const FString& Parameters)
{
	auto CheckAACLC = [this](const FFormat& F, const TCHAR* What)
	{
		TestEqual(FString::Printf(TEXT("%s codec string"), What), F.RFC6381, FString(TEXT("mp4a.40.2")));
		TestEqual(FString::Printf(TEXT("%s FourCC"), What), F.FourCC, Make4CC('m','p','4','a'));
		TestEqual(FString::Printf(TEXT("%s info"), What), F.HumanReadableFormatInfo, FString(TEXT("AAC (LC)")));
		TestTrue(FString::Printf(TEXT("%s is audio"), What), F.Type == FFormat::EType::Audio);
		if (const FFormat::FAudio* A = Audio(F))
		{
			TestEqual(FString::Printf(TEXT("%s channels"), What), A->NumChannels, 2u);
			TestEqual(FString::Printf(TEXT("%s channel configuration"), What), A->ChannelConfiguration, 2u);
			TestEqual(FString::Printf(TEXT("%s sample rate"), What), A->SampleRate, 44100u);
			TestEqual(FString::Printf(TEXT("%s samples per block"), What), A->SamplesPerBlock, 1024u);
		}
		else
		{
			AddError(FString::Printf(TEXT("%s has no audio properties"), What));
		}
		const uint8 Asc[] = { 0x12, 0x10 };
		TestTrue(FString::Printf(TEXT("%s CSD is the ASC"), What), F.CSD == TArray<uint8>(Asc, sizeof(Asc)));
	};
	{
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.ExtraBoxes.Emplace(Make4CC('e','s','d','s'), FullBox(Esds_AACLC, sizeof(Esds_AACLC)));
		TestTrue(TEXT("esds accepted"), Setup(F));
		CheckAACLC(F, TEXT("esds"));
	}
	{
		// QuickTime stores the esds box inside a wave box.
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.ExtraBoxes.Emplace(Make4CC('w','a','v','e'), MakeBox(Make4CC('e','s','d','s'), FullBox(Esds_AACLC, sizeof(Esds_AACLC))));
		TestTrue(TEXT("wave/esds accepted"), Setup(F));
		CheckAACLC(F, TEXT("wave/esds"));
	}
	{
		// Without any esds an AAC-LC configuration is made from the sample rate and channel count.
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.Properties.Emplace<FFormat::FAudio>();
		FFormat::FAudio& A = F.Properties.Get<FFormat::FAudio>();
		A.SampleRate = 48000;
		A.NumChannels = 2;
		TArray<uint8> Frma;
		AppendBE32(Frma, Make4CC('m','p','4','a'));
		F.ExtraBoxes.Emplace(Make4CC('w','a','v','e'), MakeBox(Make4CC('f','r','m','a'), Frma));
		TestTrue(TEXT("wave without esds accepted"), Setup(F));
		TestEqual(TEXT("LC configuration made"), F.RFC6381, FString(TEXT("mp4a.40.2")));
		TestTrue(TEXT("DCR made"), F.DCR.Num() > 4);
		if (const FFormat::FAudio* Out = Audio(F))
		{
			TestEqual(TEXT("Sample rate kept"), Out->SampleRate, 48000u);
			TestEqual(TEXT("Channels kept"), Out->NumChannels, 2u);
		}
	}
	{
		// MPEG-1 audio object type indication without decoder specific info.
		const uint8 Esds_MP3[] = { 0x03, 0x15, 0x00, 0x01, 0x00, 0x04, 0x0d, 0x6b, 0x15, 0x00, 0x00, 0x00, 0x00, 0x02, 0x71, 0x00, 0x00, 0x02, 0x71, 0x00, 0x06, 0x01, 0x02 };
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.ExtraBoxes.Emplace(Make4CC('e','s','d','s'), FullBox(Esds_MP3, sizeof(Esds_MP3)));
		TestTrue(TEXT("MPEG-1 audio esds accepted"), Setup(F));
		TestEqual(TEXT("MPEG-1 codec string"), F.RFC6381, FString(TEXT("mp4a.6B")));
		TestEqual(TEXT("MPEG-1 FourCC"), F.FourCC, Make4CC('m','p','g','a'));
		TestEqual(TEXT("MPEG-1 info"), F.HumanReadableFormatInfo, FString(TEXT("MPEG1 audio")));
	}
	{
		// ISO/IEC 14496-3 streams require an AudioSpecificConfig.
		const uint8 Esds_NoAsc[] = { 0x03, 0x15, 0x00, 0x01, 0x00, 0x04, 0x0d, 0x40, 0x15, 0x00, 0x00, 0x00, 0x00, 0x02, 0x71, 0x00, 0x00, 0x02, 0x71, 0x00, 0x06, 0x01, 0x02 };
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.ExtraBoxes.Emplace(Make4CC('e','s','d','s'), FullBox(Esds_NoAsc, sizeof(Esds_NoAsc)));
		TestFalse(TEXT("MPEG-4 audio esds without ASC rejected"), Setup(F));
	}
	{
		TArray<uint8> Bad = FullBox(Esds_AACLC, sizeof(Esds_AACLC));
		Bad[4] = 0x04;
		FFormat F;
		F.FourCC = Make4CC('m','p','4','a');
		F.ExtraBoxes.Emplace(Make4CC('e','s','d','s'), Bad);
		TestFalse(TEXT("esds without ES_DescrTag rejected"), Setup(F));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatOpusFlacTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.OpusAndFlacBoxes", TestFlags)
bool FElectraCodecFormatOpusFlacTest::RunTest(const FString& Parameters)
{
	{
		// OpusSpecificBox (Opus in ISOBMFF 4.3.2): version 0, 2 channels, pre-skip 312, 48 kHz, gain 0, mapping family 0.
		const uint8 DOps[] = { 0x00, 0x02, 0x01, 0x38, 0x00, 0x00, 0xbb, 0x80, 0x00, 0x00, 0x00 };
		FFormat F;
		F.FourCC = Make4CC('O','p','u','s');
		F.ExtraBoxes.Emplace(Make4CC('d','O','p','s'), TArray<uint8>(DOps, sizeof(DOps)));
		TestTrue(TEXT("dOps accepted"), Setup(F));
		TestEqual(TEXT("Opus codec string"), F.RFC6381, FString(TEXT("opus")));
		TestEqual(TEXT("Opus MIME type"), F.MimeType, FString(TEXT("audio/opus")));
		if (const FFormat::FAudio* A = Audio(F))
		{
			TestEqual(TEXT("Channels"), A->NumChannels, 2u);
			TestEqual(TEXT("Input sample rate"), A->SampleRate, 48000u);
			TestEqual(TEXT("Mapping family"), A->ChannelConfiguration, 0u);
			TestEqual(TEXT("20 ms at 48 kHz"), A->SamplesPerBlock, 960u);
		}
		TestTrue(TEXT("DCR is the box"), F.DCR == TArray<uint8>(DOps, sizeof(DOps)));
	}
	{
		// A 16 kHz input rate uses the 16 kHz Opus internal rate for the block size.
		const uint8 DOps[] = { 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x3e, 0x80, 0x00, 0x00, 0x00 };
		FFormat F;
		F.FourCC = Make4CC('O','p','u','s');
		F.DCR = TArray<uint8>(DOps, sizeof(DOps));
		TestTrue(TEXT("dOps DCR accepted"), Setup(F));
		if (const FFormat::FAudio* A = Audio(F))
		{
			TestEqual(TEXT("Mono"), A->NumChannels, 1u);
			TestEqual(TEXT("20 ms at 16 kHz"), A->SamplesPerBlock, 320u);
		}
	}
	{
		// Version 1 is not an OpusSpecificBox: the box is not used.
		const uint8 DOps[] = { 0x01, 0x02, 0x01, 0x38, 0x00, 0x00, 0xbb, 0x80, 0x00, 0x00, 0x00 };
		FFormat F;
		F.FourCC = Make4CC('O','p','u','s');
		F.ExtraBoxes.Emplace(Make4CC('d','O','p','s'), TArray<uint8>(DOps, sizeof(DOps)));
		Setup(F);
		const FFormat::FAudio* A = Audio(F);
		TestTrue(TEXT("Wrong version box gives no channel count"), A && A->NumChannels == 0);
	}
	// FLACSpecificBox: full box header, then a last STREAMINFO block (44.1 kHz, 2 channels, 16 bit).
	TArray<uint8> DfLa;
	Append(DfLa, { 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x22 });
	Append(DfLa, { 0x10, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0a, 0xc4, 0x42, 0xf0, 0x00, 0x00, 0x00, 0x00 });
	for(int32 i=0; i<16; ++i)
	{
		DfLa.Add(0);
	}
	{
		FFormat F;
		F.FourCC = Make4CC('f','L','a','C');
		F.ExtraBoxes.Emplace(Make4CC('d','f','L','a'), DfLa);
		TestTrue(TEXT("dfLa accepted"), Setup(F));
		TestEqual(TEXT("FLAC codec string"), F.RFC6381, FString(TEXT("flac")));
		if (const FFormat::FAudio* A = Audio(F))
		{
			TestEqual(TEXT("STREAMINFO sample rate"), A->SampleRate, 44100u);
			TestEqual(TEXT("STREAMINFO channels"), A->NumChannels, 2u);
		}
		else
		{
			AddError(TEXT("No FLAC audio properties"));
		}
	}
	{
		// A metadata block that claims more bytes than the box has is not used.
		TArray<uint8> Truncated(DfLa.GetData(), 24);
		FFormat F;
		F.FourCC = Make4CC('f','L','a','C');
		F.ExtraBoxes.Emplace(Make4CC('d','f','L','a'), Truncated);
		Setup(F);
		const FFormat::FAudio* A = Audio(F);
		TestTrue(TEXT("Truncated STREAMINFO gives no sample rate"), A && A->SampleRate == 0);
		TestTrue(TEXT("Truncated box is not kept as DCR"), F.DCR.IsEmpty());
	}
	{
		// The first block must be STREAMINFO (type 0).
		TArray<uint8> WrongFirst = DfLa;
		WrongFirst[4] = 0x81;
		FFormat F;
		F.FourCC = Make4CC('f','L','a','C');
		F.ExtraBoxes.Emplace(Make4CC('d','f','L','a'), WrongFirst);
		Setup(F);
		TestTrue(TEXT("Box not starting with STREAMINFO is not kept"), F.DCR.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCodecFormatSubtitleBtrtTest, "Media.ElectraCodecs.Contract.CodecFormatBoxes.SubtitleBoxesAndBitrate", TestFlags)
bool FElectraCodecFormatSubtitleBtrtTest::RunTest(const FString& Parameters)
{
	{
		const uint8 Tx3g[] = { 0x00, 0x00, 0x00, 0x00, 0x01, 0x01 };
		FFormat F;
		F.FourCC = Make4CC('t','x','3','g');
		F.DCR = TArray<uint8>(Tx3g, sizeof(Tx3g));
		TestTrue(TEXT("tx3g accepted"), Setup(F));
		TestTrue(TEXT("tx3g is a subtitle"), F.Type == FFormat::EType::Subtitle);
		TestTrue(TEXT("tx3g sample description is the CSD"), F.CSD == TArray<uint8>(Tx3g, sizeof(Tx3g)));
	}
	{
		FFormat F;
		F.ExtraBoxes.Emplace(Make4CC('w','v','t','t'), TArray<uint8>());
		TestTrue(TEXT("wvtt box accepted"), Setup(F));
		TestEqual(TEXT("wvtt FourCC"), F.FourCC, Make4CC('w','v','t','t'));
		TestEqual(TEXT("wvtt codec string"), F.RFC6381, FString(TEXT("wvtt")));
	}
	{
		FFormat F;
		F.ExtraBoxes.Emplace(Make4CC('s','t','p','p'), TArray<uint8>());
		TestTrue(TEXT("stpp box accepted"), Setup(F));
		TestEqual(TEXT("stpp codec string"), F.RFC6381, FString(TEXT("stpp.ttml.im1t")));
		TestTrue(TEXT("TTML has no CSD"), F.CSD.IsEmpty());
	}
	{
		// BitRateBox (ISO/IEC 14496-12 8.5.2.2): bufferSizeDB, maxBitrate, avgBitrate.
		TArray<uint8> Btrt;
		AppendBE32(Btrt, 0x3000);
		AppendBE32(Btrt, 5000000);
		AppendBE32(Btrt, 3000000);
		FFormat F;
		F.RFC6381 = TEXT("avc1.640028");
		F.ExtraBoxes.Emplace(Make4CC('b','t','r','t'), Btrt);
		TestTrue(TEXT("btrt accepted"), Setup(F));
		TestEqual(TEXT("Max bitrate"), F.Bitrate, 5000000u);
		TestEqual(TEXT("Average bitrate"), F.AverageBitrate, 3000000u);
	}
	return true;
}

/* ---------------------------------------------------------------- SEI messages ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSEIExtractTest, "Media.ElectraCodecs.Contract.SEIMessages.ExtractHDRMessages", TestFlags)
bool FElectraSEIExtractTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	TArray<FSEIMessage> Msgs;
	TestTrue(TEXT("SEI payload extracted"), ExtractSEIMessages(Msgs, SEI_HDR, sizeof(SEI_HDR), ESEIStreamType::H265, true));
	TestEqual(TEXT("Three messages"), Msgs.Num(), 3);
	if (Msgs.Num() != 3)
	{
		return true;
	}
	TestEqual(TEXT("MDCV type"), Msgs[0].PayloadType, (uint32)FSEIMessage::PT_mastering_display_colour_volume);
	TestEqual(TEXT("MDCV size without emulation prevention byte"), Msgs[0].Message.Num(), 24);
	TestEqual(TEXT("CLL type"), Msgs[1].PayloadType, (uint32)FSEIMessage::PT_content_light_level_info);
	TestEqual(TEXT("ATC type"), Msgs[2].PayloadType, (uint32)FSEIMessage::PT_alternative_transfer_characteristics);

	FSEImastering_display_colour_volume Mdcv;
	TestTrue(TEXT("MDCV parsed"), ParseFromSEIMessage(Mdcv, Msgs[0]));
	TestEqual(TEXT("First primary is green x (stream order)"), (int32)Mdcv.display_primaries_x[0], 8500);
	TestEqual(TEXT("Third primary is red y"), (int32)Mdcv.display_primaries_y[2], 14600);
	TestEqual(TEXT("White point x"), (int32)Mdcv.white_point_x, 15635);
	TestEqual(TEXT("Max luminance"), Mdcv.max_display_mastering_luminance, 10000000u);
	TestEqual(TEXT("Min luminance after emulation prevention removal"), Mdcv.min_display_mastering_luminance, 50u);

	FSEIcontent_light_level_info Cll;
	TestTrue(TEXT("CLL parsed"), ParseFromSEIMessage(Cll, Msgs[1]));
	TestEqual(TEXT("MaxCLL"), (int32)Cll.max_content_light_level, 1000);
	TestEqual(TEXT("MaxFALL"), (int32)Cll.max_pic_average_light_level, 400);

	FSEIalternative_transfer_characteristics Atc;
	TestTrue(TEXT("ATC parsed"), ParseFromSEIMessage(Atc, Msgs[2]));
	TestEqual(TEXT("Preferred transfer HLG"), (int32)Atc.preferred_transfer_characteristics, 18);

	// A message is only parsed by the parser for its own payload type and size.
	TestFalse(TEXT("CLL message is not an MDCV"), ParseFromSEIMessage(Mdcv, Msgs[1]));
	TestFalse(TEXT("MDCV message is not a CLL"), ParseFromSEIMessage(Cll, Msgs[0]));
	TestFalse(TEXT("MDCV message is not an ATC"), ParseFromSEIMessage(Atc, Msgs[0]));
	FSEIMessage Short = Msgs[0];
	Short.Message.SetNum(23);
	TestFalse(TEXT("Short MDCV rejected"), ParseFromSEIMessage(Mdcv, Short));
	FSEIMessage ShortCll = Msgs[1];
	ShortCll.Message.SetNum(3);
	TestFalse(TEXT("Short CLL rejected"), ParseFromSEIMessage(Cll, ShortCll));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSEIPayloadHeaderTest, "Media.ElectraCodecs.Contract.SEIMessages.PayloadHeaderAndTruncation", TestFlags)
bool FElectraSEIPayloadHeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	{
		// H.264 7.3.2.3.1: payload type and size are coded as runs of 0xFF plus a last byte. 0xFF 0x05 is type 260.
		const uint8 Sei[] = { 0xff, 0x05, 0x02, 0xaa, 0xbb, 0x80 };
		TArray<FSEIMessage> Msgs;
		TestTrue(TEXT("Extended type extracted"), ExtractSEIMessages(Msgs, Sei, sizeof(Sei), ESEIStreamType::H264, true));
		TestEqual(TEXT("One message"), Msgs.Num(), 1);
		if (Msgs.Num() == 1)
		{
			TestEqual(TEXT("Type 260"), Msgs[0].PayloadType, 260u);
			TestEqual(TEXT("Two payload bytes"), Msgs[0].Message.Num(), 2);
		}
	}
	{
		// Payload size of 300 coded as 0xFF 0x2D.
		TArray<uint8> Sei;
		Append(Sei, { 0x05, 0xff, 0x2d });
		for(int32 i=0; i<300; ++i)
		{
			Sei.Add((uint8)(1 + (i % 200)));
		}
		Sei.Add(0x80);
		TArray<FSEIMessage> Msgs;
		TestTrue(TEXT("Extended size extracted"), ExtractSEIMessages(Msgs, Sei.GetData(), Sei.Num(), ESEIStreamType::H264, true));
		TestTrue(TEXT("300 byte payload"), Msgs.Num() == 1 && Msgs[0].Message.Num() == 300);
	}
	{
		// A payload size larger than the remaining data is an error.
		const uint8 Sei[] = { 0x89, 0x18, 0x21, 0x34, 0x9b, 0xaa, 0x19, 0x96, 0x08, 0xfc };
		TArray<FSEIMessage> Msgs;
		TestFalse(TEXT("Truncated payload rejected"), ExtractSEIMessages(Msgs, Sei, sizeof(Sei), ESEIStreamType::H265, true));
	}
	{
		// The data ends inside the payload type.
		const uint8 Sei[] = { 0xff, 0xff };
		TArray<FSEIMessage> Msgs;
		TestFalse(TEXT("Data ending in the type rejected"), ExtractSEIMessages(Msgs, Sei, sizeof(Sei), ESEIStreamType::H264, true));
	}
	{
		// The data ends after the payload type, before the size.
		const uint8 Sei[] = { 0x04 };
		TArray<FSEIMessage> Msgs;
		TestFalse(TEXT("Data without size rejected"), ExtractSEIMessages(Msgs, Sei, sizeof(Sei), ESEIStreamType::H264, true));
	}
	return true;
}

/* ---------------------------------------------------------------- HDR boxes ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHDRBoxesTest, "Media.ElectraCodecs.Contract.HDRBoxes.BuildAndParse", TestFlags)
bool FElectraHDRBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	{
		// BuildMDCVBox takes R,G,B and writes the box in G,B,R order (header comment in ElectraUtilsMPEGVideo.cpp).
		FSEImastering_display_colour_volume In;
		In.display_primaries_x[0] = 35400; In.display_primaries_y[0] = 14600;
		In.display_primaries_x[1] = 8500; In.display_primaries_y[1] = 39850;
		In.display_primaries_x[2] = 6550; In.display_primaries_y[2] = 2300;
		In.white_point_x = 15635; In.white_point_y = 16450;
		In.max_display_mastering_luminance = 10000000;
		In.min_display_mastering_luminance = 50;
		const TArray<uint8> Box = BuildMDCVBox(In);
		TestEqual(TEXT("MDCV box size"), Box.Num(), 24);
		const TArray<uint8> Expected(&SEI_HDR[2], 20);
		TestTrue(TEXT("MDCV box primaries and white point in G,B,R order"), Box.Num() == 24 && FMemory::Memcmp(Box.GetData(), Expected.GetData(), 20) == 0);
		FSEImastering_display_colour_volume Out;
		TestTrue(TEXT("MDCV box parsed"), ParseFromMDCVBox(Out, Box));
		TestEqual(TEXT("Parsed box keeps stream order: green first"), (int32)Out.display_primaries_x[0], 8500);
		TestEqual(TEXT("Parsed box keeps stream order: red last"), (int32)Out.display_primaries_x[2], 35400);
		TestEqual(TEXT("Max luminance"), Out.max_display_mastering_luminance, 10000000u);
		TestEqual(TEXT("Min luminance"), Out.min_display_mastering_luminance, 50u);
		TestFalse(TEXT("Truncated MDCV box rejected"), ParseFromMDCVBox(Out, TConstArrayView<uint8>(Box.GetData(), 23)));
		TestFalse(TEXT("Empty MDCV box rejected"), ParseFromMDCVBox(Out, TConstArrayView<uint8>()));
	}
	{
		FSEIcontent_light_level_info In;
		In.max_content_light_level = 1000;
		In.max_pic_average_light_level = 400;
		const TArray<uint8> Clli = BuildCLLIBox(In);
		const uint8 Expected[] = { 0x03, 0xe8, 0x01, 0x90 };
		TestTrue(TEXT("CLLI box bytes"), Clli == TArray<uint8>(Expected, sizeof(Expected)));
		FSEIcontent_light_level_info Out;
		TestTrue(TEXT("CLLI parsed"), ParseFromCLLIBox(Out, Clli));
		TestTrue(TEXT("CLLI round trip"), Out == In);
		TestFalse(TEXT("Short CLLI rejected"), ParseFromCLLIBox(Out, TConstArrayView<uint8>(Expected, 3)));

		// 'COLL' is a full box; version 0 carries the same payload as 'clli'.
		TArray<uint8> Coll = FullBox(Expected, sizeof(Expected));
		FSEIcontent_light_level_info FromColl;
		TestTrue(TEXT("COLL version 0 parsed"), ParseFromCOLLBox(FromColl, Coll));
		TestTrue(TEXT("COLL values"), FromColl == In);
		Coll[0] = 1;
		TestFalse(TEXT("COLL version 1 rejected"), ParseFromCOLLBox(FromColl, Coll));
		TestFalse(TEXT("COLL without payload rejected"), ParseFromCOLLBox(FromColl, TConstArrayView<uint8>(Coll.GetData(), 4)));
	}
	{
		// ColourInformationBox (ISO/IEC 14496-12 12.1.5): nclx with full range flag.
		FCommonColorimetry In;
		In.colour_primaries = 9;
		In.transfer_characteristics = 16;
		In.matrix_coeffs = 9;
		In.video_full_range_flag = 1;
		const TArray<uint8> Colr = BuildCOLRBox(In);
		const uint8 Expected[] = { 'n', 'c', 'l', 'x', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x80 };
		TestTrue(TEXT("COLR box bytes"), Colr == TArray<uint8>(Expected, sizeof(Expected)));
		FCommonColorimetry Out;
		TestTrue(TEXT("COLR parsed"), ParseFromCOLRBox(Out, Colr));
		TestEqual(TEXT("Primaries"), (int32)Out.colour_primaries, 9);
		TestEqual(TEXT("Transfer"), (int32)Out.transfer_characteristics, 16);
		TestEqual(TEXT("Matrix"), (int32)Out.matrix_coeffs, 9);
		TestEqual(TEXT("Video format unspecified"), (int32)Out.video_format, 5);

		// QuickTime 'nclc' has no range byte.
		const uint8 Nclc[] = { 'n', 'c', 'l', 'c', 0x00, 0x01, 0x00, 0x01, 0x00, 0x01 };
		FCommonColorimetry FromNclc;
		TestTrue(TEXT("nclc parsed"), ParseFromCOLRBox(FromNclc, TConstArrayView<uint8>(Nclc, sizeof(Nclc))));
		TestEqual(TEXT("nclc BT.709"), (int32)FromNclc.colour_primaries, 1);
		TestEqual(TEXT("nclc limited range"), (int32)FromNclc.video_full_range_flag, 0);

		FCommonColorimetry Rejected;
		TestFalse(TEXT("nclx without range byte rejected"), ParseFromCOLRBox(Rejected, TConstArrayView<uint8>(Expected, 10)));
		const uint8 Prof[] = { 'p', 'r', 'o', 'f', 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x00 };
		TestFalse(TEXT("ICC profile colour type is not colorimetry"), ParseFromCOLRBox(Rejected, TConstArrayView<uint8>(Prof, sizeof(Prof))));
		TestFalse(TEXT("Empty COLR rejected"), ParseFromCOLRBox(Rejected, TConstArrayView<uint8>()));
	}
	return true;
}

/* ---------------------------------------------------------------- Colorimetry and HDR type ---------------------------------------------------------------- */

	TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> GetHDRInfo(Electra::MPEG::FHDRHelper& InHelper)
	{
		Electra::FParamDict Dict;
		InHelper.UpdateParamDict(Dict);
		return Dict.HaveKey(IDecoderOutputOptionNames::HDRInfo) ? Dict.GetValue(IDecoderOutputOptionNames::HDRInfo).GetSharedPointer<const IVideoDecoderHDRInformation>() : TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe>();
	}
	TSharedPtr<const IVideoDecoderColorimetry, ESPMode::ThreadSafe> GetColorimetry(Electra::MPEG::FColorimetryHelper& InHelper)
	{
		Electra::FParamDict Dict;
		InHelper.UpdateParamDict(Dict);
		return Dict.HaveKey(IDecoderOutputOptionNames::Colorimetry) ? Dict.GetValue(IDecoderOutputOptionNames::Colorimetry).GetSharedPointer<const IVideoDecoderColorimetry>() : TSharedPtr<const IVideoDecoderColorimetry, ESPMode::ThreadSafe>();
	}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHDRBoxesColrRangeTest, "Media.ElectraCodecs.Contract.HDRBoxes.ColrFullRangeFlagIsOneBit", TestFlags)
bool FElectraHDRBoxesColrRangeTest::RunTest(const FString& Parameters)
{
	/*
		ISO/IEC 14496-12 12.1.5.2 ColourInformationBox for colour_type 'nclx':
			unsigned int(16) colour_primaries; unsigned int(16) transfer_characteristics; unsigned int(16) matrix_coefficients;
			unsigned int(1) full_range_flag; unsigned int(7) reserved = 0;
		The flag is the top bit of the last byte; FCommonColorimetry::video_full_range_flag and
		IVideoDecoderColorimetry::FMPEGDefinition::VideoFullRangeFlag hold it as 0 or 1.
	*/
	using namespace ElectraDecodersUtil::MPEG;
	const uint8 FullRange[] = { 'n', 'c', 'l', 'x', 0x00, 0x01, 0x00, 0x01, 0x00, 0x01, 0x80 };
	FCommonColorimetry Out;
	TestTrue(TEXT("nclx parsed"), ParseFromCOLRBox(Out, TConstArrayView<uint8>(FullRange, sizeof(FullRange))));
	TestEqual(TEXT("Full range flag from the top bit"), (int32)Out.video_full_range_flag, 1);

	FCommonColorimetry In;
	In.video_full_range_flag = 1;
	FCommonColorimetry RoundTrip;
	TestTrue(TEXT("Built box parsed"), ParseFromCOLRBox(RoundTrip, BuildCOLRBox(In)));
	TestEqual(TEXT("Build and parse keep the flag"), (int32)RoundTrip.video_full_range_flag, 1);

	Electra::MPEG::FColorimetryHelper Helper;
	Helper.Update(TArray<uint8>(FullRange, sizeof(FullRange)));
	const TSharedPtr<const IVideoDecoderColorimetry, ESPMode::ThreadSafe> Colorimetry = GetColorimetry(Helper);
	TestTrue(TEXT("Colorimetry helper full range flag is 1"), Colorimetry.IsValid() && Colorimetry->GetMPEGDefinition()->VideoFullRangeFlag == 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraColorimetryHelperTest, "Media.ElectraCodecs.Contract.HDRHelper.ColorimetryUpdates", TestFlags)
bool FElectraColorimetryHelperTest::RunTest(const FString& Parameters)
{
	Electra::MPEG::FColorimetryHelper Helper;
	uint8 Cp = 0, Tc = 0, Mc = 0;
	TestFalse(TEXT("No values before an update"), Helper.GetCurrentValues(Cp, Tc, Mc));
	TestTrue(TEXT("Unspecified (2) values reported"), Cp == 2 && Tc == 2 && Mc == 2);

	Helper.Update(9, 16, 9, 0, 5);
	TestTrue(TEXT("Values after update"), Helper.GetCurrentValues(Cp, Tc, Mc));
	TestTrue(TEXT("BT.2020 PQ values"), Cp == 9 && Tc == 16 && Mc == 9);
	const TSharedPtr<const IVideoDecoderColorimetry, ESPMode::ThreadSafe> First = GetColorimetry(Helper);
	TestTrue(TEXT("Colorimetry in the output dictionary"), First.IsValid() && First->GetMPEGDefinition() && First->GetMPEGDefinition()->TransferCharacteristics == 16);

	// Unchanged values keep the same object so outputs can compare pointers.
	Helper.Update(9, 16, 9, 0, 5);
	TestTrue(TEXT("Same values keep the object"), GetColorimetry(Helper) == First);
	Helper.Update(9, 16, 9, 1, 5);
	TestTrue(TEXT("Changed range makes a new object"), GetColorimetry(Helper) != First);

	// Update from a COLR box.
	ElectraDecodersUtil::MPEG::FCommonColorimetry Bt709;
	Bt709.colour_primaries = 1;
	Bt709.transfer_characteristics = 1;
	Bt709.matrix_coeffs = 1;
	Helper.Update(ElectraDecodersUtil::MPEG::BuildCOLRBox(Bt709));
	Helper.GetCurrentValues(Cp, Tc, Mc);
	TestTrue(TEXT("COLR box values"), Cp == 1 && Tc == 1 && Mc == 1);
	const TSharedPtr<const IVideoDecoderColorimetry, ESPMode::ThreadSafe> FromBox = GetColorimetry(Helper);
	TestTrue(TEXT("COLR video format unspecified"), FromBox.IsValid() && FromBox->GetMPEGDefinition()->VideoFormat == 5);

	// Boxes that are not usable leave the current values alone.
	const uint8 Prof[] = { 'p', 'r', 'o', 'f', 0x00, 0x09, 0x00, 0x10, 0x00, 0x09, 0x00 };
	Helper.Update(TArray<uint8>(Prof, sizeof(Prof)));
	const uint8 ShortNclx[] = { 'n', 'c', 'l', 'x', 0x00, 0x09 };
	Helper.Update(TArray<uint8>(ShortNclx, sizeof(ShortNclx)));
	Helper.GetCurrentValues(Cp, Tc, Mc);
	TestTrue(TEXT("Unusable boxes ignored"), Cp == 1 && Tc == 1 && Mc == 1);

	Helper.Reset();
	TestFalse(TEXT("No values after reset"), Helper.GetCurrentValues(Cp, Tc, Mc));
	TestFalse(TEXT("No colorimetry object after reset"), GetColorimetry(Helper).IsValid());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHDRHelperSEITest, "Media.ElectraCodecs.Contract.HDRHelper.HDRTypeFromSEI", TestFlags)
bool FElectraHDRHelperSEITest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	TArray<FSEIMessage> Seis;
	ExtractSEIMessages(Seis, SEI_HDR, sizeof(SEI_HDR), ESEIStreamType::H265, true);
	TestEqual(TEXT("Fixture has three SEI"), Seis.Num(), 3);
	TArray<FSEIMessage> MdcvAndCll;
	for(const FSEIMessage& S : Seis)
	{
		if (S.PayloadType != FSEIMessage::PT_alternative_transfer_characteristics)
		{
			MdcvAndCll.Add(S);
		}
	}

	Electra::MPEG::FColorimetryHelper Pq;
	Pq.Update(9, 16, 9, 0, 5);
	{
		// 10 bit BT.2020 PQ with mastering display and content light level metadata is HDR10.
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		Helper.Update(10, Pq, MdcvAndCll, TArray<FSEIMessage>(), true);
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("HDR info made"), Info.IsValid());
		if (Info.IsValid())
		{
			TestTrue(TEXT("HDR10"), Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HDR10);
			const FVideoDecoderHDRMetadata_mastering_display_colour_volume* M = Info->GetMasteringDisplayColourVolume();
			TestNotNull(TEXT("Mastering display"), M);
			if (M)
			{
				// The output is in R,G,B order and in chromaticity / cd/m2 units (ST 2086 scale 0.00002 and 0.0001).
				TestEqual(TEXT("Red x"), M->display_primaries_x[0], 0.708f, 0.0001f);
				TestEqual(TEXT("Red y"), M->display_primaries_y[0], 0.292f, 0.0001f);
				TestEqual(TEXT("Green x"), M->display_primaries_x[1], 0.17f, 0.0001f);
				TestEqual(TEXT("Blue y"), M->display_primaries_y[2], 0.046f, 0.0001f);
				TestEqual(TEXT("White x"), M->white_point_x, 0.3127f, 0.0001f);
				TestEqual(TEXT("Max luminance"), M->max_display_mastering_luminance, 1000.0f, 0.01f);
				TestEqual(TEXT("Min luminance"), M->min_display_mastering_luminance, 0.005f, 0.0001f);
			}
			const FVideoDecoderHDRMetadata_content_light_level_info* L = Info->GetContentLightLevelInfo();
			TestTrue(TEXT("Content light level"), L && L->max_content_light_level == 1000 && L->max_pic_average_light_level == 400);
		}

		// The same SEI again changes nothing: the info object is kept.
		Helper.Update(10, Pq, TArray<FSEIMessage>(), MdcvAndCll, false);
		TestTrue(TEXT("Unchanged SEI keeps the info object"), GetHDRInfo(Helper) == Info);
		Helper.Reset();
		TestFalse(TEXT("Reset clears the info"), GetHDRInfo(Helper).IsValid());
	}
	{
		// Only content light level: PQ10, not HDR10.
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		FVideoDecoderHDRMetadata_content_light_level_info Cll;
		Cll.max_content_light_level = 1000;
		Helper.Update(10, Pq, TOptional<FVideoDecoderHDRMetadata_mastering_display_colour_volume>(), TOptional<FVideoDecoderHDRMetadata_content_light_level_info>(Cll));
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("PQ10 without mastering display"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::PQ10);
	}
	{
		// 8 bit PQ is not one of the 10 bit HDR types.
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		Helper.Update(8, Pq, MdcvAndCll, TArray<FSEIMessage>(), true);
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("8 bit PQ is unknown"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::Unknown);
	}
	{
		// BT.2020 with SDR transfer (14) plus an alternative transfer characteristics SEI asking for HLG (18) is HLG10.
		Electra::MPEG::FColorimetryHelper Sdr2020;
		Sdr2020.Update(9, 14, 9, 0, 5);
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		Helper.Update(10, Sdr2020, Seis, TArray<FSEIMessage>(), true);
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("HLG10 from alternative transfer"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HLG10);

		Electra::MPEG::FHDRHelper NoAtc;
		NoAtc.Reset();
		NoAtc.Update(10, Sdr2020, MdcvAndCll, TArray<FSEIMessage>(), true);
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> NoAtcInfo = GetHDRInfo(NoAtc);
		TestTrue(TEXT("Transfer 14 alone is not HDR"), NoAtcInfo.IsValid() && NoAtcInfo->GetHDRType() == IVideoDecoderHDRInformation::EType::Unknown);
	}
	{
		Electra::MPEG::FColorimetryHelper Hlg;
		Hlg.Update(9, 18, 9, 0, 5);
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		FVideoDecoderHDRMetadata_content_light_level_info Cll;
		Helper.Update(12, Hlg, TOptional<FVideoDecoderHDRMetadata_mastering_display_colour_volume>(), TOptional<FVideoDecoderHDRMetadata_content_light_level_info>(Cll));
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("12 bit HLG is HLG10"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HLG10);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHDRHelperBoxesTest, "Media.ElectraCodecs.Contract.HDRHelper.HDRTypeFromBoxes", TestFlags)
bool FElectraHDRHelperBoxesTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG;
	Electra::MPEG::FColorimetryHelper Pq;
	Pq.Update(9, 16, 9, 0, 5);
	const TArray<uint8> Mdcv(&SEI_HDR[2], 20);
	TArray<uint8> MdcvBox = Mdcv;
	Append(MdcvBox, { 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x32 });
	const uint8 Clli[] = { 0x03, 0xe8, 0x01, 0x90 };
	{
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		Helper.UpdateFromMPEGBoxes(10, Pq, MdcvBox, TArray<uint8>(Clli, sizeof(Clli)));
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("HDR10 from mdcv and clli boxes"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HDR10);
		if (Info.IsValid() && Info->GetMasteringDisplayColourVolume())
		{
			TestEqual(TEXT("Box red x"), Info->GetMasteringDisplayColourVolume()->display_primaries_x[0], 0.708f, 0.0001f);
			TestEqual(TEXT("Box blue x"), Info->GetMasteringDisplayColourVolume()->display_primaries_x[2], 0.131f, 0.0001f);
		}
	}
	{
		// A truncated mdcv box is not used: no mastering display, so not HDR10.
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		Helper.UpdateFromMPEGBoxes(10, Pq, TArray<uint8>(MdcvBox.GetData(), 20), TArray<uint8>(Clli, sizeof(Clli)));
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("Info object made"), Info.IsValid());
		TestTrue(TEXT("Truncated mdcv gives no mastering display"), Info.IsValid() && Info->GetMasteringDisplayColourVolume() == nullptr);
	}
	{
		// The UpdateWith() calls feed parsed SEI structures directly.
		Electra::MPEG::FHDRHelper Helper;
		Helper.Reset();
		FSEImastering_display_colour_volume M;
		TestTrue(TEXT("Parse fixture box"), ParseFromMDCVBox(M, MdcvBox));
		FSEIcontent_light_level_info L;
		L.max_content_light_level = 4000;
		Helper.UpdateWith(M);
		Helper.UpdateWith(L);
		Helper.SetHDRType(10, Pq);
		const TSharedPtr<const IVideoDecoderHDRInformation, ESPMode::ThreadSafe> Info = GetHDRInfo(Helper);
		TestTrue(TEXT("HDR10 from UpdateWith"), Info.IsValid() && Info->GetHDRType() == IVideoDecoderHDRInformation::EType::HDR10);
		TestTrue(TEXT("MaxCLL from UpdateWith"), Info.IsValid() && Info->GetContentLightLevelInfo() && Info->GetContentLightLevelInfo()->max_content_light_level == 4000);
	}
	return true;
}

/* ---------------------------------------------------------------- Audio channel mapper ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraChannelMapperLayoutsTest, "Media.ElectraCodecs.Contract.ChannelMapper.ChannelConfigurationLayouts", TestFlags)
bool FElectraChannelMapperLayoutsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23001-8 channel configurations mapped to the resampler layouts (mono, stereo, 3.0, quad, 5.0, 5.1, 7.1).
	struct FCase
	{
		uint32 Config;
		int32 NumTargetChannels;
	};
	const FCase Cases[] = {
		{ 1, 1 }, { 2, 2 }, { 3, 3 }, { 4, 3 }, { 5, 5 }, { 6, 6 }, { 7, 6 }, { 8, 2 },
		{ 9, 2 }, { 10, 4 }, { 11, 6 }, { 12, 8 }, { 13, 8 }, { 14, 6 }
	};
	for(const FCase& C : Cases)
	{
		Electra::FAudioChannelMapper Mapper;
		TestTrue(FString::Printf(TEXT("Configuration %u accepted"), C.Config), Mapper.Initialize(2, C.Config));
		TestTrue(FString::Printf(TEXT("Configuration %u initialized"), C.Config), Mapper.IsInitialized());
		TestEqual(FString::Printf(TEXT("Configuration %u output channels"), C.Config), Mapper.GetNumTargetChannels(), C.NumTargetChannels);
	}
	Electra::FAudioChannelMapper Mapper;
	TestFalse(TEXT("Configuration 0 (defined elsewhere) rejected"), Mapper.Initialize(2, 0u));
	TestFalse(TEXT("Reserved configuration 15 rejected"), Mapper.Initialize(4, 15u));
	TestFalse(TEXT("Not initialized after rejection"), Mapper.IsInitialized());
	TestTrue(TEXT("Initialize again"), Mapper.Initialize(4, 2u));
	Mapper.Reset();
	TestFalse(TEXT("Not initialized after reset"), Mapper.IsInitialized());
	TestEqual(TEXT("No channels after reset"), Mapper.GetNumTargetChannels(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraChannelMapperMapTest, "Media.ElectraCodecs.Contract.ChannelMapper.MapsToResamplerOrder", TestFlags)
bool FElectraChannelMapperMapTest::RunTest(const FString& Parameters)
{
	{
		// AAC 5.1 order C, L, R, Ls, Rs, LFE becomes L, R, C, LFE, Ls, Rs.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("5.1 accepted"), Mapper.Initialize(2, 6u));
		const int32 NumFrames = 3;
		TArray<int16> In, Out;
		for(int32 f=0; f<NumFrames; ++f)
		{
			for(int32 c=0; c<6; ++c)
			{
				In.Add((int16)(f * 100 + c));
			}
		}
		Out.SetNumZeroed(NumFrames * 6);
		Mapper.MapChannels(Out.GetData(), Out.Num() * sizeof(int16), In.GetData(), In.Num() * sizeof(int16), NumFrames);
		const int32 SourceOf[6] = { 1, 2, 0, 5, 3, 4 };
		bool bAllOk = true;
		for(int32 f=0; f<NumFrames; ++f)
		{
			for(int32 c=0; c<6; ++c)
			{
				bAllOk = bAllOk && Out[f * 6 + c] == (int16)(f * 100 + SourceOf[c]);
			}
		}
		TestTrue(TEXT("5.1 reordered for every frame"), bAllOk);
	}
	{
		// 22.2 (configuration 13) keeps only the channels the resampler knows: the 7.1 layout with silent Ls and Rs.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("22.2 accepted"), Mapper.Initialize(4, 13u));
		TArray<float> In, Out;
		for(int32 c=0; c<24; ++c)
		{
			In.Add((float)(c + 1));
		}
		Out.Init(-1.0f, 8);
		Mapper.MapChannels(Out.GetData(), Out.Num() * sizeof(float), In.GetData(), In.Num() * sizeof(float), 1);
		// Source order: C=0, Lc=1, Rc=2, L=3, R=4, Lss=5, Rss=6, Lsr=7, Rsr=8, Cs=9, LFE=10, ...
		const float Expected[8] = { 4.0f, 5.0f, 1.0f, 11.0f, 0.0f, 0.0f, 8.0f, 9.0f };
		bool bAllOk = true;
		for(int32 c=0; c<8; ++c)
		{
			bAllOk = bAllOk && Out[c] == Expected[c];
		}
		TestTrue(TEXT("22.2 mapped to 7.1 with silent side channels"), bAllOk);
	}
	{
		// A layout already in resampler order is copied as is, limited to the smaller buffer.
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("Stereo accepted"), Mapper.Initialize(2, 2u));
		const int16 In[4] = { 1, 2, 3, 4 };
		int16 Out[4] = { 9, 9, 9, 9 };
		Mapper.MapChannels(Out, 3 * sizeof(int16), In, sizeof(In), 2);
		TestTrue(TEXT("Direct copy limited to output size"), Out[0] == 1 && Out[1] == 2 && Out[2] == 3 && Out[3] == 9);
	}
	{
		// An explicit layout with unsupported channels drops them.
		using ECP = IElectraDecoderAudioOutput::EChannelPosition;
		const Electra::FAudioChannelMapper::FSourceLayout Layout[] = { { ECP::Cs }, { ECP::R }, { ECP::L } };
		Electra::FAudioChannelMapper Mapper;
		TestTrue(TEXT("Explicit layout accepted"), Mapper.Initialize(2, MakeArrayView(Layout)));
		TestEqual(TEXT("Back surround dropped"), Mapper.GetNumTargetChannels(), 2);
		const int16 In[3] = { 7, 20, 10 };
		int16 Out[2] = { 0, 0 };
		Mapper.MapChannels(Out, sizeof(Out), In, sizeof(In), 1);
		TestTrue(TEXT("L and R swapped into place"), Out[0] == 10 && Out[1] == 20);
	}
	return true;
}

/* ---------------------------------------------------------------- VP9 / VP8 frame headers ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP9HeaderKeyframeTest, "Media.ElectraCodecs.Contract.VP9Header.UncompressedHeader", TestFlags)
bool FElectraVP9HeaderKeyframeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::VPxVideo;
	{
		// VP9 bitstream 6.2: profile 0 key frame, BT.709 limited range, 1920x1080.
		const uint8 Frame[] = { 0x82, 0x49, 0x83, 0x42, 0x40, 0x77, 0xf0, 0x43, 0x70 };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Profile 0 key frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestTrue(TEXT("Key frame"), H.IsKeyframe());
		TestEqual(TEXT("Profile 0"), H.GetProfile(), 0);
		TestEqual(TEXT("8 bit"), H.GetBitDepth(), 8);
		TestTrue(TEXT("Shown"), H.show_frame == 1);
		TestTrue(TEXT("BT.709"), H.GetColorSpace() == FVP9UncompressedHeader::CS_BT_709);
		TestTrue(TEXT("Studio swing"), H.GetColorRange() == FVP9UncompressedHeader::CR_StudioSwing);
		TestTrue(TEXT("4:2:0"), H.GetSubSampling() == FVP9UncompressedHeader::SS_YUV_420);
		TestEqual(TEXT("Width"), H.frame_width, 1920u);
		TestEqual(TEXT("Height"), H.frame_height, 1080u);
		TestEqual(TEXT("Render width equals frame width"), H.render_width, 1920u);
		TestEqual(TEXT("Render height equals frame height"), H.render_height, 1080u);
	}
	{
		// Profile 2 key frame, 12 bit, BT.2020, 3840x2160.
		const uint8 Frame[] = { 0x92, 0x49, 0x83, 0x42, 0xd0, 0x77, 0xf8, 0x43, 0x78 };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Profile 2 key frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestEqual(TEXT("Profile 2"), H.GetProfile(), 2);
		TestEqual(TEXT("12 bit"), H.GetBitDepth(), 12);
		TestTrue(TEXT("BT.2020"), H.GetColorSpace() == FVP9UncompressedHeader::CS_BT_2020);
		TestEqual(TEXT("UHD width"), H.frame_width, 3840u);
		TestEqual(TEXT("UHD height"), H.frame_height, 2160u);
	}
	{
		// Profile 3 key frame, sRGB: full range and 4:4:4 are implied.
		const uint8 Frame[] = { 0xb1, 0x24, 0xc1, 0xa1, 0x38, 0x00, 0xfc, 0x00, 0x7c };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Profile 3 RGB parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestEqual(TEXT("Profile 3"), H.GetProfile(), 3);
		TestEqual(TEXT("10 bit"), H.GetBitDepth(), 10);
		TestTrue(TEXT("sRGB"), H.GetColorSpace() == FVP9UncompressedHeader::CS_RGB);
		TestTrue(TEXT("Full swing"), H.GetColorRange() == FVP9UncompressedHeader::CR_FullSwing);
		TestTrue(TEXT("4:4:4"), H.GetSubSampling() == FVP9UncompressedHeader::SS_YUV_444);
		TestEqual(TEXT("Width"), H.frame_width, 64u);
		TestEqual(TEXT("Height"), H.frame_height, 32u);
	}
	{
		// Profile 1 with 4:2:2: subsampling_x 1, subsampling_y 0.
		const uint8 Frame[] = { 0xa2, 0x49, 0x83, 0x42, 0x58, 0x0e, 0xfe, 0x08, 0x6e };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Profile 1 key frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestEqual(TEXT("Profile 1"), H.GetProfile(), 1);
		TestTrue(TEXT("Full range"), H.GetColorRange() == FVP9UncompressedHeader::CR_FullSwing);
		TestEqual(TEXT("subsampling_x"), (int32)H.subsampling_x, 1);
		TestEqual(TEXT("subsampling_y"), (int32)H.subsampling_y, 0);
	}
	{
		// show_existing_frame with frame_to_show_map_idx 5 ends the header.
		const uint8 Frame[] = { 0x8d };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Show existing frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestEqual(TEXT("Show existing"), (int32)H.show_existing_frame, 1);
		TestEqual(TEXT("Frame index"), (int32)H.frame_to_show_map_idx, 5);
	}
	{
		// Inter frame: no frame size in the uncompressed header part that is parsed.
		const uint8 Frame[] = { 0x86, 0x80, 0x00 };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Inter frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestFalse(TEXT("Not a key frame"), H.IsKeyframe());
		TestEqual(TEXT("Not intra only"), (int32)H.intra_only, 0);
		TestEqual(TEXT("reset_frame_context"), (int32)H.reset_frame_context, 2);
		TestEqual(TEXT("No size"), H.frame_width, 0u);
	}
	{
		// Hidden intra-only frame in profile 0 with a different render size.
		const uint8 Frame[] = { 0x84, 0x89, 0x30, 0x68, 0x5f, 0xe0, 0x4f, 0xe0, 0x2c, 0xf0, 0x13, 0xf0, 0x0b, 0x30 };
		FVP9UncompressedHeader H;
		TestTrue(TEXT("Intra only frame parsed"), ParseVP9UncompressedHeader(H, Frame, sizeof(Frame)));
		TestEqual(TEXT("Intra only"), (int32)H.intra_only, 1);
		TestTrue(TEXT("Profile 0 intra only is BT.601"), H.GetColorSpace() == FVP9UncompressedHeader::CS_BT_601);
		TestTrue(TEXT("Profile 0 intra only is 4:2:0"), H.GetSubSampling() == FVP9UncompressedHeader::SS_YUV_420);
		TestEqual(TEXT("Frame width"), H.frame_width, 640u);
		TestEqual(TEXT("Frame height"), H.frame_height, 360u);
		TestEqual(TEXT("Render width"), H.render_width, 320u);
		TestEqual(TEXT("Render height"), H.render_height, 180u);
	}
	{
		FVP9UncompressedHeader H;
		const uint8 BadMarker[] = { 0xc0, 0x00 };
		TestFalse(TEXT("frame_marker other than 2 rejected"), ParseVP9UncompressedHeader(H, BadMarker, sizeof(BadMarker)));
		const uint8 BadSync[] = { 0x82, 0x49, 0x83, 0x43, 0x40, 0x77, 0xf0, 0x43, 0x70 };
		FVP9UncompressedHeader H2;
		TestFalse(TEXT("Wrong frame sync code rejected"), ParseVP9UncompressedHeader(H2, BadSync, sizeof(BadSync)));
		const uint8 Reserved[] = { 0xa2, 0x49, 0x83, 0x42, 0x42, 0x0e, 0xfe, 0x08, 0x6e };
		FVP9UncompressedHeader H3;
		TestFalse(TEXT("Profile 1 reserved_zero set rejected"), ParseVP9UncompressedHeader(H3, Reserved, sizeof(Reserved)));
		FVP9UncompressedHeader H4;
		TestFalse(TEXT("No data rejected"), ParseVP9UncompressedHeader(H4, nullptr, 0));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP9HeaderSubsamplingTest, "Media.ElectraCodecs.Contract.VP9Header.SubsamplingFollowsColorConfig", TestFlags)
bool FElectraVP9HeaderSubsamplingTest::RunTest(const FString& Parameters)
{
	/*
		VP9 bitstream specification 7.2 (color_config semantics) table:
			subsampling_x 0, subsampling_y 0: YUV 4:4:4
			subsampling_x 0, subsampling_y 1: YUV 4:4:0
			subsampling_x 1, subsampling_y 0: YUV 4:2:2
			subsampling_x 1, subsampling_y 1: YUV 4:2:0
	*/
	using namespace ElectraDecodersUtil::VPxVideo;
	const uint8 Frame422[] = { 0xa2, 0x49, 0x83, 0x42, 0x58, 0x0e, 0xfe, 0x08, 0x6e };
	FVP9UncompressedHeader H422;
	TestTrue(TEXT("4:2:2 frame parsed"), ParseVP9UncompressedHeader(H422, Frame422, sizeof(Frame422)));
	TestEqual(TEXT("subsampling_x 1, subsampling_y 0 is 4:2:2"), (int32)H422.GetSubSampling(), (int32)FVP9UncompressedHeader::SS_YUV_422);
	const uint8 Frame440[] = { 0xa2, 0x49, 0x83, 0x42, 0x44, 0x0e, 0xfe, 0x08, 0x6e };
	FVP9UncompressedHeader H440;
	TestTrue(TEXT("4:4:0 frame parsed"), ParseVP9UncompressedHeader(H440, Frame440, sizeof(Frame440)));
	TestEqual(TEXT("subsampling_x 0, subsampling_y 1 is 4:4:0"), (int32)H440.GetSubSampling(), (int32)FVP9UncompressedHeader::SS_YUV_440);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP9SuperframeTest, "Media.ElectraCodecs.Contract.VP9Header.SuperframeIndex", TestFlags)
bool FElectraVP9SuperframeTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::VPxVideo;
	{
		// VP9 bitstream Annex B: two frames (3 and 2 bytes) with a one byte per size superframe index.
		const uint8 Data[] = { 0x82, 0x49, 0x83, 0x86, 0x80, 0xc1, 0x03, 0x02, 0xc1 };
		TArray<uint32> Sizes;
		TestTrue(TEXT("Superframe parsed"), GetVP9SuperframeSizes(Sizes, Data, sizeof(Data)));
		TestTrue(TEXT("Frame sizes 3 and 2"), Sizes.Num() == 2 && Sizes[0] == 3 && Sizes[1] == 2);
	}
	{
		// Two byte little endian sizes (0x0103 and 0x0002).
		TArray<uint8> Data;
		Data.SetNumZeroed(0x0103 + 2);
		Append(Data, { 0xc9, 0x03, 0x01, 0x02, 0x00, 0xc9 });
		TArray<uint32> Sizes;
		TestTrue(TEXT("Two byte superframe parsed"), GetVP9SuperframeSizes(Sizes, Data.GetData(), Data.Num()));
		TestTrue(TEXT("Little endian sizes"), Sizes.Num() == 2 && Sizes[0] == 0x0103 && Sizes[1] == 2);
	}
	{
		// No index: the whole buffer is one frame.
		const uint8 Data[] = { 0x82, 0x49, 0x83, 0x42, 0x00 };
		TArray<uint32> Sizes;
		TestTrue(TEXT("Single frame parsed"), GetVP9SuperframeSizes(Sizes, Data, sizeof(Data)));
		TestTrue(TEXT("One frame of the full size"), Sizes.Num() == 1 && Sizes[0] == sizeof(Data));
	}
	{
		// The first byte of the index must repeat the marker.
		const uint8 Data[] = { 0x82, 0x49, 0x83, 0x86, 0x80, 0xc0, 0x03, 0x02, 0xc1 };
		TArray<uint32> Sizes;
		TestFalse(TEXT("Index with a different first marker rejected"), GetVP9SuperframeSizes(Sizes, Data, sizeof(Data)));
		TestFalse(TEXT("No data rejected"), GetVP9SuperframeSizes(Sizes, nullptr, 0));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraVP8HeaderTest, "Media.ElectraCodecs.Contract.VP8Header.FrameTag", TestFlags)
bool FElectraVP8HeaderTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::VPxVideo;
	{
		// RFC 6386 9.1: key frame tag (key_frame bit 0), show_frame, start code 9d 01 2a, 640x480 with scaling bits set on the width.
		const uint8 Frame[] = { 0x10, 0x00, 0x00, 0x9d, 0x01, 0x2a, 0x80, 0x42, 0xe0, 0x01 };
		FVP8UncompressedHeader H;
		TestTrue(TEXT("Key frame parsed"), ParseVP8UncompressedHeader(H, Frame, sizeof(Frame)));
		TestTrue(TEXT("Key frame"), H.IsKeyframe());
		TestEqual(TEXT("Shown"), (int32)H.show_frame, 1);
		TestEqual(TEXT("Version 0"), (int32)H.version, 0);
		TestEqual(TEXT("Width without scaling bits"), (int32)H.horizontal_size_code, 640);
		TestEqual(TEXT("Height"), (int32)H.vertical_size_code, 480);
	}
	{
		const uint8 Frame[] = { 0x15, 0x00, 0x00 };
		FVP8UncompressedHeader H;
		TestTrue(TEXT("Inter frame parsed"), ParseVP8UncompressedHeader(H, Frame, sizeof(Frame)));
		TestFalse(TEXT("Inter frame"), H.IsKeyframe());
		TestEqual(TEXT("Version 2"), (int32)H.version, 2);
	}
	{
		FVP8UncompressedHeader H;
		const uint8 BadStart[] = { 0x10, 0x00, 0x00, 0x9d, 0x01, 0x2b, 0x80, 0x02, 0xe0, 0x01 };
		TestFalse(TEXT("Wrong start code rejected"), ParseVP8UncompressedHeader(H, BadStart, sizeof(BadStart)));
		const uint8 ShortKey[] = { 0x10, 0x00, 0x00, 0x9d, 0x01, 0x2a, 0x80, 0x02, 0xe0 };
		TestFalse(TEXT("Key frame shorter than 10 bytes rejected"), ParseVP8UncompressedHeader(H, ShortKey, sizeof(ShortKey)));
		const uint8 Experimental[] = { 0x18, 0x00, 0x00 };
		TestFalse(TEXT("Experimental version rejected"), ParseVP8UncompressedHeader(H, Experimental, sizeof(Experimental)));
		const uint8 Tiny[] = { 0x10, 0x00 };
		TestFalse(TEXT("Two byte frame rejected"), ParseVP8UncompressedHeader(H, Tiny, sizeof(Tiny)));
	}
	return true;
}

/* ---------------------------------------------------------------- Parameter sets to configuration records ---------------------------------------------------------------- */

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraParameterSetAvcCSDTest, "Media.ElectraCodecs.Contract.ParameterSetCSD.AvcRecordFromAnnexB", TestFlags)
bool FElectraParameterSetAvcCSDTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H264;
	{
		// ISO/IEC 14496-15 5.3.2.1: the record made from Annex B SPS + PPS equals a hand-made record.
		TArray<uint8> Csd;
		AppendStartCode(Csd, SPS_High1080p, sizeof(SPS_High1080p));
		AppendStartCode(Csd, PPS_High, sizeof(PPS_High));
		FAVCDecoderConfigurationRecord Rec;
		TestTrue(TEXT("High profile CSD accepted"), Rec.CreateFromCodecSpecificData(Csd));
		TestTrue(TEXT("Record bytes with high profile fields"), Rec.GetRawData() == MakeAvcC(SPS_High1080p, sizeof(SPS_High1080p), PPS_High, sizeof(PPS_High), true));
		TestEqual(TEXT("Profile"), (int32)Rec.GetAVCProfileIndication(), 100);
		TestEqual(TEXT("Level"), (int32)Rec.GetAVCLevelIndication(), 40);
	}
	{
		TArray<uint8> Csd;
		AppendStartCode(Csd, SPS_Baseline640, sizeof(SPS_Baseline640));
		AppendStartCode(Csd, PPS_Baseline, sizeof(PPS_Baseline));
		FAVCDecoderConfigurationRecord Rec;
		TestTrue(TEXT("Baseline CSD accepted"), Rec.CreateFromCodecSpecificData(Csd));
		TestTrue(TEXT("Baseline record has no high profile fields"), Rec.GetRawData() == MakeAvcC(SPS_Baseline640, sizeof(SPS_Baseline640), PPS_Baseline, sizeof(PPS_Baseline), false));
		TestEqual(TEXT("Constraint flags from SPS"), (int32)Rec.GetProfileCompatibility(), 0xc0);
	}
	{
		TArray<uint8> SpsOnly;
		AppendStartCode(SpsOnly, SPS_High1080p, sizeof(SPS_High1080p));
		FAVCDecoderConfigurationRecord Rec;
		TestFalse(TEXT("CSD without PPS rejected"), Rec.CreateFromCodecSpecificData(SpsOnly));
		TArray<uint8> PpsOnly;
		AppendStartCode(PpsOnly, PPS_High, sizeof(PPS_High));
		FAVCDecoderConfigurationRecord Rec2;
		TestFalse(TEXT("CSD without SPS rejected"), Rec2.CreateFromCodecSpecificData(PpsOnly));
		FAVCDecoderConfigurationRecord Rec3;
		TestFalse(TEXT("Empty CSD rejected"), Rec3.CreateFromCodecSpecificData(TConstArrayView<uint8>()));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraParameterSetHevcCSDTest, "Media.ElectraCodecs.Contract.ParameterSetCSD.HevcRecordAndVPS", TestFlags)
bool FElectraParameterSetHevcCSDTest::RunTest(const FString& Parameters)
{
	using namespace ElectraDecodersUtil::MPEG::H265;
	{
		TArray<uint8> Csd;
		AppendStartCode(Csd, VPS_Main, sizeof(VPS_Main));
		AppendStartCode(Csd, SPS_Main, sizeof(SPS_Main));
		AppendStartCode(Csd, PPS_Main, sizeof(PPS_Main));
		FHEVCDecoderConfigurationRecord Rec;
		TestTrue(TEXT("HEVC CSD accepted"), Rec.CreateFromCodecSpecificData(Csd));
		TestEqual(TEXT("Profile from SPS"), (int32)Rec.GetGeneralProfileIDC(), 1);
		TestEqual(TEXT("Level from SPS"), (int32)Rec.GetGeneralLevelIDC(), 120);
		TestEqual(TEXT("Compatibility flags from SPS"), Rec.GetGeneralProfileCompatibilityFlags(), 0x60000000u);
		FHEVCDecoderConfigurationRecord Reparsed;
		TestTrue(TEXT("Made record parses"), Reparsed.Parse(Rec.GetRawData()));
		TestEqual(TEXT("Made record codec string"), Reparsed.GetCodecSpecifierRFC6381(TEXT("hvc1")), FString(TEXT("hvc1.1.6.L120.90")));
		TestEqual(TEXT("One VPS"), Reparsed.GetVideoParameterSets().Num(), 1);
		TestEqual(TEXT("One SPS"), Reparsed.GetSequenceParameterSets().Num(), 1);
	}
	{
		TArray<uint8> NoSps;
		AppendStartCode(NoSps, VPS_Main, sizeof(VPS_Main));
		AppendStartCode(NoSps, PPS_Main, sizeof(PPS_Main));
		FHEVCDecoderConfigurationRecord Rec;
		TestFalse(TEXT("CSD without SPS rejected"), Rec.CreateFromCodecSpecificData(NoSps));
		FHEVCDecoderConfigurationRecord Rec2;
		TestFalse(TEXT("Empty CSD rejected"), Rec2.CreateFromCodecSpecificData(TConstArrayView<uint8>()));
	}
	{
		// ITU-T H.265 7.3.2.1 video parameter set of the Main fixture.
		FVideoParameterSet Vps;
		TestTrue(TEXT("VPS parsed"), ParseVideoParameterSet(Vps, VPS_Main, sizeof(VPS_Main)));
		TestEqual(TEXT("vps_video_parameter_set_id"), (int32)Vps.vps_video_parameter_set_id, 0);
		TestEqual(TEXT("vps_max_sub_layers_minus1"), (int32)Vps.vps_max_sub_layers_minus1, 0);
		TestEqual(TEXT("vps_temporal_id_nesting_flag"), (int32)Vps.vps_temporal_id_nesting_flag, 1);
		TestEqual(TEXT("general_profile_idc"), (int32)Vps.profile_tier_level.general_profile_idc, 1);
		TestEqual(TEXT("general_level_idc"), (int32)Vps.profile_tier_level.general_level_idc, 120);
		TestEqual(TEXT("vps_max_dec_pic_buffering_minus1"), (int32)Vps.vps_max_dec_pic_buffering_minus1[0], 4);
		TestEqual(TEXT("vps_max_num_reorder_pics"), (int32)Vps.vps_max_num_reorder_pics[0], 2);
		TestEqual(TEXT("No VPS timing"), (int32)Vps.vps_timing_info_present_flag, 0);

		// The SPS is not a VPS.
		FVideoParameterSet NotVps;
		AddExpectedError(TEXT("Not a VPS NALU"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("SPS NAL rejected as VPS"), ParseVideoParameterSet(NotVps, SPS_Main, sizeof(SPS_Main)));
	}
	return true;
}

} // namespace ElectraCodecParseTests

#endif
