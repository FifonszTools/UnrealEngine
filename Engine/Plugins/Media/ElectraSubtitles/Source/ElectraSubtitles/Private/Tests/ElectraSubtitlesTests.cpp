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

namespace UE::ElectraSubtitlesTests
{
	using ElectraWebVTTParser::IWebVTTParser;

	TArray<uint8> ToUtf8(const FString& Text)
	{
		FTCHARToUTF8 Converted(*Text);
		return TArray<uint8>(reinterpret_cast<const uint8*>(Converted.Get()), Converted.Length());
	}

	FString OutputText(const ISubtitleDecoderOutputPtr& Output)
	{
		const TArray<uint8>& Data = Output->GetData();
		FUTF8ToTCHAR Converted(reinterpret_cast<const ANSICHAR*>(Data.GetData()), Data.Num());
		return FString::ConstructFromPtrSize(Converted.Get(), Converted.Length());
	}

	struct FCueQuery
	{
		int32 NumCues = 0;
		FString Text;
		FString ID;
		double Start = -1.0;
		double End = -1.0;
		double NextChange = -1.0;
	};

	FCueQuery QueryCues(IWebVTTParser& Parser, TUniquePtr<IWebVTTParser::ICueIterator>& Iterator, double Seconds)
	{
		TArray<TUniquePtr<IWebVTTParser::ICue>> Cues;
		FTimespan NextChange;
		Parser.GetCuesAtTime(Cues, NextChange, Iterator, FTimespan::FromSeconds(Seconds));
		FCueQuery Result;
		Result.NumCues = Cues.Num();
		Result.NextChange = NextChange.GetTotalSeconds();
		if (Cues.Num() > 0)
		{
			Result.Text = Cues[0]->GetText();
			Result.ID = Cues[0]->GetID();
			Result.Start = Cues[0]->GetStartTime().GetTotalSeconds();
			Result.End = Cues[0]->GetEndTime().GetTotalSeconds();
		}
		return Result;
	}

	TSharedPtr<IElectraSubtitleDecoder, ESPMode::ThreadSafe> CreateDecoder(const FString& Format)
	{
		// Use the feature with the highest priority for the format, as the player does.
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

	TArray<ElectraTTMLParser::ITTMLSubtitleHandler::FActiveSubtitle> ActiveTTMLAt(ElectraTTMLParser::ITTMLParser& Parser, double Seconds)
	{
		TArray<ElectraTTMLParser::ITTMLSubtitleHandler::FActiveSubtitle> Active;
		TSharedPtr<ElectraTTMLParser::ITTMLSubtitleHandler, ESPMode::ThreadSafe> Handler = Parser.GetSubtitleHandler();
		if (Handler.IsValid())
		{
			Electra::FTimeRange Range;
			Range.Start = Electra::FTimeValue(Seconds);
			Range.End = Electra::FTimeValue(Seconds + 0.001);
			Handler->UpdateActiveRange(Range);
			Handler->GetActiveSubtitles(Active);
		}
		return Active;
	}

	const TCHAR* const BasicWebVTT =
		TEXT("WEBVTT\r\n\r\nNOTE this block must be skipped\r\n\r\n")
		TEXT("1\r\n00:00:01.000 --> 00:00:02.500\r\nHello\r\nWorld\r\n\r\n")
		TEXT("second\r\n00:03.000 --> 00:04.250 align:start\r\nSecond <b>cue</b> &amp; more\r\n\r\n")
		TEXT("01:00:00.000 --> 01:00:01.000\r\nHour\r\n");

	const TCHAR* const BasicTTML =
		TEXT("<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\" ttp:tickRate=\"10000000\"><body><div>")
		TEXT("<p begin=\"1s\" end=\"2.5s\">Hello</p><p begin=\"00:00:03.000\" dur=\"1s\">World<br/>Line2</p><p begin=\"40000000t\" end=\"50000000t\">Ticks</p>")
		TEXT("</div></body></tt>");
}

BEGIN_DEFINE_SPEC(FElectraSubtitlesContractSpec, "Media.Subtitles.Contract.Electra", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraSubtitlesContractSpec)

void FElectraSubtitlesContractSpec::Define()
{
	using namespace UE::ElectraSubtitlesTests;

	Describe(TEXT("WebVTT"), [this]()
	{
		It(TEXT("CueTimingTextAndIdentifiers"), [this]()
		{
			TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
			if (!TestTrue(TEXT("Parse"), Parser->ParseWebVTT(ToUtf8(BasicWebVTT), Electra::FParamDict())))
			{
				return;
			}
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			FCueQuery Query = QueryCues(*Parser, Iterator, 0.5);
			TestEqual(TEXT("Nothing before first cue"), Query.NumCues, 0);
			TestNearlyEqual(TEXT("Next change before first cue is its start"), Query.NextChange, 1.0, 1.0e-6);

			Query = QueryCues(*Parser, Iterator, 1.5);
			TestEqual(TEXT("One cue at 1.5 s"), Query.NumCues, 1);
			TestEqual(TEXT("Multi-line payload"), Query.Text, FString(TEXT("Hello\nWorld")));
			TestEqual(TEXT("Cue identifier"), Query.ID, FString(TEXT("1")));
			TestNearlyEqual(TEXT("Start"), Query.Start, 1.0, 1.0e-6);
			TestNearlyEqual(TEXT("End"), Query.End, 2.5, 1.0e-6);

			Query = QueryCues(*Parser, Iterator, 2.5);
			TestEqual(TEXT("Cue end is exclusive"), Query.NumCues, 0);

			Query = QueryCues(*Parser, Iterator, 3.0);
			TestEqual(TEXT("mm:ss.ttt cue starts at 3 s"), Query.NumCues, 1);
			TestEqual(TEXT("Named identifier"), Query.ID, FString(TEXT("second")));
			TestNearlyEqual(TEXT("mm:ss.ttt end"), Query.End, 4.25, 1.0e-6);

			Query = QueryCues(*Parser, Iterator, 3600.5);
			TestEqual(TEXT("hh:mm:ss.ttt cue"), Query.NumCues, 1);
			TestNearlyEqual(TEXT("hh:mm:ss.ttt start"), Query.Start, 3600.0, 1.0e-6);
		});

		// Fails on current code (excluded in the test project): the parser reads the terminating null character of the string as an extra line, so the last cue gets a line break and a null character.
		It(TEXT("LastCueAtEndOfFileHasNoTrailingLineBreak"), [this]()
		{
			TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
			if (TestTrue(TEXT("Parse"), Parser->ParseWebVTT(ToUtf8(BasicWebVTT), Electra::FParamDict())))
			{
				TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
				TestEqual(TEXT("Last cue text"), QueryCues(*Parser, Iterator, 3600.5).Text, FString(TEXT("Hour")));
			}
		});

		It(TEXT("BackwardSeekAndLoopReturnEarlierCue"), [this]()
		{
			TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
			if (!TestTrue(TEXT("Parse"), Parser->ParseWebVTT(ToUtf8(BasicWebVTT), Electra::FParamDict())))
			{
				return;
			}
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			TestEqual(TEXT("At 3.5 s"), QueryCues(*Parser, Iterator, 3.5).ID, FString(TEXT("second")));
			const FCueQuery AfterSeekBack = QueryCues(*Parser, Iterator, 1.2);
			TestEqual(TEXT("Same iterator after seeking back to 1.2 s finds cue 1"), AfterSeekBack.ID, FString(TEXT("1")));
			TestNearlyEqual(TEXT("Next change after seek back"), AfterSeekBack.NextChange, 2.5, 1.0e-6);
			TestEqual(TEXT("Loop back to 0 s shows nothing"), QueryCues(*Parser, Iterator, 0.0).NumCues, 0);
		});

		It(TEXT("CueTextTagsAndKnownEntities"), [this]()
		{
			TestEqual(TEXT("Tags stripped, known entity decoded"), IWebVTTParser::ProcessCueTextForType(TEXT("Second <b>cue</b> &amp; more"), IWebVTTParser::EWebVTTType::Subtitle), FString(TEXT("Second cue & more")));
		});

		// Fails on current code (excluded in the test project): an '&' that does not start an entity removes all text after it.
		It(TEXT("BareAmpersandKeepsFollowingText"), [this]()
		{
			TestEqual(TEXT("Bare ampersand keeps following text"), IWebVTTParser::ProcessCueTextForType(TEXT("Tom & Jerry"), IWebVTTParser::EWebVTTType::Subtitle), FString(TEXT("Tom & Jerry")));
		});

		// Fails on current code (excluded in the test project): the parser rejects a signature line with text after "WEBVTT" and a space or tab, which WebVTT allows.
		It(TEXT("HeaderWithTitleIsAccepted"), [this]()
		{
			TSharedPtr<IWebVTTParser, ESPMode::ThreadSafe> Parser = IWebVTTParser::Create();
			// The blank line after the cue ends it before the end of the file, so that this test does not depend on LastCueAtEndOfFileHasNoTrailingLineBreak.
			TestTrue(TEXT("Signature line with title parses"), Parser->ParseWebVTT(ToUtf8(TEXT("WEBVTT - Sample captions\n\n00:00:01.000 --> 00:00:02.000\nHi\n\n")), Electra::FParamDict()));
			TUniquePtr<IWebVTTParser::ICueIterator> Iterator;
			TestEqual(TEXT("Cue present"), QueryCues(*Parser, Iterator, 1.5).Text, FString(TEXT("Hi")));
		});
	});

	Describe(TEXT("WebVTTDecoder"), [this]()
	{
		It(TEXT("SideloadedCuesFollowPositionAcrossSeek"), [this]()
		{
			TSharedPtr<IElectraSubtitleDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(TEXT("text/vtt"));
			if (!TestTrue(TEXT("WebVTT decoder registered for text/vtt"), Decoder.IsValid()))
			{
				return;
			}
			TArray<ISubtitleDecoderOutputPtr> Received;
			Decoder->GetParsedSubtitleReceiveDelegate().AddLambda([&Received](ISubtitleDecoderOutputPtr Output) { Received.Add(Output); });
			TestTrue(TEXT("Init"), Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()));
			Electra::FParamDict Info;
			Info.Set(FName(TEXT("source_id")), Electra::FVariantValue(FString(TEXT("sideloaded-vtt"))));
			Decoder->AddStreamedSubtitleData(ToUtf8(BasicWebVTT), Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Info);

			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(1.5), Electra::FTimeValue(1.5));
			if (TestEqual(TEXT("One subtitle at 1.5 s"), Received.Num(), 1))
			{
				TestEqual(TEXT("Text"), OutputText(Received[0]), FString(TEXT("Hello\nWorld")));
				TestNearlyEqual(TEXT("Start"), Received[0]->GetTime().Time.GetTotalSeconds(), 1.0, 1.0e-6);
				TestNearlyEqual(TEXT("Duration"), Received[0]->GetDuration().GetTotalSeconds(), 1.5, 1.0e-6);
			}
			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(3.5), Electra::FTimeValue(3.5));
			if (TestEqual(TEXT("Second subtitle at 3.5 s"), Received.Num(), 2))
			{
				TestEqual(TEXT("Second text, tags stripped"), OutputText(Received[1]), FString(TEXT("Second cue & more")));
			}

			Decoder->Flush();
			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(1.2), Electra::FTimeValue(1.2));
			if (TestEqual(TEXT("Seek back re-delivers the first cue"), Received.Num(), 3))
			{
				TestEqual(TEXT("Text after seek"), OutputText(Received[2]), FString(TEXT("Hello\nWorld")));
			}
		});
	});

	Describe(TEXT("TTML"), [this]()
	{
		It(TEXT("TimeExpressionsAndLineBreaks"), [this]()
		{
			TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
			if (!TestTrue(TEXT("Parse"), Parser->ParseXMLDocument(ToUtf8(BasicTTML), Electra::FParamDict())) ||
				!TestTrue(TEXT("Build"), Parser->BuildSubtitleList(Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Electra::FParamDict())))
			{
				return;
			}
			struct FExpect
			{
				double At;
				const TCHAR* Text;
				double Start;
				double End;
			};
			// The queries go forward in time, as during playback. A null text means that no subtitle is active.
			const FExpect Expected[] = { { 1.2, TEXT("Hello"), 1.0, 2.5 }, { 2.7, nullptr, 0.0, 0.0 }, { 3.5, TEXT("World\nLine2"), 3.0, 4.0 }, { 4.5, TEXT("Ticks"), 4.0, 5.0 } };
			for (const FExpect& Expect : Expected)
			{
				const TArray<ElectraTTMLParser::ITTMLSubtitleHandler::FActiveSubtitle> Active = ActiveTTMLAt(*Parser, Expect.At);
				if (Expect.Text == nullptr)
				{
					TestEqual(FString::Printf(TEXT("Nothing in the gap at %.1f s"), Expect.At), Active.Num(), 0);
				}
				else if (TestEqual(FString::Printf(TEXT("One subtitle at %.1f s"), Expect.At), Active.Num(), 1))
				{
					TestEqual(TEXT("Text"), Active[0].Text, FString(Expect.Text));
					TestNearlyEqual(TEXT("Start"), Active[0].TimeRange.Start.GetAsSeconds(), Expect.Start, 1.0e-6);
					TestNearlyEqual(TEXT("End"), Active[0].TimeRange.End.GetAsSeconds(), Expect.End, 1.0e-6);
				}
			}
		});

		// Fails on current code (excluded in the test project): with no ttp:tickRate and no ttp:frameRate the TTML tick rate is 1, but the parser uses the default frame rate.
		It(TEXT("TicksWithoutTickRateAreSeconds"), [this]()
		{
			TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
			const FString Document = TEXT("<tt xmlns=\"http://www.w3.org/ns/ttml\"><body><div><p begin=\"10t\" end=\"20t\">Ten</p></div></body></tt>");
			if (TestTrue(TEXT("Parse"), Parser->ParseXMLDocument(ToUtf8(Document), Electra::FParamDict())) && TestTrue(TEXT("Build"), Parser->BuildSubtitleList(Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Electra::FParamDict())))
			{
				TestEqual(TEXT("10t..20t is active at 15 s"), ActiveTTMLAt(*Parser, 15.0).Num(), 1);
			}
		});

		// Fails on current code (excluded in the test project): the parser rejects a document with a tt: prefix on every element (EBU-TT-D documents use it).
		It(TEXT("PrefixedNamespaceDocumentParses"), [this]()
		{
			TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ElectraTTMLParser::ITTMLParser::Create();
			const FString Document = TEXT("<tt:tt xmlns:tt=\"http://www.w3.org/ns/ttml\"><tt:body><tt:div><tt:p begin=\"1s\" end=\"2s\">Prefixed</tt:p></tt:div></tt:body></tt:tt>");
			if (TestTrue(TEXT("Parse prefixed document"), Parser->ParseXMLDocument(ToUtf8(Document), Electra::FParamDict())) && TestTrue(TEXT("Build"), Parser->BuildSubtitleList(Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Electra::FParamDict())))
			{
				TestEqual(TEXT("Prefixed cue active at 1.5 s"), ActiveTTMLAt(*Parser, 1.5).Num(), 1);
			}
		});
	});

	Describe(TEXT("TTMLDecoder"), [this]()
	{
		It(TEXT("SideloadedDocumentDeliversActiveSubtitle"), [this]()
		{
			TSharedPtr<IElectraSubtitleDecoder, ESPMode::ThreadSafe> Decoder = CreateDecoder(TEXT("application/ttml+xml"));
			if (!TestTrue(TEXT("TTML decoder registered"), Decoder.IsValid()))
			{
				return;
			}
			TArray<ISubtitleDecoderOutputPtr> Received;
			Decoder->GetParsedSubtitleReceiveDelegate().AddLambda([&Received](ISubtitleDecoderOutputPtr Output) { Received.Add(Output); });
			Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict());
			Electra::FParamDict Info;
			Info.Set(FName(TEXT("source_id")), Electra::FVariantValue(FString(TEXT("sideloaded-ttml"))));
			Decoder->AddStreamedSubtitleData(ToUtf8(BasicTTML), Electra::FTimeValue::GetZero(), Electra::FTimeValue::GetPositiveInfinity(), Info);
			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(3.5), Electra::FTimeValue(3.5));
			if (TestEqual(TEXT("One subtitle at 3.5 s"), Received.Num(), 1))
			{
				TestEqual(TEXT("Text with line break"), OutputText(Received[0]), FString(TEXT("World\nLine2")));
				TestNearlyEqual(TEXT("Start"), Received[0]->GetTime().Time.GetTotalSeconds(), 3.0, 1.0e-6);
				TestNearlyEqual(TEXT("Duration"), Received[0]->GetDuration().GetTotalSeconds(), 1.0, 1.0e-6);
			}
		});
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
