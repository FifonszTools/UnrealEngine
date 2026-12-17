// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "StreamTypes.h"
#include "SynchronizedClock.h"
#include "Templates/UniquePtr.h"
#include "Utilities/TimeUtilities.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerStreamFilter.h"
#include "Player/AdaptiveStreamingPlayerEvents.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"
#include "Player/Manifest.h"
#include "Player/StreamSegmentReaderCommon.h"
#include "Player/DASH/MPDElementsDASH.h"
#include "Player/DASH/ManifestParserDASH.h"
#include "Player/DASH/ManifestBuilderDASH.h"
#include "Player/DASH/ManifestDASH.h"
#include "Player/DASH/PlaylistReaderDASH_Internal.h"

namespace UE::ElectraPlayerRuntimeTests::DASHManifest
{
	using namespace Electra;

	static const TCHAR* const DocumentURL = TEXT("https://cdn.example.com/content/manifest.mpd");
	static constexpr int64 DashHNSPerSecond = 10000000;

	/** A UTC clock that returns a time set by the test. */
	class FDashTestClock : public ISynchronizedUTCTime
	{
	public:
		FTimeValue Now;
		void SetTime(const FTimeValue& TimeNow) override { Now = TimeNow; }
		void SetTime(const FTimeValue& LocalTime, const FTimeValue& UTCTime) override { Now = UTCTime; }
		FTimeValue GetTime() override { return Now; }
		FTimeValue MapToSyncTime(const FTimeValue& InTimeToMap) override { return InTimeToMap; }
	};

	/** Collects the events that the manifest hands to the event handler. */
	class FDashTestEventHandler : public IAdaptiveStreamingPlayerAEMSHandler
	{
	public:
		TArray<TSharedPtrTS<IAdaptiveStreamingPlayerAEMSEvent>> Events;
		TArray<FString> PeriodIDs;
		void ExecutePendingEvents(FTimeValue CurrentPlaybackTime) override {}
		void FlushEverything() override {}
		void FlushDynamic() override {}
		void NewUpcomingPeriod(FString NewPeriodID, FTimeRange NewPeriodTimeRange) override {}
		void PlaybackStartingUp() override {}
		void PlaybackPeriodTransition(FString NewPeriodID, FTimeRange NewPeriodTimeRange) override {}
		void PlaybackReachedEnd(FTimeValue CurrentPlaybackTime) override {}
		void AddEvent(TSharedPtrTS<IAdaptiveStreamingPlayerAEMSEvent> InNewEvent, FString InPeriodID, EEventAddMode InAddMode) override
		{
			Events.Emplace(InNewEvent);
			PeriodIDs.Emplace(InPeriodID);
		}
		void AddAEMSReceiver(TWeakPtrTS<IAdaptiveStreamingPlayerAEMSReceiver> InReceiver, FString InForSchemeIdUri, FString InForValue, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode InDispatchMode, bool bIsAppReceiver) override {}
		void RemoveAEMSReceiver(TWeakPtrTS<IAdaptiveStreamingPlayerAEMSReceiver> InReceiver, FString InForSchemeIdUri, FString InForValue, IAdaptiveStreamingPlayerAEMSReceiver::EDispatchMode InDispatchMode) override {}
	};

	/** Stream filter that rejects every codec starting with a given prefix. */
	class FDashTestStreamFilter : public IPlayerStreamFilter
	{
	public:
		FString RejectedCodecPrefix;
		bool CanDecode(const FCodecTypeFormat& InCodecType) const override
		{
			return RejectedCodecPrefix.IsEmpty() || !InCodecType.RFC6381.StartsWith(RejectedCodecPrefix);
		}
		bool CanDecodeSubtitle(const FString& MimeType, const FString& Codec) const override { return true; }
	};

	/**
	 * Session services for building a DASH manifest without a player. Errors are counted, the clock, the event handler,
	 * the stream filter, content steering and CMCD are local objects. Nothing touches the network.
	 */
	class FDashTestSession : public IPlayerSessionServices
	{
	public:
		int32 NumErrors = 0;
		FString LastError;
		FParamDictTS Options;
		FParamDictTS MediaInfo;
		FDashTestClock Clock;
		FDashTestEventHandler EventHandler;
		FDashTestStreamFilter Filter;
		bool bUseFilter = false;
		FString AcceptedPropertyScheme;
		bool bRejectManifest = false;
		TSharedPtrTS<FContentSteeringHandler> Steering;
		TSharedPtrTS<FCMCDHandler> CMCD;

		FDashTestSession()
		{
			Steering = MakeSharedTS<FContentSteeringHandler>(this);
			FContentSteeringHandler::FInitialParams Params;
			Params.RootDocumentURL = DocumentURL;
			Steering->InitialSetup(FContentSteeringHandler::EStreamingProtocol::DASH, Params);
			CMCD = MakeSharedTS<FCMCDHandler>(this);
		}

		void PostError(const FErrorDetail& Error) override
		{
			++NumErrors;
			LastError = Error.GetMessage();
		}
		void PostLog(Facility::EFacility, IInfoLog::ELevel, const FString&) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return &Clock; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return bUseFilter ? &Filter : nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return nullptr; }
		TSharedPtrTS<IHTTPResponseCache> GetHTTPResponseCache() override { return nullptr; }
		TSharedPtrTS<IPlaylistReader> GetManifestReader() override { return nullptr; }
		TSharedPtrTS<FContentSteeringHandler> GetContentSteeringHandler() override { return Steering; }
		TSharedPtrTS<FCMCDHandler> GetCMCDHandler() override { return CMCD; }
		IAdaptiveStreamingPlayerAEMSHandler* GetAEMSEventHandler() override { return &EventHandler; }
		FParamDictTS& GetMediaInfoDictionary() override { return MediaInfo; }
		FParamDictTS& GetMutableOptions() override { return Options; }
		bool HaveOptionValue(const FName& InOption) override { return false; }
		const FVariantValue GetOptionValue(const FName& InOption) override { return FVariantValue(); }
		TSharedPtrTS<FDRMManager> GetDRMManager() override { return nullptr; }
		void SetPlaybackEnd(const FTimeValue& InEndAtTime, EPlayEndReason InEndingReason, TSharedPtrTS<IPlayEndReason> InCustomManifestObject) override {}
		ECustomPropertyResult ValidateMainPlaylistCustomProperty(const FString& InProtocol, const FString& InPlaylistURL, const TArray<FMediaHTTPHeader>& InPlaylistFetchResponseHeaders, const FPlaylistProperty& InProperty) override
		{
			if (InProperty.Tag.IsEmpty())
			{
				return bRejectManifest ? ECustomPropertyResult::Reject : ECustomPropertyResult::Default;
			}
			return InProperty.Tag.Equals(AcceptedPropertyScheme) ? ECustomPropertyResult::Accept : ECustomPropertyResult::Default;
		}
		FPlayingFormatType GetCurrentlyPlayingCodecTypeFormat(EStreamType InForStreamType) override { return FPlayingFormatType(); }
		bool GetSelectedStreamAttributes(bool& bOutIsEnabled, FStreamSelectionAttributes& OutAttributes, EStreamType InForStreamType) override { bOutIsEnabled = false; return false; }
	};

	using FRep = FManifestDASHInternal::FRepresentation;

	/** Parses MPD text into the raw element tree. */
	static FErrorDetail ParseMPDText(FDashMPD_RootEntities& OutRoot, TArray<TWeakPtrTS<IDashMPDElement>>& OutXLinks, FDashTestSession& InSession, const TCHAR* InXML)
	{
		FString Mutable(InXML);
		return IManifestParserDASH::BuildFromMPD(OutRoot, OutXLinks, Mutable.GetCharArray().GetData(), TEXT("MPD"), &InSession);
	}

	/** Builds the internal manifest from MPD text, the way the playlist reader does after the download. */
	static FErrorDetail BuildManifest(TSharedPtrTS<FManifestDASHInternal>& OutManifest, FDashTestSession& InSession, const TCHAR* InXML)
	{
		TUniquePtr<IManifestBuilderDASH> Builder(IManifestBuilderDASH::Create(&InSession));
		FString Mutable(InXML);
		TArray<FMediaHTTPHeader> NoHeaders;
		return Builder->BuildFromMPD(OutManifest, Mutable.GetCharArray().GetData(), DocumentURL, FString(), NoHeaders);
	}

	/** Prepares the adaptation sets of a period (this is where representations are kept or dropped). */
	static TSharedPtrTS<FManifestDASHInternal::FPeriod> PreparePeriod(const TSharedPtrTS<FManifestDASHInternal>& InManifest, int32 InIndex)
	{
		if (!InManifest.IsValid() || InIndex >= InManifest->GetPeriods().Num())
		{
			return nullptr;
		}
		TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = InManifest->GetPeriods()[InIndex];
		InManifest->PreparePeriodAdaptationSets(Period, false);
		return Period;
	}

	static TSharedPtrTS<FRep> FindRep(const TSharedPtrTS<FManifestDASHInternal::FPeriod>& InPeriod, const TCHAR* InID)
	{
		if (InPeriod.IsValid())
		{
			for(const TSharedPtrTS<FManifestDASHInternal::FAdaptationSet>& Adapt : InPeriod->GetAdaptationSets())
			{
				TSharedPtrTS<FRep> Rep = Adapt->GetRepresentationByUniqueID(InID);
				if (Rep.IsValid())
				{
					return Rep;
				}
			}
		}
		return nullptr;
	}

	static FTimeValue Millis(int64 InMilliseconds)
	{
		return FTimeValue(InMilliseconds, (uint32)1000);
	}

	/** Finds the segment for a period local time. */
	static FRep::ESearchResult FindSegmentAt(FSegmentInformationCommon& OutInfo, const TSharedPtrTS<FRep>& InRep, FDashTestSession& InSession, int64 InLocalMillis, int64 InPeriodDurationMillis, IManifest::ESearchType InType, bool bInitOnly = false)
	{
		FManifestDASHInternal::FSegmentSearchOption Opt;
		Opt.PeriodLocalTime = Millis(InLocalMillis);
		Opt.PeriodDuration = InPeriodDurationMillis >= 0 ? Millis(InPeriodDurationMillis) : FTimeValue::GetPositiveInfinity();
		Opt.SearchType = InType;
		Opt.bInitSegmentSetupOnly = bInitOnly;
		Opt.StreamType = EStreamType::Video;
		TArray<TWeakPtrTS<FMPDLoadRequestDASH>> Requests;
		OutInfo = FSegmentInformationCommon();
		return InRep->FindSegment(&InSession, OutInfo, Requests, Opt);
	}

	/** Static MPD with one video representation using a number based segment template. */
	static const TCHAR* const NumberTemplateMPD =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <BaseURL>https://cdn.example.com/content/</BaseURL>")
		TEXT(" <Period id=\"p0\" start=\"PT0S\">")
		TEXT("  <AdaptationSet id=\"1\" mimeType=\"video/mp4\">")
		TEXT("   <SegmentTemplate timescale=\"90000\" initialization=\"init_$RepresentationID$_$Bandwidth$.mp4\" media=\"seg_$RepresentationID$_$Number%05d$.m4s\" startNumber=\"7\" duration=\"180000\"/>")
		TEXT("   <Representation id=\"v1\" bandwidth=\"3000000\" width=\"1920\" height=\"1080\" codecs=\"avc1.640028\"/>")
		TEXT("  </AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");

	/** Static MPD with a segment timeline: 4 x 2s, 1 x 3s, a gap from 11s to 20s, then 2s segments repeated up to the period end. */
	static const TCHAR* const TimelineMPD =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p0\" start=\"PT0S\" duration=\"PT30S\">")
		TEXT("  <AdaptationSet id=\"1\" mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("   <SegmentTemplate timescale=\"1000\" initialization=\"$RepresentationID$/init.mp4\" media=\"$RepresentationID$/t$Time$_n$Number$.m4s\">")
		TEXT("    <SegmentTimeline><S t=\"0\" d=\"2000\" r=\"3\"/><S d=\"3000\"/><S t=\"20000\" d=\"2000\" r=\"-1\"/></SegmentTimeline>")
		TEXT("   </SegmentTemplate>")
		TEXT("   <Representation id=\"tl\" bandwidth=\"800000\" width=\"640\" height=\"360\"/>")
		TEXT("  </AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
}

using namespace UE::ElectraPlayerRuntimeTests::DASHManifest;

/*********************************************************************************************************************
 * DASHMPD: the parser reads every element and attribute into the element tree.
 *********************************************************************************************************************/

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDDescriptorsTest, "Media.Electra.Contract.DASHMPD.AdaptationSetDescriptors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDDescriptorsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.3 AdaptationSet, 5.3.7 common attributes and elements, 5.8 descriptors.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" xmlns:cenc=\"urn:mpeg:cenc:2013\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-on-demand:2011\">")
		TEXT(" <Period id=\"p\">")
		TEXT("  <AdaptationSet id=\"3\" group=\"2\" lang=\"de\" contentType=\"audio\" mimeType=\"audio/mp4\" par=\"16:9\" selectionPriority=\"5\" audioSamplingRate=\"48000\">")
		TEXT("   <ContentProtection schemeIdUri=\"urn:mpeg:dash:mp4protection:2011\" value=\"cenc\" cenc:default_KID=\"10000000-1000-1000-1000-100000000001\"/>")
		TEXT("   <ContentProtection schemeIdUri=\"urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed\"/>")
		TEXT("   <Accessibility schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"description\"/>")
		TEXT("   <Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"commentary\"/>")
		TEXT("   <EssentialProperty schemeIdUri=\"urn:example:essential\" value=\"e1\" id=\"9\"/>")
		TEXT("   <SupplementalProperty schemeIdUri=\"urn:example:supplemental\" value=\"s1\"/>")
		TEXT("   <AudioChannelConfiguration schemeIdUri=\"urn:mpeg:mpegB:cicp:ChannelConfiguration\" value=\"6\"/>")
		TEXT("   <InbandEventStream schemeIdUri=\"urn:mpeg:dash:event:2012\" value=\"1\"/>")
		TEXT("   <Label id=\"4\" lang=\"en\">Director commentary</Label>")
		TEXT("   <Representation id=\"a\" bandwidth=\"96000\" codecs=\"mp4a.40.2\" frameRate=\"30000/1001\" sar=\"1:1\" qualityRanking=\"2\"/>")
		TEXT("  </AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	const FErrorDetail Error = ParseMPDText(Root, XLinks, Session, XML);
	if (!TestFalse(FString::Printf(TEXT("Parse succeeds (%s)"), *Error.GetMessage()), Error.IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	TestTrue(TEXT("On-demand profile kept"), Root.MPDs[0]->GetProfiles().Contains(TEXT("urn:mpeg:dash:profile:isoff-on-demand:2011")));
	const TSharedPtrTS<FDashMPD_AdaptationSetType> AS = Root.MPDs[0]->GetPeriods()[0]->GetAdaptationSets()[0];
	TestEqual(TEXT("id"), AS->GetID(), (uint64)3);
	TestTrue(TEXT("group"), AS->GetGroup().IsSet() && AS->GetGroup().Value() == 2);
	TestEqual(TEXT("lang"), AS->GetLanguage(), FString(TEXT("de")));
	TestEqual(TEXT("par numerator"), (int64)AS->GetPAR().GetNumerator(), (int64)16);
	TestEqual(TEXT("par denominator"), (int64)AS->GetPAR().GetDenominator(), (int64)9);
	TestEqual(TEXT("selectionPriority"), AS->GetSelectionPriority(), (uint64)5);
	TestTrue(TEXT("audioSamplingRate"), AS->GetAudioSamplingRate().Num() == 1 && AS->GetAudioSamplingRate()[0] == 48000);
	if (TestEqual(TEXT("Two ContentProtection"), AS->GetContentProtections().Num(), 2))
	{
		const TSharedPtrTS<FDashMPD_DescriptorType> CP = AS->GetContentProtections()[0];
		TestEqual(TEXT("CP scheme"), CP->GetSchemeIdUri(), FString(TEXT("urn:mpeg:dash:mp4protection:2011")));
		TestEqual(TEXT("CP value"), CP->GetValue(), FString(TEXT("cenc")));
		bool bHaveKID = false;
		for(const IDashMPDElement::FXmlAttribute& Attr : CP->GetOtherAttributes())
		{
			bHaveKID |= Attr.GetName().Contains(TEXT("default_KID")) && Attr.GetValue().Equals(TEXT("10000000-1000-1000-1000-100000000001"));
		}
		TestTrue(TEXT("Namespaced default_KID kept as other attribute"), bHaveKID);
		TestEqual(TEXT("Second CP scheme"), AS->GetContentProtections()[1]->GetSchemeIdUri(), FString(TEXT("urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed")));
	}
	TestTrue(TEXT("Role"), AS->GetRoles().Num() == 1 && AS->GetRoles()[0]->GetValue().Equals(TEXT("commentary")));
	TestTrue(TEXT("Accessibility"), AS->GetAccessibilities().Num() == 1 && AS->GetAccessibilities()[0]->GetValue().Equals(TEXT("description")));
	TestTrue(TEXT("EssentialProperty with id"), AS->GetEssentialProperties().Num() == 1 && AS->GetEssentialProperties()[0]->GetID().Equals(TEXT("9")));
	TestTrue(TEXT("SupplementalProperty"), AS->GetSupplementalProperties().Num() == 1 && AS->GetSupplementalProperties()[0]->GetValue().Equals(TEXT("s1")));
	TestTrue(TEXT("AudioChannelConfiguration"), AS->GetAudioChannelConfigurations().Num() == 1 && AS->GetAudioChannelConfigurations()[0]->GetValue().Equals(TEXT("6")));
	TestTrue(TEXT("InbandEventStream"), AS->GetInbandEventStreams().Num() == 1 && AS->GetInbandEventStreams()[0]->GetSchemeIdUri().Equals(TEXT("urn:mpeg:dash:event:2012")));
	if (TestEqual(TEXT("One Label"), AS->GetLabels().Num(), 1))
	{
		TestEqual(TEXT("Label id"), AS->GetLabels()[0]->GetID(), (uint64)4);
		TestEqual(TEXT("Label lang"), AS->GetLabels()[0]->GetLanguage(), FString(TEXT("en")));
		TestEqual(TEXT("Label text"), AS->GetLabels()[0]->GetData(), FString(TEXT("Director commentary")));
	}
	const TSharedPtrTS<FDashMPD_RepresentationType> Rep = AS->GetRepresentations()[0];
	TestEqual(TEXT("frameRate numerator"), (int64)Rep->GetFrameRate().GetNumerator(), (int64)30000);
	TestEqual(TEXT("frameRate denominator"), (int64)Rep->GetFrameRate().GetDenominator(), (int64)1001);
	TestEqual(TEXT("sar"), (int64)Rep->GetSAR().GetNumerator(), (int64)1);
	TestTrue(TEXT("qualityRanking"), Rep->GetQualityRanking().IsSet() && Rep->GetQualityRanking().Value() == 2);
	TestEqual(TEXT("No errors"), Session.NumErrors, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDEventStreamTest, "Media.Electra.Contract.DASHMPD.EventStreamAndEvents",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDEventStreamTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.10.2 EventStream and Event.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\" start=\"PT10S\">")
		TEXT("  <EventStream schemeIdUri=\"urn:example:events\" value=\"v1\" timescale=\"1000\" presentationTimeOffset=\"2000\">")
		TEXT("   <Event presentationTime=\"5000\" duration=\"1500\" id=\"7\">hello</Event>")
		TEXT("   <Event presentationTime=\"9000\" id=\"8\" contentEncoding=\"base64\" messageData=\"aGk=\"/>")
		TEXT("  </EventStream>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	const FErrorDetail Error = ParseMPDText(Root, XLinks, Session, XML);
	if (!TestFalse(TEXT("Parse succeeds"), Error.IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	const TArray<TSharedPtrTS<FDashMPD_EventStreamType>>& Streams = Root.MPDs[0]->GetPeriods()[0]->GetEventStreams();
	if (!TestEqual(TEXT("One event stream"), Streams.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("scheme"), Streams[0]->GetSchemeIdUri(), FString(TEXT("urn:example:events")));
	TestEqual(TEXT("value"), Streams[0]->GetValue(), FString(TEXT("v1")));
	TestTrue(TEXT("timescale"), Streams[0]->GetTimescale().IsSet() && Streams[0]->GetTimescale().Value() == 1000);
	TestTrue(TEXT("presentationTimeOffset"), Streams[0]->GetPresentationTimeOffset().IsSet() && Streams[0]->GetPresentationTimeOffset().Value() == 2000);
	if (TestEqual(TEXT("Two events"), Streams[0]->GetEvents().Num(), 2))
	{
		const TSharedPtrTS<FDashMPD_EventType> E0 = Streams[0]->GetEvents()[0];
		const TSharedPtrTS<FDashMPD_EventType> E1 = Streams[0]->GetEvents()[1];
		TestEqual(TEXT("E0 presentationTime"), E0->GetPresentationTime(), (uint64)5000);
		TestTrue(TEXT("E0 duration"), E0->GetDuration().IsSet() && E0->GetDuration().Value() == 1500);
		TestTrue(TEXT("E0 id"), E0->GetID().IsSet() && E0->GetID().Value() == 7);
		TestEqual(TEXT("E0 body"), E0->GetData(), FString(TEXT("hello")));
		TestFalse(TEXT("E1 has no duration"), E1->GetDuration().IsSet());
		TestEqual(TEXT("E1 contentEncoding"), E1->GetContentEncoding(), FString(TEXT("base64")));
		TestEqual(TEXT("E1 messageData"), E1->GetMessageData(), FString(TEXT("aGk=")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDSegmentBaseListTest, "Media.Electra.Contract.DASHMPD.SegmentBaseAndSegmentList",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDSegmentBaseListTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.2 SegmentBase, 5.3.9.3 SegmentList and SegmentURL.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT8S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-on-demand:2011\">")
		TEXT(" <Period id=\"p\">")
		TEXT("  <AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("   <Representation id=\"base\" bandwidth=\"500000\">")
		TEXT("    <BaseURL>video.mp4</BaseURL>")
		TEXT("    <SegmentBase timescale=\"90000\" indexRange=\"832-1015\" indexRangeExact=\"true\" presentationTimeOffset=\"900\"><Initialization sourceURL=\"init.mp4\" range=\"0-831\"/></SegmentBase>")
		TEXT("   </Representation>")
		TEXT("   <Representation id=\"list\" bandwidth=\"400000\">")
		TEXT("    <SegmentList timescale=\"1000\" duration=\"4000\" startNumber=\"3\">")
		TEXT("     <Initialization sourceURL=\"list_init.mp4\"/>")
		TEXT("     <SegmentURL media=\"s1.m4s\" mediaRange=\"0-999\"/><SegmentURL media=\"s2.m4s\" index=\"s2.idx\" indexRange=\"10-20\"/>")
		TEXT("    </SegmentList>")
		TEXT("   </Representation>")
		TEXT("  </AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	if (!TestFalse(TEXT("Parse succeeds"), ParseMPDText(Root, XLinks, Session, XML).IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	const TArray<TSharedPtrTS<FDashMPD_RepresentationType>>& Reps = Root.MPDs[0]->GetPeriods()[0]->GetAdaptationSets()[0]->GetRepresentations();
	if (!TestEqual(TEXT("Two representations"), Reps.Num(), 2))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_SegmentBaseType> SB = Reps[0]->GetSegmentBase();
	if (TestTrue(TEXT("SegmentBase present"), SB.IsValid()))
	{
		TestEqual(TEXT("indexRange"), SB->GetIndexRange(), FString(TEXT("832-1015")));
		TestTrue(TEXT("indexRangeExact"), SB->GetIndexRangeExact());
		TestTrue(TEXT("timescale"), SB->GetTimescale().IsSet() && SB->GetTimescale().Value() == 90000);
		TestTrue(TEXT("presentationTimeOffset"), SB->GetPresentationTimeOffset().IsSet() && SB->GetPresentationTimeOffset().Value() == 900);
		TestTrue(TEXT("Initialization"), SB->GetInitialization().IsValid() && SB->GetInitialization()->GetSourceURL().Equals(TEXT("init.mp4")) && SB->GetInitialization()->GetRange().Equals(TEXT("0-831")));
	}
	TestTrue(TEXT("BaseURL on representation"), Reps[0]->GetBaseURLs().Num() == 1 && Reps[0]->GetBaseURLs()[0]->GetURL().Equals(TEXT("video.mp4")));
	const TSharedPtrTS<FDashMPD_SegmentListType> SL = Reps[1]->GetSegmentList();
	if (TestTrue(TEXT("SegmentList present"), SL.IsValid()))
	{
		TestTrue(TEXT("list duration"), SL->GetDuration().IsSet() && SL->GetDuration().Value() == 4000);
		TestTrue(TEXT("list startNumber"), SL->GetStartNumber().IsSet() && SL->GetStartNumber().Value() == 3);
		if (TestEqual(TEXT("Two SegmentURL"), SL->GetSegmentURLs().Num(), 2))
		{
			TestEqual(TEXT("media"), SL->GetSegmentURLs()[0]->GetMedia(), FString(TEXT("s1.m4s")));
			TestEqual(TEXT("mediaRange"), SL->GetSegmentURLs()[0]->GetMediaRange(), FString(TEXT("0-999")));
			TestEqual(TEXT("index"), SL->GetSegmentURLs()[1]->GetIndex(), FString(TEXT("s2.idx")));
			TestEqual(TEXT("indexRange"), SL->GetSegmentURLs()[1]->GetIndexRange(), FString(TEXT("10-20")));
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDTimelineEntriesTest, "Media.Electra.Contract.DASHMPD.SegmentTimelineEntries",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDTimelineEntriesTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.6 SegmentTimeline: S@t, S@n, S@d, S@r (with -1 meaning repeat until the next S@t or the period end), S@k.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\"><SegmentTemplate timescale=\"1000\" media=\"$Time$.m4s\" endNumber=\"40\" eptDelta=\"-5\">")
		TEXT("  <SegmentTimeline><S t=\"100\" n=\"5\" d=\"2000\" r=\"2\"/><S d=\"1000\" r=\"-1\" k=\"2\"/></SegmentTimeline>")
		TEXT(" </SegmentTemplate><Representation id=\"r\" bandwidth=\"1\" codecs=\"avc1.64001f\"/></AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	if (!TestFalse(TEXT("Parse succeeds"), ParseMPDText(Root, XLinks, Session, XML).IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_SegmentTemplateType> Template = Root.MPDs[0]->GetPeriods()[0]->GetAdaptationSets()[0]->GetSegmentTemplate();
	if (!TestTrue(TEXT("Template"), Template.IsValid() && Template->GetSegmentTimeline().IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("endNumber"), Template->GetEndNumber().IsSet() && Template->GetEndNumber().Value() == 40);
	TestTrue(TEXT("eptDelta"), Template->GetEptDelta().IsSet() && Template->GetEptDelta().Value() == -5);
	const TChunkedArray<FDashMPD_SegmentTimelineType::FSElement, 20480>& S = Template->GetSegmentTimeline()->GetS_Elements();
	if (!TestEqual(TEXT("Two S entries"), S.Num(), 2))
	{
		return false;
	}
	TestTrue(TEXT("S0 t"), S[0].HaveT && S[0].T == 100);
	TestTrue(TEXT("S0 n"), S[0].HaveN && S[0].N == 5);
	TestTrue(TEXT("S0 d"), S[0].HaveD && S[0].D == 2000);
	TestTrue(TEXT("S0 r"), S[0].HaveR && S[0].R == 2);
	TestFalse(TEXT("S0 has no k"), (bool)S[0].HaveK);
	TestFalse(TEXT("S1 has no t"), (bool)S[1].HaveT);
	TestTrue(TEXT("S1 r is -1"), S[1].HaveR && S[1].R == -1);
	TestTrue(TEXT("S1 k"), S[1].HaveK && S[1].K == 2);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDLiveRootTest, "Media.Electra.Contract.DASHMPD.DynamicRootAttributesAndTiming",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDLiveRootTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.1.2 MPD attributes for type="dynamic", 5.8.4.11 UTCTiming, Annex K ServiceDescription.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" id=\"live1\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:01:40Z\" availabilityEndTime=\"2026-01-02T00:00:00Z\"")
		TEXT(" minimumUpdatePeriod=\"PT2S\" timeShiftBufferDepth=\"PT30S\" suggestedPresentationDelay=\"PT6S\" maxSegmentDuration=\"PT2S\" minBufferTime=\"PT1S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <ServiceDescription id=\"0\"><Latency target=\"3000\" min=\"2000\" max=\"6000\" referenceId=\"7\"/><PlaybackRate min=\"0.96\" max=\"1.04\"/></ServiceDescription>")
		TEXT(" <Period id=\"live\" start=\"PT0S\"/>")
		TEXT(" <UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:http-xsdate:2014\" value=\"https://time.example.com/xsdate\"/>")
		TEXT(" <UTCTiming schemeIdUri=\"urn:mpeg:dash:utc:direct:2014\" value=\"2026-01-01T00:01:40Z\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	if (!TestFalse(TEXT("Parse succeeds"), ParseMPDText(Root, XLinks, Session, XML).IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FDashMPD_MPDType> MPD = Root.MPDs[0];
	FTimeValue AST;
	TestTrue(TEXT("Reference date parses"), ISO8601::ParseDateTime(AST, TEXT("2026-01-01T00:00:00Z")));
	TestEqual(TEXT("id"), MPD->GetID(), FString(TEXT("live1")));
	TestEqual(TEXT("type"), MPD->GetType(), FString(TEXT("dynamic")));
	TestEqual(TEXT("availabilityStartTime"), MPD->GetAvailabilityStartTime().GetAsHNS(), AST.GetAsHNS());
	TestEqual(TEXT("publishTime is 100s later"), (MPD->GetPublishTime() - AST).GetAsHNS(), 100 * DashHNSPerSecond);
	TestEqual(TEXT("availabilityEndTime is one day later"), (MPD->GetAvailabilityEndTime() - AST).GetAsHNS(), 86400 * DashHNSPerSecond);
	TestEqual(TEXT("minimumUpdatePeriod"), MPD->GetMinimumUpdatePeriod().GetAsHNS(), 2 * DashHNSPerSecond);
	TestEqual(TEXT("timeShiftBufferDepth"), MPD->GetTimeShiftBufferDepth().GetAsHNS(), 30 * DashHNSPerSecond);
	TestEqual(TEXT("suggestedPresentationDelay"), MPD->GetSuggestedPresentationDelay().GetAsHNS(), 6 * DashHNSPerSecond);
	TestEqual(TEXT("maxSegmentDuration"), MPD->GetMaxSegmentDuration().GetAsHNS(), 2 * DashHNSPerSecond);
	if (TestEqual(TEXT("Two UTCTiming"), MPD->GetUTCTimings().Num(), 2))
	{
		TestEqual(TEXT("UTCTiming scheme"), MPD->GetUTCTimings()[0]->GetSchemeIdUri(), FString(TEXT("urn:mpeg:dash:utc:http-xsdate:2014")));
		TestEqual(TEXT("UTCTiming value"), MPD->GetUTCTimings()[1]->GetValue(), FString(TEXT("2026-01-01T00:01:40Z")));
	}
	if (TestEqual(TEXT("One ServiceDescription"), MPD->GetServiceDescriptions().Num(), 1))
	{
		const TSharedPtrTS<FDashMPD_ServiceDescriptionType> SD = MPD->GetServiceDescriptions()[0];
		TestTrue(TEXT("ServiceDescription id"), SD->GetID().IsSet() && SD->GetID().Value() == 0);
		if (TestEqual(TEXT("One Latency"), SD->GetLatencies().Num(), 1))
		{
			TestTrue(TEXT("target"), SD->GetLatencies()[0]->GetTarget().IsSet() && SD->GetLatencies()[0]->GetTarget().Value() == 3000);
			TestTrue(TEXT("referenceId"), SD->GetLatencies()[0]->GetReferenceID().IsSet() && SD->GetLatencies()[0]->GetReferenceID().Value() == 7);
		}
		TestEqual(TEXT("One PlaybackRate"), SD->GetPlaybackRates().Num(), 1);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHMPDXLinkTest, "Media.Electra.Contract.DASHMPD.XLinkElementsReported",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHMPDXLinkTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.5 remote elements: elements with xlink:href are reported to the caller for resolution.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"local\" duration=\"PT10S\"/>")
		TEXT(" <Period xlink:href=\"remote/period.xml\" xlink:actuate=\"onLoad\"/>")
		TEXT(" <Period id=\"lazy\" xlink:href=\"https://ads.example.com/p.xml\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	FDashMPD_RootEntities Root;
	TArray<TWeakPtrTS<IDashMPDElement>> XLinks;
	if (!TestFalse(TEXT("Parse succeeds"), ParseMPDText(Root, XLinks, Session, XML).IsError()) || !TestEqual(TEXT("One MPD"), Root.MPDs.Num(), 1))
	{
		return false;
	}
	TestEqual(TEXT("Three periods"), Root.MPDs[0]->GetPeriods().Num(), 3);
	if (TestEqual(TEXT("Two xlink elements reported"), XLinks.Num(), 2))
	{
		TSharedPtrTS<IDashMPDElement> First = XLinks[0].Pin();
		TSharedPtrTS<IDashMPDElement> Second = XLinks[1].Pin();
		if (TestTrue(TEXT("Elements alive"), First.IsValid() && Second.IsValid()))
		{
			TestEqual(TEXT("First href"), First->GetXLink().GetHref(), FString(TEXT("remote/period.xml")));
			TestEqual(TEXT("First actuate"), First->GetXLink().GetActuate(), FString(TEXT("onLoad")));
			TestEqual(TEXT("Second href"), Second->GetXLink().GetHref(), FString(TEXT("https://ads.example.com/p.xml")));
			TestFalse(TEXT("Second is not onLoad"), Second->GetXLink().GetActuate().Equals(TEXT("onLoad")));
		}
	}
	return true;
}

/*********************************************************************************************************************
 * DASHBuilder: MPD validation and which representations are kept or dropped.
 *********************************************************************************************************************/

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderMPDValidationTest, "Media.Electra.Contract.DASHBuilder.MPDLevelValidation",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderMPDValidationTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* RootAttributes;
		const TCHAR* Body;
		const TCHAR* ExpectedMessage;
	};
	const TCHAR* const LivePeriod = TEXT("<Period id=\"p\" start=\"PT0S\" duration=\"PT10S\"/>");
	const FCase Cases[] =
	{
		{ TEXT("missing profiles"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\""), LivePeriod, TEXT("profiles is required") },
		{ TEXT("unsupported profile"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:example:profile\""), LivePeriod, TEXT("no supported profile") },
		{ TEXT("static with minimumUpdatePeriod"), TEXT("type=\"static\" minimumUpdatePeriod=\"PT2S\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\""), LivePeriod, TEXT("must not have MPD@minimumUpdatePeriod") },
		{ TEXT("missing minBufferTime"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\""), LivePeriod, TEXT("minBufferTime is required") },
		{ TEXT("no period"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\""), TEXT(""), TEXT("At least one Period") },
		{ TEXT("unknown essential property"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\""), TEXT("<EssentialProperty schemeIdUri=\"urn:example:unknown\"/><Period id=\"p\"/>"), TEXT("unsupported EssentialProperty") },
		{ TEXT("reserved essential property is never asked"), TEXT("type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\""), TEXT("<EssentialProperty schemeIdUri=\"urn:mpeg:dash:accepted-by-app\"/><Period id=\"p\"/>"), TEXT("unsupported EssentialProperty") },
	};
	for(const FCase& Case : Cases)
	{
		FDashTestSession Session;
		Session.AcceptedPropertyScheme = TEXT("urn:mpeg:dash:accepted-by-app");
		const FString XML = FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" %s>%s</MPD>"), Case.RootAttributes, Case.Body);
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, *XML);
		TestTrue(FString::Printf(TEXT("%s: rejected"), Case.Name), Error.IsError());
		TestTrue(FString::Printf(TEXT("%s: message names the problem (%s)"), Case.Name, *Error.GetMessage()), Error.GetMessage().Contains(Case.ExpectedMessage));
		TestFalse(FString::Printf(TEXT("%s: no manifest returned"), Case.Name), Manifest.IsValid());
	}
	// An essential property the application accepts lets the MPD through; the same MPD is refused if the application rejects it.
	const TCHAR* const AcceptedXML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:example:other,urn:mpeg:dash:profile:full:2011\">")
		TEXT("<EssentialProperty schemeIdUri=\"urn:example:app\" id=\"1\"/><EssentialProperty schemeIdUri=\"urn:example:alt\" id=\"1\"/><Period id=\"p\"/></MPD>");
	{
		FDashTestSession Session;
		Session.AcceptedPropertyScheme = TEXT("urn:example:app");
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, AcceptedXML);
		TestFalse(FString::Printf(TEXT("Accepted property and its id alternative pass (%s)"), *Error.GetMessage()), Error.IsError());
		TestTrue(TEXT("Manifest returned"), Manifest.IsValid() && Manifest->IsStaticType());
		TestTrue(TEXT("Document URL stored"), Manifest.IsValid() && Manifest->GetMPDRoot()->GetDocumentURL().Equals(DocumentURL));
	}
	{
		FDashTestSession Session;
		Session.AcceptedPropertyScheme = TEXT("urn:example:app");
		Session.bRejectManifest = true;
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, AcceptedXML);
		TestTrue(TEXT("Application rejection fails the build"), Error.IsError() && Error.GetMessage().Contains(TEXT("rejected by application")));
	}
	{
		FDashTestSession Session;
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, TEXT("<Period id=\"x\"/>"));
		TestTrue(TEXT("Document without MPD root is rejected"), Error.IsError());
	}
	{
		FDashTestSession Session;
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:dvb:dash:profile:dvb-dash:2014\"><Period id=\"p\"/></MPD>"));
		TestFalse(TEXT("DVB-DASH profile accepted"), Error.IsError());
		TestTrue(TEXT("DVB-DASH flagged on the MPD"), Manifest.IsValid() && Manifest->GetMPDRoot()->IsDVBDash());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderPeriodTimingTest, "Media.Electra.Contract.DASHBuilder.PeriodStartAndDurationInference",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderPeriodTimingTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.2.1: a missing Period@start is the previous start plus the previous duration (0 for the first static period),
	// a missing duration ends at the next Period@start or at MPD@mediaPresentationDuration for the last period.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT40S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period duration=\"PT10S\"/>")
		TEXT(" <Period id=\"second\"/>")
		TEXT(" <Period id=\"third\" start=\"PT25S\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	if (!TestFalse(FString::Printf(TEXT("Build succeeds (%s)"), *Error.GetMessage()), Error.IsError()) || !TestTrue(TEXT("Manifest"), Manifest.IsValid()))
	{
		return false;
	}
	const TArray<TSharedPtrTS<FManifestDASHInternal::FPeriod>>& Periods = Manifest->GetPeriods();
	if (!TestEqual(TEXT("Three periods"), Periods.Num(), 3))
	{
		return false;
	}
	TestEqual(TEXT("Unnamed static period gets a generated id"), Periods[0]->GetID(), FString(TEXT("$period.0$")));
	TestEqual(TEXT("P0 start"), Periods[0]->GetStart().GetAsHNS(), (int64)0);
	TestEqual(TEXT("P0 end"), Periods[0]->GetEnd().GetAsHNS(), 10 * DashHNSPerSecond);
	TestEqual(TEXT("P1 start from previous duration"), Periods[1]->GetStart().GetAsHNS(), 10 * DashHNSPerSecond);
	TestEqual(TEXT("P1 end at next start"), Periods[1]->GetEnd().GetAsHNS(), 25 * DashHNSPerSecond);
	TestEqual(TEXT("P2 end from presentation duration"), Periods[2]->GetEnd().GetAsHNS(), 40 * DashHNSPerSecond);
	TestTrue(TEXT("P0 has following period"), Periods[0]->GetHasFollowingPeriod());
	TestFalse(TEXT("Last period has no following period"), Periods[2]->GetHasFollowingPeriod());
	TestTrue(TEXT("Following regular period known"), Manifest->HasFollowingRegularPeriod(Periods[1]));
	TestTrue(TEXT("Lookup by id"), Manifest->GetPeriodByUniqueID(Periods[1]->GetUniqueIdentifier()) == Periods[1]);
	TestEqual(TEXT("Duration"), Manifest->GetDuration().GetAsHNS(), 40 * DashHNSPerSecond);
	const FTimeRange Total = Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Total range start"), Total.Start.GetAsHNS(), (int64)0);
	TestEqual(TEXT("Total range end"), Total.End.GetAsHNS(), 40 * DashHNSPerSecond);
	const FTimeRange Seekable = Manifest->GetSeekableTimeRange();
	TestEqual(TEXT("Seekable end is the last period end"), Seekable.End.GetAsHNS(), 40 * DashHNSPerSecond);
	TestFalse(TEXT("Static has no updates"), Manifest->AreUpdatesExpected());
	TestEqual(TEXT("Static time shift buffer is zero"), Manifest->GetTimeshiftBufferDepth().GetAsHNS(), (int64)0);
	TestFalse(TEXT("Static has no availability start time"), Manifest->UsesAST());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderPeriodErrorsTest, "Media.Electra.Contract.DASHBuilder.PeriodValidationErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderPeriodErrorsTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* RootAttributes;
		const TCHAR* Periods;
		const TCHAR* ExpectedMessage;
	};
	const FCase Cases[] =
	{
		{ TEXT("duplicate id"), TEXT("mediaPresentationDuration=\"PT20S\""), TEXT("<Period id=\"a\" duration=\"PT10S\"/><Period id=\"a\"/>"), TEXT("duplicate period") },
		{ TEXT("decreasing start"), TEXT("mediaPresentationDuration=\"PT20S\""), TEXT("<Period id=\"a\" start=\"PT10S\"/><Period id=\"b\" start=\"PT5S\"/>"), TEXT("negative") },
		{ TEXT("last period open without presentation duration"), TEXT(""), TEXT("<Period id=\"a\" start=\"PT0S\"/>"), TEXT("mediaPresentationDuration set") },
		{ TEXT("start cannot be derived"), TEXT("mediaPresentationDuration=\"PT20S\""), TEXT("<Period id=\"a\"/><Period id=\"b\"/>"), TEXT("cannot be derived") },
	};
	for(const FCase& Case : Cases)
	{
		FDashTestSession Session;
		const FString XML = FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" %s>%s</MPD>"), Case.RootAttributes, Case.Periods);
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, *XML);
		TestTrue(FString::Printf(TEXT("%s: rejected with matching message (%s)"), Case.Name, *Error.GetMessage()), Error.IsError() && Error.GetMessage().Contains(Case.ExpectedMessage));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderRepresentationFilterTest, "Media.Electra.Contract.DASHBuilder.RepresentationsKeptOrDropped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderRepresentationFilterTest::RunTest(const FString& Parameters)
{
	// Representations with features the player does not support are dropped; the rest are ranked by bandwidth.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet id=\"1\" mimeType=\"video/mp4\" width=\"1280\" height=\"720\" frameRate=\"25\">")
		TEXT("  <SegmentTemplate timescale=\"1000\" media=\"$RepresentationID$_$Number$.m4s\" duration=\"2000\"/>")
		TEXT("  <Representation id=\"low\" bandwidth=\"500000\" codecs=\"avc1.64001f\"/>")
		TEXT("  <Representation id=\"high\" bandwidth=\"2000000\" codecs=\"avc1.640028\" width=\"1920\" height=\"1080\" sar=\"1:1\"/>")
		TEXT("  <Representation id=\"mid\" bandwidth=\"1000000\" codecs=\"avc1.64001f\"/>")
		TEXT("  <Representation id=\"nocodec\" bandwidth=\"700000\"/>")
		TEXT("  <Representation id=\"badcodec\" bandwidth=\"700000\" codecs=\"zzzz.1\"/>")
		TEXT("  <Representation id=\"drm\" bandwidth=\"700000\" codecs=\"avc1.64001f\"><ContentProtection schemeIdUri=\"urn:mpeg:dash:mp4protection:2011\" value=\"cenc\"/></Representation>")
		TEXT("  <Representation id=\"dep\" bandwidth=\"700000\" codecs=\"avc1.64001f\" dependencyId=\"low\"/>")
		TEXT("  <Representation id=\"sub\" bandwidth=\"700000\" codecs=\"avc1.64001f\"><SubRepresentation level=\"0\" bandwidth=\"100\"/></Representation>")
		TEXT("  <Representation id=\"ess\" bandwidth=\"700000\" codecs=\"avc1.64001f\"><EssentialProperty schemeIdUri=\"urn:example:needs\"/></Representation>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = PreparePeriod(Manifest, 0);
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Period"), Period.IsValid()) || !TestEqual(TEXT("One adaptation set"), Period->GetAdaptationSets().Num(), 1))
	{
		return false;
	}
	const TSharedPtrTS<FManifestDASHInternal::FAdaptationSet> Adapt = Period->GetAdaptationSets()[0];
	TArray<FString> Kept;
	for(const TSharedPtrTS<FRep>& Rep : Adapt->GetRepresentations())
	{
		Kept.Emplace(Rep->GetUniqueIdentifier());
	}
	TestEqual(FString::Printf(TEXT("Only the three plain representations are kept (%s)"), *FString::Join(Kept, TEXT(","))), Kept.Num(), 3);
	TestTrue(TEXT("low kept"), Kept.Contains(TEXT("low")));
	TestTrue(TEXT("mid kept"), Kept.Contains(TEXT("mid")));
	TestTrue(TEXT("high kept"), Kept.Contains(TEXT("high")));
	TSharedPtrTS<FRep> Low = Adapt->GetRepresentationByUniqueID(TEXT("low"));
	TSharedPtrTS<FRep> Mid = Adapt->GetRepresentationByUniqueID(TEXT("mid"));
	TSharedPtrTS<FRep> High = Adapt->GetRepresentationByUniqueID(TEXT("high"));
	if (TestTrue(TEXT("Representations found"), Low.IsValid() && Mid.IsValid() && High.IsValid()))
	{
		TestEqual(TEXT("Lowest bandwidth has quality 0"), Low->GetQualityIndex(), 0);
		TestEqual(TEXT("Middle bandwidth has quality 1"), Mid->GetQualityIndex(), 1);
		TestEqual(TEXT("Highest bandwidth has quality 2"), High->GetQualityIndex(), 2);
		TestEqual(TEXT("Bitrate"), High->GetBitrate(), 2000000);
		TestTrue(TEXT("Playable"), High->CanBePlayed());
		TestTrue(TEXT("Resolution from representation"), High->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FVideo>() && High->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FVideo>().Width == 1920);
		TestTrue(TEXT("Resolution inherited from adaptation set"), Low->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FVideo>() && Low->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FVideo>().Height == 720);
		TestTrue(TEXT("Frame rate inherited from adaptation set"), Low->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FVideo>() && Low->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FVideo>().FrameRate.Numerator == 25);
	}
	TestEqual(TEXT("Adaptation set bandwidth is the highest"), Adapt->GetMaxBandwidth(), 2000000);
	TestEqual(TEXT("Adaptation set codec is the highest bandwidth one"), Adapt->GetCodec().RFC6381, FString(TEXT("avc1.640028")));
	TestTrue(TEXT("Adaptation set usable"), Adapt->GetIsUsable());
	TestTrue(TEXT("Lookup by unique id"), Period->GetAdaptationSetByUniqueID(Adapt->GetUniqueIdentifier()) == Adapt);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderAdaptationFilterTest, "Media.Electra.Contract.DASHBuilder.AdaptationSetsKeptOrDropped",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderAdaptationFilterTest::RunTest(const FString& Parameters)
{
	// Adaptation sets with unsupported essential properties, frame packing, viewpoints, ratings or content protection without
	// a DRM system are dropped. A codec the stream filter refuses drops the representation, not the set.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\">")
		TEXT("  <AdaptationSet id=\"1\" mimeType=\"video/mp4\"><SegmentTemplate media=\"$Number$.m4s\" duration=\"2\"/>")
		TEXT("   <Representation id=\"avc\" bandwidth=\"1000000\" codecs=\"avc1.64001f\"/><Representation id=\"hevc\" bandwidth=\"3000000\" codecs=\"hvc1.1.6.L93.B0\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"2\" mimeType=\"video/mp4\"><EssentialProperty schemeIdUri=\"urn:example:needs\"/><Representation id=\"e\" bandwidth=\"1\" codecs=\"avc1.64001f\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"3\" mimeType=\"video/mp4\"><FramePacking schemeIdUri=\"urn:mpeg:mpegB:cicp:VideoFramePackingType\" value=\"3\"/><Representation id=\"fp\" bandwidth=\"1\" codecs=\"avc1.64001f\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"4\" mimeType=\"video/mp4\"><Viewpoint schemeIdUri=\"urn:example:vp\" value=\"1\"/><Representation id=\"vp\" bandwidth=\"1\" codecs=\"avc1.64001f\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"5\" mimeType=\"video/mp4\"><ContentProtection schemeIdUri=\"urn:mpeg:dash:mp4protection:2011\" value=\"cenc\"/><Representation id=\"enc\" bandwidth=\"1\" codecs=\"avc1.64001f\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"6\" mimeType=\"audio/mp4\" lang=\"en\"><SegmentTemplate media=\"a$Number$.m4s\" duration=\"2\"/>")
		TEXT("   <Representation id=\"aac\" bandwidth=\"128000\" codecs=\"mp4a.40.2\" audioSamplingRate=\"44100\"><AudioChannelConfiguration schemeIdUri=\"urn:mpeg:mpegB:cicp:ChannelConfiguration\" value=\"6\"/></Representation></AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	Session.bUseFilter = true;
	Session.Filter.RejectedCodecPrefix = TEXT("hvc1");
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = PreparePeriod(Manifest, 0);
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Period"), Period.IsValid()))
	{
		return false;
	}
	TestTrue(TEXT("AVC kept"), FindRep(Period, TEXT("avc")).IsValid());
	TestFalse(TEXT("HEVC refused by the stream filter"), FindRep(Period, TEXT("hevc")).IsValid());
	TestFalse(TEXT("Unsupported essential property drops the set"), FindRep(Period, TEXT("e")).IsValid());
	TestFalse(TEXT("Frame packing drops the set"), FindRep(Period, TEXT("fp")).IsValid());
	TestFalse(TEXT("Viewpoint drops the set"), FindRep(Period, TEXT("vp")).IsValid());
	TestFalse(TEXT("Encrypted set without DRM is dropped"), FindRep(Period, TEXT("enc")).IsValid());
	TSharedPtrTS<FRep> Audio = FindRep(Period, TEXT("aac"));
	if (TestTrue(TEXT("Audio kept"), Audio.IsValid()) && TestTrue(TEXT("Audio codec info"), Audio->GetCodecTypeFormat().Properties.IsType<FCodecTypeFormat::FAudio>()))
	{
		const FCodecTypeFormat::FAudio& Aud = Audio->GetCodecTypeFormat().Properties.Get<FCodecTypeFormat::FAudio>();
		TestEqual(TEXT("Sample rate"), (int32)Aud.SampleRate, 44100);
		TestEqual(TEXT("Channel configuration"), (int32)Aud.ChannelConfiguration, 6);
		TestEqual(TEXT("Channel count from configuration 6"), (int32)Aud.NumChannels, 6);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderTrackMetadataTest, "Media.Electra.Contract.DASHBuilder.RolesMapToTrackKinds",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderTrackMetadataTest::RunTest(const FString& Parameters)
{
	// Role and Accessibility map to HTML5 track kinds (comment in PlaylistReaderDASH_Internal.h, MapRoleAccessibilityToHTML5).
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT12S\" minBufferTime=\"PT3S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\">")
		TEXT("  <AdaptationSet id=\"10\" mimeType=\"audio/mp4\" lang=\"en\"><Representation id=\"en\" bandwidth=\"128000\" codecs=\"mp4a.40.2\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"11\" mimeType=\"audio/mp4\" lang=\"de\"><Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"commentary\"/><Representation id=\"de\" bandwidth=\"64000\" codecs=\"mp4a.40.2\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"12\" mimeType=\"audio/mp4\" lang=\"fr\"><Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"main\"/><Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"dub\"/>")
		TEXT("   <Label lang=\"fr\">Doublage</Label><Representation id=\"fr\" bandwidth=\"96000\" codecs=\"mp4a.40.2\"/></AdaptationSet>")
		TEXT("  <AdaptationSet id=\"13\" mimeType=\"audio/mp4\" lang=\"es\"><Role schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"main\"/><Accessibility schemeIdUri=\"urn:mpeg:dash:role:2011\" value=\"description\"/>")
		TEXT("   <Representation id=\"es\" bandwidth=\"97000\" codecs=\"mp4a.40.2\"/></AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Internal;
	const FErrorDetail Error = BuildManifest(Internal, Session, XML);
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Manifest"), Internal.IsValid()))
	{
		return false;
	}
	TSharedPtrTS<FManifestDASH> Manifest = FManifestDASH::Create(&Session, Internal);
	TestTrue(TEXT("Format is DASH"), Manifest->GetMediaFormatType() == EMediaFormatType::DASH);
	TestTrue(TEXT("Static is on demand"), Manifest->GetPresentationType() == IManifest::EType::OnDemand);
	TestTrue(TEXT("No replay"), Manifest->GetReplayType() == IManifest::EReplayEventType::NoReplay);
	TestEqual(TEXT("Duration"), Manifest->GetDuration().GetAsHNS(), 12 * DashHNSPerSecond);
	TestEqual(TEXT("minBufferTime"), Manifest->GetMinBufferTime().GetAsHNS(), 3 * DashHNSPerSecond);
	TestFalse(TEXT("No low latency descriptor"), Manifest->GetLowLatencyDescriptor().IsValid());
	TestTrue(TEXT("Normal rate allowed"), Manifest->GetPossiblePlaybackRates(IManifest::EPlayRateType::ThinnedRate).Contains(1.0));
	TestFalse(TEXT("Double rate not allowed thinned"), Manifest->GetPossiblePlaybackRates(IManifest::EPlayRateType::ThinnedRate).Contains(2.0));
	TestTrue(TEXT("Unthinned range up to 4"), Manifest->GetPossiblePlaybackRates(IManifest::EPlayRateType::UnthinnedRate).Contains(4.0));

	TArray<FTrackMetadata> Audio;
	Manifest->GetTrackMetadata(Audio, EStreamType::Audio);
	TMap<FString, FString> KindByID;
	for(const FTrackMetadata& Track : Audio)
	{
		KindByID.Add(FString::FromInt(Track.HighestBandwidth), Track.Kind);
	}
	TestEqual(TEXT("Four audio tracks"), Audio.Num(), 4);
	TestEqual(TEXT("No role means main"), KindByID.FindRef(TEXT("128000")), FString(TEXT("main")));
	TestEqual(TEXT("Commentary alone"), KindByID.FindRef(TEXT("64000")), FString(TEXT("commentary")));
	TestEqual(TEXT("Main and dub is translation"), KindByID.FindRef(TEXT("96000")), FString(TEXT("translation")));
	TArray<FTrackMetadata> Video;
	Manifest->GetTrackMetadata(Video, EStreamType::Video);
	TestEqual(TEXT("No video tracks"), Video.Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderPeriodEventsTest, "Media.Electra.Contract.DASHBuilder.PeriodEventsDelivered",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderPeriodEventsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.10.2.2: event time = Period@start + (Event@presentationTime - EventStream@presentationTimeOffset) / timescale.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT30S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"first\" duration=\"PT10S\"/>")
		TEXT(" <Period id=\"ev\">")
		TEXT("  <EventStream schemeIdUri=\"urn:example:events\" value=\"v1\" timescale=\"1000\" presentationTimeOffset=\"2000\">")
		TEXT("   <Event presentationTime=\"5000\" duration=\"1500\" id=\"7\">hello</Event>")
		TEXT("   <Event presentationTime=\"9000\" id=\"8\" contentEncoding=\"base64\">aGk=</Event>")
		TEXT("  </EventStream>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestEqual(TEXT("Two events delivered"), Session.EventHandler.Events.Num(), 2))
	{
		return false;
	}
	const TSharedPtrTS<IAdaptiveStreamingPlayerAEMSEvent> E0 = Session.EventHandler.Events[0];
	const TSharedPtrTS<IAdaptiveStreamingPlayerAEMSEvent> E1 = Session.EventHandler.Events[1];
	TestEqual(TEXT("Period id"), Session.EventHandler.PeriodIDs[0], FString(TEXT("ev")));
	TestEqual(TEXT("Scheme"), E0->GetSchemeIdUri(), FString(TEXT("urn:example:events")));
	TestEqual(TEXT("Value"), E0->GetValue(), FString(TEXT("v1")));
	TestEqual(TEXT("ID"), E0->GetID(), FString(TEXT("7")));
	TestTrue(TEXT("Origin is the MPD event stream"), E0->GetOrigin() == IAdaptiveStreamingPlayerAEMSEvent::EOrigin::EventStream);
	TestEqual(TEXT("Time = 10 + (5000 - 2000) / 1000"), E0->GetPresentationTime().GetAsHNS(), 13 * DashHNSPerSecond);
	TestEqual(TEXT("Duration"), E0->GetDuration().GetAsHNS(), 15 * DashHNSPerSecond / 10);
	TestEqual(TEXT("Plain text payload"), E0->GetMessageData().Num(), 5);
	TestEqual(TEXT("Second time"), E1->GetPresentationTime().GetAsHNS(), 17 * DashHNSPerSecond);
	TestTrue(TEXT("Base64 payload decoded"), E1->GetMessageData().Num() == 2 && E1->GetMessageData()[0] == 'h' && E1->GetMessageData()[1] == 'i');
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHBuilderXLinkTest, "Media.Electra.Contract.DASHBuilder.OnLoadXLinkPeriodResolved",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHBuilderXLinkTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.5.3: onLoad remote elements are fetched before the MPD is used; onRequest ones are not.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <BaseURL>https://cdn.example.com/base/</BaseURL>")
		TEXT(" <Period id=\"local\" duration=\"PT10S\"/>")
		TEXT(" <Period xlink:href=\"remote/period.xml\" xlink:actuate=\"onLoad\"/>")
		TEXT(" <Period id=\"lazy\" start=\"PT15S\" xlink:href=\"https://ads.example.com/p.xml\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	if (!TestTrue(TEXT("Build asks to try again until remote elements are loaded"), Error.IsTryAgain()) || !TestTrue(TEXT("Manifest returned"), Manifest.IsValid()))
	{
		return false;
	}
	TArray<TWeakPtrTS<FMPDLoadRequestDASH>> Requests;
	Manifest->GetRemoteElementLoadRequests(Requests);
	if (!TestEqual(TEXT("Only the onLoad element is requested"), Requests.Num(), 1))
	{
		return false;
	}
	TSharedPtrTS<FMPDLoadRequestDASH> Request = Requests[0].Pin();
	if (!TestTrue(TEXT("Request alive"), Request.IsValid()))
	{
		return false;
	}
	TestEqual(TEXT("Relative href resolved against BaseURL"), Request->Url.URL, FString(TEXT("https://cdn.example.com/base/remote/period.xml")));
	TestTrue(TEXT("Request type is a remote period"), Request->GetLoadType() == FMPDLoadRequestDASH::ELoadType::XLink_Period);

	Error = Manifest->ResolveInitialRemoteElementRequest(Request, FString(TEXT("<Period id=\"remote\" duration=\"PT5S\"/>")), true);
	TestFalse(FString::Printf(TEXT("Remote period accepted (%s)"), *Error.GetMessage()), Error.IsError());
	Error = Manifest->BuildAfterInitialRemoteElementDownload();
	TestFalse(FString::Printf(TEXT("Build completes (%s)"), *Error.GetMessage()), Error.IsError());
	if (TestEqual(TEXT("Three periods after resolve"), Manifest->GetPeriods().Num(), 3))
	{
		TestEqual(TEXT("Remote period replaced the placeholder"), Manifest->GetPeriods()[1]->GetID(), FString(TEXT("remote")));
		TestEqual(TEXT("Remote period starts after the first"), Manifest->GetPeriods()[1]->GetStart().GetAsHNS(), 10 * DashHNSPerSecond);
		TestEqual(TEXT("Remote period ends at the next start"), Manifest->GetPeriods()[1]->GetEnd().GetAsHNS(), 15 * DashHNSPerSecond);
	}
	return true;
}

/*********************************************************************************************************************
 * DASHSegments: which URL, number and time a segment gets for a play position.
 *********************************************************************************************************************/

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsNumberTemplateTest, "Media.Electra.Contract.DASHSegments.NumberTemplateSearchModes",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsNumberTemplateTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.4.4: $Number%05d$ is zero padded, $RepresentationID$ and $Bandwidth$ are substituted.
	// Segment k (0 based) covers [k*duration, (k+1)*duration) and has number startNumber + k.
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, NumberTemplateMPD);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("v1"));
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("5.0s closest is found"), FindSegmentAt(Info, Rep, Session, 5000, 10000, IManifest::ESearchType::Closest) == FRep::ESearchResult::Found);
	TestEqual(TEXT("5.0s closest number"), Info.Number, (int64)9);
	TestEqual(TEXT("5.0s closest time"), Info.Time, (int64)360000);
	TestEqual(TEXT("Duration"), Info.Duration, (int64)180000);
	TestEqual(TEXT("Timescale"), (int64)Info.Timescale, (int64)90000);
	TestEqual(TEXT("Media URL"), Info.MediaURL.Url.URL, FString(TEXT("https://cdn.example.com/content/seg_v1_00009.m4s")));
	TestEqual(TEXT("Init URL"), Info.InitializationURL.Url.URL, FString(TEXT("https://cdn.example.com/content/init_v1_3000000.mp4")));
	TestFalse(TEXT("Not the last segment"), Info.bMayBeMissing);
	TestTrue(TEXT("Container is ISO BMFF"), Info.ContainerType == FSegmentInformationCommon::EContainerType::ISO14496_12);

	FindSegmentAt(Info, Rep, Session, 5100, 10000, IManifest::ESearchType::Closest);
	TestEqual(TEXT("5.1s closest rounds up"), Info.Number, (int64)10);
	FindSegmentAt(Info, Rep, Session, 5000, 10000, IManifest::ESearchType::After);
	TestEqual(TEXT("5.0s after"), Info.Number, (int64)10);
	FindSegmentAt(Info, Rep, Session, 4000, 10000, IManifest::ESearchType::After);
	TestEqual(TEXT("Exact boundary after"), Info.Number, (int64)9);
	FindSegmentAt(Info, Rep, Session, 5000, 10000, IManifest::ESearchType::StrictlyBefore);
	TestEqual(TEXT("5.0s strictly before"), Info.Number, (int64)8);
	FindSegmentAt(Info, Rep, Session, 5900, 10000, IManifest::ESearchType::Same);
	TestEqual(TEXT("5.9s same"), Info.Number, (int64)9);
	FindSegmentAt(Info, Rep, Session, 0, 10000, IManifest::ESearchType::StrictlyBefore);
	TestEqual(TEXT("Strictly before the first stays first"), Info.Number, (int64)7);

	TestTrue(TEXT("Last segment found"), FindSegmentAt(Info, Rep, Session, 9000, 10000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Last number"), Info.Number, (int64)11);
	TestTrue(TEXT("Last segment may be missing"), Info.bMayBeMissing);
	TestFalse(TEXT("No following period, not last-in-period"), Info.bIsLastInPeriod);
	TestTrue(TEXT("After the last segment is past EOS"), FindSegmentAt(Info, Rep, Session, 9500, 10000, IManifest::ESearchType::After) == FRep::ESearchResult::PastEOS);

	TestTrue(TEXT("Init segment only"), FindSegmentAt(Info, Rep, Session, 0, 10000, IManifest::ESearchType::Same, true) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Init only URL"), Info.InitializationURL.Url.URL, FString(TEXT("https://cdn.example.com/content/init_v1_3000000.mp4")));
	TestEqual(TEXT("No errors"), Session.NumErrors, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimeTemplateTest, "Media.Electra.Contract.DASHSegments.TimeTemplateAndBaseURLChain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimeTemplateTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.6.4: relative BaseURLs resolve level by level (MPD, Period, AdaptationSet, Representation).
	// $Time$ includes the presentationTimeOffset, $$ is a literal dollar sign, $Bandwidth%08d$ is zero padded.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <BaseURL>https://cdn.example.com/content/</BaseURL>")
		TEXT(" <Period id=\"p\"><BaseURL>p1/</BaseURL>")
		TEXT("  <AdaptationSet mimeType=\"audio/mp4\" codecs=\"mp4a.40.2\"><BaseURL>audio/</BaseURL>")
		TEXT("   <SegmentTemplate timescale=\"48000\" presentationTimeOffset=\"96000\" media=\"$Bandwidth%08d$/t$Time$$$x.m4s\" duration=\"96000\" startNumber=\"0\"/>")
		TEXT("   <Representation id=\"a\" bandwidth=\"64000\"><BaseURL>en/</BaseURL></Representation>")
		TEXT("  </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("a"));
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Found"), FindSegmentAt(Info, Rep, Session, 6500, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Number from start number 0"), Info.Number, (int64)3);
	TestEqual(TEXT("Time includes PTO"), Info.Time, (int64)(96000 + 3 * 96000));
	TestEqual(TEXT("PTO"), Info.PTO, (int64)96000);
	TestEqual(TEXT("URL chain and substitutions"), Info.MediaURL.Url.URL, FString(TEXT("https://cdn.example.com/content/p1/audio/en/00064000/t384000%24x.m4s")));
	TestTrue(TEXT("No init template gives no init URL"), Info.InitializationURL.Url.URL.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsEndNumberTest, "Media.Electra.Contract.DASHSegments.TemplateEndNumberLimitsSegments",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsEndNumberTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.2 table 16: @endNumber is the number of the last segment in the period.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\" duration=\"2000\" startNumber=\"1\" endNumber=\"3\"/>")
		TEXT("  <Representation id=\"r\" bandwidth=\"100000\"/>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("r"));
	if (!TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Segment 3 exists"), FindSegmentAt(Info, Rep, Session, 5000, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Number 3"), Info.Number, (int64)3);
	TestTrue(TEXT("Number 3 is the last one"), Info.bMayBeMissing);
	TestTrue(TEXT("Segment 4 does not exist"), FindSegmentAt(Info, Rep, Session, 7000, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::PastEOS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsBadRepresentationTest, "Media.Electra.Contract.DASHSegments.InvalidAddressingRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsBadRepresentationTest::RunTest(const FString& Parameters)
{
	// A representation whose segment addressing is invalid or unsupported is reported as BadType and marked unusable.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\">")
		TEXT("  <AdaptationSet id=\"1\" mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("   <Representation id=\"ts0\" bandwidth=\"1\"><SegmentTemplate timescale=\"0\" media=\"$Number$.m4s\" duration=\"2\"/></Representation>")
		TEXT("   <Representation id=\"nodur\" bandwidth=\"2\"><SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\"/></Representation>")
		TEXT("   <Representation id=\"both\" bandwidth=\"3\"><SegmentBase indexRange=\"0-10\"/><SegmentTemplate media=\"$Number$.m4s\" duration=\"2\"/></Representation>")
		TEXT("   <Representation id=\"list\" bandwidth=\"4\"><SegmentList duration=\"2\"><SegmentURL media=\"a.m4s\"/></SegmentList></Representation>")
		TEXT("   <Representation id=\"none\" bandwidth=\"5\"/>")
		TEXT("   <Representation id=\"nomedia\" bandwidth=\"6\"><SegmentTemplate duration=\"2\"/></Representation>")
		TEXT("  </AdaptationSet>")
		TEXT(" </Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = PreparePeriod(Manifest, 0);
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Period"), Period.IsValid()))
	{
		return false;
	}
	const TCHAR* const IDs[] = { TEXT("ts0"), TEXT("nodur"), TEXT("both"), TEXT("list"), TEXT("none"), TEXT("nomedia") };
	for(const TCHAR* ID : IDs)
	{
		TSharedPtrTS<FRep> Rep = FindRep(Period, ID);
		if (!TestTrue(FString::Printf(TEXT("%s kept by the builder"), ID), Rep.IsValid()))
		{
			continue;
		}
		FSegmentInformationCommon Info;
		TestTrue(FString::Printf(TEXT("%s is BadType"), ID), FindSegmentAt(Info, Rep, Session, 1000, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::BadType);
		TestFalse(FString::Printf(TEXT("%s is no longer playable"), ID), Rep->CanBePlayed());
	}
	TestTrue(TEXT("Errors were posted for the bad representations"), Session.NumErrors >= 5);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsUnknownIdentifierTest, "Media.Electra.Contract.DASHSegments.UnknownTemplateIdentifierRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsUnknownIdentifierTest::RunTest(const FString& Parameters)
{
	// ManifestDASH.cpp ApplyTemplateStrings(): an unknown $identifier$ or an unterminated '$' means
	// "This representation is not to be used!". The segment must not resolve to a URL.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <BaseURL>https://cdn.example.com/content/</BaseURL>")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <Representation id=\"unknown\" bandwidth=\"1\"><SegmentTemplate timescale=\"1000\" media=\"seg_$Foo$_$Number$.m4s\" duration=\"2000\"/></Representation>")
		TEXT("  <Representation id=\"open\" bandwidth=\"2\"><SegmentTemplate timescale=\"1000\" media=\"seg_$Number.m4s\" duration=\"2000\"/></Representation>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = PreparePeriod(Manifest, 0);
	const TCHAR* const IDs[] = { TEXT("unknown"), TEXT("open") };
	for(const TCHAR* ID : IDs)
	{
		TSharedPtrTS<FRep> Rep = FindRep(Period, ID);
		if (!TestTrue(FString::Printf(TEXT("%s kept by the builder"), ID), Rep.IsValid()))
		{
			continue;
		}
		FSegmentInformationCommon Info;
		const FRep::ESearchResult Result = FindSegmentAt(Info, Rep, Session, 3000, 20000, IManifest::ESearchType::Same);
		TestTrue(FString::Printf(TEXT("%s: template that cannot be expanded is not Found (URL was \"%s\")"), ID, *Info.MediaURL.Url.URL), Result != FRep::ESearchResult::Found);
		TestFalse(FString::Printf(TEXT("%s: no request to the bare BaseURL"), ID), Info.MediaURL.Url.URL.Equals(TEXT("https://cdn.example.com/content/")));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimelineTest, "Media.Electra.Contract.DASHSegments.TimelineSearchRepeatAndOpenRepeat",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimelineTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.6: S@r repeats S@d, r=-1 repeats until the next S@t or the period end. Numbers start at @startNumber (default 1).
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, TimelineMPD);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("tl"));
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("5s same found"), FindSegmentAt(Info, Rep, Session, 5000, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("5s same time"), Info.Time, (int64)4000);
	TestEqual(TEXT("5s same number"), Info.Number, (int64)3);
	TestEqual(TEXT("5s same duration"), Info.Duration, (int64)2000);
	TestEqual(TEXT("URL"), Info.MediaURL.Url.URL, FString(TEXT("https://cdn.example.com/content/tl/t4000_n3.m4s")));
	TestEqual(TEXT("Init URL"), Info.InitializationURL.Url.URL, FString(TEXT("https://cdn.example.com/content/tl/init.mp4")));
	FindSegmentAt(Info, Rep, Session, 5000, 30000, IManifest::ESearchType::After);
	TestEqual(TEXT("5s after time"), Info.Time, (int64)6000);
	TestEqual(TEXT("5s after number"), Info.Number, (int64)4);
	FindSegmentAt(Info, Rep, Session, 4000, 30000, IManifest::ESearchType::StrictlyBefore);
	TestEqual(TEXT("4s strictly before"), Info.Number, (int64)2);
	FindSegmentAt(Info, Rep, Session, 4900, 30000, IManifest::ESearchType::Closest);
	TestEqual(TEXT("4.9s closest"), Info.Time, (int64)4000);
	FindSegmentAt(Info, Rep, Session, 5100, 30000, IManifest::ESearchType::Closest);
	TestEqual(TEXT("5.1s closest"), Info.Time, (int64)6000);
	FindSegmentAt(Info, Rep, Session, 21000, 30000, IManifest::ESearchType::After);
	TestEqual(TEXT("21s after time (r=-1 run)"), Info.Time, (int64)22000);
	TestEqual(TEXT("21s after number"), Info.Number, (int64)7);
	TestTrue(TEXT("29s same found"), FindSegmentAt(Info, Rep, Session, 29000, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("29s same time"), Info.Time, (int64)28000);
	TestEqual(TEXT("29s same number"), Info.Number, (int64)10);
	TestTrue(TEXT("Last segment may be missing"), Info.bMayBeMissing);
	TestTrue(TEXT("Beyond the period end"), FindSegmentAt(Info, Rep, Session, 31000, 30000, IManifest::ESearchType::After) != FRep::ESearchResult::Found);
	TestEqual(TEXT("No errors"), Session.NumErrors, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimelineNumberGapTest, "Media.Electra.Contract.DASHSegments.TimelineNumberBeforeGap",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimelineNumberGapTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.6.3: segments are numbered consecutively in timeline order; a gap in S@t does not consume a number.
	// The 3s segment at t=8000 is the fifth segment, so it has number 5 whatever the position searched inside it.
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, TimelineMPD);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("tl"));
	if (!TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("8.5s found"), FindSegmentAt(Info, Rep, Session, 8500, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("8.5s time"), Info.Time, (int64)8000);
	TestEqual(TEXT("8.5s number"), Info.Number, (int64)5);
	TestTrue(TEXT("9.0s found"), FindSegmentAt(Info, Rep, Session, 9000, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("9.0s time"), Info.Time, (int64)8000);
	TestEqual(TEXT("9.0s number matches the segment at t=8000"), Info.Number, (int64)5);
	TestEqual(TEXT("9.0s URL"), Info.MediaURL.Url.URL, FString(TEXT("https://cdn.example.com/content/tl/t8000_n5.m4s")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimelineGapMissingTest, "Media.Electra.Contract.DASHSegments.TimelineGapReportedMissing",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimelineGapMissingTest::RunTest(const FString& Parameters)
{
	// ManifestDASH.cpp FindSegment_Timeline(): a jump in S@t is "an actual gap in the timeline due to a missing segment" and the gap is
	// returned with bIsMissing set so that the reader inserts filler data instead of fetching. This must hold for any position in the gap.
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, TimelineMPD);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("tl"));
	if (!TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("11s (gap start) found"), FindSegmentAt(Info, Rep, Session, 11000, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("11s gap start time"), Info.Time, (int64)11000);
	TestTrue(TEXT("11s gap is missing"), Info.bIsMissing);
	TestTrue(TEXT("15s (inside gap) found"), FindSegmentAt(Info, Rep, Session, 15000, 30000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("15s returns the gap"), Info.Time, (int64)11000);
	TestTrue(TEXT("15s gap is missing"), Info.bIsMissing);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimelineEndNumberTest, "Media.Electra.Contract.DASHSegments.TimelineEndNumberHonored",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimelineEndNumberTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.2 table 16: @endNumber is the number of the last segment in the period. It applies to
	// <SegmentTimeline> addressing the same as to duration based templates.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\" startNumber=\"1\" endNumber=\"5\"><SegmentTimeline><S t=\"0\" d=\"2000\" r=\"9\"/></SegmentTimeline></SegmentTemplate>")
		TEXT("  <Representation id=\"r\" bandwidth=\"100000\"/>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("r"));
	if (!TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Segment 5 exists"), FindSegmentAt(Info, Rep, Session, 9000, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Segment 5 number"), Info.Number, (int64)5);
	const FRep::ESearchResult Result = FindSegmentAt(Info, Rep, Session, 15000, 20000, IManifest::ESearchType::Same);
	TestTrue(FString::Printf(TEXT("Segment after endNumber is past EOS (got number %lld)"), (long long)Info.Number), Result == FRep::ESearchResult::PastEOS);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsTimelineInvalidTest, "Media.Electra.Contract.DASHSegments.TimelineInvalidEntriesRejected",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsTimelineInvalidTest::RunTest(const FString& Parameters)
{
	// d=0, an S without d, S@k (unsupported) and r=-1 in an open-ended period are rejected with an error instead of looping or guessing.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <Representation id=\"d0\" bandwidth=\"1\"><SegmentTemplate media=\"$Time$.m4s\"><SegmentTimeline><S t=\"0\" d=\"1\"/><S d=\"0\"/></SegmentTimeline></SegmentTemplate></Representation>")
		TEXT("  <Representation id=\"nod\" bandwidth=\"2\"><SegmentTemplate media=\"$Time$.m4s\"><SegmentTimeline><S t=\"0\"/></SegmentTimeline></SegmentTemplate></Representation>")
		TEXT("  <Representation id=\"k\" bandwidth=\"3\"><SegmentTemplate timescale=\"1000\" media=\"$Time$.m4s\"><SegmentTimeline><S t=\"0\" d=\"2000\" k=\"2\" r=\"9\"/></SegmentTimeline></SegmentTemplate></Representation>")
		TEXT("  <Representation id=\"open\" bandwidth=\"4\"><SegmentTemplate timescale=\"1000\" media=\"$Time$.m4s\"><SegmentTimeline><S t=\"0\" d=\"2000\" r=\"-1\"/></SegmentTimeline></SegmentTemplate></Representation>")
		TEXT("  <Representation id=\"empty\" bandwidth=\"5\"><SegmentTemplate timescale=\"1000\" media=\"$Time$.m4s\"><SegmentTimeline/></SegmentTemplate></Representation>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FManifestDASHInternal::FPeriod> Period = PreparePeriod(Manifest, 0);
	struct FCase
	{
		const TCHAR* ID;
		int64 PeriodDurationMillis;
	};
	const FCase Cases[] = { { TEXT("d0"), 20000 }, { TEXT("nod"), 20000 }, { TEXT("k"), 20000 }, { TEXT("open"), -1 }, { TEXT("empty"), 20000 } };
	for(const FCase& Case : Cases)
	{
		TSharedPtrTS<FRep> Rep = FindRep(Period, Case.ID);
		if (!TestTrue(FString::Printf(TEXT("%s kept by the builder"), Case.ID), Rep.IsValid()))
		{
			continue;
		}
		FSegmentInformationCommon Info;
		const int32 ErrorsBefore = Session.NumErrors;
		TestTrue(FString::Printf(TEXT("%s is BadType"), Case.ID), FindSegmentAt(Info, Rep, Session, 5000, Case.PeriodDurationMillis, IManifest::ESearchType::Same) == FRep::ESearchResult::BadType);
		TestTrue(FString::Printf(TEXT("%s posts an error"), Case.ID), Session.NumErrors > ErrorsBefore);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsSegmentBaseInitTest, "Media.Electra.Contract.DASHSegments.SegmentBaseInitializationRange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsSegmentBaseInitTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.2: SegmentBase/Initialization@range is a byte range in the representation's BaseURL resource.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-on-demand:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"audio/mp4\" codecs=\"mp4a.40.2\" lang=\"en\">")
		TEXT("  <InbandEventStream schemeIdUri=\"urn:mpeg:dash:event:2012\" value=\"1\"/>")
		TEXT("  <Representation id=\"sb\" bandwidth=\"128000\"><BaseURL>audio_en.mp4</BaseURL><SegmentBase indexRange=\"832-1015\" timescale=\"48000\"><Initialization range=\"0-831\"/></SegmentBase></Representation>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("sb"));
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Init setup found"), FindSegmentAt(Info, Rep, Session, 0, 20000, IManifest::ESearchType::Same, true) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Media URL is the BaseURL resource"), Info.MediaURL.Url.URL, FString(TEXT("https://cdn.example.com/content/audio_en.mp4")));
	TestEqual(TEXT("Init URL is the same resource"), Info.InitializationURL.Url.URL, FString(TEXT("https://cdn.example.com/content/audio_en.mp4")));
	TestEqual(TEXT("Init byte range"), Info.InitializationURL.Range, FString(TEXT("0-831")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHSegmentsInbandEventsTest, "Media.Electra.Contract.DASHSegments.InbandEventStreamsAttached",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHSegmentsInbandEventsTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.10.3.2: InbandEventStream on the AdaptationSet or Representation tells the reader which 'emsg' schemes to expect.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT20S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"p\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <InbandEventStream schemeIdUri=\"urn:mpeg:dash:event:2012\" value=\"1\"/>")
		TEXT("  <SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\" duration=\"2000\"/>")
		TEXT("  <Representation id=\"r\" bandwidth=\"1\"><InbandEventStream schemeIdUri=\"urn:example:scte35\" value=\"x\"/></Representation>")
		TEXT(" </AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("r"));
	if (!TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Found"), FindSegmentAt(Info, Rep, Session, 1000, 20000, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TArray<FString> Schemes;
	for(const FSegmentInformationCommon::FInbandEventStream& Ev : Info.InbandEventStreams)
	{
		Schemes.Emplace(Ev.SchemeIdUri);
	}
	TestTrue(FString::Printf(TEXT("Representation scheme attached (%s)"), *FString::Join(Schemes, TEXT(","))), Schemes.Contains(TEXT("urn:example:scte35")));
	TestTrue(TEXT("Adaptation set scheme attached"), Schemes.Contains(TEXT("urn:mpeg:dash:event:2012")));
	return true;
}

/*********************************************************************************************************************
 * DASHLive: dynamic presentations, time ranges and availability.
 *********************************************************************************************************************/

namespace UE::ElectraPlayerRuntimeTests::DASHManifest
{
	static FTimeValue LiveAST()
	{
		FTimeValue AST;
		ISO8601::ParseDateTime(AST, TEXT("2026-01-01T00:00:00Z"));
		return AST;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHLiveUpdatingRangesTest, "Media.Electra.Contract.DASHLive.TimeRangesWithUpdates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHLiveUpdatingRangesTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.1.2 and the DASH-IF timing model: the live edge is "now" (capped by fetch time + minimumUpdatePeriod), the
	// time shift buffer starts timeShiftBufferDepth before it, and playback stays suggestedPresentationDelay behind the edge.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:01:39Z\"")
		TEXT(" minimumUpdatePeriod=\"PT2S\" timeShiftBufferDepth=\"PT30S\" suggestedPresentationDelay=\"PT6S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"live\" start=\"PT0S\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\"><SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\" duration=\"2000\"/>")
		TEXT("  <Representation id=\"r\" bandwidth=\"1\"/></AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	const FTimeValue AST = LiveAST();
	Session.Clock.Now = AST + FTimeValue(100.0);
	TSharedPtrTS<FManifestDASHInternal> Internal;
	const FErrorDetail Error = BuildManifest(Internal, Session, XML);
	if (!TestFalse(FString::Printf(TEXT("Build succeeds (%s)"), *Error.GetMessage()), Error.IsError()) || !TestTrue(TEXT("Manifest"), Internal.IsValid()))
	{
		return false;
	}
	Internal->GetMPDRoot()->SetFetchTime(AST + FTimeValue(99.0));
	TSharedPtrTS<FManifestDASH> Manifest = FManifestDASH::Create(&Session, Internal);
	TestTrue(TEXT("Dynamic is live"), Manifest->GetPresentationType() == IManifest::EType::Live);
	TestTrue(TEXT("Updates expected"), Internal->AreUpdatesExpected());
	TestTrue(TEXT("Uses AST"), Internal->UsesAST());
	TestEqual(TEXT("Anchor is AST"), Manifest->GetAnchorTime().GetAsHNS(), AST.GetAsHNS());
	TestEqual(TEXT("minimumUpdatePeriod"), Internal->GetMinimumUpdatePeriod().GetAsHNS(), 2 * DashHNSPerSecond);
	TestEqual(TEXT("Time shift buffer"), Internal->GetTimeshiftBufferDepth().GetAsHNS(), 30 * DashHNSPerSecond);
	TestTrue(TEXT("Duration is open"), Manifest->GetDuration().IsInfinity());
	TestEqual(TEXT("MPD valid until fetch + minimumUpdatePeriod"), (Internal->GetMPDValidityEndTime() - AST).GetAsHNS(), 101 * DashHNSPerSecond);
	TestEqual(TEXT("Desired latency from suggestedPresentationDelay"), Manifest->GetDesiredLiveLatency().GetAsHNS(), 6 * DashHNSPerSecond);
	const FTimeRange Total = Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Total end is now"), (Total.End - AST).GetAsHNS(), 100 * DashHNSPerSecond);
	TestEqual(TEXT("Total start is end minus time shift buffer"), (Total.Start - AST).GetAsHNS(), 70 * DashHNSPerSecond);
	const FTimeRange Seekable = Manifest->GetSeekableTimeRange();
	TestEqual(TEXT("Seekable end is edge minus delay"), (Seekable.End - AST).GetAsHNS(), 94 * DashHNSPerSecond);
	TestEqual(TEXT("Seekable start"), (Seekable.Start - AST).GetAsHNS(), 70 * DashHNSPerSecond);
	TestEqual(TEXT("Live latency at 90s is 10s"), Manifest->CalculateCurrentLiveLatency(AST + FTimeValue(90.0), FTimeValue(), false).GetAsHNS(), 10 * DashHNSPerSecond);

	// Early in the stream the buffer start is clamped to the period start.
	Session.Clock.Now = AST + FTimeValue(10.0);
	Internal->GetMPDRoot()->SetFetchTime(AST + FTimeValue(10.0));
	const FTimeRange Early = Manifest->GetTotalTimeRange();
	TestEqual(TEXT("Early total start clamped to period start"), (Early.Start - AST).GetAsHNS(), (int64)0);
	TestEqual(TEXT("Early total end"), (Early.End - AST).GetAsHNS(), 10 * DashHNSPerSecond);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHLiveEndedRangesTest, "Media.Electra.Contract.DASHLive.TimeRangesWithoutUpdates",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHLiveEndedRangesTest::RunTest(const FString& Parameters)
{
	// A dynamic MPD without minimumUpdatePeriod but with mediaPresentationDuration describes a finished event: the range ends at
	// AST + duration and there is no extra distance to a live edge.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:01:00Z\"")
		TEXT(" mediaPresentationDuration=\"PT60S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"live\" start=\"PT0S\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	const FTimeValue AST = LiveAST();
	Session.Clock.Now = AST + FTimeValue(100.0);
	TSharedPtrTS<FManifestDASHInternal> Internal;
	const FErrorDetail Error = BuildManifest(Internal, Session, XML);
	if (!TestFalse(FString::Printf(TEXT("Build succeeds (%s)"), *Error.GetMessage()), Error.IsError()) || !TestTrue(TEXT("Manifest"), Internal.IsValid()))
	{
		return false;
	}
	TestFalse(TEXT("No updates"), Internal->AreUpdatesExpected());
	TestFalse(TEXT("No minimumUpdatePeriod"), Internal->GetMinimumUpdatePeriod().IsValid());
	TestTrue(TEXT("Infinite time shift buffer by default"), Internal->GetTimeshiftBufferDepth().IsInfinity());
	TestEqual(TEXT("Duration"), Internal->GetDuration().GetAsHNS(), 60 * DashHNSPerSecond);
	TestEqual(TEXT("Last period end"), (Internal->GetLastPeriodEndTime(true) - AST).GetAsHNS(), 60 * DashHNSPerSecond);
	const FTimeRange Total = Internal->GetTotalTimeRange();
	TestEqual(TEXT("Total start is AST"), (Total.Start - AST).GetAsHNS(), (int64)0);
	TestEqual(TEXT("Total end is AST + duration"), (Total.End - AST).GetAsHNS(), 60 * DashHNSPerSecond);
	const FTimeRange Seekable = Internal->GetSeekableTimeRange();
	TestEqual(TEXT("Seekable end is AST + duration"), (Seekable.End - AST).GetAsHNS(), 60 * DashHNSPerSecond);
	TestEqual(TEXT("Seekable start"), (Seekable.Start - AST).GetAsHNS(), (int64)0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHLiveValidationTest, "Media.Electra.Contract.DASHLive.DynamicValidationAndEarlyPeriods",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHLiveValidationTest::RunTest(const FString& Parameters)
{
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* RootAttributes;
		const TCHAR* Periods;
		const TCHAR* ExpectedMessage;
	};
	const FCase Cases[] =
	{
		{ TEXT("no publishTime"), TEXT("availabilityStartTime=\"2026-01-01T00:00:00Z\" minimumUpdatePeriod=\"PT2S\""), TEXT("<Period id=\"a\" start=\"PT0S\"/>"), TEXT("publishTime") },
		{ TEXT("no availabilityStartTime"), TEXT("publishTime=\"2026-01-01T00:00:00Z\" minimumUpdatePeriod=\"PT2S\""), TEXT("<Period id=\"a\" start=\"PT0S\"/>"), TEXT("availabilityStartTime") },
		{ TEXT("unnamed period"), TEXT("availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\" minimumUpdatePeriod=\"PT2S\""), TEXT("<Period start=\"PT0S\"/>"), TEXT("Unnamed period") },
		{ TEXT("open last period without updates"), TEXT("availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\""), TEXT("<Period id=\"a\" start=\"PT0S\"/>"), TEXT("mediaPresentationDuration set") },
		{ TEXT("regular after early period"), TEXT("availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\" minimumUpdatePeriod=\"PT2S\""), TEXT("<Period id=\"a\" start=\"PT0S\"/><Period id=\"early\"/><Period id=\"b\" start=\"PT100S\"/>"), TEXT("must not be followed") },
	};
	for(const FCase& Case : Cases)
	{
		FDashTestSession Session;
		const FString XML = FString::Printf(TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\" %s>%s</MPD>"), Case.RootAttributes, Case.Periods);
		TSharedPtrTS<FManifestDASHInternal> Manifest;
		const FErrorDetail Error = BuildManifest(Manifest, Session, *XML);
		TestTrue(FString::Printf(TEXT("%s: rejected with matching message (%s)"), Case.Name, *Error.GetMessage()), Error.IsError() && Error.GetMessage().Contains(Case.ExpectedMessage));
	}
	// A trailing period without start after an open period is an early available period.
	FDashTestSession Session;
	Session.Clock.Now = LiveAST() + FTimeValue(50.0);
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session,
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\" minimumUpdatePeriod=\"PT2S\" minBufferTime=\"PT2S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT("<Period id=\"a\" start=\"PT0S\"/><Period id=\"early\"/></MPD>"));
	if (TestFalse(FString::Printf(TEXT("Early period accepted (%s)"), *Error.GetMessage()), Error.IsError()) && TestEqual(TEXT("Two periods"), Manifest->GetPeriods().Num(), 2))
	{
		TestFalse(TEXT("First is regular"), Manifest->GetPeriods()[0]->GetIsEarlyPeriod());
		TestTrue(TEXT("Second is early"), Manifest->GetPeriods()[1]->GetIsEarlyPeriod());
		TestFalse(TEXT("No regular period follows the first"), Manifest->HasFollowingRegularPeriod(Manifest->GetPeriods()[0]));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHLiveServiceDescriptionTest, "Media.Electra.Contract.DASHLive.ServiceDescriptionLatency",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHLiveServiceDescriptionTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 Annex K.4: ServiceDescription Latency@target/min/max in milliseconds and PlaybackRate@min/max.
	// The target latency wins over suggestedPresentationDelay. A ServiceDescription without @id is rejected.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\"")
		TEXT(" minimumUpdatePeriod=\"PT2S\" suggestedPresentationDelay=\"PT10S\" timeShiftBufferDepth=\"PT60S\" minBufferTime=\"PT1S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <ServiceDescription id=\"0\"><Latency target=\"3000\" min=\"2000\" max=\"6000\" referenceId=\"7\"/><PlaybackRate min=\"0.96\" max=\"1.04\"/></ServiceDescription>")
		TEXT(" <Period id=\"live\" start=\"PT0S\"/>")
		TEXT("</MPD>");
	FDashTestSession Session;
	Session.Clock.Now = LiveAST() + FTimeValue(100.0);
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	if (!TestFalse(FString::Printf(TEXT("Build succeeds (%s)"), *Error.GetMessage()), Error.IsError()) || !TestTrue(TEXT("Manifest"), Manifest.IsValid()))
	{
		return false;
	}
	TSharedPtrTS<const FLowLatencyDescriptor> LL = Manifest->GetLowLatencyDescriptor();
	if (TestTrue(TEXT("Low latency descriptor"), LL.IsValid()))
	{
		TestEqual(TEXT("Target"), LL->Latency.Target.GetAsHNS(), 3 * DashHNSPerSecond);
		TestEqual(TEXT("Min"), LL->Latency.Min.GetAsHNS(), 2 * DashHNSPerSecond);
		TestEqual(TEXT("Max"), LL->Latency.Max.GetAsHNS(), 6 * DashHNSPerSecond);
		TestEqual(TEXT("Reference id"), LL->Latency.ReferenceID, (int64)7);
		TestTrue(TEXT("Play rate min"), FMath::IsNearlyEqual(LL->PlayRate.Min.GetAsSeconds(), 0.96, 0.001));
		TestTrue(TEXT("Play rate max"), FMath::IsNearlyEqual(LL->PlayRate.Max.GetAsSeconds(), 1.04, 0.001));
	}
	TestEqual(TEXT("Desired latency is the target"), Manifest->GetDesiredLiveLatency().GetAsHNS(), 3 * DashHNSPerSecond);

	FDashTestSession Session2;
	TSharedPtrTS<FManifestDASHInternal> Manifest2;
	const FErrorDetail Error2 = BuildManifest(Manifest2, Session2,
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"static\" mediaPresentationDuration=\"PT10S\" minBufferTime=\"PT1S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT("<ServiceDescription><Latency target=\"3000\"/></ServiceDescription><Period id=\"p\"/></MPD>"));
	TestTrue(FString::Printf(TEXT("ServiceDescription without id rejected (%s)"), *Error2.GetMessage()), Error2.IsError() && Error2.GetMessage().Contains(TEXT("ServiceDescription")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraDASHLiveAvailabilityOffsetTest, "Media.Electra.Contract.DASHLive.SegmentAvailabilityTimeOffset",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraDASHLiveAvailabilityOffsetTest::RunTest(const FString& Parameters)
{
	// ISO/IEC 23009-1 5.3.9.5.3: availabilityTimeOffset makes segments available earlier; availabilityTimeComplete="false" means
	// chunked low latency delivery. Both are reported with the segment so the reader can request it early.
	const TCHAR* const XML =
		TEXT("<MPD xmlns=\"urn:mpeg:dash:schema:mpd:2011\" type=\"dynamic\" availabilityStartTime=\"2026-01-01T00:00:00Z\" publishTime=\"2026-01-01T00:00:00Z\"")
		TEXT(" minimumUpdatePeriod=\"PT2S\" timeShiftBufferDepth=\"PT60S\" minBufferTime=\"PT1S\" profiles=\"urn:mpeg:dash:profile:isoff-live:2011\">")
		TEXT(" <Period id=\"live\" start=\"PT0S\"><AdaptationSet mimeType=\"video/mp4\" codecs=\"avc1.64001f\">")
		TEXT("  <SegmentTemplate timescale=\"1000\" media=\"$Number$.m4s\" duration=\"2000\" startNumber=\"100\" availabilityTimeOffset=\"1.5\" availabilityTimeComplete=\"false\"/>")
		TEXT("  <Representation id=\"ll\" bandwidth=\"1\"/></AdaptationSet></Period>")
		TEXT("</MPD>");
	FDashTestSession Session;
	Session.Clock.Now = LiveAST() + FTimeValue(100.0);
	TSharedPtrTS<FManifestDASHInternal> Manifest;
	const FErrorDetail Error = BuildManifest(Manifest, Session, XML);
	TSharedPtrTS<FRep> Rep = FindRep(PreparePeriod(Manifest, 0), TEXT("ll"));
	if (!TestFalse(TEXT("Build succeeds"), Error.IsError()) || !TestTrue(TEXT("Representation"), Rep.IsValid()))
	{
		return false;
	}
	FSegmentInformationCommon Info;
	TestTrue(TEXT("Found in open period"), FindSegmentAt(Info, Rep, Session, 95000, -1, IManifest::ESearchType::Same) == FRep::ESearchResult::Found);
	TestEqual(TEXT("Number counts from startNumber"), Info.Number, (int64)147);
	TestEqual(TEXT("Availability time offset"), Info.ATO.GetAsHNS(), 15 * DashHNSPerSecond / 10);
	TestTrue(TEXT("Chunked low latency expected"), Info.bLowLatencyChunkedEncodingExpected);
	TestFalse(TEXT("Open period: segment not last"), Info.bMayBeMissing);
	const FTimeValue ASAST = Info.CalculateASAST(LiveAST(), FTimeValue::GetZero(), false);
	TestEqual(TEXT("Segment available at end minus offset"), (ASAST - LiveAST()).GetAsHNS(), 945 * DashHNSPerSecond / 10);
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
