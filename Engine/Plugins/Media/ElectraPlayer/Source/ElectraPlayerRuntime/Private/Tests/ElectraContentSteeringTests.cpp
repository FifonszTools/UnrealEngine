// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ErrorDetail.h"
#include "PlayerTime.h"
#include "SynchronizedClock.h"
#include "MediaURLType.h"
#include "HTTP/HTTPManager.h"
#include "Player/PlayerSessionServices.h"
#include "Player/PlayerEntityCache.h"
#include "Player/ContentSteeringHandler.h"
#include "Player/CMCDHandler.h"

namespace UE::ElectraPlayerRuntimeTests::Steering
{
	using namespace Electra;

	/** A clock the test moves by hand. */
	class FSteeringFakeClock : public ISynchronizedUTCTime
	{
	public:
		FTimeValue Now { 1000.0, 0 };
		void SetTime(const FTimeValue& TimeNow) override { Now = TimeNow; }
		void SetTime(const FTimeValue& LocalTime, const FTimeValue& UTCTime) override { Now = UTCTime; }
		FTimeValue GetTime() override { return Now; }
		FTimeValue MapToSyncTime(const FTimeValue& InTimeToMap) override { return InTimeToMap; }
		void Advance(double InSeconds) { Now = Now + FTimeValue(InSeconds, 0); }
	};

	/** Session services that provide a hand-driven clock and a real entity cache. Every other service is absent. */
	class FSteeringSessionServices : public IPlayerSessionServices
	{
	public:
		FSteeringFakeClock Clock;
		TSharedPtrTS<IPlayerEntityCache> EntityCache;
		FParamDictTS Options;
		FParamDictTS MediaInfo;

		FSteeringSessionServices() { EntityCache = IPlayerEntityCache::Create(this); }

		void PostError(const FErrorDetail& Error) override {}
		void PostLog(Facility::EFacility FromFacility, IInfoLog::ELevel /*LogLevel*/, const FString& Message) override {}
		void SendMessageToPlayer(TSharedPtrTS<IPlayerMessage> PlayerMessage) override {}
		void GetExternalGuid(FGuid& OutExternalGuid) override { OutExternalGuid.Invalidate(); }
		ISynchronizedUTCTime* GetSynchronizedUTCTime() override { return &Clock; }
		TSharedPtr<IAdaptiveStreamingPlayerResourceProvider, ESPMode::ThreadSafe> GetStaticResourceProvider() override { return nullptr; }
		TSharedPtrTS<IElectraHttpManager> GetHTTPManager() override { return nullptr; }
		TSharedPtrTS<IAdaptiveStreamSelector> GetStreamSelector() override { return nullptr; }
		IPlayerABRLiveControl* GetPlayerARBControl() override { return nullptr; }
		IPlayerStreamFilter* GetStreamFilter() override { return nullptr; }
		TOptional<FCodecSelectionPriorities> GetCodecSelectionPriorities() override { return TOptional<FCodecSelectionPriorities>(); }
		TSharedPtrTS<IPlayerEntityCache> GetEntityCache() override { return EntityCache; }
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

	static const TCHAR* const SteeringRootURL = TEXT("https://example.com/video/main.m3u8");
	static const TCHAR* const SteeringServerURL = TEXT("https://example.com/video/steer/first.json");

	/** Sets up a handler with real content steering that must be queried before playback starts. */
	static bool SetupSteering(FContentSteeringHandler& InHandler, FContentSteeringHandler::EStreamingProtocol InProtocol, const TCHAR* InDefaultCDN)
	{
		FContentSteeringHandler::FInitialParams Params;
		Params.RootDocumentURL = SteeringRootURL;
		Params.FirstSteeringURL = TEXT("steer/first.json");
		Params.InitialDefaultCDN = InDefaultCDN;
		Params.bHasContentSteering = true;
		Params.bQueryBeforeStart = true;
		return InHandler.InitialSetup(InProtocol, Params);
	}

	/** Delivers a steering server response the way the player does: mark the request as pending, then hand over the body. */
	static void Deliver(FContentSteeringHandler& InHandler, const FString& InBody, int32 InStatus = 200, const TArray<HTTP::FHTTPHeader>& InHeaders = TArray<HTTP::FHTTPHeader>())
	{
		InHandler.SetSteeringServerRequestIsPending();
		InHandler.UpdateWithSteeringServerResponse(InBody, InStatus, SteeringServerURL, InHeaders);
	}

	/** Runs the periodic handler at the current fake time and returns whether a new steering manifest is due. */
	static bool IsRefreshDue(FContentSteeringHandler& InHandler)
	{
		InHandler.PeriodicHandle();
		return InHandler.NeedToObtainNewSteeringManifestNow();
	}

	static FContentSteeringHandler::FCandidateURL SteeringCandidate(const TCHAR* InCDN, const TCHAR* InURL, int32 InDVBPriority = 1, int32 InDVBWeight = 1)
	{
		FContentSteeringHandler::FCandidateURL Cand;
		Cand.MediaURL.CDN = InCDN;
		Cand.MediaURL.URL = InURL;
		Cand.MediaURL.DVBpriority = InDVBPriority;
		Cand.MediaURL.DVBweight = InDVBWeight;
		return Cand;
	}

	static FMediaHTTPHeader MakeSteeringHeader(const TCHAR* InName, const TCHAR* InValue)
	{
		FMediaHTTPHeader Header;
		Header.Header = InName;
		Header.Value = InValue;
		return Header;
	}
}

using namespace UE::ElectraPlayerRuntimeTests::Steering;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringInitialSetupValidatesPathways, "Media.Electra.Contract.ContentSteering.InitialSetupValidatesPathways",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringInitialSetupValidatesPathways::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// A comma or white space separated list of valid pathway names becomes the priority list in the given order.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		TestTrue(TEXT("Valid list is accepted"), SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a, cdn_b,cdn.c")));
		TestEqual(TEXT("Priority list keeps the playlist order"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-a,cdn_b,cdn.c")));
		TestEqual(TEXT("Relative steering URL is resolved against the main playlist"), Handler.GetBaseSteeringServerRequestURL(), FString(SteeringServerURL));
		TestTrue(TEXT("Query-before-start asks for a steering manifest right away"), Handler.NeedToObtainNewSteeringManifestNow());
		TestFalse(TEXT("Setup can be done only once"), SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-z")));
		TestEqual(TEXT("A second setup changes nothing"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-a,cdn_b,cdn.c")));
	}
	// Pathway IDs may only use [a-zA-Z0-9._-].
	{
		AddExpectedError(TEXT("Invalid initial pathway name"), EAutomationExpectedErrorFlags::Contains, 1);
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		TestFalse(TEXT("Pathway name with a slash is rejected"), SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a,cdn/b")));
	}
	// The same name is allowed when the caller asks for synthesized names.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		FContentSteeringHandler::FInitialParams Params;
		Params.InitialDefaultCDN = TEXT("cdn/b");
		Params.bAllowAnyPathwayNames = true;
		TestTrue(TEXT("Any name is accepted when allowed"), Handler.InitialSetup(FContentSteeringHandler::EStreamingProtocol::HLS, Params));
		TestFalse(TEXT("No steering server means no manifest request"), Handler.NeedToObtainNewSteeringManifestNow());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringCustomFirstCDN, "Media.Electra.Contract.ContentSteering.CustomFirstCDNPrioritization",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringCustomFirstCDN::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// With a single weighted choice the dice must always pick it and move it to the front of the priority list.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		FContentSteeringHandler::FInitialParams Params;
		Params.InitialDefaultCDN = TEXT("cdn-a,cdn-b,cdn-c");
		Params.CustomFirstCDNPrioritization = TEXT("cdn-c=7;locked");
		TestTrue(TEXT("Setup succeeds"), Handler.InitialSetup(FContentSteeringHandler::EStreamingProtocol::HLS, Params));
		TestEqual(TEXT("Chosen CDN moves to the front"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-c,cdn-a,cdn-b")));
	}
	// A probability of zero, a missing value or a bad name are rejected.
	const TCHAR* const BadValues[] = { TEXT("cdn-a=0"), TEXT("cdn-a"), TEXT("cdn/a=5"), TEXT(";locked"), TEXT("cdn-a=-3") };
	for (const TCHAR* Bad : BadValues)
	{
		AddExpectedError(TEXT("Invalid custom initial CDN selection parameters"), EAutomationExpectedErrorFlags::Contains, 1);
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		FContentSteeringHandler::FInitialParams Params;
		Params.InitialDefaultCDN = TEXT("cdn-a,cdn-b");
		Params.CustomFirstCDNPrioritization = Bad;
		TestFalse(FString::Printf(TEXT("\"%s\" is rejected"), Bad), Handler.InitialSetup(FContentSteeringHandler::EStreamingProtocol::HLS, Params));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringHLSManifestApplied, "Media.Electra.Contract.ContentSteering.HLSManifestAppliesPriorityTTLReloadURI",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringHLSManifestApplied::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FSteeringSessionServices Session;
	FContentSteeringHandler Handler(&Session);
	SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));

	const FString FirstURL = Handler.GetFinalSteeringServerRequestURL(Handler.GetBaseSteeringServerRequestURL());
	TestTrue(TEXT("First HLS request reports the current pathway"), FirstURL.StartsWith(FString(SteeringServerURL) + TEXT("?")) && FirstURL.Contains(TEXT("_HLS_pathway=")) && FirstURL.Contains(TEXT("cdn-a")));
	TestEqual(TEXT("data: URLs are not modified"), Handler.GetFinalSteeringServerRequestURL(TEXT("data:application/json,{}")), FString(TEXT("data:application/json,{}")));

	Handler.SetSteeringServerRequestIsPending();
	TestFalse(TEXT("No second request while one is pending"), Handler.NeedToObtainNewSteeringManifestNow());
	TArray<HTTP::FHTTPHeader> Headers;
	Headers.Emplace(MakeSteeringHeader(TEXT("Age"), TEXT("3")));
	Handler.UpdateWithSteeringServerResponse(TEXT("{\"VERSION\":1,\"TTL\":10,\"RELOAD-URI\":\"next.json?session=7\",\"PATHWAY-PRIORITY\":[\"cdn-b\",\"cdn-a\"]}"), 200, SteeringServerURL, Headers);

	TestEqual(TEXT("PATHWAY-PRIORITY replaces the priority list"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-b,cdn-a")));
	TestEqual(TEXT("RELOAD-URI is resolved against the steering manifest URL"), Handler.GetBaseSteeringServerRequestURL(), FString(TEXT("https://example.com/video/steer/next.json?session=7")));
	TestEqual(TEXT("Each response increments the steering ID"), Handler.GetCurrentRequestID(), (int64)1);

	FString CachedURL;
	TArray<FMediaHTTPHeader> CachedHeaders;
	Session.EntityCache->GetRecentResponseHeaders(CachedURL, CachedHeaders, IPlayerEntityCache::EEntityType::Steering, 0);
	TestEqual(TEXT("Response headers are stored for the steering entity"), CachedURL, FString(SteeringServerURL));
	TestTrue(TEXT("Stored headers contain the Age header"), CachedHeaders.Num() == 1 && CachedHeaders[0].Value == TEXT("3"));

	// TTL: no refresh before 10 seconds have passed, a refresh after.
	Session.Clock.Advance(9.0);
	TestFalse(TEXT("No refresh before TTL"), IsRefreshDue(Handler));
	Session.Clock.Advance(2.0);
	TestTrue(TEXT("Refresh once TTL has passed"), IsRefreshDue(Handler));

	// The pathway list decides which candidate is used. Unknown names in the list are skipped.
	TArray<FContentSteeringHandler::FCandidateURL> Cands;
	Cands.Emplace(SteeringCandidate(TEXT("cdn-a"), TEXT("https://a.example.com/v.m3u8")));
	Cands.Emplace(SteeringCandidate(TEXT("cdn-b"), TEXT("https://b.example.com/v.m3u8")));
	FString Message;
	FContentSteeringHandler::FSelectedCandidateURL Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Playlist, Cands);
	TestEqual(TEXT("Highest priority pathway wins"), Sel.MediaURL.CDN, FString(TEXT("cdn-b")));
	TestEqual(TEXT("Selection carries the steering ID"), Sel.SteeringID, (int64)1);

	TArray<FContentSteeringHandler::FCandidateURL> Unlisted;
	Unlisted.Emplace(SteeringCandidate(TEXT("cdn-x"), TEXT("https://x.example.com/v.m3u8")));
	Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Playlist, Unlisted);
	TestEqual(TEXT("Without a listed pathway the first unpenalized candidate is used"), Sel.MediaURL.CDN, FString(TEXT("cdn-x")));

	Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Playlist, TArray<FContentSteeringHandler::FCandidateURL>());
	TestTrue(TEXT("No candidates gives an empty selection and a message"), Sel.MediaURL.URL.IsEmpty() && !Message.IsEmpty());

	// An empty PATHWAY-PRIORITY array keeps the current list.
	Deliver(Handler, TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[]}"));
	TestEqual(TEXT("Empty priority list keeps the previous one"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-b,cdn-a")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringInvalidManifestRetries, "Media.Electra.Contract.ContentSteering.InvalidManifestRetriesAfterPreviousTTL",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringInvalidManifestRetries::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// A steering response that cannot be used (truncated JSON, missing VERSION, unknown VERSION, bad TTL) must keep the
	// current pathway list and must not stop steering. The next request is due after the previous TTL, like any other error.
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* Body;
		const TCHAR* ExpectedLog;
	};
	const FCase Cases[] =
	{
		{ TEXT("truncated JSON"), TEXT("{\"VERSION\":1,\"TTL\":20,\"PATHWAY-PRI"), nullptr },
		{ TEXT("missing VERSION"), TEXT("{\"TTL\":20,\"PATHWAY-PRIORITY\":[\"cdn-a\"]}"), TEXT("missing mandatory VERSION") },
		{ TEXT("VERSION 2"), TEXT("{\"VERSION\":2,\"TTL\":20,\"PATHWAY-PRIORITY\":[\"cdn-a\"]}"), TEXT("is not yet understood") },
		{ TEXT("TTL 0"), TEXT("{\"VERSION\":1,\"TTL\":0,\"PATHWAY-PRIORITY\":[\"cdn-b\",\"cdn-a\"]}"), TEXT("bad TTL field") },
	};
	for (const FCase& Case : Cases)
	{
		if (Case.ExpectedLog)
		{
			AddExpectedError(Case.ExpectedLog, EAutomationExpectedErrorFlags::Contains, 1);
		}
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));
		Deliver(Handler, TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"cdn-b\",\"cdn-a\"]}"));
		Session.Clock.Advance(11.0);
		TestTrue(FString::Printf(TEXT("%s: refresh due after the first TTL"), Case.Name), IsRefreshDue(Handler));

		Deliver(Handler, Case.Body);
		TestEqual(FString::Printf(TEXT("%s: pathway list is kept"), Case.Name), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-b,cdn-a")));
		Session.Clock.Advance(5.0);
		TestFalse(FString::Printf(TEXT("%s: no immediate retry"), Case.Name), IsRefreshDue(Handler));
		Session.Clock.Advance(6.0);
		TestTrue(FString::Printf(TEXT("%s: retry after the previous TTL of 10 s"), Case.Name), IsRefreshDue(Handler));
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringHTTPStatus, "Media.Electra.Contract.ContentSteering.HTTPStatusHandling",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringHTTPStatus::RunTest(const FString& Parameters)
{
	using namespace Electra;
	const TCHAR* const Good = TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"cdn-b\",\"cdn-a\"]}");
	// 410 Gone: never ask again.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));
		Deliver(Handler, Good);
		Session.Clock.Advance(11.0);
		TestTrue(TEXT("410: refresh due"), IsRefreshDue(Handler));
		Deliver(Handler, FString(), 410);
		Session.Clock.Advance(100000.0);
		TestFalse(TEXT("410: no more steering requests"), IsRefreshDue(Handler));
		TestEqual(TEXT("410: pathway list is kept"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("cdn-b,cdn-a")));
	}
	// 429 Too Many Requests with Retry-After in seconds.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));
		Deliver(Handler, Good);
		Session.Clock.Advance(11.0);
		TestTrue(TEXT("429: refresh due"), IsRefreshDue(Handler));
		TArray<HTTP::FHTTPHeader> Headers;
		Headers.Emplace(MakeSteeringHeader(TEXT("retry-after"), TEXT("30")));
		Deliver(Handler, FString(), 429, Headers);
		Session.Clock.Advance(29.0);
		TestFalse(TEXT("429: not before Retry-After"), IsRefreshDue(Handler));
		Session.Clock.Advance(2.0);
		TestTrue(TEXT("429: after Retry-After"), IsRefreshDue(Handler));
	}
	// Other errors retry after the previous TTL.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));
		Deliver(Handler, Good);
		Session.Clock.Advance(11.0);
		TestTrue(TEXT("500: refresh due"), IsRefreshDue(Handler));
		Deliver(Handler, FString(TEXT("oops")), 500);
		TestEqual(TEXT("500: steering ID unchanged"), Handler.GetCurrentRequestID(), (int64)1);
		Session.Clock.Advance(9.0);
		TestFalse(TEXT("500: not before the previous TTL"), IsRefreshDue(Handler));
		Session.Clock.Advance(2.0);
		TestTrue(TEXT("500: retry after the previous TTL"), IsRefreshDue(Handler));
	}
	// Without query-before-start the first request waits for a stable buffer.
	{
		FSteeringSessionServices Session;
		FContentSteeringHandler Handler(&Session);
		FContentSteeringHandler::FInitialParams Params;
		Params.RootDocumentURL = SteeringRootURL;
		Params.FirstSteeringURL = SteeringServerURL;
		Params.InitialDefaultCDN = TEXT("cdn-a");
		Params.bHasContentSteering = true;
		Handler.InitialSetup(FContentSteeringHandler::EStreamingProtocol::HLS, Params);
		TestFalse(TEXT("Not before the buffer is stable"), Handler.NeedToObtainNewSteeringManifestNow());
		Handler.ReachedStableBuffer();
		TestTrue(TEXT("Requested once the buffer is stable"), Handler.NeedToObtainNewSteeringManifestNow());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringPathwayClones, "Media.Electra.Contract.ContentSteering.PathwayClonesCreatedOnce",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringPathwayClones::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FSteeringSessionServices Session;
	FContentSteeringHandler Handler(&Session);
	SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::HLS, TEXT("cdn-a"));
	const TCHAR* const Manifest = TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"cdn-c\",\"cdn-a\"],\"PATHWAY-CLONES\":["
		"{\"BASE-ID\":\"cdn-a\",\"ID\":\"cdn-c\",\"URI-REPLACEMENT\":{\"HOST\":\"c.example.com\",\"PARAMS\":{\"token\":\"abc\"},"
		"\"PER-VARIANT-URIS\":{\"v1\":\"https://c.example.com/v1.m3u8\"},\"PER-RENDITION-URIS\":{\"r1\":\"https://c.example.com/r1.m3u8\"}}},"
		"{\"ID\":\"cdn-d\",\"URI-REPLACEMENT\":{}},"
		"{\"BASE-ID\":\"cdn-a\",\"ID\":\"cdn-e\"}]}");
	AddExpectedError(TEXT("missing mandatory BASE-ID"), EAutomationExpectedErrorFlags::Contains, 2);
	AddExpectedError(TEXT("missing mandatory URI-REPLACEMENT"), EAutomationExpectedErrorFlags::Contains, 2);
	Deliver(Handler, Manifest);

	TArray<FContentSteeringHandler::FPathwayCloneEntry> Clones = Handler.GetCurrentCloneEntries();
	if (TestEqual(TEXT("Only the complete clone entry is kept"), Clones.Num(), 1))
	{
		TestEqual(TEXT("BASE-ID"), Clones[0].BaseId, FString(TEXT("cdn-a")));
		TestEqual(TEXT("ID"), Clones[0].Id, FString(TEXT("cdn-c")));
		TestEqual(TEXT("HOST"), Clones[0].Host, FString(TEXT("c.example.com")));
		TestTrue(TEXT("PARAMS"), Clones[0].Params.Num() == 1 && Clones[0].Params[0].Name == TEXT("token") && Clones[0].Params[0].Value == TEXT("abc"));
		TestTrue(TEXT("PER-VARIANT-URIS"), Clones[0].PerVariantURIs.FindRef(TEXT("v1")) == TEXT("https://c.example.com/v1.m3u8"));
		TestTrue(TEXT("PER-RENDITION-URIS"), Clones[0].PerRenditionURIs.FindRef(TEXT("r1")) == TEXT("https://c.example.com/r1.m3u8"));
	}
	// Once created, a clone is not offered again by later manifests.
	Handler.CreatedClone(TEXT("cdn-c"));
	TestEqual(TEXT("Created clone leaves the list"), Handler.GetCurrentCloneEntries().Num(), 0);
	Deliver(Handler, Manifest);
	TestEqual(TEXT("Created clone is not offered again"), Handler.GetCurrentCloneEntries().Num(), 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringDASHClone, "Media.Electra.Contract.ContentSteering.DASHCloneAndLegacyPriorityKey",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringDASHClone::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FSteeringSessionServices Session;
	FContentSteeringHandler Handler(&Session);
	SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::DASH, TEXT("alpha"));
	// The early DASH steering draft has no mandatory TTL (default 300 s) and calls the list SERVICE-LOCATION-PRIORITY.
	AddExpectedError(TEXT("missing mandatory TTL"), EAutomationExpectedErrorFlags::Contains, 1);
	Deliver(Handler, TEXT("{\"VERSION\":1,\"SERVICE-LOCATION-PRIORITY\":[\"gamma\",\"alpha\"],\"PATHWAY-CLONES\":[{\"BASE-ID\":\"alpha\",\"ID\":\"gamma\",\"URI-REPLACEMENT\":{\"HOST\":\"gamma.example.com\",\"PARAMS\":{\"k\":\"v\"}}}]}"));
	TestEqual(TEXT("Legacy key is read for DASH"), Handler.GetCurrentCDNListForDisplay(), FString(TEXT("gamma,alpha")));

	TArray<FContentSteeringHandler::FCandidateURL> Cands;
	Cands.Emplace(SteeringCandidate(TEXT("alpha"), TEXT("https://alpha.example.com/v/seg.mp4")));
	FString Message;
	FContentSteeringHandler::FSelectedCandidateURL Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestEqual(TEXT("Clone with higher priority is chosen"), Sel.MediaURL.CDN, FString(TEXT("gamma")));
	TestTrue(TEXT("Clone is marked as dynamically created"), Sel.bWasDynamicallyCloned);
	TestTrue(TEXT("Clone URL uses the new host and keeps the path"), Sel.MediaURL.URL.StartsWith(TEXT("https://gamma.example.com/v/seg.mp4")));
	TestTrue(TEXT("Clone URL carries the new query parameter"), Sel.MediaURL.URL.Contains(TEXT("k=v")));

	Session.Clock.Advance(299.0);
	TestFalse(TEXT("Default TTL of 300 s: not yet"), IsRefreshDue(Handler));
	Session.Clock.Advance(2.0);
	TestTrue(TEXT("Default TTL of 300 s: due"), IsRefreshDue(Handler));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringDASHNoMatch, "Media.Electra.Contract.ContentSteering.DASHUnknownPathwayFailsAfterUpdate",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringDASHNoMatch::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FSteeringSessionServices Session;
	FContentSteeringHandler Handler(&Session);
	SetupSteering(Handler, FContentSteeringHandler::EStreamingProtocol::DASH, TEXT("alpha"));
	Deliver(Handler, TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"omega\"]}"));

	TArray<FContentSteeringHandler::FCandidateURL> Cands;
	Cands.Emplace(SteeringCandidate(TEXT("alpha"), TEXT("https://alpha.example.com/seg.mp4")));
	Cands.Emplace(SteeringCandidate(TEXT("beta"), TEXT("https://beta.example.com/seg.mp4")));
	FString Message;
	FContentSteeringHandler::FSelectedCandidateURL Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestEqual(TEXT("First miss falls back to the first candidate"), Sel.MediaURL.CDN, FString(TEXT("alpha")));
	Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestEqual(TEXT("Same steering manifest: still falls back"), Sel.MediaURL.CDN, FString(TEXT("alpha")));

	// A new manifest that still lists no usable pathway is an error (no silent fallback any more).
	Deliver(Handler, TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"omega\"]}"));
	Message.Empty();
	Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestTrue(TEXT("Still no match after an update fails"), Sel.MediaURL.URL.IsEmpty() && !Message.IsEmpty());

	// A manifest that lists a candidate pathway clears the failure state.
	Deliver(Handler, TEXT("{\"VERSION\":1,\"TTL\":10,\"PATHWAY-PRIORITY\":[\"omega\",\"beta\"]}"));
	Sel = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestEqual(TEXT("Listed pathway is chosen again"), Sel.MediaURL.CDN, FString(TEXT("beta")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraSteeringDVBPriority, "Media.Electra.Contract.ContentSteering.DVBLowestPriorityValueAndSticky",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraSteeringDVBPriority::RunTest(const FString& Parameters)
{
	using namespace Electra;
	FSteeringSessionServices Session;
	FContentSteeringHandler Handler(&Session);
	FContentSteeringHandler::FInitialParams Params;
	Params.InitialDefaultCDN = TEXT("");
	Params.bUseDVBPriorities = true;
	TestTrue(TEXT("Setup"), Handler.InitialSetup(FContentSteeringHandler::EStreamingProtocol::DASH, Params));
	TestTrue(TEXT("Reports DVB mode"), Handler.IsDVBDash());

	// DVB-DASH: the lowest @priority value wins; among equal values the choice is weighted and then kept.
	TArray<FContentSteeringHandler::FCandidateURL> Cands;
	Cands.Emplace(SteeringCandidate(TEXT("backup"), TEXT("https://backup.example.com/seg.mp4"), 5, 100));
	Cands.Emplace(SteeringCandidate(TEXT("p1"), TEXT("https://p1.example.com/seg.mp4"), 1, 3));
	Cands.Emplace(SteeringCandidate(TEXT("p2"), TEXT("https://p2.example.com/seg.mp4"), 1, 1));
	FString Message;
	FContentSteeringHandler::FSelectedCandidateURL First = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestTrue(TEXT("A priority 1 location is chosen"), First.MediaURL.CDN == TEXT("p1") || First.MediaURL.CDN == TEXT("p2"));
	for (int32 i = 0; i < 20; ++i)
	{
		FContentSteeringHandler::FSelectedCandidateURL Again = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
		if (!TestEqual(TEXT("The choice is kept for later segments"), Again.MediaURL.CDN, First.MediaURL.CDN))
		{
			break;
		}
	}
	// When the chosen location disappears, another priority 1 location is chosen, never the backup.
	Cands.RemoveAll([&First](const FContentSteeringHandler::FCandidateURL& In) { return In.MediaURL.CDN == First.MediaURL.CDN; });
	FContentSteeringHandler::FSelectedCandidateURL Next = Handler.SelectBestCandidateFrom(Message, FContentSteeringHandler::ESelectFor::Segment, Cands);
	TestTrue(TEXT("Remaining priority 1 location is chosen"), Next.MediaURL.CDN != First.MediaURL.CDN && Next.MediaURL.CDN != TEXT("backup"));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraEntityCacheInsertLookup, "Media.Electra.Contract.EntityCache.InsertLookupReplaceByURLAndRange",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraEntityCacheInsertLookup::RunTest(const FString& Parameters)
{
	using namespace Electra;
	TSharedPtrTS<IPlayerEntityCache> Cache = IPlayerEntityCache::Create(nullptr);
	auto MakeItem = [](const TCHAR* InURL, const TCHAR* InRange, uint8 InTag)
	{
		IPlayerEntityCache::FCacheItem Item;
		Item.URL = InURL;
		Item.Range = InRange;
		Item.RawPayloadData = MakeShared<const TArray<uint8>, ESPMode::ThreadSafe>(TArray<uint8>({ InTag }));
		return Item;
	};
	auto TagOf = [](const IPlayerEntityCache::FCacheItem& InItem) { return InItem.RawPayloadData.IsValid() && InItem.RawPayloadData->Num() == 1 ? (int32)(*InItem.RawPayloadData)[0] : -1; };

	const TCHAR* const URL = TEXT("https://example.com/init.mp4");
	Cache->CacheEntity(MakeItem(URL, TEXT(""), 1));
	Cache->CacheEntity(MakeItem(URL, TEXT("0-99"), 2));
	IPlayerEntityCache::FCacheItem Out;
	TestTrue(TEXT("Whole file found"), Cache->GetCachedEntity(Out, URL, TEXT("")));
	TestEqual(TEXT("Whole file payload"), TagOf(Out), 1);
	TestTrue(TEXT("Range found"), Cache->GetCachedEntity(Out, URL, TEXT("0-99")));
	TestEqual(TEXT("Range payload is separate"), TagOf(Out), 2);
	TestFalse(TEXT("Other range not found"), Cache->GetCachedEntity(Out, URL, TEXT("100-199")));
	TestFalse(TEXT("Other URL not found"), Cache->GetCachedEntity(Out, TEXT("https://example.com/other.mp4"), TEXT("")));

	// Adding the same URL and range again replaces the entry.
	Cache->CacheEntity(MakeItem(URL, TEXT("0-99"), 3));
	TestTrue(TEXT("Replaced entry found"), Cache->GetCachedEntity(Out, URL, TEXT("0-99")));
	TestEqual(TEXT("Replaced payload is returned"), TagOf(Out), 3);
	TestEqual(TEXT("Returned item keeps its URL"), Out.URL, FString(URL));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraEntityCacheLRU, "Media.Electra.Contract.EntityCache.EvictsLeastRecentlyUsed",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraEntityCacheLRU::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// The cache holds 256 entries; a lookup counts as a use.
	TSharedPtrTS<IPlayerEntityCache> Cache = IPlayerEntityCache::Create(nullptr);
	auto URLOf = [](int32 i) { return FString::Printf(TEXT("https://example.com/seg%d.m4s"), i); };
	for (int32 i = 0; i < 256; ++i)
	{
		IPlayerEntityCache::FCacheItem Item;
		Item.URL = URLOf(i);
		Cache->CacheEntity(Item);
	}
	IPlayerEntityCache::FCacheItem Out;
	TestTrue(TEXT("Oldest entry still present at capacity"), Cache->GetCachedEntity(Out, URLOf(0), FString()));
	IPlayerEntityCache::FCacheItem Extra;
	Extra.URL = URLOf(256);
	Cache->CacheEntity(Extra);
	TestTrue(TEXT("Recently used entry survives"), Cache->GetCachedEntity(Out, URLOf(0), FString()));
	TestFalse(TEXT("Least recently used entry is evicted"), Cache->GetCachedEntity(Out, URLOf(1), FString()));
	TestTrue(TEXT("Newest entry present"), Cache->GetCachedEntity(Out, URLOf(256), FString()));
	TestTrue(TEXT("Other entries present"), Cache->GetCachedEntity(Out, URLOf(2), FString()) && Cache->GetCachedEntity(Out, URLOf(255), FString()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraEntityCacheResponseHeaders, "Media.Electra.Contract.EntityCache.RecentResponseHeadersPerTypeAndAdaptationSet",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraEntityCacheResponseHeaders::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using EType = IPlayerEntityCache::EEntityType;
	TSharedPtrTS<IPlayerEntityCache> Cache = IPlayerEntityCache::Create(nullptr);
	auto Headers = [](const TCHAR* InValue) { return TArray<FMediaHTTPHeader>({ MakeSteeringHeader(TEXT("X-Test"), InValue) }); };
	FString OutURL;
	TArray<FMediaHTTPHeader> OutHeaders;

	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Document, 0);
	TestTrue(TEXT("Nothing stored yet"), OutURL.IsEmpty() && OutHeaders.IsEmpty());

	// Only segments and init segments are kept per adaptation set; other types ignore the value.
	Cache->SetRecentResponseHeaders(EType::Document, TEXT("https://example.com/a.mpd"), 77, Headers(TEXT("doc")));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Document, 12345);
	TestEqual(TEXT("Document ignores the adaptation set value"), OutURL, FString(TEXT("https://example.com/a.mpd")));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Steering, 0);
	TestTrue(TEXT("Types are kept apart"), OutURL.IsEmpty());

	Cache->SetRecentResponseHeaders(EType::Segment, TEXT("https://example.com/v1.m4s"), 1, Headers(TEXT("v1")));
	Cache->SetRecentResponseHeaders(EType::Segment, TEXT("https://example.com/a1.m4s"), 2, Headers(TEXT("a1")));
	Cache->SetRecentResponseHeaders(EType::InitSegment, TEXT("https://example.com/a.mp4"), 2, Headers(TEXT("ai")));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Segment, 1);
	TestTrue(TEXT("Segment of set 1"), OutURL == TEXT("https://example.com/v1.m4s") && OutHeaders.Num() == 1 && OutHeaders[0].Value == TEXT("v1"));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Segment, 2);
	TestEqual(TEXT("Segment of set 2"), OutURL, FString(TEXT("https://example.com/a1.m4s")));
	Cache->SetRecentResponseHeaders(EType::Segment, TEXT("https://example.com/v2.m4s"), 1, Headers(TEXT("v2")));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Segment, 1);
	TestEqual(TEXT("Newer segment response replaces the older one"), OutURL, FString(TEXT("https://example.com/v2.m4s")));

	// At most 64 adaptation set values are remembered; the least recently set one (2, since 1 was set again above)
	// is dropped for all types.
	for (uint64 Value = 3; Value <= 65; ++Value)
	{
		Cache->SetRecentResponseHeaders(EType::Segment, FString::Printf(TEXT("https://example.com/s%llu.m4s"), Value), Value, Headers(TEXT("x")));
	}
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Segment, 2);
	TestTrue(TEXT("Least recently set adaptation set value is dropped"), OutURL.IsEmpty());
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::InitSegment, 2);
	TestTrue(TEXT("Dropped value is removed for init segments too"), OutURL.IsEmpty());
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Segment, 1);
	TestEqual(TEXT("More recently set value is kept"), OutURL, FString(TEXT("https://example.com/v2.m4s")));
	Cache->GetRecentResponseHeaders(OutURL, OutHeaders, EType::Document, 0);
	TestEqual(TEXT("Document entry is not affected"), OutURL, FString(TEXT("https://example.com/a.mpd")));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraCMCDDisabledLeavesRequest, "Media.Electra.Contract.CMCD.DisabledHandlerLeavesRequestUntouched",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FElectraCMCDDisabledLeavesRequest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	// A configuration that cannot be used must switch CMCD off for the session, and a switched-off handler must not
	// add any query argument or header to a request.
	struct FCase
	{
		const TCHAR* Name;
		const TCHAR* ContentID;
		const TCHAR* SessionID;
		const TCHAR* Config;
		bool bSetFormat;
	};
	const FCase Cases[] =
	{
		{ TEXT("truncated JSON"), TEXT("content-1"), TEXT("session-1"), TEXT("{\"version\":1,"), true },
		{ TEXT("no content or session ID"), TEXT(""), TEXT(""), TEXT("{}"), true },
		{ TEXT("streaming format never set"), TEXT("content-1"), TEXT("session-1"), TEXT("{}"), false },
	};
	for (const FCase& Case : Cases)
	{
		FSteeringSessionServices Session;
		FCMCDHandler Handler(&Session);
		Handler.Initialize(Case.ContentID, Case.SessionID, Case.Config);
		if (Case.bSetFormat)
		{
			Handler.SetStreamingFormat(FCMCDHandler::EStreamingFormat::DASH);
		}
		TestFalse(FString::Printf(TEXT("%s: handler is disabled"), Case.Name), Handler.IsEnabled());

		const FString OriginalURL(TEXT("https://cdn.example.com/v/seg-1.m4s?token=abc"));
		FString URL(OriginalURL);
		TArray<HTTP::FHTTPHeader> Headers;
		Headers.Emplace(MakeSteeringHeader(TEXT("X-Keep"), TEXT("1")));
		FCMCDHandler::FRequestObjectInfo ObjectInfo;
		ObjectInfo.MediaStreamType = EStreamType::Video;
		ObjectInfo.EncodedBitrate = 2000000;
		ObjectInfo.ObjectDuration = 2000;
		Handler.SetupRequestObject(FCMCDHandler::ERequestType::Segment, FCMCDHandler::EObjectType::VideoOnly, URL, Headers, TEXT("cdn-a"), ObjectInfo);
		TestEqual(FString::Printf(TEXT("%s: URL unchanged"), Case.Name), URL, OriginalURL);
		TestTrue(FString::Printf(TEXT("%s: headers unchanged"), Case.Name), Headers.Num() == 1 && Headers[0].Header == TEXT("X-Keep"));
		Handler.PeriodicHandle();
	}
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
