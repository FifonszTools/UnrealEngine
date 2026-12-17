// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "ElectraHTTPStream.h"
#include "Player/HLS/PlaylistParserHLS.h"

namespace UE::ElectraPlayerRuntimeTests::HLS
{
	using namespace Electra;

	using FParser = FPlaylistParserHLS;
	using EExtTag = FPlaylistParserHLS::EExtTag;
	using FElement = FPlaylistParserHLS::FElement;
	using FAttribute = FPlaylistParserHLS::FAttribute;

	static const TCHAR* const TestPlaylistURL = TEXT("https://example.com/path/master.m3u8?token=abc&Mode=Low");

	/** Parses the given text and returns the error detail. */
	static FErrorDetail ParseText(FParser& InOutParser, const FString& InText)
	{
		TArray<FMediaHTTPHeader> Headers;
		return InOutParser.Parse(InText, TestPlaylistURL, Headers);
	}

	/** Returns the N-th element with the given tag, or nullptr. */
	static const FElement* FindElement(const FParser& InParser, EExtTag InTag, int32 InNth = 0)
	{
		for(const TUniquePtr<FElement>& Element : InParser.GetElements())
		{
			if (Element->Tag == InTag && InNth-- == 0)
			{
				return Element.Get();
			}
		}
		return nullptr;
	}

	static int32 CountElements(const FParser& InParser, EExtTag InTag)
	{
		int32 Count = 0;
		for(const TUniquePtr<FElement>& Element : InParser.GetElements())
		{
			Count += Element->Tag == InTag ? 1 : 0;
		}
		return Count;
	}

	static const FAttribute* FindAttribute(const FElement* InElement, const TCHAR* InName)
	{
		if (InElement)
		{
			for(const FAttribute& Attribute : InElement->AttributeList)
			{
				if (Attribute.Name.Equals(InName))
				{
					return &Attribute;
				}
			}
		}
		return nullptr;
	}

	/** Returns the attribute value, or a marker string when the attribute is missing. */
	static FString AttrValue(const FElement* InElement, const TCHAR* InName)
	{
		const FAttribute* Attribute = FindAttribute(InElement, InName);
		return Attribute ? Attribute->Value : FString(TEXT("<missing>"));
	}

	static const TCHAR* const MediaPlaylistVOD =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-VERSION:4\n")
		TEXT("#EXT-X-TARGETDURATION:10\n")
		TEXT("#EXT-X-MEDIA-SEQUENCE:42\n")
		TEXT("#EXT-X-PLAYLIST-TYPE:VOD\n")
		TEXT("#EXTINF:9.009,first segment\n")
		TEXT("seg42.ts\n")
		TEXT("#EXTINF:10,\n")
		TEXT("seg43.ts\n")
		TEXT("#EXT-X-DISCONTINUITY\n")
		TEXT("#EXTINF:3.5\n")
		TEXT("seg44.ts\n")
		TEXT("#EXT-X-ENDLIST\n");

	/** Checks the parse result of the VOD media playlist above. Shared by the LF and CRLF tests. */
	static void CheckMediaPlaylistVOD(FAutomationTestBase& Test, const FParser& Parser)
	{
		Test.TestTrue(TEXT("Is a media playlist"), Parser.IsVariantPlaylist());
		Test.TestFalse(TEXT("Is not a multivariant playlist"), Parser.IsMultiVariantPlaylist());
		Test.TestTrue(TEXT("EXT-X-ENDLIST seen"), Parser.HasEndList());
		Test.TestTrue(TEXT("Playlist type is VOD"), Parser.GetPlaylistType() == FParser::EPlaylistType::VOD);
		// The unknown EXT-X-VERSION tag is skipped; 8 known tags remain.
		Test.TestEqual(TEXT("Number of elements"), Parser.GetElements().Num(), 8);

		const FElement* TargetDuration = FindElement(Parser, EExtTag::EXT_X_TARGETDURATION);
		const FElement* MediaSequence = FindElement(Parser, EExtTag::EXT_X_MEDIA_SEQUENCE);
		Test.TestTrue(TEXT("EXT-X-TARGETDURATION present"), TargetDuration != nullptr);
		Test.TestTrue(TEXT("EXT-X-MEDIA-SEQUENCE present"), MediaSequence != nullptr);
		if (TargetDuration && MediaSequence)
		{
			Test.TestEqual(TEXT("Target duration"), TargetDuration->ElementValue.Value, FString(TEXT("10")));
			Test.TestEqual(TEXT("Media sequence"), MediaSequence->ElementValue.Value, FString(TEXT("42")));
		}

		Test.TestEqual(TEXT("Three EXTINF"), CountElements(Parser, EExtTag::EXTINF), 3);
		const TCHAR* const Durations[] = { TEXT("9.009"), TEXT("10"), TEXT("3.5") };
		const TCHAR* const URIs[] = { TEXT("seg42.ts"), TEXT("seg43.ts"), TEXT("seg44.ts") };
		for(int32 i=0; i<3; ++i)
		{
			const FElement* Inf = FindElement(Parser, EExtTag::EXTINF, i);
			Test.TestTrue(FString::Printf(TEXT("EXTINF %d present"), i), Inf != nullptr);
			if (Inf == nullptr)
			{
				return;
			}
			Test.TestEqual(FString::Printf(TEXT("EXTINF %d duration"), i), Inf->ElementValue.Value, FString(Durations[i]));
			Test.TestEqual(FString::Printf(TEXT("EXTINF %d URI"), i), Inf->URI.Value, FString(URIs[i]));
		}
		const FElement* First = FindElement(Parser, EExtTag::EXTINF, 0);
		const FElement* Second = FindElement(Parser, EExtTag::EXTINF, 1);
		Test.TestEqual(TEXT("First EXTINF has a title"), First->AttributeList.Num(), 1);
		if (First->AttributeList.Num() == 1)
		{
			Test.TestEqual(TEXT("EXTINF title"), First->AttributeList[0].Value, FString(TEXT("first segment")));
		}
		Test.TestEqual(TEXT("Empty title is not stored"), Second->AttributeList.Num(), 0);

		// The discontinuity must sit between the second and the third segment.
		const TArray<TUniquePtr<FElement>>& Elements = Parser.GetElements();
		if (Elements.Num() == 8)
		{
			Test.TestTrue(TEXT("Discontinuity before third EXTINF"), Elements[5]->Tag == EExtTag::EXT_X_DISCONTINUITY && Elements[6]->Tag == EExtTag::EXTINF);
			Test.TestTrue(TEXT("ENDLIST is last"), Elements[7]->Tag == EExtTag::EXT_X_ENDLIST);
		}
	}
}

using namespace UE::ElectraPlayerRuntimeTests::HLS;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserMultiVariantStreamInfTest, "Media.Electra.Contract.HLSParser.MultiVariantStreamInf",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserMultiVariantStreamInfTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.4.2: EXT-X-STREAM-INF attributes, the next line is the URI of the variant.
	const FString Text =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1280000,AVERAGE-BANDWIDTH=1000000,CODECS=\"avc1.4d401f,mp4a.40.2\",RESOLUTION=1280x720,FRAME-RATE=29.970\n")
		TEXT("video/720.m3u8\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=640000,CODECS=\"avc1.42e01e,mp4a.40.2\",RESOLUTION=640x360\n")
		TEXT("video/360.m3u8");

	FParser Parser;
	const FErrorDetail Error = ParseText(Parser, Text);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	TestTrue(TEXT("Is a multivariant playlist"), Parser.IsMultiVariantPlaylist());
	TestFalse(TEXT("Is not a media playlist"), Parser.IsVariantPlaylist());
	TestEqual(TEXT("Two variants"), CountElements(Parser, EExtTag::EXT_X_STREAM_INF), 2);

	const FElement* V0 = FindElement(Parser, EExtTag::EXT_X_STREAM_INF, 0);
	const FElement* V1 = FindElement(Parser, EExtTag::EXT_X_STREAM_INF, 1);
	TestTrue(TEXT("Both variants present"), V0 && V1);
	if (!(V0 && V1))
	{
		return false;
	}
	TestEqual(TEXT("Five attributes"), V0->AttributeList.Num(), 5);
	TestEqual(TEXT("BANDWIDTH"), AttrValue(V0, TEXT("BANDWIDTH")), FString(TEXT("1280000")));
	TestEqual(TEXT("AVERAGE-BANDWIDTH"), AttrValue(V0, TEXT("AVERAGE-BANDWIDTH")), FString(TEXT("1000000")));
	TestEqual(TEXT("Quoted CODECS keeps the comma"), AttrValue(V0, TEXT("CODECS")), FString(TEXT("avc1.4d401f,mp4a.40.2")));
	TestEqual(TEXT("RESOLUTION"), AttrValue(V0, TEXT("RESOLUTION")), FString(TEXT("1280x720")));
	TestEqual(TEXT("FRAME-RATE"), AttrValue(V0, TEXT("FRAME-RATE")), FString(TEXT("29.970")));
	const FAttribute* Codecs = FindAttribute(V0, TEXT("CODECS"));
	const FAttribute* Bandwidth = FindAttribute(V0, TEXT("BANDWIDTH"));
	TestTrue(TEXT("CODECS marked as quoted"), Codecs && Codecs->bWasQuoted);
	TestTrue(TEXT("BANDWIDTH marked as not quoted"), Bandwidth && !Bandwidth->bWasQuoted);
	TestFalse(TEXT("No duplicate attributes"), V0->bHaveDuplicateAttribute);
	TestEqual(TEXT("First URI"), V0->URI.Value, FString(TEXT("video/720.m3u8")));
	TestEqual(TEXT("Second URI without trailing newline"), V1->URI.Value, FString(TEXT("video/360.m3u8")));
	TestTrue(TEXT("Full line kept for the variant"), V0->FullLineAfterTag.StartsWith(TEXT("BANDWIDTH=1280000,")) && V0->FullLineAfterTag.EndsWith(TEXT("FRAME-RATE=29.970")));

	FString QueryValue;
	TestTrue(TEXT("Query parameter from playlist URL"), Parser.GetQueryParam(QueryValue, TEXT("token")) && QueryValue.Equals(TEXT("abc")));
	TestFalse(TEXT("Query parameter names are case sensitive"), Parser.GetQueryParam(QueryValue, TEXT("mode")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserMediaGroupsTest, "Media.Electra.Contract.HLSParser.MediaGroups",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserMediaGroupsTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.4.1: EXT-X-MEDIA renditions grouped by GROUP-ID.
	const FString Text =
		TEXT("#EXTM3U\n")
		TEXT("#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English, main\",LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,CHANNELS=\"2\",URI=\"audio/en.m3u8\"\n")
		TEXT("#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"subs\",NAME=\"Deutsch\",LANGUAGE=\"de\",FORCED=NO,URI=\"subs/de.m3u8\"\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=800000,AUDIO=\"aud\",SUBTITLES=\"subs\"\n")
		TEXT("v.m3u8\n");

	FParser Parser;
	const FErrorDetail Error = ParseText(Parser, Text);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	TestTrue(TEXT("Is a multivariant playlist"), Parser.IsMultiVariantPlaylist());
	TestEqual(TEXT("Two renditions"), CountElements(Parser, EExtTag::EXT_X_MEDIA), 2);

	const FElement* Audio = FindElement(Parser, EExtTag::EXT_X_MEDIA, 0);
	const FElement* Subs = FindElement(Parser, EExtTag::EXT_X_MEDIA, 1);
	const FElement* Variant = FindElement(Parser, EExtTag::EXT_X_STREAM_INF, 0);
	TestTrue(TEXT("Elements present"), Audio && Subs && Variant);
	if (!(Audio && Subs && Variant))
	{
		return false;
	}
	TestEqual(TEXT("Audio attribute count"), Audio->AttributeList.Num(), 8);
	TestEqual(TEXT("TYPE enumerated value"), AttrValue(Audio, TEXT("TYPE")), FString(TEXT("AUDIO")));
	TestEqual(TEXT("GROUP-ID"), AttrValue(Audio, TEXT("GROUP-ID")), FString(TEXT("aud")));
	TestEqual(TEXT("NAME with comma and space"), AttrValue(Audio, TEXT("NAME")), FString(TEXT("English, main")));
	TestEqual(TEXT("DEFAULT"), AttrValue(Audio, TEXT("DEFAULT")), FString(TEXT("YES")));
	TestEqual(TEXT("CHANNELS"), AttrValue(Audio, TEXT("CHANNELS")), FString(TEXT("2")));
	TestEqual(TEXT("Rendition URI attribute"), AttrValue(Audio, TEXT("URI")), FString(TEXT("audio/en.m3u8")));
	TestTrue(TEXT("Rendition has no URI line"), Audio->URI.Value.IsEmpty());
	TestEqual(TEXT("Subtitle language"), AttrValue(Subs, TEXT("LANGUAGE")), FString(TEXT("de")));
	TestEqual(TEXT("FORCED"), AttrValue(Subs, TEXT("FORCED")), FString(TEXT("NO")));
	TestEqual(TEXT("Variant references audio group"), AttrValue(Variant, TEXT("AUDIO")), FString(TEXT("aud")));
	TestEqual(TEXT("Variant URI"), Variant->URI.Value, FString(TEXT("v.m3u8")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserMediaPlaylistVODTest, "Media.Electra.Contract.HLSParser.MediaPlaylistVOD",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserMediaPlaylistVODTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.1 EXTINF, 4.3.3.1 EXT-X-TARGETDURATION, 4.3.3.2 EXT-X-MEDIA-SEQUENCE, 4.3.3.4 EXT-X-ENDLIST, 4.3.3.5 EXT-X-PLAYLIST-TYPE.
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser, MediaPlaylistVOD);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	CheckMediaPlaylistVOD(*this, Parser);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserCRLFTest, "Media.Electra.Contract.HLSParser.CRLFLineEndings",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserCRLFTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.1: lines are terminated by LF or CR LF. Results must match the LF version and no CR may leak into values.
	const FString Text = FString(MediaPlaylistVOD).Replace(TEXT("\n"), TEXT("\r\n"));
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser, Text);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	CheckMediaPlaylistVOD(*this, Parser);
	for(const TUniquePtr<FElement>& Element : Parser.GetElements())
	{
		TestFalse(TEXT("No CR in URI"), Element->URI.Value.Contains(TEXT("\r")));
		TestFalse(TEXT("No CR in value"), Element->ElementValue.Value.Contains(TEXT("\r")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserLiveAndEventTest, "Media.Electra.Contract.HLSParser.LiveAndEvent",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserLiveAndEventTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.3.5 and 6.2.1: without EXT-X-ENDLIST and EXT-X-PLAYLIST-TYPE the playlist is live.
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser,
			TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:1000\n#EXT-X-DISCONTINUITY-SEQUENCE:3\n")
			TEXT("#EXT-X-PROGRAM-DATE-TIME:2026-12-10T10:00:00.000Z\n#EXTINF:6.0,\nlive1000.ts\n#EXTINF:6.0,\nlive1001.ts\n"));
		TestFalse(TEXT("Live parse succeeds"), Error.IsError());
		TestFalse(TEXT("Live has no ENDLIST"), Parser.HasEndList());
		TestTrue(TEXT("Live playlist type"), Parser.GetPlaylistType() == FParser::EPlaylistType::Live);
		TestTrue(TEXT("Program date time seen"), Parser.HasProgramDateTime());
		const FElement* Pdt = FindElement(Parser, EExtTag::EXT_X_PROGRAM_DATE_TIME);
		TestTrue(TEXT("Program date time value"), Pdt && Pdt->ElementValue.Value.Equals(TEXT("2026-12-10T10:00:00.000Z")));
		const FElement* DiscSeq = FindElement(Parser, EExtTag::EXT_X_DISCONTINUITY_SEQUENCE);
		TestTrue(TEXT("Discontinuity sequence value"), DiscSeq && DiscSeq->ElementValue.Value.Equals(TEXT("3")));
	}
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, TEXT("#EXTM3U\n#EXT-X-PLAYLIST-TYPE:EVENT\n#EXT-X-TARGETDURATION:6\n#EXTINF:6,\na.ts\n"));
		TestFalse(TEXT("Event parse succeeds"), Error.IsError());
		TestTrue(TEXT("Event playlist type"), Parser.GetPlaylistType() == FParser::EPlaylistType::Event);
		TestFalse(TEXT("Event has no ENDLIST yet"), Parser.HasEndList());
		TestFalse(TEXT("No program date time"), Parser.HasProgramDateTime());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserByteRangeOrderTest, "Media.Electra.Contract.HLSParser.ByteRangeTagOrder",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserByteRangeOrderTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.2: EXT-X-BYTERANGE applies to the next URI. The parser moves the EXTINF that owns the URI after
	// the tags that follow it, so that all tags of a segment come before the segment element.
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser,
		TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MAP:URI=\"init.mp4\",BYTERANGE=\"720@0\"\n")
		TEXT("#EXTINF:4,\n#EXT-X-BYTERANGE:1000@720\nmedia.mp4\n")
		TEXT("#EXTINF:4,\n#EXT-X-BYTERANGE:1200\nmedia.mp4\n#EXT-X-ENDLIST\n"));
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	const TArray<TUniquePtr<FElement>>& E = Parser.GetElements();
	if (!TestEqual(TEXT("Element count"), E.Num(), 7))
	{
		return false;
	}
	TestTrue(TEXT("Map element"), E[1]->Tag == EExtTag::EXT_X_MAP);
	TestEqual(TEXT("Map URI"), AttrValue(E[1].Get(), TEXT("URI")), FString(TEXT("init.mp4")));
	TestEqual(TEXT("Map byte range"), AttrValue(E[1].Get(), TEXT("BYTERANGE")), FString(TEXT("720@0")));
	TestTrue(TEXT("First byte range before its EXTINF"), E[2]->Tag == EExtTag::EXT_X_BYTERANGE && E[3]->Tag == EExtTag::EXTINF);
	TestEqual(TEXT("First byte range value"), E[2]->ElementValue.Value, FString(TEXT("1000@720")));
	TestEqual(TEXT("First segment URI"), E[3]->URI.Value, FString(TEXT("media.mp4")));
	TestTrue(TEXT("Second byte range before its EXTINF"), E[4]->Tag == EExtTag::EXT_X_BYTERANGE && E[5]->Tag == EExtTag::EXTINF);
	TestEqual(TEXT("Byte range without offset"), E[4]->ElementValue.Value, FString(TEXT("1200")));
	TestEqual(TEXT("Second segment URI"), E[5]->URI.Value, FString(TEXT("media.mp4")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserKeyAttributesTest, "Media.Electra.Contract.HLSParser.KeyAttributes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserKeyAttributesTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.2.4 EXT-X-KEY, 4.2 hexadecimal-sequence and quoted-string values. No decryption is done here.
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser,
		TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:4\n")
		TEXT("#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.example.com/k?id=1,2\",IV=0x0123456789ABCDEF0123456789abcdef,KEYFORMAT=\"identity\"\n")
		TEXT("#EXTINF:4,\na.ts\n#EXT-X-KEY:METHOD=NONE\n#EXTINF:4,\nb.ts\n"));
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	const FElement* Key = FindElement(Parser, EExtTag::EXT_X_KEY, 0);
	const FElement* NoKey = FindElement(Parser, EExtTag::EXT_X_KEY, 1);
	TestTrue(TEXT("Both keys present"), Key && NoKey);
	if (!(Key && NoKey))
	{
		return false;
	}
	TestEqual(TEXT("METHOD"), AttrValue(Key, TEXT("METHOD")), FString(TEXT("AES-128")));
	TestEqual(TEXT("Quoted key URI with comma"), AttrValue(Key, TEXT("URI")), FString(TEXT("https://keys.example.com/k?id=1,2")));
	TestEqual(TEXT("Hex IV kept as written"), AttrValue(Key, TEXT("IV")), FString(TEXT("0x0123456789ABCDEF0123456789abcdef")));
	TestEqual(TEXT("KEYFORMAT"), AttrValue(Key, TEXT("KEYFORMAT")), FString(TEXT("identity")));
	TestEqual(TEXT("Second key method"), AttrValue(NoKey, TEXT("METHOD")), FString(TEXT("NONE")));
	TestEqual(TEXT("Second key has one attribute"), NoKey->AttributeList.Num(), 1);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserHeaderRequiredTest, "Media.Electra.Contract.HLSParser.HeaderRequired",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserHeaderRequiredTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.1.1: EXTM3U MUST be the first line. RFC 8216 4.1: clients SHOULD fail to parse playlists with a BOM.
	const TCHAR* const BadInputs[] =
	{
		TEXT("#EXTINF:10,\na.ts\n"),
		TEXT("#EXT\n"),
		TEXT("a.ts\n#EXTM3U\n"),
		TEXT("\xFEFF#EXTM3U\n#EXT-X-TARGETDURATION:10\n"),
		TEXT("#EXTM3X\n#EXT-X-TARGETDURATION:10\n"),
	};
	for(const TCHAR* Input : BadInputs)
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, Input);
		TestTrue(FString::Printf(TEXT("Rejected: %s"), *FString(Input).ReplaceCharWithEscapedChar()), Error.IsError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserEmptyInputTest, "Media.Electra.Contract.HLSParser.EmptyInputRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserEmptyInputTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.3.1.1: an empty or whitespace-only body has no EXTM3U line and is not a playlist.
	const TCHAR* const BadInputs[] = { TEXT(""), TEXT("\n\n"), TEXT(" \r\n\t\r\n") };
	for(const TCHAR* Input : BadInputs)
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, Input);
		TestTrue(FString::Printf(TEXT("Rejected: '%s'"), *FString(Input).ReplaceCharWithEscapedChar()), Error.IsError());
		TestEqual(TEXT("No elements"), Parser.GetElements().Num(), 0);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserMalformedLinesTest, "Media.Electra.Contract.HLSParser.MalformedLines",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserMalformedLinesTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.2: attribute names are [A-Z0-9-], the list is comma separated with no whitespace,
	// quoted strings end with a double quote on the same line. RFC 8216 4.3.2.1: one URI per EXTINF.
	const TCHAR* const BadInputs[] =
	{
		TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:10\nseg.ts\n"),
		TEXT("#EXTM3U\n#EXTINF:10,\na.ts\nb.ts\n"),
		TEXT("#EXTM3U\n#EXT-X-STREAM-INF:bandwidth=1\nv.m3u8\n"),
		TEXT("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH\nv.m3u8\n"),
		TEXT("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=\nv.m3u8\n"),
		TEXT("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1 ,CODECS=\"a\"\nv.m3u8\n"),
		TEXT("#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\nNAME=\"x\"\n"),
		TEXT("#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,URI=\"{$a{$b}}\"\n"),
		TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:10\n#EXTINF:10,\n{$a{$b}}.ts\n"),
	};
	for(const TCHAR* Input : BadInputs)
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, Input);
		TestTrue(FString::Printf(TEXT("Rejected: %s"), *FString(Input).ReplaceCharWithEscapedChar()), Error.IsError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserUnterminatedQuoteTest, "Media.Electra.Contract.HLSParser.UnterminatedQuoteAtEnd",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserUnterminatedQuoteTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.2: a quoted-string is enclosed in a pair of double quotes. A missing closing quote is rejected
	// when a newline follows; it must also be rejected when the playlist ends right after the value.
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin\n"));
		TestTrue(TEXT("Rejected when a newline follows"), Error.IsError());
	}
	{
		FParser Parser;
		const FErrorDetail Error = ParseText(Parser, TEXT("#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-KEY:METHOD=AES-128,URI=\"key.bin"));
		TestTrue(TEXT("Rejected at end of playlist"), Error.IsError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserUnknownTagsTest, "Media.Electra.Contract.HLSParser.CommentsUnknownTagsDuplicates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserUnknownTagsTest::RunTest(const FString& Parameters)
{
	// RFC 8216 4.1: lines starting with '#' but not '#EXT' are comments. RFC 8216 6.3.1: clients MUST ignore unknown tags.
	// RFC 8216 4.2: an attribute name must not occur more than once; the parser flags it for the caller.
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser,
		TEXT("#EXTM3U\n# a comment with #EXTINF inside\n#EXT-X-VERSION:7\n#EXT-X-INDEPENDENT-SEGMENTS\n#EXT-X-FUTURE-TAG:FOO=\"bar\"\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1,BANDWIDTH=2\nv1.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=3\nv2.m3u8\n"));
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	TestEqual(TEXT("Only the two variants are stored"), Parser.GetElements().Num(), 2);
	const FElement* V0 = FindElement(Parser, EExtTag::EXT_X_STREAM_INF, 0);
	const FElement* V1 = FindElement(Parser, EExtTag::EXT_X_STREAM_INF, 1);
	TestTrue(TEXT("Variants present"), V0 && V1);
	if (!(V0 && V1))
	{
		return false;
	}
	TestTrue(TEXT("Duplicate attribute flagged"), V0->bHaveDuplicateAttribute);
	TestEqual(TEXT("Both duplicates kept"), V0->AttributeList.Num(), 2);
	TestFalse(TEXT("No duplicate on second variant"), V1->bHaveDuplicateAttribute);
	TestEqual(TEXT("URI after duplicate"), V0->URI.Value, FString(TEXT("v1.m3u8")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraHLSParserVariableSubstitutionTest, "Media.Electra.Contract.HLSParser.VariableSubstitution",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraHLSParserVariableSubstitutionTest::RunTest(const FString& Parameters)
{
	// RFC 8216bis 4.3: {$name} references in URI lines and quoted-string values, defined by EXT-X-DEFINE.
	FParser Parser;
	const FErrorDetail Error = ParseText(Parser,
		TEXT("#EXTM3U\n#EXT-X-DEFINE:NAME=\"host\",VALUE=\"cdn.example.com\"\n")
		TEXT("#EXT-X-STREAM-INF:BANDWIDTH=1000,CODECS=\"{$codec}\"\nhttps://{$host}/v.m3u8\n"));
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	const FElement* Variant = FindElement(Parser, EExtTag::EXT_X_STREAM_INF);
	TestTrue(TEXT("Variant present"), Variant != nullptr);
	if (!(Variant != nullptr))
	{
		return false;
	}
	TestEqual(TEXT("URI keeps the reference"), Variant->URI.Value, FString(TEXT("https://{$host}/v.m3u8")));
	TestTrue(TEXT("URI substitution recorded"), Variant->URI.VariableSubstitutions.Num() == 1 && Variant->URI.VariableSubstitutions[0].Equals(TEXT("{$host}")));
	const FAttribute* Codecs = FindAttribute(Variant, TEXT("CODECS"));
	TestTrue(TEXT("Quoted value substitution recorded"), Codecs && Codecs->VariableSubstitutions.Num() == 1 && Codecs->VariableSubstitutions[0].Equals(TEXT("{$codec}")));
	const FAttribute* Bandwidth = FindAttribute(Variant, TEXT("BANDWIDTH"));
	TestTrue(TEXT("Plain value has no substitutions"), Bandwidth && Bandwidth->VariableSubstitutions.IsEmpty());

	TArray<FParser::FVariableSubstitution> Vars;
	Vars.Add({ TEXT("{$host}"), TEXT("cdn.example.com") });
	FString Resolved;
	TestTrue(TEXT("Known variable resolves"), Variant->URI.GetValue(Resolved, Vars));
	TestEqual(TEXT("Resolved URI"), Resolved, FString(TEXT("https://cdn.example.com/v.m3u8")));
	TestFalse(TEXT("Unknown variable does not resolve"), Codecs && Codecs->GetValue(Resolved, Vars));

	const FElement* Define = FindElement(Parser, EExtTag::EXT_X_DEFINE);
	for(const TUniquePtr<FElement>& Element : Parser.GetElements())
	{
		if (Element.Get() == Define)
		{
			FErrorDetail DefineError;
			TestTrue(TEXT("Valid EXT-X-DEFINE accepted"), Parser.Validate_EXT_X_DEFINE(DefineError, Element));
		}
	}

	// Invalid definitions. Each is the only EXT-X-DEFINE in its playlist.
	struct FBadDefine { const TCHAR* Text; const TCHAR* What; };
	const FBadDefine BadDefines[] =
	{
		{ TEXT("#EXTM3U\n#EXT-X-DEFINE:NAME=\"bad name\",VALUE=\"x\"\n"), TEXT("space in name") },
		{ TEXT("#EXTM3U\n#EXT-X-DEFINE:NAME=\"a\",IMPORT=\"b\",VALUE=\"x\"\n"), TEXT("NAME and IMPORT") },
		{ TEXT("#EXTM3U\n#EXT-X-DEFINE:NAME=\"a\"\n"), TEXT("NAME without VALUE") },
		{ TEXT("#EXTM3U\n#EXT-X-DEFINE:VALUE=\"x\"\n"), TEXT("neither NAME, IMPORT nor QUERYPARAM") },
		{ TEXT("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv.m3u8\n#EXT-X-DEFINE:IMPORT=\"a\"\n"), TEXT("IMPORT in multivariant playlist") },
		{ TEXT("#EXTM3U\n#EXT-X-DEFINE:NAME=\"a\",VALUE=\"{$b}\"\n"), TEXT("substitution inside define") },
	};
	for(const FBadDefine& Bad : BadDefines)
	{
		FParser BadParser;
		const FErrorDetail BadParse = ParseText(BadParser, Bad.Text);
		TestFalse(FString::Printf(TEXT("Tokenizes: %s"), Bad.What), BadParse.IsError());
		bool bFound = false;
		for(const TUniquePtr<FElement>& Element : BadParser.GetElements())
		{
			if (Element->Tag == EExtTag::EXT_X_DEFINE)
			{
				bFound = true;
				FErrorDetail DefineError;
				TestFalse(FString::Printf(TEXT("Rejected: %s"), Bad.What), BadParser.Validate_EXT_X_DEFINE(DefineError, Element));
				TestTrue(FString::Printf(TEXT("Error set: %s"), Bad.What), DefineError.IsError());
			}
		}
		TestTrue(FString::Printf(TEXT("Define element found: %s"), Bad.What), bFound);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
