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
#include "ttml/TTMLParser.h"
#include "ttml/TTMLSubtitleHandler.h"

namespace UE::ElectraSubtitleDecoderTests
{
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

	void AppendU32(TArray<uint8>& Out, uint32 Value)
	{
		Out.Add(uint8(Value >> 24));
		Out.Add(uint8(Value >> 16));
		Out.Add(uint8(Value >> 8));
		Out.Add(uint8(Value));
	}

	/** Builds an ISO/IEC 14496-12 box: 32 bit size, 4 character type, payload. */
	TArray<uint8> Box(const char* Type, const TArray<uint8>& Payload)
	{
		TArray<uint8> Out;
		AppendU32(Out, uint32(8 + Payload.Num()));
		Out.Append(reinterpret_cast<const uint8*>(Type), 4);
		Out.Append(Payload);
		return Out;
	}

	TArray<uint8> Join(std::initializer_list<TArray<uint8>> Parts)
	{
		TArray<uint8> Out;
		for (const TArray<uint8>& Part : Parts)
		{
			Out.Append(Part);
		}
		return Out;
	}

	/** A WVTTSampleEntry body as handed to the decoder: 6 reserved bytes, data_reference_index, then the boxes. */
	TArray<uint8> SampleEntry(const TArray<uint8>& Boxes)
	{
		TArray<uint8> Out;
		Out.AddZeroed(6);
		Out.Add(0);
		Out.Add(1);
		Out.Append(Boxes);
		return Out;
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
	struct FDecoderRig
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

		void Add(const TArray<uint8>& Data, double Start, double Duration, const TCHAR* SourceID = nullptr, double PresentationTimeOffset = -1.0)
		{
			Electra::FParamDict Info;
			if (SourceID != nullptr)
			{
				Info.Set(FName(TEXT("source_id")), Electra::FVariantValue(FString(SourceID)));
			}
			if (PresentationTimeOffset >= 0.0)
			{
				Info.Set(FName(TEXT("PresentationTimeOffset")), Electra::FVariantValue(Electra::FTimeValue(PresentationTimeOffset)));
			}
			Decoder->AddStreamedSubtitleData(Data, Electra::FTimeValue(Start), Duration < 0.0 ? Electra::FTimeValue::GetPositiveInfinity() : Electra::FTimeValue(Duration), Info);
		}

		void At(double Absolute, double Local)
		{
			Decoder->UpdatePlaybackPosition(Electra::FTimeValue(Absolute), Electra::FTimeValue(Local));
		}
	};

	Electra::FParamDict BoolOption(const TCHAR* Name)
	{
		Electra::FParamDict Options;
		Options.Set(FName(Name), Electra::FVariantValue(true));
		return Options;
	}

	const TCHAR* const OverlapVTT =
		TEXT("WEBVTT\n\n")
		TEXT("a\n00:00:01.000 --> 00:00:05.000\nLong\n\n")
		TEXT("b\n00:00:02.000 --> 00:00:03.000\nShort\n\n")
		TEXT("NOTE the document does not end with a cue\n");

	const TCHAR* const GapVTT =
		TEXT("WEBVTT\n\n")
		TEXT("00:00:01.000 --> 00:00:02.500\nFirst\n\n")
		TEXT("00:00:03.000 --> 00:00:04.000\nSecond\n\n")
		TEXT("NOTE the document does not end with a cue\n");

	/** Parses a TTML document and returns the joined text and the time range of what is active at the given time. */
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

	const TCHAR* const TTMLHead = TEXT("<tt xmlns=\"http://www.w3.org/ns/ttml\" xmlns:tts=\"http://www.w3.org/ns/ttml#styling\" xmlns:ttp=\"http://www.w3.org/ns/ttml#parameter\" xml:lang=\"en\"");
}

BEGIN_DEFINE_SPEC(FElectraSubtitleDecoderContractSpec, "Media.Subtitles.Contract.ElectraDecoder", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraSubtitleDecoderContractSpec)

void FElectraSubtitleDecoderContractSpec::Define()
{
	using namespace UE::ElectraSubtitleDecoderTests;

	It(TEXT("FactoryResolvesCodecsAndMimeTypes"), [this]()
	{
		const TCHAR* const Known[] = { TEXT("wvtt"), TEXT("stpp"), TEXT("stpp.ttml.im1t"), TEXT("tx3g") };
		for (const TCHAR* Format : Known)
		{
			TestTrue(FString::Printf(TEXT("A decoder exists for %s"), Format), MakeDecoder(Format).IsValid());
		}
		TestFalse(TEXT("No decoder for an unknown format"), MakeDecoder(TEXT("application/x-unknown-subtitles")).IsValid());
		TestFalse(TEXT("No decoder for an empty format"), MakeDecoder(FString()).IsValid());
	});

	It(TEXT("WVTTSampleEntryNeedsWebVTTConfiguration"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")))
		{
			return;
		}
		const TArray<uint8> Good = SampleEntry(Join({ Box("vttC", Utf8(TEXT("WEBVTT\n"))), Box("vlab", Utf8(TEXT("en"))), Box("btrt", TArray<uint8>({ 0,0,0,0, 0,0,0,0, 0,0,0,0 })) }));
		TestTrue(TEXT("Sample entry with vttC, vlab and btrt is accepted"), Rig.Decoder->InitializeStreamWithCSD(Good, Electra::FParamDict()));
		TestTrue(TEXT("Raw WebVTT text as CSD is accepted"), MakeDecoder(TEXT("wvtt"))->InitializeStreamWithCSD(Utf8(TEXT("WEBVTT\n\n")), Electra::FParamDict()));
		TestTrue(TEXT("Delivery time offset is zero"), Rig.Decoder->GetStreamedDeliveryTimeOffset() == Electra::FTimeValue::GetZero());

		AddExpectedError(TEXT("Bad WVTT configuration box"), EAutomationExpectedErrorFlags::Contains, 2);
		AddExpectedError(TEXT("Not enough CSD bytes"), EAutomationExpectedErrorFlags::Contains, 1);
		TestFalse(TEXT("Sample entry without vttC is rejected"), MakeDecoder(TEXT("wvtt"))->InitializeStreamWithCSD(SampleEntry(Box("vlab", Utf8(TEXT("en")))), Electra::FParamDict()));
		TestFalse(TEXT("vttC that does not start with WEBVTT is rejected"), MakeDecoder(TEXT("wvtt"))->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("NOTVTT")))), Electra::FParamDict()));
		TestFalse(TEXT("Sample entry shorter than its fixed header is rejected"), MakeDecoder(TEXT("wvtt"))->InitializeStreamWithCSD(TArray<uint8>({ 0, 0, 0, 0 }), Electra::FParamDict()));
	});

	It(TEXT("WVTTSampleCueIdTextAndTiming"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !TestTrue(TEXT("Init"), Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict())))
		{
			return;
		}
		const TArray<uint8> Cue = Box("vttc", Join({ Box("iden", Utf8(TEXT("intro"))), Box("sttg", Utf8(TEXT("line:0 align:start"))), Box("payl", Utf8(TEXT("<v Bob>Hi</v> &amp; <i>bye</i>\r\n"))) }));
		Rig.Add(Cue, 10.0, 2.0);
		if (TestEqual(TEXT("One subtitle per vttc"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("Voice and class tags removed, entity decoded, trailing line break removed"), TextOf(Rig.Received[0]), FString(TEXT("Hi & bye")));
			TestEqual(TEXT("Cue identifier from iden"), Rig.Received[0]->GetID(), FString(TEXT("intro")));
			TestNearlyEqual(TEXT("Start is the sample time"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 10.0, 1.0e-6);
			TestNearlyEqual(TEXT("Duration is the sample duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 2.0, 1.0e-6);
			TestEqual(TEXT("Format"), Rig.Received[0]->GetFormat(), FString(TEXT("wvtt")));
		}
	});

	// ISO/IEC 14496-30 7.4: a sample holds one or more VTTCueBox; each cue has its own optional identifier.
	It(TEXT("WVTTSampleCueWithoutIdDoesNotInheritId"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict()))
		{
			return;
		}
		const TArray<uint8> Sample = Join({ Box("vttc", Join({ Box("iden", Utf8(TEXT("first"))), Box("payl", Utf8(TEXT("One"))) })), Box("vttc", Box("payl", Utf8(TEXT("Two")))) });
		Rig.Add(Sample, 1.0, 1.0);
		if (TestEqual(TEXT("Two cues in one sample give two subtitles"), Rig.Received.Num(), 2))
		{
			TestEqual(TEXT("First text"), TextOf(Rig.Received[0]), FString(TEXT("One")));
			TestEqual(TEXT("Second text"), TextOf(Rig.Received[1]), FString(TEXT("Two")));
			TestEqual(TEXT("First id"), Rig.Received[0]->GetID(), FString(TEXT("first")));
			TestFalse(TEXT("A cue without iden gets a generated id, not an empty one"), Rig.Received[1]->GetID().IsEmpty());
		}
	});

	// ISO/IEC 14496-30 7.4: VTTAdditionalTextBox (comments) may sit between cue boxes; cues after a comment are still cues.
	It(TEXT("WVTTSampleCueAfterCommentIsDelivered"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict()))
		{
			return;
		}
		const TArray<uint8> Sample = Join({ Box("vttc", Box("payl", Utf8(TEXT("Before")))), Box("vtta", Utf8(TEXT("NOTE a comment"))), Box("vttc", Box("payl", Utf8(TEXT("After")))) });
		Rig.Add(Sample, 5.0, 1.0);
		TArray<FString> Texts;
		for (const ISubtitleDecoderOutputPtr& Output : Rig.Received)
		{
			Texts.Add(TextOf(Output));
		}
		TestEqual(TEXT("Both cues are delivered and the comment is not"), FString::Join(Texts, TEXT("|")), FString(TEXT("Before|After")));
	});

	It(TEXT("WVTTEmptyCueSampleDeliversEmptySubtitle"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict()))
		{
			return;
		}
		// A vtte sample means no cue is active. Boxes after it are an authoring error and must not create cues.
		Rig.Add(Join({ Box("vtte", TArray<uint8>()), Box("vttc", Box("payl", Utf8(TEXT("Ignored")))) }), 3.0, 0.5);
		if (TestEqual(TEXT("One subtitle for the empty sample"), Rig.Received.Num(), 1))
		{
			TestTrue(TEXT("It has no text"), Rig.Received[0]->GetData().IsEmpty());
			TestNearlyEqual(TEXT("Start"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 3.0, 1.0e-6);
			TestNearlyEqual(TEXT("Duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 0.5, 1.0e-6);
		}
		Rig.Add(TArray<uint8>(), 4.0, 0.5);
		TestEqual(TEXT("A sample with no boxes delivers nothing"), Rig.Received.Num(), 1);
	});

	It(TEXT("WVTTSampleBadBoxSizeIsIgnored"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict()))
		{
			return;
		}
		AddExpectedError(TEXT("Bad WVTT text sample box"), EAutomationExpectedErrorFlags::Contains, 3);
		TArray<uint8> TooLong = Box("vttc", Box("payl", Utf8(TEXT("Cut"))));
		TooLong[3] = 0x40;
		Rig.Add(TooLong, 1.0, 1.0);
		TArray<uint8> TooShort;
		AppendU32(TooShort, 4);
		TooShort.Append(reinterpret_cast<const uint8*>("vttc"), 4);
		Rig.Add(TooShort, 2.0, 1.0);
		Rig.Add(TArray<uint8>({ 0, 0, 0 }), 3.0, 1.0);
		TestEqual(TEXT("Broken samples deliver nothing"), Rig.Received.Num(), 0);

		Rig.Add(Box("vttc", Box("payl", Utf8(TEXT("Good")))), 4.0, 1.0);
		if (TestEqual(TEXT("The next good sample is delivered"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[0]), FString(TEXT("Good")));
		}
	});

	It(TEXT("WVTTUnknownBoxesAreSkipped"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("wvtt")) || !Rig.Decoder->InitializeStreamWithCSD(SampleEntry(Box("vttC", Utf8(TEXT("WEBVTT")))), Electra::FParamDict()))
		{
			return;
		}
		TArray<uint8> SourceID;
		AppendU32(SourceID, 7);
		const TArray<uint8> Sample = Join({ Box("free", Utf8(TEXT("padding"))), Box("vttc", Join({ Box("vsid", SourceID), Box("ctim", Utf8(TEXT("00:00:01.000"))), Box("zzzz", Utf8(TEXT("payl"))), Box("payl", Utf8(TEXT("Kept"))) })) });
		Rig.Add(Sample, 1.0, 1.0);
		if (TestEqual(TEXT("One subtitle"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("Only the payl text"), TextOf(Rig.Received[0]), FString(TEXT("Kept")));
			TestTrue(TEXT("Generated id"), Rig.Received[0]->GetID().StartsWith(TEXT("<")));
		}
	});

	It(TEXT("SideloadOverlappingCuesSplitAtBoundaries"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()))
		{
			return;
		}
		Rig.Add(Utf8(OverlapVTT), 0.0, -1.0, TEXT("overlap"));
		struct FExpect { double At; const TCHAR* Text; double Start; double Duration; };
		// [1..5] Long and [2..3] Short must give [1..2] Long, [2..3] Long+Short, [3..5] Long.
		const FExpect Expected[] = { { 1.5, TEXT("Long"), 1.0, 1.0 }, { 2.5, TEXT("Long\nShort"), 2.0, 1.0 }, { 3.5, TEXT("Long"), 3.0, 2.0 } };
		for (int32 Index = 0; Index < UE_ARRAY_COUNT(Expected); ++Index)
		{
			Rig.At(Expected[Index].At, Expected[Index].At);
			if (TestEqual(FString::Printf(TEXT("Subtitles after %.1f s"), Expected[Index].At), Rig.Received.Num(), Index + 1))
			{
				TestEqual(TEXT("Text"), TextOf(Rig.Received[Index]), FString(Expected[Index].Text));
				TestNearlyEqual(TEXT("Start"), Rig.Received[Index]->GetTime().Time.GetTotalSeconds(), Expected[Index].Start, 1.0e-6);
				TestNearlyEqual(TEXT("Duration"), Rig.Received[Index]->GetDuration().GetTotalSeconds(), Expected[Index].Duration, 1.0e-6);
			}
		}
		if (Rig.Received.Num() == 3)
		{
			TestEqual(TEXT("Single cue keeps its id"), Rig.Received[0]->GetID(), FString(TEXT("a")));
			TestTrue(TEXT("Combined cues get a generated id"), Rig.Received[1]->GetID().StartsWith(TEXT("<")));
		}
		Rig.At(4.0, 4.0);
		TestEqual(TEXT("No new subtitle before the next change"), Rig.Received.Num(), 3);
	});

	It(TEXT("SideloadSameDocumentAddedTwiceIsNotDuplicated"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()))
		{
			return;
		}
		Rig.Add(Utf8(GapVTT), 0.0, -1.0, TEXT("same"));
		Rig.Add(Utf8(GapVTT), 0.0, -1.0, TEXT("same"));
		Rig.At(1.5, 1.5);
		if (TestEqual(TEXT("One subtitle"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("The cue is not doubled"), TextOf(Rig.Received[0]), FString(TEXT("First")));
		}
		// Adding the same range again forces an evaluation, but the same subtitle must not be sent twice.
		Rig.Add(Utf8(GapVTT), 0.0, -1.0, TEXT("same"));
		Rig.At(1.6, 1.6);
		TestEqual(TEXT("Not sent again"), Rig.Received.Num(), 1);
	});

	It(TEXT("SideloadEmptySubtitleFillsGap"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), BoolOption(TEXT("sendEmptySubtitleDuringGaps"))))
		{
			return;
		}
		Rig.Add(Utf8(GapVTT), 0.0, -1.0, TEXT("gap"));
		Rig.At(1.5, 1.5);
		Rig.At(2.7, 2.7);
		if (TestEqual(TEXT("Cue then empty subtitle"), Rig.Received.Num(), 2))
		{
			TestTrue(TEXT("Gap subtitle has no text"), Rig.Received[1]->GetData().IsEmpty());
			TestNearlyEqual(TEXT("Gap starts at the end of the cue"), Rig.Received[1]->GetTime().Time.GetTotalSeconds(), 2.5, 1.0e-6);
			TestNearlyEqual(TEXT("Gap lasts until the next cue"), Rig.Received[1]->GetDuration().GetTotalSeconds(), 0.5, 1.0e-6);
		}
		Rig.At(3.5, 3.5);
		if (TestEqual(TEXT("Next cue"), Rig.Received.Num(), 3))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[2]), FString(TEXT("Second")));
		}
	});

	It(TEXT("SideloadReplayEventUsesLocalTime"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), BoolOption(TEXT("isReplayEvent"))))
		{
			return;
		}
		Rig.Add(Utf8(GapVTT), 100.0, -1.0, TEXT("replay"));
		// Absolute position 101.5 is local position 1.5: the cue at local 1..2.5 is active at absolute 101..102.5.
		Rig.At(101.5, 1.5);
		if (TestEqual(TEXT("One subtitle"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[0]), FString(TEXT("First")));
			TestNearlyEqual(TEXT("Start mapped to absolute time"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 101.0, 1.0e-6);
			TestNearlyEqual(TEXT("Duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 1.5, 1.0e-6);
		}
	});

	It(TEXT("SideloadBadDocumentDeliversNothing"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("text/vtt")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()))
		{
			return;
		}
		AddExpectedError(TEXT("Bad WebVTT document"), EAutomationExpectedErrorFlags::Contains, 1);
		Rig.Add(Utf8(TEXT("NOT A WEBVTT FILE\n\n00:00:01.000 --> 00:00:02.000\nText\n")), 0.0, -1.0, TEXT("bad"));
		Rig.At(1.5, 1.5);
		TestEqual(TEXT("Nothing delivered"), Rig.Received.Num(), 0);
	});

	It(TEXT("TTMLSampleTimesClampedToSample"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("stpp")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), BoolOption(TEXT("sendEmptySubtitleDuringGaps"))))
		{
			return;
		}
		const FString Document = FString(TTMLHead) + TEXT("><body><div><p begin=\"10.5s\" end=\"11.5s\">A</p><p begin=\"11.8s\" end=\"13s\">B</p></div></body></tt>");
		Rig.Add(Utf8(Document), 10.0, 2.0);
		Rig.At(10.7, 10.7);
		if (TestEqual(TEXT("Subtitle and gap filler"), Rig.Received.Num(), 2))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[0]), FString(TEXT("A")));
			TestNearlyEqual(TEXT("Start"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 10.5, 1.0e-6);
			TestNearlyEqual(TEXT("Duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 1.0, 1.0e-6);
			TestTrue(TEXT("Gap filler is empty"), Rig.Received[1]->GetData().IsEmpty());
			TestNearlyEqual(TEXT("Gap filler starts at the end"), Rig.Received[1]->GetTime().Time.GetTotalSeconds(), 11.5, 1.0e-6);
			TestNearlyEqual(TEXT("Gap filler lasts to the sample end"), Rig.Received[1]->GetDuration().GetTotalSeconds(), 0.5, 1.0e-6);
			TestEqual(TEXT("Format"), Rig.Received[0]->GetFormat(), FString(TEXT("stpp")));
		}
		Rig.At(11.9, 11.9);
		if (TestEqual(TEXT("Second subtitle"), Rig.Received.Num(), 3))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[2]), FString(TEXT("B")));
			TestNearlyEqual(TEXT("Duration clamped to the sample end"), Rig.Received[2]->GetDuration().GetTotalSeconds(), 0.2, 1.0e-6);
		}
		Rig.At(12.5, 12.5);
		TestEqual(TEXT("Nothing after the sample has ended"), Rig.Received.Num(), 3);
	});

	It(TEXT("TTMLSamplePresentationTimeOffset"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("stpp.ttml.im1t")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()))
		{
			return;
		}
		// The document uses media times that start at 100 s; the presentation time offset maps them to 0.
		const FString Document = FString(TTMLHead) + TEXT("><body><div><p begin=\"100.5s\" end=\"101.5s\">Offset</p></div></body></tt>");
		Rig.Add(Utf8(Document), 0.0, 2.0, nullptr, 100.0);
		Rig.At(0.7, 0.7);
		if (TestEqual(TEXT("One subtitle"), Rig.Received.Num(), 1))
		{
			TestEqual(TEXT("Text"), TextOf(Rig.Received[0]), FString(TEXT("Offset")));
			TestNearlyEqual(TEXT("Start on the presentation timeline"), Rig.Received[0]->GetTime().Time.GetTotalSeconds(), 0.5, 1.0e-6);
			TestNearlyEqual(TEXT("Duration"), Rig.Received[0]->GetDuration().GetTotalSeconds(), 1.0, 1.0e-6);
		}
	});

	It(TEXT("TTMLBadDocumentDeliversNothing"), [this]()
	{
		FDecoderRig Rig;
		if (!Rig.Create(*this, TEXT("stpp")) || !Rig.Decoder->InitializeStreamWithCSD(TArray<uint8>(), Electra::FParamDict()))
		{
			return;
		}
		AddExpectedError(TEXT("root element"), EAutomationExpectedErrorFlags::Contains, 1);
		Rig.Add(Utf8(TEXT("<nottt><body><div><p begin=\"0s\" end=\"5s\">X</p></div></body></nottt>")), 0.0, 5.0);
		Rig.At(1.0, 1.0);
		TestEqual(TEXT("Nothing delivered"), Rig.Received.Num(), 0);
	});
}

BEGIN_DEFINE_SPEC(FElectraTTMLStyleContractSpec, "Media.Subtitles.Contract.ElectraTTMLStyle", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
END_DEFINE_SPEC(FElectraTTMLStyleContractSpec)

void FElectraTTMLStyleContractSpec::Define()
{
	using namespace UE::ElectraSubtitleDecoderTests;

	It(TEXT("StylingAndLayoutKeepPlainText"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT(">")
			TEXT("<head><styling><style xml:id=\"s1\" tts:color=\"yellow\" tts:fontStyle=\"italic\"/></styling>")
			TEXT("<layout><region xml:id=\"bottom\" tts:origin=\"10% 80%\" tts:extent=\"80% 20%\" tts:textAlign=\"center\"/></layout></head>")
			TEXT("<body style=\"s1\" region=\"bottom\"><div><p begin=\"1s\" end=\"3s\" style=\"s1\" region=\"bottom\" tts:fontWeight=\"bold\">")
			TEXT("Hello <span tts:color=\"red\">big <span tts:fontStyle=\"normal\">wide</span></span> world</p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		const FTTMLAt Active = TTMLAt(*Parser, 2.0);
		TestEqual(TEXT("Nested styled spans give the plain text in order"), Active.Text, FString(TEXT("Hello big wide world")));
		TestNearlyEqual(TEXT("Start"), Active.Start, 1.0, 1.0e-6);
		TestNearlyEqual(TEXT("End"), Active.End, 3.0, 1.0e-6);
	});

	// TTML2 12.1.2 (par time container): the times of a child are relative to the begin of its parent.
	It(TEXT("SpanTimesAreRelativeToParagraph"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT("><body><div><p begin=\"10s\" end=\"20s\">Start<span begin=\"2s\" end=\"4s\"> mid</span></p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		const FTTMLAt Before = TTMLAt(*Parser, 11.0);
		const FTTMLAt During = TTMLAt(*Parser, 13.0);
		const FTTMLAt After = TTMLAt(*Parser, 15.0);
		TestEqual(TEXT("Before the span only the paragraph text"), Before.Text, FString(TEXT("Start")));
		TestEqual(TEXT("During the span (12 s to 14 s) both texts"), During.Text, FString(TEXT("Start mid")));
		TestEqual(TEXT("After the span only the paragraph text"), After.Text, FString(TEXT("Start")));
		TestEqual(TEXT("Nothing at 3 s (span times are not absolute)"), TTMLAt(*Parser, 3.0).Num, 0);
	});

	It(TEXT("DivBeginOffsetsParagraphs"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT("><body><div begin=\"5s\"><p begin=\"1s\" dur=\"1s\">X</p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		TestEqual(TEXT("Not active at its own begin time"), TTMLAt(*Parser, 1.5).Num, 0);
		const FTTMLAt Active = TTMLAt(*Parser, 6.5);
		TestEqual(TEXT("Active at div begin plus p begin"), Active.Text, FString(TEXT("X")));
		TestNearlyEqual(TEXT("Start"), Active.Start, 6.0, 1.0e-6);
		TestNearlyEqual(TEXT("End"), Active.End, 7.0, 1.0e-6);
	});

	// TTML2 12.4 (SMIL semantics): with both dur and end the earlier one ends the element; a child cannot outlive its parent.
	It(TEXT("EarliestOfDurEndAndParentEndWins"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT("><body><div><p begin=\"1s\" dur=\"5s\" end=\"3s\">DurEnd</p></div>")
			TEXT("<div begin=\"10s\" end=\"12s\"><p begin=\"1s\" end=\"5s\">Clipped</p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		const FTTMLAt First = TTMLAt(*Parser, 2.0);
		TestEqual(TEXT("First paragraph"), First.Text, FString(TEXT("DurEnd")));
		TestNearlyEqual(TEXT("end before begin+dur ends it"), First.End, 3.0, 1.0e-6);
		TestEqual(TEXT("Not active at 4 s"), TTMLAt(*Parser, 4.0).Num, 0);
		const FTTMLAt Second = TTMLAt(*Parser, 11.5);
		TestEqual(TEXT("Second paragraph"), Second.Text, FString(TEXT("Clipped")));
		TestNearlyEqual(TEXT("Parent end clips the child"), Second.End, 12.0, 1.0e-6);
		TestEqual(TEXT("Not active after the parent ended"), TTMLAt(*Parser, 13.0).Num, 0);
	});

	// TTML2 10.3.1: frames use the effective frame rate, ttp:frameRate times ttp:frameRateMultiplier.
	It(TEXT("FrameTimesUseFrameRateMultiplier"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT(" ttp:frameRate=\"30\" ttp:frameRateMultiplier=\"1000 1001\"><body><div><p begin=\"30f\" end=\"90f\">Frames</p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		const FTTMLAt Active = TTMLAt(*Parser, 2.0);
		TestEqual(TEXT("Text"), Active.Text, FString(TEXT("Frames")));
		TestNearlyEqual(TEXT("30 frames at 29.97 fps"), Active.Start, 30.0 * 1001.0 / 30000.0, 1.0e-4);
		TestNearlyEqual(TEXT("90 frames at 29.97 fps"), Active.End, 90.0 * 1001.0 / 30000.0, 1.0e-4);
	});

	// TTML2 10.2.3 (xml:space): default collapses white space, preserve keeps it.
	It(TEXT("WhiteSpaceDefaultAndPreserve"), [this]()
	{
		const FString Document = FString(TTMLHead) + TEXT("><body><div><p begin=\"0s\" end=\"1s\">a  \n   b\tc</p><p begin=\"2s\" end=\"3s\" xml:space=\"preserve\">a  b</p></div></body></tt>");
		TSharedPtr<ElectraTTMLParser::ITTMLParser, ESPMode::ThreadSafe> Parser = ParseTTML(*this, Document);
		if (!Parser.IsValid())
		{
			return;
		}
		TestEqual(TEXT("Default white space collapses"), TTMLAt(*Parser, 0.5).Text, FString(TEXT("a b c")));
		TestEqual(TEXT("Preserved white space is kept"), TTMLAt(*Parser, 2.5).Text, FString(TEXT("a  b")));
	});
}

#endif // WITH_DEV_AUTOMATION_TESTS
