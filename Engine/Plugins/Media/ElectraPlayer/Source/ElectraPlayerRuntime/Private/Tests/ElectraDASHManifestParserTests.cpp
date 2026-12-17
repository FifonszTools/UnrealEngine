// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "Utilities/TimeUtilities.h"
#include "Player/PlayerSessionServices.h"
#include "Player/DASH/MPDElementsDASH.h"
#include "Player/DASH/ManifestParserDASH.h"

namespace UE::ElectraPlayerRuntimeTests::DASH
{
	using namespace Electra;

	/**
	 * Minimal session services for the MPD parser. The parser only reports errors and log messages through it;
	 * every other service is absent.
	 */
	class FFakeSessionServices : public IPlayerSessionServices
	{
	public:
		int32 NumErrors = 0;
		FString LastError;
		FParamDictTS Options;
		FParamDictTS MediaInfo;

		void PostError(const FErrorDetail& Error) override
		{
			++NumErrors;
			LastError = Error.GetMessage();
		}
		void PostLog(Facility::EFacility, IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return nullptr; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return nullptr; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return nullptr; }
		IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return nullptr; }
		FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const FVariantValue GetOptionValue(const FName& InOption) override { return FVariantValue(); }
		TSharedPtrTS<FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override { return ECustomPropertyResult::Default; }
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};

	/** Parses the MPD text. The parser works in place on a mutable copy. */
	static FErrorDetail ParseMPD(FDashMPD_RootEntities& OutRoot, FFakeSessionServices& InSession, const TCHAR* InXML, const TCHAR* InExpectedRoot = TEXT("MPD"))
	{
		FString Mutable(InXML);
		TArray<TWeakPtrTS<IDashMPDElement>> XLinkElements;
		return IManifestParserDASH::BuildFromMPD(OutRoot, XLinkElements, Mutable.GetCharArray().GetData(), InExpectedRoot, &InSession);
	}

	static int64 DurationHNS(const TCHAR* InDuration, bool& bOutOk)
	{
		FTimeValue Value;
		bOutOk = ISO8601::ParseDuration(Value, InDuration);
		return Value.GetAsHNS(-1);
	}

	static constexpr int64 HNSPerSecond = 10000000;
}

using namespace UE::ElectraPlayerRuntimeTests::DASH;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHParserStaticStructureTest, "Media.Electra.Contract.DASHParser.StaticStructure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHParserStaticStructureTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.1 MPD, 5.3.2 Period, 5.3.3 AdaptationSet, 5.3.5 Representation, 5.3.9.4 SegmentTemplate, 5.6 BaseURL.
	const TCHAR* const XML =
		TEXT("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n")
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT1H2M3.5S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">\n")
		TEXT(" <BaseURL>https://cdn.example.com/content/</BaseURL>\n")
		TEXT(" <Period id=\"p0\" start=\"PT0S\" duration=\"PT1H2M3.5S\">\n")
		TEXT("  <AdaptationSet id=\"1\" contentType=\"video\" mimeType=\"video/mp4\" segmentAlignment=\"true\">\n")
		TEXT("   <SegmentTemplate timescale=\"90000\" initialization=\"init_$RepresentationID$.mp4\" media=\"seg_$RepresentationID$_$Number%05d$.m4s\" startNumber=\"7\" duration=\"180000\"/>\n")
		TEXT("   <Representation id=\"v1\" bandwidth=\"3000000\" width=\"1920\" height=\"1080\" codecs=\"avc1.640028\"/>\n")
		TEXT("   <Representation id=\"v2\" bandwidth=\"1500000\" width=\"1280\" height=\"720\" codecs=\"avc1.64001f\"/>\n")
		TEXT("  </AdaptationSet>\n")
		TEXT("  <AdaptationSet id=\"2\" contentType=\"audio\" lang=\"en\" mimeType=\"audio/mp4\">\n")
		TEXT("   <Representation id=\"a1\" bandwidth=\"128000\" codecs=\"mp4a.40.2\"><BaseURL>audio/</BaseURL></Representation>\n")
		TEXT("  </AdaptationSet>\n")
		TEXT(" </Period>\n")
		TEXT("</MPD>\n");

	FFakeSessionServices Session;
	FDashMPD_RootEntities Root;
	const FErrorDetail Error = ParseMPD(Root, Session, XML);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	TestEqual(TEXT("No errors posted"), Session.NumErrors, 0);
	if (!TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_MPDType> MPD = Root.MPDs[0];
	TestEqual(TEXT("Type"), MPD->GetType(), FString(TEXT("static")));
	TestEqual(TEXT("mediaPresentationDuration"), MPD->GetMediaPresentationDuration().GetAsHNS(), 37235 * HNSPerSecond / 10);
	TestEqual(TEXT("minBufferTime"), MPD->GetMinBufferTime().GetAsHNS(), 2 * HNSPerSecond);
	TestTrue(TEXT("MPD BaseURL"), MPD->GetBaseURLs().Num() == 1 && MPD->GetBaseURLs()[0]->GetURL().Equals(TEXT("https://cdn.example.com/content/")));
	if (!TestEqual(TEXT("One period"), MPD->GetPeriods().Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_PeriodType> Period = MPD->GetPeriods()[0];
	TestEqual(TEXT("Period id"), Period->GetID(), FString(TEXT("p0")));
	TestEqual(TEXT("Period start"), Period->GetStart().GetAsHNS(-1), (int64)0);
	TestEqual(TEXT("Period duration"), Period->GetDuration().GetAsHNS(), 37235 * HNSPerSecond / 10);
	if (!TestEqual(TEXT("Two adaptation sets"), Period->GetAdaptationSets().Num(), 2))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_AdaptationSetType> Video = Period->GetAdaptationSets()[0];
	const TSharedPtrTS<FDashMPD_AdaptationSetType> Audio = Period->GetAdaptationSets()[1];
	TestEqual(TEXT("Video id"), Video->GetID(), (uint64)1);
	TestEqual(TEXT("Video content type"), Video->GetContentType(), FString(TEXT("video")));
	TestEqual(TEXT("Video mime type"), Video->GetMimeType(), FString(TEXT("video/mp4")));
	if (TestEqual(TEXT("Two video representations"), Video->GetRepresentations().Num(), 2))
	{
		const TSharedPtrTS<FDashMPD_RepresentationType> V1 = Video->GetRepresentations()[0];
		TestEqual(TEXT("Representation id"), V1->GetID(), FString(TEXT("v1")));
		TestEqual(TEXT("Representation bandwidth"), V1->GetBandwidth(), (uint64)3000000);
		TestTrue(TEXT("Representation width"), V1->GetWidth().IsSet() && V1->GetWidth().Value() == 1920);
		TestTrue(TEXT("Representation codecs"), V1->GetCodecs().Num() == 1 && V1->GetCodecs()[0].Equals(TEXT("avc1.640028")));
		TestEqual(TEXT("Second bandwidth"), Video->GetRepresentations()[1]->GetBandwidth(), (uint64)1500000);
	}
	const TSharedPtrTS<FDashMPD_SegmentTemplateType> Template = Video->GetSegmentTemplate();
	if (TestTrue(TEXT("Segment template on adaptation set"), Template.IsValid()))
	{
		TestTrue(TEXT("Timescale"), Template->GetTimescale().IsSet() && Template->GetTimescale().Value() == 90000);
		TestTrue(TEXT("Start number"), Template->GetStartNumber().IsSet() && Template->GetStartNumber().Value() == 7);
		TestTrue(TEXT("Segment duration"), Template->GetDuration().IsSet() && Template->GetDuration().Value() == 180000);
		TestEqual(TEXT("Media template kept verbatim"), Template->GetMediaTemplate(), FString(TEXT("seg_$RepresentationID$_$Number%05d$.m4s")));
		TestEqual(TEXT("Init template kept verbatim"), Template->GetInitializationTemplate(), FString(TEXT("init_$RepresentationID$.mp4")));
	}
	TestEqual(TEXT("Audio language"), Audio->GetLanguage(), FString(TEXT("en")));
	if (TestEqual(TEXT("One audio representation"), Audio->GetRepresentations().Num(), 1))
	{
		const TSharedPtrTS<FDashMPD_RepresentationType> A1 = Audio->GetRepresentations()[0];
		TestTrue(TEXT("Relative BaseURL on representation"), A1->GetBaseURLs().Num() == 1 && A1->GetBaseURLs()[0]->GetURL().Equals(TEXT("audio/")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHParserDynamicTimelineTest, "Media.Electra.Contract.DASHParser.DynamicSegmentTimeline",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHParserDynamicTimelineTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.1.2 (dynamic MPD attributes) and 5.3.9.6 SegmentTimeline: @r = -1 repeats until the next S
	// or the end of the period, @t is optional on later S elements.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"1970-01-01T00:00:10Z\" publishTime=\"2026-12-10T10:00:00Z\"")
		TEXT(" minimumUpdatePeriod=\"PT2S\" timeShiftBufferDepth=\"PT30S\" suggestedPresentationDelay=\"PT6S\" minBufferTime=\"PT1.5S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT("<Period id=\"live\" start=\"PT0S\"><AdaptationSet id=\"1\" contentType=\"video\" mimeType=\"video/mp4\">")
		TEXT("<SegmentTemplate timescale=\"1000\" media=\"$RepresentationID$/$Time$.m4s\" initialization=\"$RepresentationID$/init.mp4\">")
		TEXT("<SegmentTimeline><S t=\"1000\" d=\"2000\" r=\"2\"/><S d=\"1000\" r=\"-1\"/></SegmentTimeline>")
		TEXT("</SegmentTemplate><Representation id=\"v\" bandwidth=\"500000\"/></AdaptationSet></Period></MPD>");

	FFakeSessionServices Session;
	FDashMPD_RootEntities Root;
	const FErrorDetail Error = ParseMPD(Root, Session, XML);
	TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError());
	if (!TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1) || !TestEqual(TEXT("One period"), Root.MPDs[0]->GetPeriods().Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_MPDType> MPD = Root.MPDs[0];
	TestEqual(TEXT("Type"), MPD->GetType(), FString(TEXT("dynamic")));
	TestEqual(TEXT("availabilityStartTime is 10 s after the epoch"), MPD->GetAvailabilityStartTime().GetAsHNS(), 10 * HNSPerSecond);
	TestEqual(TEXT("minimumUpdatePeriod"), MPD->GetMinimumUpdatePeriod().GetAsHNS(), 2 * HNSPerSecond);
	TestEqual(TEXT("timeShiftBufferDepth"), MPD->GetTimeShiftBufferDepth().GetAsHNS(), 30 * HNSPerSecond);
	TestEqual(TEXT("suggestedPresentationDelay"), MPD->GetSuggestedPresentationDelay().GetAsHNS(), 6 * HNSPerSecond);
	TestEqual(TEXT("minBufferTime with fraction"), MPD->GetMinBufferTime().GetAsHNS(), 15 * HNSPerSecond / 10);
	TestTrue(TEXT("publishTime after availabilityStartTime"), MPD->GetPublishTime() > MPD->GetAvailabilityStartTime());

	const TSharedPtrTS<FDashMPD_PeriodType> Period = MPD->GetPeriods()[0];
	if (!TestEqual(TEXT("One adaptation set"), Period->GetAdaptationSets().Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_SegmentTemplateType> Template = Period->GetAdaptationSets()[0]->GetSegmentTemplate();
	TestTrue(TEXT("Template with timeline"), Template.IsValid() && Template->GetSegmentTimeline().IsValid());
	if (!(Template.IsValid() && Template->GetSegmentTimeline().IsValid()))
	{
		return false;
	}
	const TChunkedArray<FDashMPD_SegmentTimelineType::FSElement, 20480>& S = Template->GetSegmentTimeline()->GetS_Elements();
	if (!TestEqual(TEXT("Two S elements"), S.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("First S has t"), S[0].HaveT && S[0].T == 1000);
	TestTrue(TEXT("First S d and r"), S[0].HaveD && S[0].D == 2000 && S[0].HaveR && S[0].R == 2);
	TestFalse(TEXT("Second S has no t"), !!S[1].HaveT);
	TestTrue(TEXT("Second S repeats until the end"), S[1].HaveR && S[1].R == -1 && S[1].D == 1000);
	TestEqual(TEXT("Media template kept verbatim"), Template->GetMediaTemplate(), FString(TEXT("$RepresentationID$/$Time$.m4s")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHParserBadInputTest, "Media.Electra.Contract.DASHParser.BadInputRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHParserBadInputTest::RunTest(const FString& Parameters)
{
	// Malformed XML, a wrong root element and a time attribute that is not an xs:duration must fail the parse.
	struct FCase { const TCHAR* XML; const TCHAR* What; };
	const FCase Cases[] =
	{
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\"><Period></MPD>"), TEXT("mismatched closing tag") },
		{ TEXT("<Manifest type=\"static\"/>"), TEXT("wrong root element") },
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"1 hour\"/>"), TEXT("bad duration") },
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"yesterday\"/>"), TEXT("bad date time") },
	};
	for(const FCase& Case : Cases)
	{
		FFakeSessionServices Session;
		FDashMPD_RootEntities Root;
		const FErrorDetail Error = ParseMPD(Root, Session, Case.XML);
		TestTrue(FString::Printf(TEXT("Rejected: %s"), Case.What), Error.IsError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHParserTruncatedTest, "Media.Electra.Contract.DASHParser.TruncatedDocumentRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHParserTruncatedTest::RunTest(const FString& Parameters)
{
	// XML 1.0, 2.1 and 3: a well-formed document has one root element and every start tag has a matching end tag.
	// An MPD cut short (for example by an interrupted download) must not be taken as a complete manifest.
	struct FCase { const TCHAR* XML; const TCHAR* What; };
	const FCase Cases[] =
	{
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\"><Period"), TEXT("ends inside a start tag") },
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\"><Period id=\"p0\">"), TEXT("ends after a start tag") },
		{ TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\">"), TEXT("root element never closed") },
	};
	for(const FCase& Case : Cases)
	{
		FFakeSessionServices Session;
		FDashMPD_RootEntities Root;
		const FErrorDetail Error = ParseMPD(Root, Session, Case.XML);
		TestTrue(FString::Printf(TEXT("Rejected: %s"), Case.What), Error.IsError());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHDurationValidTest, "Media.Electra.Contract.DASHDuration.ValidForms",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHDurationValidTest::RunTest(const FString& Parameters)
{
	// W3C XML Schema Part 2, 3.2.6 duration, as used by every MPD time attribute (ISO/IEC 23009-1 5.3.1.2).
	// Years and months use the DASH-IF convention of 12 months of 30 days.
	struct FCase { const TCHAR* Text; int64 HNS; };
	const FCase Cases[] =
	{
		{ TEXT("PT1H2M3.5S"), 37235 * HNSPerSecond / 10 },
		{ TEXT("P1D"), 86400 * HNSPerSecond },
		{ TEXT("P1DT12H"), 129600 * HNSPerSecond },
		{ TEXT("PT0.25S"), HNSPerSecond / 4 },
		{ TEXT("PT.5S"), HNSPerSecond / 2 },
		{ TEXT("PT0S"), 0 },
		{ TEXT("P0D"), 0 },
		{ TEXT("PT1M"), 60 * HNSPerSecond },
		{ TEXT("P1M"), 30 * 86400 * HNSPerSecond },
		{ TEXT("P1Y"), 360 * 86400 * HNSPerSecond },
		{ TEXT("PT1.123456789S"), 11234567 },
		{ TEXT("PT36H"), 36 * 3600 * HNSPerSecond },
		{ TEXT("PT3600S"), 3600 * HNSPerSecond },
	};
	for(const FCase& Case : Cases)
	{
		bool bOk = false;
		const int64 HNS = DurationHNS(Case.Text, bOk);
		TestTrue(FString::Printf(TEXT("Accepted: %s"), Case.Text), bOk);
		TestEqual(FString::Printf(TEXT("Value: %s"), Case.Text), HNS, Case.HNS);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHDurationInvalidTest, "Media.Electra.Contract.DASHDuration.InvalidForms",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHDurationInvalidTest::RunTest(const FString& Parameters)
{
	// W3C XML Schema Part 2, 3.2.6.1: designators in order, each at most once, H/M/S only after T, Y/M/D only before T,
	// a fraction only on seconds and with at least one digit after the point.
	const TCHAR* const Cases[] =
	{
		TEXT(""), TEXT("1H"), TEXT("T1H"), TEXT("PT1H2H"), TEXT("P1H"), TEXT("PT1D"), TEXT("PT3.S"),
		TEXT("PT1.5M"), TEXT("P1Y2Y"), TEXT("PT1H 2M"), TEXT("PTXS"), TEXT("PT1H2M3"),
	};
	for(const TCHAR* Text : Cases)
	{
		bool bOk = true;
		DurationHNS(Text, bOk);
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), bOk);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHDurationNegativeTest, "Media.Electra.Contract.DASHDuration.NegativeSign",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHDurationNegativeTest::RunTest(const FString& Parameters)
{
	// W3C XML Schema Part 2, 3.2.6.1: "An optional preceding minus sign ('-') is allowed, to indicate a negative duration."
	bool bOk = false;
	int64 HNS = DurationHNS(TEXT("-PT10S"), bOk);
	TestTrue(TEXT("Negative duration accepted"), bOk);
	TestEqual(TEXT("Negative duration value"), HNS, -10 * HNSPerSecond);
	HNS = DurationHNS(TEXT("-P1DT0.5S"), bOk);
	TestTrue(TEXT("Negative duration with days accepted"), bOk);
	TestEqual(TEXT("Negative duration with days value"), HNS, -(86400 * HNSPerSecond + HNSPerSecond / 2));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHDurationEmptyTest, "Media.Electra.Contract.DASHDuration.NoComponentRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHDurationEmptyTest::RunTest(const FString& Parameters)
{
	// W3C XML Schema Part 2, 3.2.6.1: "at least one number and its designator must be present" and
	// "the designator 'T' must be absent if and only if all of the time items are absent".
	const TCHAR* const Cases[] = { TEXT("P"), TEXT("PT"), TEXT("-P"), TEXT("-PT"), TEXT("P1DT") };
	for(const TCHAR* Text : Cases)
	{
		bool bOk = true;
		DurationHNS(Text, bOk);
		TestFalse(FString::Printf(TEXT("Rejected: '%s'"), Text), bOk);
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
