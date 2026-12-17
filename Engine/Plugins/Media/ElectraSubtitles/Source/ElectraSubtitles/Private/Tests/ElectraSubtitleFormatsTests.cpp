// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreTypes.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Features/IModularFeatures.h"
#include "IElectraSubtitleDecoder.h"
#include "IElectraSubtitleModule.h"
#include "MediaSubtitleDecoderOutput.h"
#include "Misc/AutomationTest.h"
#include "ParameterDictionary.h"
#include "PlayerTime.h"
#include "Templates/UniquePtr.h"
#include "ttml/TTMLParser.h"
#include "ttml/TTMLSubtitleHandler.h"
#include "wvtt/WebVTTParser.h"

namespace UE::ElectraSubtitleFormatsTests
{
	using ElectraWebVTTParser::IWebVTTParser;

	TArray<uint8> Utf8(const FString& Text)
	{
		FTCHARToUTF8 Converted(*Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	FString TextOf(const ISubtitleDecoderOutputPtr& Output)
	{
		const TArray<uint8>& Data = Output->GetData();
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Data.GetData()), Data.Num());
		return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
	}

	TSharedPtr<IElectraSubtitleDecoder, ESPMode::ThreadSafe> MakeDecoder(const FString& Format)
	{
		IElectraSubtitleModularFeature* BestFeature = nullptr;
		for (IElectraSubtitleModularFeature* Feature : IModularFeatures::Get().GetModularFeatureImplementations<IElectraSubtitleModularFeature>(IElectraSubtitlesModule::GetModularFeatureName()))
		{
			if (Feature != nullptr && Feature->SupportsFormat(Format) && (BestFeature == nullptr || Feature->GetPriorityForFormat(Format) > BestFeature->GetPriorityForFormat(Format)))
			{
				BestFeature = Feature;
			}
		}
		return BestFeature != nullptr ? BestFeature->CreateDecoderForFormat(Format) : nullptr;
	}

	/** A decoder plus everything it delivered. */
	struct FRig
	{
		TSharedPtr<IElectraSubtitleDecoder, ESPMode::ThreadSafe> Decoder;
		TArray<ISubtitleDecoderOutputPtr> Received;

		bool Create(FAutomationTestBase& Test, const FString& Format)
		{
			Decoder = MakeDecoder(Format);
			if (!Test.TestTrue(FString::Printf(TEXT("Decoder for %s"), *Format), Decoder.IsValid()))
			{
				return false;
			}
			Decoder->GetParsedSubtitleReceiveDelegate().AddLambda([this](ISubtitleDecoderOutputPtr Output) { Received.Add(Output); });
			return true;
		}
		void Add(const TArray<uint8>& Data, double Start, double Duration)
		{
			Decoder->AddStreamedSubtitleData(Data, Electra::FTimeValue(Start), Electra::FTimeValue(Duration), Electra::FParamDict());
		}
		void At(double Seconds)
		{
			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(Seconds), Electra::FTimeValue(Seconds));
		}
		~FRig()
		{
			if (Decoder.IsValid())
			{
				Decoder->GetParsedSubtitleReceiveDelegate().Clear();
			}
		}
	};

	/** The TTML text active at a time, joined, and the range of the first active subtitle. */
	struct FTTMLAt
	{
		int32 Num = 0;
		FString Text;
		double Start = -1.0;
		double End = -1.0;
	};

	TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> ParseTTML(FAutomationTestBase& Test, const FString& Document)
	{
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
		const bool bParsed = Parser->ParseXMLDocument(Utf8(Document), Electra::FParamDict());
		if (!Test.TestTrue(FString::Printf(TEXT("Parse (%s)"), *Parser->GetLastErrorMessage()), bParsed) ||
			!Test.TestTrue(FString::Printf(TEXT("Build (%s)"), *Parser->GetLastErrorMessage()), Parser->BuildSubtitleList(Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Electra::FParamDict())))
		{
			return nullptr;
		}
		return Parser;
	}

	FTTMLAt TTMLAt(ElectraTTMLParser::ITTMLParser& Parser, double Seconds)
	{
		FTTMLAt Result;
		TSharedPtr<ElectraTTMLParser::ITTMLSubtitleHandler, ESPMode::ThreadSafe> Handler = Parser.GetSubtitleHandler();
		if (!Handler.IsValid())
		{
			return Result;
		}
		Electra::FTimeRange Range;
		Range.Start = Electra::FTimeValue(Seconds);
		Range.End = Electra::FTimeValue(Seconds + 0.001);
		Handler->UpdateActiveRange(Range);
		TArray<ElectraTTMLParser::ITTMLSubtitleHandler::FActiveSubtitle> Active;
		Handler->GetActiveSubtitles(Active);
		for (const ElectraTTMLParser::ITTMLSubtitleHandler::FActiveSubtitle& Subtitle : Active)
		{
			if (Subtitle.bIsEmptyGap)
			{
				continue;
			}
			if (Result.Num++ == 0)
			{
				Result.Start = Subtitle.TimeRange.Start.GetAsSeconds();
				Result.End = Subtitle.TimeRange.End.GetAsSeconds();
			}
			Result.Text.Append(Subtitle.Text);
		}
		return Result;
	}

	const TCHAR* const TTMLOpen = TEXT("<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:tts=\"http://www.w3.org/ns/ttml#styling\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\"");

	struct FCueQuery
	{
		int32 NumCues = 0;
		FString Text;
		FString ID;
		double NextChange = -1.0;
	};

	FCueQuery Query(IWebVTTParser& Parser, TUniquePtr<IWebVTTParser::ICueIterator>& Iterator, double Seconds)
	{
		TArray<TUniquePtr<IWebVTTParser::ICue>> Cues;
		FTimespan NextChange;
		Parser.GetCuesAtTime(Cues, NextChange, Iterator, FTimespan::FromSeconds(Seconds));
		FCueQuery Result;
		Result.NumCues = Cues.Num();
		Result.NextChange = NextChange == FTimespan::MaxValue() ? -1.0 : NextChange.GetTotalSeconds();
		for (int32 Index = 0; Index < Cues.Num(); ++Index)
		{
			Result.Text += (Index ? TEXT("|") : TEXT("")) + Cues[Index]->GetText();
		}
		if (Cues.Num() > 0)
		{
			Result.ID = Cues[0]->GetID();
		}
		return Result;
	}

	void AppendU16(TArray<uint8>& Out, uint16 Value)
	{
		Out.Add(uint8(Value >> 8));
		Out.Add(uint8(Value & 0xff));
	}

	void AppendU32(TArray<uint8>& Out, uint32 Value)
	{
		Out.Add(uint8(Value >> 24));
		Out.Add(uint8((Value >> 16) & 0xff));
		Out.Add(uint8((Value >> 8) & 0xff));
		Out.Add(uint8(Value & 0xff));
	}

	/** ISO/IEC 14496-12 box: 32 bit size, type, payload. */
	TArray<uint8> Box(const char* Type, const TArray<uint8>& Payload)
	{
		TArray<uint8> Out;
		AppendU32(Out, uint32(8 + Payload.Num()));
		Out.Append(reinterpret_cast<const uint8*>(Type), 4);
		Out.Append(Payload);
		return Out;
	}

	/** 3GPP TS 26.245 5.16 TextSampleEntry body (after the box header) with one font in the font table. */
	TArray<uint8> TX3GSampleEntry(const TArray<uint8>& FontName, bool bWithFontTable = true)
	{
		TArray<uint8> Out;
		Out.AddZeroed(6);
		AppendU16(Out, 1);						// data_reference_index
		AppendU32(Out, 0);						// displayFlags
		Out.Add(1);								// horizontal-justification
		Out.Add(0xff);							// vertical-justification (-1)
		Out.Append({ 0, 0, 0, 0xff });			// background-color-rgba
		AppendU16(Out, 0); AppendU16(Out, 0); AppendU16(Out, 60); AppendU16(Out, 320);	// BoxRecord
		AppendU16(Out, 0); AppendU16(Out, 0); AppendU16(Out, 1);						// StyleRecord chars and font id
		Out.Add(0); Out.Add(18);																// face style flags, font size
		Out.Append({ 0xff, 0xff, 0xff, 0xff });												// text color
		TArray<uint8> FontTable;
		AppendU16(FontTable, 1);				// entry-count
		AppendU16(FontTable, 1);				// font-ID
		FontTable.Add(uint8(FontName.Num()));
		FontTable.Append(FontName);
		Out.Append(Box(bWithFontTable ? "ftab" : "free", FontTable));
		return Out;
	}

	/** 3GPP TS 26.245 5.17 TextSample: 16 bit length, UTF-8 text, then modifier boxes. */
	TArray<uint8> TX3GSample(const FString& Text, std::initializer_list<TArray<uint8>> Modifiers = {})
	{
		const TArray<uint8> Bytes = Utf8(Text);
		TArray<uint8> Out;
		AppendU16(Out, uint16(Bytes.Num()));
		Out.Append(Bytes);
		for (const TArray<uint8>& Modifier : Modifiers)
		{
			Out.Append(Modifier);
		}
		return Out;
	}
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraSubtitlesTTMLStyleSpec, "Media.Electra.Contract.SubtitlesTTMLStyle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraSubtitlesTTMLStyleSpec)

void FElectraSubtitlesTTMLStyleSpec::Define()
{
	using namespace UE::ElectraSubtitleFormatsTests;

	// TTML2 10.3.1 <time-expression>: offset-time with the metrics h, m, s and ms.
	// Media.Subtitles.Contract.Electra covers the t metric (ticks at ttp:tickRate).
	It(TEXT("OffsetTimeMetricsHoursMinutesMilliseconds"), [this]()
	{
		const FString Document = FString(TTMLOpen) + TEXT("><body><div>")
			TEXT("<p begin=\"1.5m\" end=\"91.5s\">Minutes</p>")
			TEXT("<p begin=\"100000ms\" dur=\"2s\">Millis</p>")
			TEXT("<p begin=\"0.05h\" end=\"181.000s\">Hours</p>")
			TEXT("</div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		struct FCase { double At; const TCHAR* Text; double Start; double End; };
		const FCase Cases[] = { { 90.5, TEXT("Minutes"), 90.0, 91.5 }, { 101.0, TEXT("Millis"), 100.0, 102.0 }, { 180.5, TEXT("Hours"), 180.0, 181.0 } };
		for (const FCase& Case : Cases)
		{
			const FTTMLAt Active = TTMLAt(*Parser, Case.At);
			TestEqual(FString::Printf(TEXT("Text at %.1f"), Case.At), Active.Text, FString(Case.Text));
			TestNearlyEqual(FString::Printf(TEXT("Start of %s"), Case.Text), Active.Start, Case.Start, 1.0e-6);
			TestNearlyEqual(FString::Printf(TEXT("End of %s"), Case.Text), Active.End, Case.End, 1.0e-6);
		}
		TestEqual(TEXT("Nothing between"), TTMLAt(*Parser, 95.0).Num, 0);
	});

	// TTML2 10.3.1 clock-time: hours:minutes:seconds(.fraction) and hours:minutes:seconds:frames(.sub-frames) with
	// ttp:frameRate and ttp:subFrameRate.
	It(TEXT("ClockTimeWithFractionFramesAndSubFrames"), [this]()
	{
		const FString Document = FString(TTMLOpen) + TEXT(" ttp:timeBase=\"media\" ttp:frameRate=\"25\" ttp:subFrameRate=\"2\"><body><div>")
			TEXT("<p begin=\"00:00:10:05\" end=\"00:00:11:00.1\">Frames</p>")
			TEXT("<p begin=\"00:00:12.250\" end=\"00:00:13.5\">Fraction</p>")
			TEXT("<p begin=\"01:00:00\" end=\"100:00:00.000\">Hours</p>")
			TEXT("</div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		const FTTMLAt Frames = TTMLAt(*Parser, 10.5);
		TestEqual(TEXT("Frame time text"), Frames.Text, FString(TEXT("Frames")));
		TestNearlyEqual(TEXT("5 frames at 25 fps"), Frames.Start, 10.2, 1.0e-4);
		TestNearlyEqual(TEXT("Sub-frame 1 of 2 at 25 fps"), Frames.End, 11.02, 1.0e-4);
		const FTTMLAt Fraction = TTMLAt(*Parser, 13.0);
		TestEqual(TEXT("Fraction text"), Fraction.Text, FString(TEXT("Fraction")));
		TestNearlyEqual(TEXT("Fraction start"), Fraction.Start, 12.25, 1.0e-6);
		TestNearlyEqual(TEXT("Fraction end"), Fraction.End, 13.5, 1.0e-6);
		const FTTMLAt Hours = TTMLAt(*Parser, 3600.5);
		TestEqual(TEXT("Hours text"), Hours.Text, FString(TEXT("Hours")));
		TestNearlyEqual(TEXT("Three digit hours"), Hours.End, 360000.0, 1.0e-3);
	});

	It(TEXT("NestedSpansSetAndUnknownElementsKeepText"), [this]()
	{
		const FString Document = FString(TTMLOpen) + TEXT(" xml:lang=\"en\">")
			TEXT("<head><metadata><desc>not shown</desc></metadata><styling><style xml:id=\"s\" tts:color=\"lime\"/></styling></head>")
			TEXT("<body><div><p begin=\"0s\" end=\"10s\" style=\"s\">One <set begin=\"1s\" end=\"2s\" tts:color=\"red\"/>two")
			TEXT("<span begin=\"4s\" end=\"6s\"> three<span tts:fontWeight=\"bold\"> four</span></span><animate tts:color=\"blue\"/></p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		TestEqual(TEXT("set and animate add no text; metadata is not shown"), TTMLAt(*Parser, 1.5).Text, FString(TEXT("One two")));
		TestEqual(TEXT("Timed span with a nested span"), TTMLAt(*Parser, 5.0).Text, FString(TEXT("One two three four")));
		TestEqual(TEXT("After the span"), TTMLAt(*Parser, 7.0).Text, FString(TEXT("One two")));
	});

	It(TEXT("DocumentWithoutParagraphsHasNoSubtitles"), [this]()
	{
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, FString(TTMLOpen) + TEXT("><head/><body><div/></body></tt>"));
		if (Parser.IsValid())
		{
			TestEqual(TEXT("Nothing active"), TTMLAt(*Parser, 1.0).Num, 0);
		}
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Unparsed = ElectraTTMLParser::ITTMLParser::Create();
		TestFalse(TEXT("No list without a parsed document"), Unparsed->BuildSubtitleList(Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Electra::FParamDict()));
		TestEqual(TEXT("Error for no document"), Unparsed->GetLastErrorMessage(), FString(TEXT("No valid parsed document")));
	});

	// Features the parser does not implement must be rejected with a message, not parsed wrongly.
	It(TEXT("UnsupportedTimingIsRejectedWithMessage"), [this]()
	{
		struct FCase { const TCHAR* TTAttributes; const TCHAR* PAttributes; const TCHAR* Message; };
		const FCase Cases[] = {
			{ TEXT(" ttp:clockMode=\"local\""), TEXT("begin=\"1s\""), TEXT("is not supported") },
			{ TEXT(" ttp:dropMode=\"dropNTSC\""), TEXT("begin=\"1s\""), TEXT("is not supported") },
			{ TEXT(" ttp:timeBase=\"video\""), TEXT("begin=\"1s\""), TEXT("is not supported") },
			{ TEXT(""), TEXT("begin=\"wallclock(2026-01-01T00:00:00)\""), TEXT("is not supported") },
			{ TEXT(""), TEXT("begin=\"1s\" timeContainer=\"sometimes\""), TEXT("is bad") },
			{ TEXT(" ttp:frameRate=\"0\""), TEXT("begin=\"1s\""), TEXT("is bad") },
			{ TEXT(" ttp:frameRateMultiplier=\"1000\""), TEXT("begin=\"1s\""), TEXT("is bad") },
			{ TEXT(" ttp:subFrameRate=\"x\""), TEXT("begin=\"1s\""), TEXT("is bad") },
			{ TEXT(" ttp:tickRate=\"0\""), TEXT("begin=\"1s\""), TEXT("is bad") },
			{ TEXT(""), TEXT("begin=\"00:00:01:30\""), TEXT("larger frame number") },
			{ TEXT(" ttp:subFrameRate=\"2\""), TEXT("begin=\"00:00:01:01.2\""), TEXT("larger subframe number") },
			{ TEXT(""), TEXT("begin=\"soon\""), TEXT("could not be parsed") },
			{ TEXT(""), TEXT("begin=\"1:2:3\""), TEXT("could not be parsed") },
		};
		for (const FCase& Case : Cases)
		{
			const FString Document = FString(TTMLOpen) + Case.TTAttributes + TEXT("><body><div><p ") + Case.PAttributes + TEXT(">x</p></div></body></tt>");
			TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
			TestFalse(FString::Printf(TEXT("Rejected: %s %s"), Case.TTAttributes, Case.PAttributes), Parser->ParseXMLDocument(Utf8(Document), Electra::FParamDict()));
			TestTrue(FString::Printf(TEXT("Message for %s %s: %s"), Case.TTAttributes, Case.PAttributes, *Parser->GetLastErrorMessage()), Parser->GetLastErrorMessage().Contains(Case.Message));
		}
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
		TestFalse(TEXT("Root element must be tt"), Parser->ParseXMLDocument(Utf8(TEXT("<html><body/></html>")), Electra::FParamDict()));
		TestTrue(TEXT("Root element message"), Parser->GetLastErrorMessage().Contains(TEXT("root element is not <tt>")));
		Parser = ElectraTTMLParser::ITTMLParser::Create();
		TestFalse(TEXT("Truncated XML"), Parser->ParseXMLDocument(Utf8(FString(TTMLOpen) + TEXT("><body><div><p begin=\"1s\">x")), Electra::FParamDict()));
		TestTrue(TEXT("XML error message"), Parser->GetLastErrorMessage().StartsWith(TEXT("Parsing of TTML document failed")));
	});
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraSubtitlesWebVTTCuesSpec, "Media.Electra.Contract.SubtitlesWebVTTCues", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraSubtitlesWebVTTCuesSpec)

void FElectraSubtitlesWebVTTCuesSpec::Define()
{
	using namespace UE::ElectraSubtitleFormatsTests;

	// W3C WebVTT 4.1: STYLE and REGION blocks come before the cues and are not cues; cue settings (6.3) follow the timing.
	It(TEXT("StyleRegionAndCueSettingsAreParsed"), [this]()
	{
		const TCHAR* const Document =
			TEXT("\xFEFFWEBVTT\n\n")
			TEXT("STYLE\n::cue {\n  color: yellow;\n}\n\n")
			TEXT("REGION\nid:fred width:40% lines:3\nregionanchor:0%,100% viewportanchor:10%,90% scroll:up\n\n")
			TEXT("NOTE a comment\nover two lines\n\n")
			TEXT("intro\n00:00:01.000 --> 00:00:02.000 region:fred line:0 position:10%,line-left align:start size:35% vertical:rl\nHello <c.yellow>world</c>\n\n")
			TEXT("00:00:03.000 --> 00:00:04.000 line:90%,end position:50%,center align:right\nSecond\n\n")
			TEXT("NOTE end\n");
		TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
		if (!TestTrue(TEXT("Parse with byte order mark"), Parser->ParseWebVTT(Utf8(Document), Electra::FParamDict())))
		{
			return;
		}
		TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
		FCueQuery Before = Query(*Parser, Iterator, 0.5);
		TestEqual(TEXT("Style and region text are not cues"), Before.NumCues, 0);
		TestNearlyEqual(TEXT("First cue at 1 s"), Before.NextChange, 1.0, 1.0e-6);
		FCueQuery First = Query(*Parser, Iterator, 1.5);
		TestEqual(TEXT("First cue text keeps its markup"), First.Text, FString(TEXT("Hello <c.yellow>world</c>")));
		TestNearlyEqual(TEXT("Next change is its end"), First.NextChange, 2.0, 1.0e-6);
		FCueQuery Second = Query(*Parser, Iterator, 3.5);
		TestEqual(TEXT("Second cue"), Second.Text, FString(TEXT("Second")));
		TestTrue(TEXT("Second cue has no id"), Second.ID.IsEmpty());
	});

	// W3C WebVTT 6.4: voice, class and timestamp tags are markup, not text; entities are decoded.
	It(TEXT("VoiceClassAndTimestampTagsAreStripped"), [this]()
	{
		TestEqual(TEXT("Subtitle text"), IWebVTTParser::ProcessCueTextForType(TEXT("<v Bob>Hi</v> <c.loud.red>there</c><00:00:01.500> now &lt;3&gt;&nbsp;&quot;ok&quot;"), IWebVTTParser::EWebVTTType::Subtitle), FString(TEXT("Hi there now <3> \"ok\"")));
		TestEqual(TEXT("Ruby and language tags"), IWebVTTParser::ProcessCueTextForType(TEXT("<lang en><ruby>\u6F22<rt>kan</rt></ruby></lang>"), IWebVTTParser::EWebVTTType::Subtitle), FString(TEXT("\u6F22kan")));
		TestEqual(TEXT("Chapters are not processed"), IWebVTTParser::ProcessCueTextForType(TEXT("<b>Chapter</b> &amp;"), IWebVTTParser::EWebVTTType::Chapters), FString(TEXT("<b>Chapter</b> &amp;")));
		TestEqual(TEXT("Metadata is not processed"), IWebVTTParser::ProcessCueTextForType(TEXT("{\"a\":\"<b>\"}"), IWebVTTParser::EWebVTTType::Metadata), FString(TEXT("{\"a\":\"<b>\"}")));
		TestEqual(TEXT("Empty text"), IWebVTTParser::ProcessCueTextForType(TEXT(""), IWebVTTParser::EWebVTTType::Subtitle), FString());
		TestEqual(TEXT("Plain text unchanged"), IWebVTTParser::ProcessCueTextForType(TEXT("plain"), IWebVTTParser::EWebVTTType::Subtitle), FString(TEXT("plain")));
	});

	// W3C WebVTT 4.5 timestamps: hours are two or more digits, minutes and seconds 00-59, three digit fraction.
	It(TEXT("TimestampFormsAndInvalidStartTimes"), [this]()
	{
		TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
		if (TestTrue(TEXT("Parse"), Parser->ParseWebVTT(Utf8(TEXT("WEBVTT\n\n100:00:00.000 --> 100:00:01.500\nLong hours\n\nNOTE end\n")), Electra::FParamDict())))
		{
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			TestEqual(TEXT("Three digit hours"), Query(*Parser, Iterator, 360001.0).Text, FString(TEXT("Long hours")));
		}
		const TCHAR* const BadStarts[] = { TEXT("00:60:00.000"), TEXT("00:00:60.000"), TEXT("00:00:01.00"), TEXT("00:00:01,000"), TEXT("1:02.000"), TEXT("00:00:01") };
		for (const TCHAR* Bad : BadStarts)
		{
			const FString Document = FString::Printf(TEXT("WEBVTT\n\n%s --> 00:01:00.000\nText\n\nNOTE end\n"), Bad);
			TestFalse(FString::Printf(TEXT("Rejected start %s"), Bad), Parser->ParseWebVTT(Utf8(Document), Electra::FParamDict()));
			TestTrue(FString::Printf(TEXT("Message names %s"), Bad), Parser->GetLastErrorMessage().Contains(Bad));
		}
		TestFalse(TEXT("Arrow without end"), Parser->ParseWebVTT(Utf8(TEXT("WEBVTT\n\n00:00:01.000 -->\nText\n\nNOTE end\n")), Electra::FParamDict()));
		TestTrue(TEXT("Not a cue"), Parser->GetLastErrorMessage().Contains(TEXT("is not a cue")));
		TestFalse(TEXT("Missing header"), Parser->ParseWebVTT(Utf8(TEXT("00:00:01.000 --> 00:00:02.000\nText\n")), Electra::FParamDict()));
	});

	It(TEXT("InvalidEndTimestampIsNamedInError"), [this]()
	{
		TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
		TestFalse(TEXT("Rejected"), Parser->ParseWebVTT(Utf8(TEXT("WEBVTT\n\n00:00:01.000 --> 00:00:0x.000\nText\n\nNOTE end\n")), Electra::FParamDict()));
		TestTrue(FString::Printf(TEXT("Message names the bad end time (%s)"), *Parser->GetLastErrorMessage()), Parser->GetLastErrorMessage().Contains(TEXT("00:00:0x.000")));
	});

	// RFC 8216 3.5: X-TIMESTAMP-MAP maps the cue times (LOCAL) to the MPEG-2 90 kHz time (MPEGTS).
	It(TEXT("HLSTimestampMapShiftsCuesWhenEnabled"), [this]()
	{
		const TCHAR* const MpegFirst = TEXT("WEBVTT\nX-TIMESTAMP-MAP=MPEGTS:900000,LOCAL:00:00:00.000\n\n00:00:01.000 --> 00:00:02.000\nShifted\n\nNOTE end\n");
		const TCHAR* const LocalFirst = TEXT("WEBVTT\nX-TIMESTAMP-MAP=LOCAL:00:00:01.000,MPEGTS:180000\n\n00:00:01.000 --> 00:00:02.000\nShifted\n\nNOTE end\n");
		Electra::FParamDict Options;
		Options.Set(FName(TEXT("handle_ts_mapping")), Electra::FVariantValue(true));
		TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
		if (TestTrue(TEXT("Parse MPEGTS first"), Parser->ParseWebVTT(Utf8(MpegFirst), Options)))
		{
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			FCueQuery Before = Query(*Parser, Iterator, 1.5);
			TestEqual(TEXT("Nothing at the unshifted time"), Before.NumCues, 0);
			TestNearlyEqual(TEXT("Cue starts at 11 s"), Before.NextChange, 11.0, 1.0e-6);
			TestEqual(TEXT("Cue at 11.5 s"), Query(*Parser, Iterator, 11.5).Text, FString(TEXT("Shifted")));
			TestEqual(TEXT("Cue ends at 12 s"), Query(*Parser, Iterator, 12.5).NumCues, 0);
		}
		Parser = IWebVTTParser::Create();
		if (TestTrue(TEXT("Parse LOCAL first"), Parser->ParseWebVTT(Utf8(LocalFirst), Options)))
		{
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			TestEqual(TEXT("2 s MPEG time minus 1 s local time: cue at 2 to 3 s"), Query(*Parser, Iterator, 2.5).Text, FString(TEXT("Shifted")));
		}
		Parser = IWebVTTParser::Create();
		if (TestTrue(TEXT("Parse without the option"), Parser->ParseWebVTT(Utf8(MpegFirst), Electra::FParamDict())))
		{
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			TestEqual(TEXT("Mapping ignored without the option"), Query(*Parser, Iterator, 1.5).Text, FString(TEXT("Shifted")));
		}
	});

	It(TEXT("FreshIteratorInGapAndOverlappingCues"), [this]()
	{
		const TCHAR* const Document = TEXT("WEBVTT\n\n00:00:01.000 --> 00:00:02.000\nA\n\n00:00:03.000 --> 00:00:06.000\nB\n\n00:00:04.000 --> 00:00:05.000\nC\n\nNOTE end\n");
		TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
		if (!TestTrue(TEXT("Parse"), Parser->ParseWebVTT(Utf8(Document), Electra::FParamDict())))
		{
			return;
		}
		TUniquePtr<IWebVTTParser::ICueIterator> Gap;
		FCueQuery InGap = Query(*Parser, Gap, 2.5);
		TestEqual(TEXT("Nothing in the gap"), InGap.NumCues, 0);
		TestNearlyEqual(TEXT("Next change is the next cue"), InGap.NextChange, 3.0, 1.0e-6);
		TUniquePtr<IWebVTTParser::ICueIterator> Fresh;
		FCueQuery Both = Query(*Parser, Fresh, 4.5);
		TestEqual(TEXT("Two overlapping cues"), Both.Text, FString(TEXT("B|C")));
		TestNearlyEqual(TEXT("Next change is the inner end"), Both.NextChange, 5.0, 1.0e-6);
		TestEqual(TEXT("Only the outer cue after 5 s"), Query(*Parser, Fresh, 5.5).Text, FString(TEXT("B")));
		FCueQuery After = Query(*Parser, Fresh, 7.0);
		TestEqual(TEXT("Nothing after the last cue"), After.NumCues, 0);
		TestEqual(TEXT("No further change"), After.NextChange, -1.0);
		TestTrue(TEXT("Iterator dropped after the end"), !Fresh.IsValid());
	});

	It(TEXT("DecoderJoinsOverlappingCuesAndResendsAfterFlush"), [this]()
	{
		FRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")))
		{
			return;
		}
		if (!TestTrue(TEXT("Raw WEBVTT configuration means whole documents"), Rig.Decoder->InitializeStreamWithCSD(Utf8(TEXT("WEBVTT")), Electra::FParamDict())))
		{
			return;
		}
		Rig.Decoder->Start();
		Rig.Add(Utf8(TEXT("WEBVTT\n\n00:00:01.000 --> 00:00:05.000\n<v Ann>Long</v>\n\n00:00:02.000 --> 00:00:03.000\nShort &amp; sweet\n\nNOTE end\n")), 0.0, 10.0);
		Rig.At(2.5);
		if (!TestEqual(TEXT("One delivery"), Rig.Received.Num(), 1))
		{
			return;
		}
		TestEqual(TEXT("Cues joined by a line break, markup removed"), TextOf(Rig.Received[0]), FString(TEXT("Long\nShort & sweet")));
		Rig.At(2.7);
		Rig.Decoder->Flush();
		Rig.At(2.7);
		if (TestEqual(TEXT("Delivered again after a flush"), Rig.Received.Num(), 2))
		{
			TestEqual(TEXT("Same text after the flush"), TextOf(Rig.Received[1]), FString(TEXT("Long\nShort & sweet")));
		}
		Rig.At(3.5);
		if (TestEqual(TEXT("New delivery when the inner cue ends"), Rig.Received.Num(), 3))
		{
			TestEqual(TEXT("Only the outer cue"), TextOf(Rig.Received[2]), FString(TEXT("Long")));
		}
		Rig.Decoder->SignalStreamedSubtitleEOD();
		Rig.Decoder->Stop();
	});
}

/***************************************************************************************************************************/

BEGIN_DEFINE_SPEC(FElectraSubtitlesTX3GSpec, "Media.Electra.Contract.SubtitlesTX3G", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraSubtitlesTX3GSpec)

void FElectraSubtitlesTX3GSpec::Define()
{
	using namespace UE::ElectraSubtitleFormatsTests;

	// 3GPP TS 26.245 5.16: the sample entry carries the default style and a font table box ('ftab').
	It(TEXT("SampleEntryNeedsFontTable"), [this]()
	{
		FRig Rig;
		if (!Rig.Create(*this, TEXT("tx3g")))
		{
			return;
		}
		Electra::FParamDict Info;
		Info.Set(FName(TEXT("width")), Electra::FVariantValue(int64(320)));
		Info.Set(FName(TEXT("height")), Electra::FVariantValue(int64(60)));
		Info.Set(FName(TEXT("timescale")), Electra::FVariantValue(int64(1000)));
		TestTrue(TEXT("Valid sample entry"), Rig.Decoder->InitializeStreamWithCSD(TX3GSampleEntry(Utf8(TEXT("Sans"))), Info));
		TestTrue(TEXT("Empty font name"), MakeDecoder(TEXT("tx3g"))->InitializeStreamWithCSD(TX3GSampleEntry({}), Electra::FParamDict()));

		AddExpectedErrorPlain(TEXT("TX3G CSD is missing the ftab box!"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("Missing font table"), MakeDecoder(TEXT("tx3g"))->InitializeStreamWithCSD(TX3GSampleEntry(Utf8(TEXT("Sans")), false), Electra::FParamDict()));
		AddExpectedErrorPlain(TEXT("Not enough CSD bytes to parse TX3G text sample entry"), EAutomationExpectedErrorFlags::Contains, 1);
		TArray<uint8> Truncated = TX3GSampleEntry(Utf8(TEXT("Sans")));
		Truncated.SetNum(20);
		TestFalse(TEXT("Truncated sample entry"), MakeDecoder(TEXT("tx3g"))->InitializeStreamWithCSD(Truncated, Electra::FParamDict()));
		AddExpectedErrorPlain(TEXT("TX3G uses UTF16 which is not supported"), EAutomationExpectedErrorFlags::Contains, 1);
		AddExpectedErrorPlain(TEXT("TX3G CSD has an unreadable font name!"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("UTF-16 font name"), MakeDecoder(TEXT("tx3g"))->InitializeStreamWithCSD(TX3GSampleEntry({ 0xfe, 0xff, 0x00, 0x41 }), Electra::FParamDict()));
	});

	// 3GPP TS 26.245 5.17 and 7: a text sample is the text plus optional modifier boxes (styl, hlit, hclr, krok, dlay,
	// href, tbox, blnk, twrp); unknown boxes are skipped. The text is delivered with the sample time and duration.
	It(TEXT("SampleWithStyleAndModifierBoxesDeliversText"), [this]()
	{
		FRig Rig;
		if (!Rig.Create(*this, TEXT("tx3g")) || !TestTrue(TEXT("Init"), Rig.Decoder->InitializeStreamWithCSD(TX3GSampleEntry(Utf8(TEXT("Sans"))), Electra::FParamDict())))
		{
			return;
		}
		TArray<uint8> Styl;
		AppendU16(Styl, 2);
		for (uint16 Start : { uint16(0), uint16(6) })
		{
			AppendU16(Styl, Start); AppendU16(Styl, uint16(Start + 5)); AppendU16(Styl, 1);
			Styl.Add(1); Styl.Add(20); Styl.Append({ 0xff, 0, 0, 0xff });
		}
		TArray<uint8> Hlit;
		AppendU16(Hlit, 0); AppendU16(Hlit, 5);
		TArray<uint8> Krok;
		AppendU32(Krok, 0); AppendU16(Krok, 2);
		AppendU32(Krok, 500); AppendU16(Krok, 0); AppendU16(Krok, 5);
		AppendU32(Krok, 1000); AppendU16(Krok, 6); AppendU16(Krok, 11);
		TArray<uint8> Dlay;
		AppendU32(Dlay, 250);
		TArray<uint8> Href;
		AppendU16(Href, 6); AppendU16(Href, 11);
		const TArray<uint8> Url = Utf8(TEXT("http://127.0.0.1/"));
		Href.Add(uint8(Url.Num())); Href.Append(Url);
		Href.Add(3); Href.Append(Utf8(TEXT("alt")));
		TArray<uint8> Tbox;
		AppendU16(Tbox, 10); AppendU16(Tbox, 20); AppendU16(Tbox, 50); AppendU16(Tbox, 300);
		TArray<uint8> Blnk;
		AppendU16(Blnk, 0); AppendU16(Blnk, 2);
		const TArray<uint8> Sample = TX3GSample(TEXT("Hello world"), { Box("styl", Styl), Box("hlit", Hlit), Box("hclr", { 0, 0xff, 0, 0xff }), Box("krok", Krok), Box("dlay", Dlay),
			Box("href", Href), Box("tbox", Tbox), Box("blnk", Blnk), Box("twrp", { 1 }), Box("zzzz", { 1, 2, 3, 4 }) });
		Rig.Add(Sample, 5.0, 2.0);
		Rig.Add(TX3GSample(TEXT("Gr\u00FC\u00DFe \u5B57\u5E55")), 7.0, 1.5);
		if (!TestEqual(TEXT("Two deliveries"), Rig.Received.Num(), 2))
		{
			return;
		}
		TestEqual(TEXT("Text"), TextOf(Rig.Received[0]), FString(TEXT("Hello world")));
		TestNearlyEqual(TEXT("Timestamp"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 5.0, 1.0e-6);
		TestNearlyEqual(TEXT("Duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 2.0, 1.0e-6);
		TestEqual(TEXT("Format"), Rig.Received[0]->GetFormat(), FString(TEXT("tx3g")));
		TestEqual(TEXT("First id"), Rig.Received[0]->GetID(), FString(TEXT("1")));
		TestEqual(TEXT("UTF-8 text"), TextOf(Rig.Received[1]), FString(TEXT("Gr\u00FC\u00DFe \u5B57\u5E55")));
		TestEqual(TEXT("Second id"), Rig.Received[1]->GetID(), FString(TEXT("2")));
		// Delivery happens per sample; the playback position does not cause more deliveries.
		Rig.Decoder->Start();
		Rig.At(5.5);
		Rig.Decoder->Flush();
		Rig.Decoder->SignalStreamedSubtitleEOD();
		Rig.Decoder->Stop();
		TestEqual(TEXT("No extra deliveries"), Rig.Received.Num(), 2);
		TestTrue(TEXT("No delivery offset"), Rig.Decoder->GetStreamedDeliveryTimeOffset() == Electra::FTimeValue::GetZero());
	});

	// 3GPP TS 26.245 5.17: a sample with zero text length means no text is shown for its duration.
	It(TEXT("EmptySampleDeliversEmptyText"), [this]()
	{
		FRig Rig;
		if (!Rig.Create(*this, TEXT("tx3g")) || !TestTrue(TEXT("Init"), Rig.Decoder->InitializeStreamWithCSD(TX3GSampleEntry(Utf8(TEXT("Sans"))), Electra::FParamDict())))
		{
			return;
		}
		Rig.Add(TX3GSample(TEXT("")), 3.0, 4.0);
		if (TestEqual(TEXT("One delivery"), Rig.Received.Num(), 1))
		{
			TestTrue(TEXT("Empty text"), Rig.Received[0]->GetData().IsEmpty());
			TestNearlyEqual(TEXT("Duration kept"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 4.0, 1.0e-6);
		}
	});

	It(TEXT("BadModifierBoxesAreRejectedCleanly"), [this]()
	{
		FRig Rig;
		if (!Rig.Create(*this, TEXT("tx3g")) || !TestTrue(TEXT("Init"), Rig.Decoder->InitializeStreamWithCSD(TX3GSampleEntry(Utf8(TEXT("Sans"))), Electra::FParamDict())))
		{
			return;
		}
		// A modifier box with a size below 8 stops modifier parsing; the text is still shown.
		TArray<uint8> SmallBox;
		AppendU32(SmallBox, 4);
		SmallBox.Append(reinterpret_cast<const uint8*>("styl"), 4);
		AddExpectedErrorPlain(TEXT("Bad TX3G text sample formatting box, ignoring."), EAutomationExpectedErrorFlags::Contains, 2);
		Rig.Add(TX3GSample(TEXT("Kept"), { SmallBox }), 1.0, 1.0);
		// Trailing bytes too short for a box header are ignored the same way.
		Rig.Add(TX3GSample(TEXT("Also kept"), { TArray<uint8>({ 0, 0, 0 }) }), 2.0, 1.0);
		// A style box that announces more records than it holds drops the sample.
		TArray<uint8> Styl;
		AppendU16(Styl, 2);
		AppendU16(Styl, 0); AppendU16(Styl, 4); AppendU16(Styl, 1); Styl.Add(0); Styl.Add(18); Styl.Append({ 0xff, 0xff, 0xff, 0xff });
		AddExpectedErrorPlain(TEXT("Bad TX3G text sample, ignoring."), EAutomationExpectedErrorFlags::Contains, 1);
		Rig.Add(TX3GSample(TEXT("Dropped"), { Box("styl", Styl) }), 3.0, 1.0);
		// UTF-16 text is not supported: an empty subtitle is delivered instead.
		TArray<uint8> Utf16;
		AppendU16(Utf16, 4);
		Utf16.Append({ 0xfe, 0xff, 0x00, 0x41 });
		AddExpectedErrorPlain(TEXT("TX3G uses UTF16 which is not supported"), EAutomationExpectedErrorFlags::Contains, 1);
		Rig.Add(Utf16, 4.0, 1.0);
		if (TestEqual(TEXT("Three deliveries"), Rig.Received.Num(), 3))
		{
			TestEqual(TEXT("Text before the small box"), TextOf(Rig.Received[0]), FString(TEXT("Kept")));
			TestEqual(TEXT("Text before the short tail"), TextOf(Rig.Received[1]), FString(TEXT("Also kept")));
			TestTrue(TEXT("UTF-16 sample gives empty text"), Rig.Received[2]->GetData().IsEmpty());
			TestNearlyEqual(TEXT("UTF-16 sample time"), Rig.Received[2]->GetTime().Time.GetTotalSeconds(), 4.0, 1.0e-6);
		}
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
