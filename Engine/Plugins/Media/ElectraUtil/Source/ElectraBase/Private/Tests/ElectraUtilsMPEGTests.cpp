// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/Variant.h"
#include "Utilities/UtilsMPEG.h"
#include "Utilities/Utilities.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraUtilsMPEGTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	/*
		ES_Descriptor (ISO/IEC 14496-1 section 7.2.6.5) without optional fields and without a DecoderSpecificInfo:
		an H.264 video stream with buffer size 4096, max bitrate 1000000 and average bitrate 500000.
		The reserved bit after the upstream flag is 0 on purpose (the parser must tolerate it).
	*/
	static TArray<uint8> MinimalVideoESDS()
	{
		return {
			0x03, 0x15,							// ES_DescrTag, size 21
			0x00, 0x05,							// ES_ID
			0x00,								// no dependency, no URL, no OCR, priority 0
			0x04, 0x0d,							// DecoderConfigDescrTag, size 13
			0x21,								// objectTypeIndication: H.264
			0x10,								// streamType 4 (visual), upstream 0, reserved 0
			0x00, 0x10, 0x00,					// bufferSizeDB
			0x00, 0x0f, 0x42, 0x40,				// maxBitrate
			0x00, 0x07, 0xa1, 0x20,				// avgBitrate
			0x06, 0x01, 0x02					// SLConfigDescrTag, size 1, predefined = 2
		};
	}

	/** ID3v2.3 frame: 4 character id, 32 bit big endian size, two flag bytes, payload. */
	static TArray<uint8> ID3Frame(const char* InID, const TArray<uint8>& InPayload, uint8 InFlags2 = 0)
	{
		TArray<uint8> F(reinterpret_cast<const uint8*>(InID), 4);
		const uint32 N = (uint32)InPayload.Num();
		F.Append({ uint8(N >> 24), uint8(N >> 16), uint8(N >> 8), uint8(N), 0, InFlags2 });
		F.Append(InPayload);
		return F;
	}

	/** ID3v2.3 tag header with a sync-safe size followed by the frames. */
	static TArray<uint8> ID3Tag(const TArray<TArray<uint8>>& InFrames, uint8 InHeaderFlags = 0)
	{
		TArray<uint8> Frames;
		for (const TArray<uint8>& Frame : InFrames)
		{
			Frames.Append(Frame);
		}
		const uint32 N = (uint32)Frames.Num();
		TArray<uint8> T = { 'I', 'D', '3', 3, 0, InHeaderFlags, uint8((N >> 21) & 0x7f), uint8((N >> 14) & 0x7f), uint8((N >> 7) & 0x7f), uint8(N & 0x7f) };
		T.Append(Frames);
		return T;
	}

	static TArray<uint8> Latin1(const char* InText, bool bInTerminate)
	{
		TArray<uint8> P(reinterpret_cast<const uint8*>(InText), FCStringAnsi::Strlen(InText));
		if (bInTerminate)
		{
			P.Add(0);
		}
		return P;
	}

	static TArray<uint8> Bytes(const Electra::MPEG::FID3V2Metadata::FItem& InItem)
	{
		return InItem.Value.GetType() == EVariantTypes::ByteArray ? InItem.Value.GetValue<TArray<uint8>>() : TArray<uint8>();
	}

	static FString Text(Electra::MPEG::FID3V2Metadata& InMeta, uint32 InTag)
	{
		Electra::MPEG::FID3V2Metadata::FItem Item;
		if (!InMeta.GetTag(Item, InTag) || Item.Value.GetType() != EVariantTypes::String)
		{
			return FString();
		}
		return Item.Value.GetValue<FString>();
	}
}


/*
	ES_Descriptor with the stream dependence, URL and OCR flags all set: the parser must skip the dependent ES_ID, the URL and the
	OCR ES_ID and then read the DecoderConfigDescriptor fields and the DecoderSpecificInfo bytes. The ES_Descriptor size uses the
	longest (4 byte) expandable size form (ISO/IEC 14496-1 section 8.3.3). Parsing a second descriptor replaces the first one.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraESDescriptorOptionalFieldsTest, "Media.Electra.Contract.ESDescriptor.OptionalFieldsSkippedAndReparseReplacesState", ElectraUtilsMPEGTests::TestFlags)
bool FElectraESDescriptorOptionalFieldsTest::RunTest(const FString& Parameters)
{
	using namespace Electra::MPEG;
	const TArray<uint8> Esds = {
		0x03, 0x80, 0x80, 0x80, 0x21,		// ES_DescrTag, size 33 in the 4 byte form
		0x00, 0x01,							// ES_ID
		0xe5,								// streamDependenceFlag 1, URL_Flag 1, OCRstreamFlag 1, priority 5
		0x00, 0x02,							// dependsOn_ES_ID
		0x03, 'a', 'b', 'c',				// URL length and URL
		0x00, 0x03,							// OCR_ES_Id
		0x04, 0x11,							// DecoderConfigDescrTag, size 17
		0x40,								// objectTypeIndication: MPEG-4 audio
		0x15,								// streamType 5 (audio), upstream 0, reserved 1
		0x00, 0x18, 0x00,					// bufferSizeDB = 6144
		0x00, 0x01, 0xf4, 0x00,				// maxBitrate = 128000
		0x00, 0x01, 0xf0, 0x00,				// avgBitrate = 126976
		0x05, 0x02, 0x12, 0x10,				// DecSpecificInfoTag, size 2, AudioSpecificConfig
		0x06, 0x01, 0x02					// SLConfigDescrTag, size 1, predefined = 2
	};

	FESDescriptor Desc;
	TestEqual(TEXT("Object type is unknown before parsing"), (int32)Desc.GetObjectTypeID(), (int32)FESDescriptor::FObjectTypeID::Unknown);
	TestEqual(TEXT("Stream type is unknown before parsing"), (int32)Desc.GetStreamType(), (int32)FESDescriptor::FStreamType::Unknown);
	Desc.SetRawData(Esds.GetData(), Esds.Num());
	TestTrue(TEXT("Raw data is stored as a copy of the input"), Desc.GetRawData() == Esds);
	TestTrue(TEXT("Descriptor parses"), Desc.Parse());
	TestEqual(TEXT("Object type"), (int32)Desc.GetObjectTypeID(), (int32)FESDescriptor::FObjectTypeID::MPEG4_Audio);
	TestEqual(TEXT("Stream type"), (int32)Desc.GetStreamType(), (int32)FESDescriptor::FStreamType::AudioStream);
	TestEqual(TEXT("Buffer size"), Desc.GetBufferSize(), 6144u);
	TestEqual(TEXT("Max bitrate"), Desc.GetMaxBitrate(), 128000u);
	TestEqual(TEXT("Average bitrate"), Desc.GetAvgBitrate(), 126976u);
	const TArray<uint8> ExpectedCSD = { 0x12, 0x10 };
	TestTrue(TEXT("Codec specific data is the DecoderSpecificInfo payload"), Desc.GetCodecSpecificData() == ExpectedCSD);

	// A DecoderConfigDescriptor of exactly 13 bytes has no DecoderSpecificInfo. Parsing it into the same object must replace
	// every field and must not keep the codec specific data of the previous descriptor.
	const TArray<uint8> Video = ElectraUtilsMPEGTests::MinimalVideoESDS();
	Desc.SetRawData(Video.GetData(), Video.Num());
	TestTrue(TEXT("Raw data is replaced"), Desc.GetRawData() == Video);
	TestTrue(TEXT("Video descriptor parses with the reserved bit at 0"), Desc.Parse());
	TestEqual(TEXT("Reparse: object type"), (int32)Desc.GetObjectTypeID(), (int32)FESDescriptor::FObjectTypeID::H264);
	TestEqual(TEXT("Reparse: stream type"), (int32)Desc.GetStreamType(), (int32)FESDescriptor::FStreamType::VisualStream);
	TestEqual(TEXT("Reparse: buffer size"), Desc.GetBufferSize(), 4096u);
	TestEqual(TEXT("Reparse: max bitrate"), Desc.GetMaxBitrate(), 1000000u);
	TestEqual(TEXT("Reparse: average bitrate"), Desc.GetAvgBitrate(), 500000u);
	TestEqual(TEXT("Reparse: no codec specific data is left from the previous descriptor"), Desc.GetCodecSpecificData().Num(), 0);
	return true;
}


/*
	Each mandatory descriptor tag and the SLConfigDescriptor (size 1, predefined 2 for MP4 files, ISO/IEC 14496-14 section 3.1.2)
	are checked. A wrong tag, a wrong SL size or value or truncated data must make Parse() return false.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraESDescriptorMalformedTest, "Media.Electra.Contract.ESDescriptor.MalformedDescriptorsRejected", ElectraUtilsMPEGTests::TestFlags)
bool FElectraESDescriptorMalformedTest::RunTest(const FString& Parameters)
{
	using namespace Electra::MPEG;
	using namespace ElectraUtilsMPEGTests;

	const TArray<uint8> Good = MinimalVideoESDS();
	auto ParseMutated = [&Good](int32 InIndex, uint8 InValue) -> bool
	{
		TArray<uint8> Data = Good;
		Data[InIndex] = InValue;
		FESDescriptor Desc;
		Desc.SetRawData(Data.GetData(), Data.Num());
		return Desc.Parse();
	};
	{
		FESDescriptor Desc;
		Desc.SetRawData(Good.GetData(), Good.Num());
		TestTrue(TEXT("Unchanged descriptor parses"), Desc.Parse());
	}
	TestFalse(TEXT("First tag that is not ES_DescrTag is rejected"), ParseMutated(0, 0x04));
	TestFalse(TEXT("Missing DecoderConfigDescrTag is rejected"), ParseMutated(5, 0x05));
	TestFalse(TEXT("Config size above 13 without a DecSpecificInfoTag is rejected"), ParseMutated(6, 0x0f));
	TestFalse(TEXT("Missing SLConfigDescrTag is rejected"), ParseMutated(20, 0x07));
	TestFalse(TEXT("SLConfigDescriptor size other than 1 is rejected"), ParseMutated(21, 0x02));
	TestFalse(TEXT("SLConfigDescriptor predefined value other than 2 is rejected"), ParseMutated(22, 0x01));
	{
		FESDescriptor Desc;
		Desc.SetRawData(Good.GetData(), Good.Num() - 1);
		TestFalse(TEXT("Descriptor without its last byte is rejected"), Desc.Parse());
	}
	{
		FESDescriptor Desc;
		Desc.SetRawData(Good.GetData(), Good.Num());
		Desc.SetRawData(nullptr, 0);
		TestEqual(TEXT("Setting empty raw data clears the previous data"), Desc.GetRawData().Num(), 0);
	}
	return true;
}


/*
	APIC (ID3v2.3 section 4.15): <text encoding> <MIME type> $00 <picture type> <description> $00 <picture data>.
	The MIME type, the picture type and the picture bytes must be kept, the description must not end up in the picture data.
	A frame that ends right after the MIME type has no picture and must not be stored.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3APICTest, "Media.Electra.Contract.ID3.APICCoverImageIsKept", ElectraUtilsMPEGTests::TestFlags)
bool FElectraID3APICTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraUtilsMPEGTests;
	const uint32 APIC = Utils::Make4CC('A','P','I','C');

	TArray<uint8> Payload = { 0 };
	Payload.Append(Latin1("image/png", true));
	Payload.Add(3);
	Payload.Append(Latin1("cover", true));
	const TArray<uint8> Picture = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a };
	Payload.Append(Picture);
	const TArray<uint8> Tag = ID3Tag({ ID3Frame("APIC", Payload) });

	MPEG::FID3V2Metadata Meta;
	TestTrue(TEXT("Tag parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
	TestTrue(TEXT("APIC is present"), Meta.HaveTag(APIC));
	MPEG::FID3V2Metadata::FItem Item;
	TestTrue(TEXT("APIC can be read"), Meta.GetTag(Item, APIC));
	TestEqual(TEXT("MIME type"), Item.MimeType, FString(TEXT("image/png")));
	TestEqual(TEXT("Picture type"), Item.ItemType, 3);
	TestTrue(TEXT("Picture bytes follow the description"), Bytes(Item) == Picture);
	const MPEG::FID3V2Metadata& ConstMeta = Meta;
	TestEqual(TEXT("Only the APIC frame is stored"), ConstMeta.GetTags().Num(), 1);

	TArray<uint8> NoPicture = { 0 };
	NoPicture.Append(Latin1("image/jpeg", true));
	const TArray<uint8> ShortTag = ID3Tag({ ID3Frame("APIC", NoPicture), ID3Frame("TIT2", { 0, 'S' }) });
	MPEG::FID3V2Metadata ShortMeta;
	TestTrue(TEXT("Tag with a short APIC parses"), ShortMeta.Parse(ShortTag.GetData(), ShortTag.Num()));
	TestFalse(TEXT("APIC without picture type and data is not stored"), ShortMeta.HaveTag(APIC));
	TestEqual(TEXT("Frame after the short APIC is read"), Text(ShortMeta, Utils::Make4CC('T','I','T','2')), FString(TEXT("S")));
	return true;
}


/*
	PRIV (ID3v2.3 section 4.28): <owner identifier> $00 <private data>. PRIV frames may repeat and are returned as private items
	in order, with the owner in MimeType and the data bytes in Value. They are not part of the regular tag map.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3PRIVTest, "Media.Electra.Contract.ID3.PRIVFramesArePrivateItems", ElectraUtilsMPEGTests::TestFlags)
bool FElectraID3PRIVTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraUtilsMPEGTests;

	const TArray<uint8> Timestamp = { 0, 0, 0, 0, 0, 0x01, 0x5f, 0x90 };
	TArray<uint8> First = Latin1("com.apple.streaming.transportStreamTimestamp", true);
	First.Append(Timestamp);
	TArray<uint8> Second = Latin1("org.example", true);
	Second.Append({ 0xaa, 0x00, 0xbb });
	const TArray<uint8> Tag = ID3Tag({ ID3Frame("PRIV", First), ID3Frame("PRIV", Second) });

	MPEG::FID3V2Metadata Meta;
	TestTrue(TEXT("Tag parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
	TestFalse(TEXT("PRIV is not stored as a regular tag"), Meta.HaveTag(Utils::Make4CC('P','R','I','V')));
	const TArray<MPEG::FID3V2Metadata::FItem>& Items = Meta.GetPrivateItems();
	if (TestEqual(TEXT("Both PRIV frames are kept"), Items.Num(), 2))
	{
		TestEqual(TEXT("First owner"), Items[0].MimeType, FString(TEXT("com.apple.streaming.transportStreamTimestamp")));
		TestTrue(TEXT("First private data"), Bytes(Items[0]) == Timestamp);
		TestEqual(TEXT("Second owner"), Items[1].MimeType, FString(TEXT("org.example")));
		const TArray<uint8> ExpectedSecond = { 0xaa, 0x00, 0xbb };
		TestTrue(TEXT("Second private data keeps embedded zero bytes"), Bytes(Items[1]) == ExpectedSecond);
	}
	return true;
}


/*
	ID3v2.3 section 4.2: ISO-8859-1 text may contain tab and line feed; other control characters are not allowed.
	Characters 0xA0-0xFF must become the matching Unicode code points.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3Latin1Test, "Media.Electra.Contract.ID3.Latin1TextIsConvertedToUnicode", ElectraUtilsMPEGTests::TestFlags)
bool FElectraID3Latin1Test::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraUtilsMPEGTests;

	const TArray<uint8> Title = { 0, 'A', 0x09, 'B', 0x0a, 'C', 0xe9, 0x01, 0x85, 'D', 0xff };
	const TArray<uint8> Tag = ID3Tag({ ID3Frame("TIT2", Title) });
	MPEG::FID3V2Metadata Meta;
	TestTrue(TEXT("Tag parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
	TestEqual(TEXT("Tab and line feed kept, control characters dropped, upper half converted"), Text(Meta, Utils::Make4CC('T','I','T','2')), FString(TEXT("A\tB\nC\u00e9D\u00ff")));
	return true;
}


/*
	MLLT is kept as raw bytes. Unknown frames are skipped. Frames flagged as compressed or encrypted (ID3v2.3 section 3.3.1, second flag
	byte) cannot be read and are skipped. Parsing goes on after each skipped frame and a tag that ends right after its
	last frame (no padding) is valid.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3SkippedFramesTest, "Media.Electra.Contract.ID3.MLLTUnknownAndFlaggedFrames", ElectraUtilsMPEGTests::TestFlags)
bool FElectraID3SkippedFramesTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraUtilsMPEGTests;

	const TArray<uint8> Mllt = { 0x00, 0x10, 0x00, 0x01, 0x00, 0x00, 0x1a, 0x18, 0x08, 0x12, 0x34 };
	const TArray<uint8> Tag = ID3Tag({
		ID3Frame("MLLT", Mllt),
		ID3Frame("XYZ1", { 1, 2, 3 }),
		ID3Frame("TIT3", { 0, 'Z' }, 0x80),
		ID3Frame("TPE2", { 0, 'E' }, 0x40),
		ID3Frame("TIT2", { 0, 'T' })
	});
	MPEG::FID3V2Metadata Meta;
	TestTrue(TEXT("Tag without padding parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
	MPEG::FID3V2Metadata::FItem Item;
	TestTrue(TEXT("MLLT is stored"), Meta.GetTag(Item, Utils::Make4CC('M','L','L','T')));
	TestTrue(TEXT("MLLT bytes are unchanged"), Bytes(Item) == Mllt);
	TestFalse(TEXT("Unknown frame is not stored"), Meta.HaveTag(Utils::Make4CC('X','Y','Z','1')));
	TestFalse(TEXT("Compressed frame is skipped"), Meta.HaveTag(Utils::Make4CC('T','I','T','3')));
	TestFalse(TEXT("Encrypted frame is skipped"), Meta.HaveTag(Utils::Make4CC('T','P','E','2')));
	TestEqual(TEXT("Frame after the skipped frames is read"), Text(Meta, Utils::Make4CC('T','I','T','2')), FString(TEXT("T")));
	TestEqual(TEXT("Number of stored tags"), Meta.GetTags().Num(), 2);
	return true;
}


/*
	Malformed tags: the experimental header flag is not supported, a frame whose size field is 0 is invalid, a frame id with
	characters outside A-Z and 0-9 that is not padding ends the tag with an error, and UTF-16 text without a byte order mark
	(ID3v2.3 section 3.3: encoding $01 starts with a BOM) gives no value.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraID3MalformedTest, "Media.Electra.Contract.ID3.MalformedTagsAndFramesRejected", ElectraUtilsMPEGTests::TestFlags)
bool FElectraID3MalformedTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using namespace ElectraUtilsMPEGTests;
	const uint32 TIT2 = Utils::Make4CC('T','I','T','2');
	const uint32 TPE1 = Utils::Make4CC('T','P','E','1');

	{
		const TArray<uint8> Tag = ID3Tag({ ID3Frame("TIT2", { 0, 'X' }) }, 0x20);
		MPEG::FID3V2Metadata Meta;
		TestFalse(TEXT("Experimental tag is rejected"), Meta.Parse(Tag.GetData(), Tag.Num()));
		TestFalse(TEXT("Experimental tag stores nothing"), Meta.HaveTag(TIT2));
	}
	{
		const TArray<uint8> Tag = ID3Tag({ ID3Frame("TIT2", {}), ID3Frame("TPE1", { 0, 'X' }) });
		MPEG::FID3V2Metadata Meta;
		TestFalse(TEXT("Frame with size 0 is rejected"), Meta.Parse(Tag.GetData(), Tag.Num()));
		TestFalse(TEXT("Nothing after the bad frame is stored"), Meta.HaveTag(TPE1));
	}
	{
		const TArray<uint8> Tag = ID3Tag({ ID3Frame("TIT2", { 0, 'X' }), ID3Frame("tpe1", { 0, 'Y' }) });
		MPEG::FID3V2Metadata Meta;
		TestFalse(TEXT("Frame id with lower case characters is rejected"), Meta.Parse(Tag.GetData(), Tag.Num()));
		TestEqual(TEXT("Frame before the bad id is kept"), Text(Meta, TIT2), FString(TEXT("X")));
	}
	{
		const TArray<uint8> Tag = ID3Tag({ ID3Frame("TIT2", { 1, 'A', 0, 'B', 0 }), ID3Frame("TPE1", { 0, 'Y' }) });
		MPEG::FID3V2Metadata Meta;
		TestTrue(TEXT("Tag with UTF-16 text without BOM parses"), Meta.Parse(Tag.GetData(), Tag.Num()));
		TestFalse(TEXT("UTF-16 text without BOM is not stored"), Meta.HaveTag(TIT2));
		TestEqual(TEXT("Next frame is read"), Text(Meta, TPE1), FString(TEXT("Y")));
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
