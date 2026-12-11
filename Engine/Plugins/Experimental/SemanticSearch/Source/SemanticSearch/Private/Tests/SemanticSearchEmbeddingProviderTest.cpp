// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/StringConv.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "DerivedDataRequestOwner.h"
#include "DerivedDataRequestTypes.h"
#include "Dom/JsonObject.h"
#include "EmbeddingProviders/FabEmbeddingProvider.h"
#include "EmbeddingProviders/LociEmbeddingProvider.h"
#include "EmbeddingProviders/OpenAIEmbeddingProvider.h"
#include "EmbeddingProviders/SemanticHttpUtils.h"
#include "HttpModule.h"
#include "HttpRequestAdapter.h"
#include "HybridSearchIndex.h"
#include "ISemanticSearchModule.h"
#include "Interfaces/IEmbeddingProvider.h"
#include "Interfaces/IHttpBase.h"
#include "Interfaces/IHttpRequest.h"
#include "Interfaces/IHttpResponse.h"
#include "Logging/LogVerbosity.h"
#include "Misc/Optional.h"
#include "Misc/ScopeExit.h"
#include "SemanticSearchModule.h"
#include "Settings/SemanticSearchSettings.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "Tests/SemanticSearchTestUtils.h"
#include "UObject/UObjectGlobals.h"

#include <atomic>

namespace UE::SemanticSearch::Private::Tests
{

/** Discard port on the loopback address. Requests that a provider test builds by mistake never leave the machine. */
static const TCHAR* const GEmbeddingProviderTestLoopbackUrl = TEXT("http://127.0.0.1:9");

/** Largest image FFabEmbeddingProvider sends for captioning (GFabMaxImageBytes in FabEmbeddingProvider.cpp). */
static constexpr int32 GEmbeddingProviderTestFabMaxImageBytes = 1024 * 1024;

/** A canned HTTP response, so a test can feed status codes, headers and bodies to the provider HTTP layer. */
class FEmbeddingProviderTestHttpResponse : public IHttpResponse
{
public:
	FEmbeddingProviderTestHttpResponse(int32 InResponseCode, FString InBody, TMap<FString, FString> InHeaders = {})
		: ResponseCode(InResponseCode)
		, Body(MoveTemp(InBody))
		, Headers(MoveTemp(InHeaders))
	{
		const FTCHARToUTF8 Utf8(*Body);
		Content.Append(reinterpret_cast<const uint8*>(Utf8.Get()), Utf8.Length());
	}

	virtual const FString& GetURL() const override
	{
		return URL;
	}

	virtual const FString& GetEffectiveURL() const override
	{
		return URL;
	}

	virtual EHttpRequestStatus::Type GetStatus() const override
	{
		return EHttpRequestStatus::Succeeded;
	}

	virtual EHttpFailureReason GetFailureReason() const override
	{
		return EHttpFailureReason::None;
	}

	virtual FString GetURLParameter(const FString& ParameterName) const override
	{
		return FString();
	}

	virtual FString GetHeader(const FString& HeaderName) const override
	{
		const FString* Value = Headers.Find(HeaderName);
		return Value ? *Value : FString();
	}

	virtual TArray<FString> GetAllHeaders() const override
	{
		TArray<FString> AllHeaders;
		for (const TPair<FString, FString>& Header : Headers)
		{
			AllHeaders.Add(FString::Printf(TEXT("%s: %s"), *Header.Key, *Header.Value));
		}
		return AllHeaders;
	}

	virtual FString GetContentType() const override
	{
		return TEXT("application/json");
	}

	virtual uint64 GetContentLength() const override
	{
		return static_cast<uint64>(Content.Num());
	}

	virtual const TArray<uint8>& GetContent() const override
	{
		return Content;
	}

	virtual TArray<uint8> TakeContent() override
	{
		return MoveTemp(Content);
	}

	virtual int32 GetResponseCode() const override
	{
		return ResponseCode;
	}

	virtual FString GetContentAsString() const override
	{
		return Body;
	}

	virtual FUtf8StringView GetContentAsUtf8StringView() const override
	{
		return FUtf8StringView(reinterpret_cast<const UTF8CHAR*>(Content.GetData()), Content.Num());
	}

private:
	int32 ResponseCode = 0;
	FString Body;
	TMap<FString, FString> Headers;
	TArray<uint8> Content;
	FString URL;
};

/** Completes a send right away with its canned response, or as a failed connection when it has none. Never touches the network. */
class FEmbeddingProviderTestHttpRequest : public FHttpRequestAdapterBase
{
public:
	explicit FEmbeddingProviderTestHttpRequest(FHttpResponsePtr InResponse)
		: FHttpRequestAdapterBase(FHttpModule::Get().CreateRequest())
		, Response(MoveTemp(InResponse))
	{
	}

	virtual bool ProcessRequest() override
	{
		++StartCount;
		OnProcessRequestComplete().ExecuteIfBound(AsShared(), Response, Response.IsValid());
		return true;
	}

	virtual void CancelRequest() override
	{
	}

	int32 StartCount = 0;

private:
	FHttpResponsePtr Response;
};

/** What one request through DispatchHttpJsonRequest produced. */
struct FEmbeddingProviderTestHttpOutcome
{
	int32 CompletionCount = 0;
	int32 ParseCount = 0;
	int32 StartCount = 0;
	int32 InFlightCountAfter = 0;
	FEmbeddingResponse Response;
};

/**
 * Sends one interactive embedding request whose HTTP answer is Response (null for a failed connection), through the
 * same HTTP layer the OpenAI and Fab providers use. The body parser reads "model" into ModelVersion, and reports the
 * "parser_error" string, if any, without a failure reason, as a provider's body parser does for an unexpected body.
 */
static FEmbeddingProviderTestHttpOutcome DispatchEmbeddingProviderTestResponse(FHttpResponsePtr Response)
{
	const TSharedRef<FEmbeddingProviderTestHttpOutcome> Outcome = MakeShared<FEmbeddingProviderTestHttpOutcome>();
	const TSharedRef<FThrottledRequestQueue> Queue = MakeShared<FThrottledRequestQueue>();
	const TSharedRef<FEmbeddingProviderTestHttpRequest> Http = MakeShared<FEmbeddingProviderTestHttpRequest>(MoveTemp(Response));
	DispatchHttpJsonRequest<FEmbeddingResponse>(Http, Queue, nullptr,
		[Outcome](FEmbeddingResponse&& Completed)
		{
			++Outcome->CompletionCount;
			Outcome->Response = MoveTemp(Completed);
		},
		[Outcome](const TSharedRef<FJsonObject>& Json, FEmbeddingResponse& Parsed)
		{
			++Outcome->ParseCount;
			Json->TryGetStringField(TEXT("model"), Parsed.ModelVersion);
			FString ParserError;
			if (Json->TryGetStringField(TEXT("parser_error"), ParserError))
			{
				Parsed.ErrorMessage = MoveTemp(ParserError);
			}
		});
	Outcome->StartCount = Http->StartCount;
	Outcome->InFlightCountAfter = Queue->InFlightCount;
	return *Outcome;
}

static FHttpResponsePtr MakeEmbeddingProviderTestResponse(int32 ResponseCode, const TCHAR* Body, TMap<FString, FString> Headers = {})
{
	return MakeShared<FEmbeddingProviderTestHttpResponse>(ResponseCode, FString(Body), MoveTemp(Headers));
}

/**
 * Keeps the feature enabled for the scope, with startup auto-indexing off so enabling it cannot start indexing. The
 * feature is on by default, so this normally changes nothing. Restores both on destruction.
 */
class FEmbeddingProviderTestEnvironment : public FNoncopyable
{
public:
	FEmbeddingProviderTestEnvironment()
		: AutoIndexCached(GetMutableDefault<USemanticSearchSettings>()->bAutoIndexCachedOnStartup, false)
		, AutoIndexUncached(GetMutableDefault<USemanticSearchSettings>()->bAutoIndexUncachedOnStartup, false)
		, Enabled(TEXT("SemanticSearch.Enabled"), TEXT("1"))
	{
	}

	/**
	 * True when provider requests can run: the feature is enabled and no rate limit is recorded. A test that records a
	 * rate limit lifts it at the end, so it must not start while an earlier limit is active.
	 */
	bool IsReady(FAutomationTestBase& Test) const
	{
		if (!Test.TestTrue(TEXT("The semantic search feature CVar is registered"), Enabled.IsValid())
			|| !Test.TestTrue(TEXT("The semantic search feature is enabled for the test"), ISemanticSearchModule::IsEnabled()))
		{
			return false;
		}
		if (ISemanticSearchModule::GetRateLimitRemainingSeconds() > 0.0)
		{
			Test.AddInfo(TEXT("Skipped: a rate limit recorded before this test is still active, and the test must not lift it."));
			return false;
		}
		return true;
	}

private:
	TGuardValue<bool> AutoIndexCached;
	TGuardValue<bool> AutoIndexUncached;
	FScopedConsoleVariable Enabled;
};

/**
 * An OpenAI provider whose endpoints are the loopback discard port and whose API keys are empty, so no request can
 * reach a service or carry a secret. With bHoldAllRequests, its queues have no request slot, so every request that
 * passes the feature and rate-limit checks waits in a queue until it is canceled. Settings are restored on return.
 */
static TUniquePtr<FOpenAIEmbeddingProvider> CreateEmbeddingProviderTestOpenAI(bool bHoldAllRequests)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const TGuardValue<FString> CaptioningUrl(Settings->CaptioningBaseUrl, FString(GEmbeddingProviderTestLoopbackUrl));
	const TGuardValue<FString> EmbeddingUrl(Settings->EmbeddingBaseUrl, FString(GEmbeddingProviderTestLoopbackUrl));
	const TGuardValue<FString> CaptioningKey(Settings->CaptioningApiKey, FString());
	const TGuardValue<FString> EmbeddingKey(Settings->EmbeddingApiKey, FString());
	const TGuardValue<int32> CaptionSlots(Settings->MaxConcurrentCaptionRequests, bHoldAllRequests ? 0 : Settings->MaxConcurrentCaptionRequests);
	const TGuardValue<int32> EmbedSlots(Settings->MaxConcurrentEmbedRequests, bHoldAllRequests ? 0 : Settings->MaxConcurrentEmbedRequests);
	return MakeUnique<FOpenAIEmbeddingProvider>();
}

/** A Fab provider. With bHoldAllRequests, its queues have no request slot, like CreateEmbeddingProviderTestOpenAI. */
static TUniquePtr<FFabEmbeddingProvider> CreateEmbeddingProviderTestFab(bool bHoldAllRequests)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const TGuardValue<int32> CaptionSlots(Settings->MaxConcurrentCaptionRequests, bHoldAllRequests ? 0 : Settings->MaxConcurrentCaptionRequests);
	const TGuardValue<int32> EmbedSlots(Settings->MaxConcurrentEmbedRequests, bHoldAllRequests ? 0 : Settings->MaxConcurrentEmbedRequests);
	return MakeUnique<FFabEmbeddingProvider>();
}

/** A caption request with one media payload of the given type and size. */
static FCaptionRequest MakeEmbeddingProviderTestCaptionRequest(const TCHAR* MimeType, int32 NumBytes)
{
	FCaptionRequest Request;
	Request.AssetPath = TEXT("/Game/EmbeddingProviderTest/Asset.Asset");
	Request.AssetType = TEXT("StaticMesh");
	FAssetMedia& Media = Request.AssetMedia.AddDefaulted_GetRef();
	Media.MimeType = MimeType;
	Media.Data.SetNumZeroed(NumBytes);
	return Request;
}

/** Requests an embedding and returns where its response lands. Set right away when the provider completes inline. */
static TSharedRef<TOptional<FEmbeddingResponse>> RequestEmbeddingProviderTestEmbedding(IEmbeddingProvider& Provider, DerivedData::FRequestOwner* Owner)
{
	const TSharedRef<TOptional<FEmbeddingResponse>> Result = MakeShared<TOptional<FEmbeddingResponse>>();
	Provider.GenerateEmbeddingAsync(TEXT("embedding provider test"),
		[Result](FEmbeddingResponse&& Response)
		{
			Result->Emplace(MoveTemp(Response));
		}, Owner);
	return Result;
}

/** Requests a caption and returns where its response lands. Set right away when the provider completes inline. */
static TSharedRef<TOptional<FCaptionResponse>> RequestEmbeddingProviderTestCaption(IEmbeddingProvider& Provider, FCaptionRequest&& Request,
	DerivedData::FRequestOwner* Owner)
{
	const TSharedRef<TOptional<FCaptionResponse>> Result = MakeShared<TOptional<FCaptionResponse>>();
	Provider.GenerateCaptionAsync(MoveTemp(Request),
		[Result](FCaptionResponse&& Response)
		{
			Result->Emplace(MoveTemp(Response));
		}, Owner);
	return Result;
}

/** Counts completions of requests that may complete on any thread. */
struct FEmbeddingProviderTestCompletions
{
	std::atomic<int32> Completed{0};
	std::atomic<int32> Canceled{0};
	std::atomic<int32> Failed{0};
	std::atomic<int32> RateLimited{0};

	void Record(const FString& ErrorMessage, EAssetIndexFailureReason FailureReason, bool bRateLimited)
	{
		++Completed;
		if (ErrorMessage == TEXT("Request canceled"))
		{
			++Canceled;
		}
		if (FailureReason != EAssetIndexFailureReason::None)
		{
			++Failed;
		}
		if (bRateLimited)
		{
			++RateLimited;
		}
	}
};

/**
 * Queues two embedding requests and one caption request on a provider whose queues have no request slot, then checks
 * that CancelAllPendingRequests completes each of them exactly once, as canceled rather than failed.
 */
static void TestEmbeddingProviderCancelAllPendingRequests(FAutomationTestBase& Test, IEmbeddingProvider& Provider)
{
	const TSharedRef<FEmbeddingProviderTestCompletions> Completions = MakeShared<FEmbeddingProviderTestCompletions>();
	DerivedData::FRequestOwner Owner(DerivedData::EPriority::Normal);
	// Runs first on any exit, so no queued request outlives the owner or the provider.
	ON_SCOPE_EXIT
	{
		Provider.CancelAllPendingRequests();
		Owner.Wait();
	};

	{
		// An owner only begins a request after its first one while a barrier is in scope. Released before Owner.Wait(),
		// which also waits for open barriers.
		const DerivedData::FRequestBarrier Barrier(Owner);
		for (int32 Index = 0; Index < 2; ++Index)
		{
			Provider.GenerateEmbeddingAsync(TEXT("embedding provider test"),
				[Completions](FEmbeddingResponse&& Response)
				{
					Completions->Record(Response.ErrorMessage, Response.FailureReason, Response.bRateLimited);
				}, &Owner);
		}
		Provider.GenerateCaptionAsync(MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), 16),
			[Completions](FCaptionResponse&& Response)
			{
				Completions->Record(Response.ErrorMessage, Response.FailureReason, Response.bRateLimited);
			}, &Owner);
	}

	Test.TestEqual(TEXT("Requests wait in the queue while no request slot is free"), Completions->Completed.load(), 0);
	Test.TestFalse(TEXT("The queued requests are still outstanding"), Owner.Poll());

	Provider.CancelAllPendingRequests();
	Owner.Wait();
	Test.TestEqual(TEXT("Canceling completes every queued caption and embedding request"), Completions->Completed.load(), 3);
	Test.TestEqual(TEXT("Every queued request completes as canceled"), Completions->Canceled.load(), 3);
	Test.TestEqual(TEXT("Canceled requests are not asset failures"), Completions->Failed.load(), 0);
	Test.TestEqual(TEXT("Canceled requests are not rate limited"), Completions->RateLimited.load(), 0);

	Provider.CancelAllPendingRequests();
	Owner.Wait();
	Test.TestEqual(TEXT("Canceling again completes no request a second time"), Completions->Completed.load(), 3);
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAIConfigHashTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.ConfigHash",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAIConfigHashTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const TGuardValue<FString> Model(Settings->EmbeddingModel, FString(TEXT("embedding-provider-test-model-a")));
	const TGuardValue<int32> Dimension(Settings->EmbeddingDimension, 256);

	const FOpenAIEmbeddingProvider Provider;
	const uint32 Hash = Provider.GetConfigHash();
	TestTrue(TEXT("Two providers with the same settings report the same configuration hash"),
		FOpenAIEmbeddingProvider().GetConfigHash() == Hash);

	{
		const TGuardValue<FString> OtherModel(Settings->EmbeddingModel, FString(TEXT("embedding-provider-test-model-b")));
		TestTrue(TEXT("Another embedding model changes the configuration hash"), FOpenAIEmbeddingProvider().GetConfigHash() != Hash);
		TestTrue(TEXT("A provider keeps the hash of the settings it was created with"), Provider.GetConfigHash() == Hash);
	}
	{
		const TGuardValue<int32> OtherDimension(Settings->EmbeddingDimension, 128);
		TestTrue(TEXT("Another embedding dimension changes the configuration hash"), FOpenAIEmbeddingProvider().GetConfigHash() != Hash);
		TestTrue(TEXT("A provider keeps the hash of the dimension it was created with"), Provider.GetConfigHash() == Hash);
	}
	{
		const TGuardValue<FString> CaptioningKey(Settings->CaptioningApiKey, FString(TEXT("embedding-provider-test-key")));
		const TGuardValue<FString> EmbeddingKey(Settings->EmbeddingApiKey, FString(TEXT("embedding-provider-test-key")));
		TestTrue(TEXT("API keys do not change the configuration hash"), FOpenAIEmbeddingProvider().GetConfigHash() == Hash);
	}
	{
		const TGuardValue<FString> EmbeddingUrl(Settings->EmbeddingBaseUrl, FString(TEXT("http://127.0.0.1:9/embedding-provider-test")));
		TestTrue(TEXT("The embedding server URL does not change the configuration hash"), FOpenAIEmbeddingProvider().GetConfigHash() == Hash);
	}
	{
		// Fab serves the same model name and dimension; each provider salts its hash so cached embeddings never mix.
		const TGuardValue<FString> FabModel(Settings->EmbeddingModel, FString(TEXT("text-embedding-3-small")));
		const TGuardValue<int32> FabDimension(Settings->EmbeddingDimension, 512);
		const FFabEmbeddingProvider Fab;
		const FOpenAIEmbeddingProvider SameModel;
		if (TestEqual(TEXT("The OpenAI provider is set up like the Fab provider"), SameModel.GetEmbeddingDimension(), Fab.GetEmbeddingDimension()))
		{
			TestTrue(TEXT("OpenAI and Fab report different hashes for the same embedding model and dimension"),
				SameModel.GetConfigHash() != Fab.GetConfigHash());
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAIDimensionTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.EmbeddingDimension",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAIDimensionTest::RunTest(const FString& Parameters)
{
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	TUniquePtr<FOpenAIEmbeddingProvider> Small;
	{
		const TGuardValue<int32> Dimension(Settings->EmbeddingDimension, 64);
		Small = MakeUnique<FOpenAIEmbeddingProvider>();
		TestEqual(TEXT("The embedding dimension follows the settings"), Small->GetEmbeddingDimension(), 64);
	}
	{
		const TGuardValue<int32> Dimension(Settings->EmbeddingDimension, 1536);
		TestEqual(TEXT("A provider created after a settings change reports the new dimension"), FOpenAIEmbeddingProvider().GetEmbeddingDimension(), 1536);
		TestEqual(TEXT("A provider keeps the dimension it was created with"), Small->GetEmbeddingDimension(), 64);
	}
	return true;
}

/**
 * Answers requests whose URL contains UrlPattern with HTTP 200 and Body through http.UrlPatternsToMockResponse, then
 * requests one embedding, so the provider's own body parser runs without a network. Body must not contain spaces.
 */
static TOptional<FEmbeddingResponse> RequestEmbeddingProviderTestMockedEmbedding(IEmbeddingProvider& Provider,
	FScopedConsoleVariable& MockResponses, const TCHAR* UrlPattern, const TCHAR* Body)
{
	MockResponses.Set(*FString::Printf(TEXT("%s->200++%s"), UrlPattern, Body));
	DerivedData::FRequestOwner Owner(DerivedData::EPriority::Normal);
	const TSharedRef<TOptional<FEmbeddingResponse>> Result = RequestEmbeddingProviderTestEmbedding(Provider, &Owner);
	Owner.Wait();
	return *Result;
}

/** Like RequestEmbeddingProviderTestMockedEmbedding, for a caption of one small PNG. */
static TOptional<FCaptionResponse> RequestEmbeddingProviderTestMockedCaption(IEmbeddingProvider& Provider,
	FScopedConsoleVariable& MockResponses, const TCHAR* UrlPattern, const TCHAR* Body)
{
	MockResponses.Set(*FString::Printf(TEXT("%s->200++%s"), UrlPattern, Body));
	DerivedData::FRequestOwner Owner(DerivedData::EPriority::Normal);
	const TSharedRef<TOptional<FCaptionResponse>> Result = RequestEmbeddingProviderTestCaption(Provider,
		MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), 16), &Owner);
	Owner.Wait();
	return *Result;
}

/** A response body that a provider's body parser rejects, and the message it reports. */
struct FEmbeddingProviderTestRejectedBody
{
	const TCHAR* Body;
	const TCHAR* ExpectedError;
};

/** Checks that a mocked response that the body parser rejected is a provider failure with ExpectedError and no data. */
static void TestEmbeddingProviderRejectedEmbedding(FAutomationTestBase& Test, const TOptional<FEmbeddingResponse>& Response,
	const FEmbeddingProviderTestRejectedBody& Case)
{
	if (Test.TestTrue(FString::Printf(TEXT("The embedding for body %s completes"), Case.Body), Response.IsSet()))
	{
		Test.TestEqual(FString::Printf(TEXT("Body %s reports the parser's message"), Case.Body), Response->ErrorMessage, FString(Case.ExpectedError));
		Test.TestTrue(FString::Printf(TEXT("Body %s is a retryable provider failure"), Case.Body), Response->FailureReason == EAssetIndexFailureReason::Provider);
		Test.TestFalse(FString::Printf(TEXT("Body %s is not a rate limit"), Case.Body), Response->bRateLimited);
		Test.TestTrue(FString::Printf(TEXT("Body %s returns no vector"), Case.Body), Response->Embedding.IsEmpty());
	}
}

/** Like TestEmbeddingProviderRejectedEmbedding, for a caption. */
static void TestEmbeddingProviderRejectedCaption(FAutomationTestBase& Test, const TOptional<FCaptionResponse>& Response,
	const FEmbeddingProviderTestRejectedBody& Case)
{
	if (Test.TestTrue(FString::Printf(TEXT("The caption for body %s completes"), Case.Body), Response.IsSet()))
	{
		Test.TestEqual(FString::Printf(TEXT("Body %s reports the parser's message"), Case.Body), Response->ErrorMessage, FString(Case.ExpectedError));
		Test.TestTrue(FString::Printf(TEXT("Body %s is a retryable provider failure"), Case.Body), Response->FailureReason == EAssetIndexFailureReason::Provider);
		Test.TestFalse(FString::Printf(TEXT("Body %s is not a rate limit"), Case.Body), Response->bRateLimited);
		Test.TestTrue(FString::Printf(TEXT("Body %s returns no caption"), Case.Body), Response->Caption.IsEmpty() && Response->Keywords.IsEmpty());
	}
}

/**
 * A provider for the Loci API, which Fab also serves, with 2-dimensional embeddings and endpoints on the loopback
 * discard port, so a test can run the shared body parsers without the Restricted config or a Fab backend URL.
 */
static TUniquePtr<FLociEmbeddingProvider> CreateEmbeddingProviderTestLoci()
{
	FLociEmbeddingConfig Config;
	Config.EmbedURL = FString::Printf(TEXT("%s/embed"), GEmbeddingProviderTestLoopbackUrl);
	Config.CaptionURL = FString::Printf(TEXT("%s/caption"), GEmbeddingProviderTestLoopbackUrl);
	Config.EmbeddingDimension = 2;
	return MakeUnique<FLociEmbeddingProvider>(MoveTemp(Config));
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAIEmbeddingLengthTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.EmbeddingLength",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAIEmbeddingLengthTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	FScopedConsoleVariable MockResponses(TEXT("http.UrlPatternsToMockResponse"), TEXT(""));
	if (!TestTrue(TEXT("The HTTP mock response CVar is registered"), MockResponses.IsValid()))
	{
		return false;
	}

	TUniquePtr<FOpenAIEmbeddingProvider> Provider;
	{
		const TGuardValue<int32> Dimension(GetMutableDefault<USemanticSearchSettings>()->EmbeddingDimension, 2);
		Provider = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ false);
	}

	const TOptional<FEmbeddingResponse> Expected = RequestEmbeddingProviderTestMockedEmbedding(*Provider, MockResponses, TEXT("127.0.0.1:9/embeddings"),
		TEXT("{\"model\":\"embedding-provider-test-model\",\"data\":[{\"embedding\":[0.5,0.25]}]}"));
	if (TestTrue(TEXT("An embedding of the configured length completes"), Expected.IsSet()))
	{
		TestEqual(TEXT("An embedding of the configured length reports no error"), Expected->ErrorMessage, FString());
		TestTrue(TEXT("An embedding of the configured length is not a failure"), Expected->FailureReason == EAssetIndexFailureReason::None);
		TestTrue(TEXT("An embedding of the configured length keeps its values"), Expected->Embedding == TArray<float>{0.5f, 0.25f});
		TestEqual(TEXT("The embedding reports the model that made it"), Expected->ModelVersion, FString(TEXT("embedding-provider-test-model")));
	}

	const TOptional<FEmbeddingResponse> WrongLength = RequestEmbeddingProviderTestMockedEmbedding(*Provider, MockResponses, TEXT("127.0.0.1:9/embeddings"),
		TEXT("{\"model\":\"embedding-provider-test-model\",\"data\":[{\"embedding\":[0.5,0.25,0.125]}]}"));
	if (TestTrue(TEXT("An embedding of the wrong length completes"), WrongLength.IsSet()))
	{
		TestEqual(TEXT("An embedding of the wrong length names both lengths"), WrongLength->ErrorMessage, FString(TEXT("Embedding has 3 values, expected 2")));
		TestTrue(TEXT("An embedding of the wrong length is a retryable provider failure"), WrongLength->FailureReason == EAssetIndexFailureReason::Provider);
		TestFalse(TEXT("An embedding of the wrong length is not a rate limit"), WrongLength->bRateLimited);
		TestTrue(TEXT("An embedding of the wrong length returns no vector"), WrongLength->Embedding.IsEmpty());
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAIEmbeddingBodyTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.EmbeddingBodyErrors",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAIEmbeddingBodyTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	FScopedConsoleVariable MockResponses(TEXT("http.UrlPatternsToMockResponse"), TEXT(""));
	if (!TestTrue(TEXT("The HTTP mock response CVar is registered"), MockResponses.IsValid()))
	{
		return false;
	}

	TUniquePtr<FOpenAIEmbeddingProvider> Provider;
	{
		const TGuardValue<int32> Dimension(GetMutableDefault<USemanticSearchSettings>()->EmbeddingDimension, 2);
		Provider = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ false);
	}

	const FEmbeddingProviderTestRejectedBody Cases[] = {
		{ TEXT("{\"model\":\"embedding-provider-test-model\"}"), TEXT("Missing 'data' in embeddings response") },
		{ TEXT("{\"data\":[]}"), TEXT("Missing 'data' in embeddings response") },
		{ TEXT("{\"data\":[{\"index\":0}]}"), TEXT("Missing 'embedding' in data[0]") },
		{ TEXT("{\"data\":[{\"embedding\":[0.5,\"x\"]}]}"), TEXT("Invalid value in embedding array") },
	};
	for (const FEmbeddingProviderTestRejectedBody& Case : Cases)
	{
		TestEmbeddingProviderRejectedEmbedding(*this,
			RequestEmbeddingProviderTestMockedEmbedding(*Provider, MockResponses, TEXT("127.0.0.1:9/embeddings"), Case.Body), Case);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAICaptionBodyTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.CaptionBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAICaptionBodyTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	FScopedConsoleVariable MockResponses(TEXT("http.UrlPatternsToMockResponse"), TEXT(""));
	if (!TestTrue(TEXT("The HTTP mock response CVar is registered"), MockResponses.IsValid()))
	{
		return false;
	}
	const TUniquePtr<FOpenAIEmbeddingProvider> Provider = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ false);
	const TCHAR* const UrlPattern = TEXT("127.0.0.1:9/chat/completions");

	// The message content is the structured JSON the request's response_format asks for, as a string.
	const TOptional<FCaptionResponse> Parsed = RequestEmbeddingProviderTestMockedCaption(*Provider, MockResponses, UrlPattern,
		TEXT(R"({"choices":[{"finish_reason":"stop","message":{"content":"{\"caption\":\"A_grey_cube\",\"tags\":[\"cube\",\"grey\"]}"}}]})"));
	if (TestTrue(TEXT("A structured caption completes"), Parsed.IsSet()))
	{
		TestEqual(TEXT("A structured caption reports no error"), Parsed->ErrorMessage, FString());
		TestTrue(TEXT("A structured caption is not a failure"), Parsed->FailureReason == EAssetIndexFailureReason::None);
		TestEqual(TEXT("The caption comes from the content's 'caption'"), Parsed->Caption, FString(TEXT("A_grey_cube")));
		TestTrue(TEXT("The keywords come from the content's 'tags'"), Parsed->Keywords == TArray<FString>{TEXT("cube"), TEXT("grey")});
	}

	const FEmbeddingProviderTestRejectedBody Cases[] = {
		{ TEXT("{\"choices\":[]}"), TEXT("Missing 'choices' in response") },
		{ TEXT(R"({"choices":[{"finish_reason":"length","message":{"content":"{\"caption\":\"A_grey\"}"}}]})"), TEXT("Non-stop finish_reason: length") },
		{ TEXT("{\"choices\":[{\"finish_reason\":\"stop\"}]}"), TEXT("Missing 'message' in choice") },
		{ TEXT("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"\",\"refusal\":\"no_thanks\"}}]}"), TEXT("Model refused: no_thanks") },
		{ TEXT("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"\"}}]}"), TEXT("Empty 'content' in message") },
		{ TEXT("{\"choices\":[{\"finish_reason\":\"stop\",\"message\":{\"content\":\"not_json\"}}]}"), TEXT("Failed to parse structured content: not_json") },
	};
	for (const FEmbeddingProviderTestRejectedBody& Case : Cases)
	{
		TestEmbeddingProviderRejectedCaption(*this, RequestEmbeddingProviderTestMockedCaption(*Provider, MockResponses, UrlPattern, Case.Body), Case);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderLociEmbeddingBodyTest,
	"System.SemanticSearch.EmbeddingProvider.Loci.EmbeddingBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderLociEmbeddingBodyTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	FScopedConsoleVariable MockResponses(TEXT("http.UrlPatternsToMockResponse"), TEXT(""));
	if (!TestTrue(TEXT("The HTTP mock response CVar is registered"), MockResponses.IsValid()))
	{
		return false;
	}
	const TUniquePtr<FLociEmbeddingProvider> Provider = CreateEmbeddingProviderTestLoci();
	const TCHAR* const UrlPattern = TEXT("127.0.0.1:9/embed");

	const TOptional<FEmbeddingResponse> Parsed = RequestEmbeddingProviderTestMockedEmbedding(*Provider, MockResponses, UrlPattern,
		TEXT("{\"embedding\":[0.5,0.25],\"metadata\":{\"model_name\":\"embedding-provider-test-model\"}}"));
	if (TestTrue(TEXT("An embedding of the configured length completes"), Parsed.IsSet()))
	{
		TestEqual(TEXT("An embedding of the configured length reports no error"), Parsed->ErrorMessage, FString());
		TestTrue(TEXT("An embedding of the configured length is not a failure"), Parsed->FailureReason == EAssetIndexFailureReason::None);
		TestTrue(TEXT("The vector comes from 'embedding'"), Parsed->Embedding == TArray<float>{0.5f, 0.25f});
		TestEqual(TEXT("The model comes from 'metadata.model_name'"), Parsed->ModelVersion, FString(TEXT("embedding-provider-test-model")));
	}

	const FEmbeddingProviderTestRejectedBody Cases[] = {
		{ TEXT("{\"embedding\":[0.5,0.25,0.125]}"), TEXT("Embedding has 3 values, expected 2") },
		{ TEXT("{\"metadata\":{}}"), TEXT("Missing 'embedding' in response") },
		{ TEXT("{\"embedding\":[0.5,\"x\"]}"), TEXT("Invalid value in embedding array") },
	};
	for (const FEmbeddingProviderTestRejectedBody& Case : Cases)
	{
		TestEmbeddingProviderRejectedEmbedding(*this, RequestEmbeddingProviderTestMockedEmbedding(*Provider, MockResponses, UrlPattern, Case.Body), Case);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderLociCaptionBodyTest,
	"System.SemanticSearch.EmbeddingProvider.Loci.CaptionBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderLociCaptionBodyTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	FScopedConsoleVariable MockResponses(TEXT("http.UrlPatternsToMockResponse"), TEXT(""));
	if (!TestTrue(TEXT("The HTTP mock response CVar is registered"), MockResponses.IsValid()))
	{
		return false;
	}
	const TUniquePtr<FLociEmbeddingProvider> Provider = CreateEmbeddingProviderTestLoci();
	const TCHAR* const UrlPattern = TEXT("127.0.0.1:9/caption");

	const TOptional<FCaptionResponse> Parsed = RequestEmbeddingProviderTestMockedCaption(*Provider, MockResponses, UrlPattern,
		TEXT("{\"caption\":\"A_grey_cube\",\"tags\":[\"cube\",\"grey\"]}"));
	if (TestTrue(TEXT("A caption with tags completes"), Parsed.IsSet()))
	{
		TestEqual(TEXT("A caption with tags reports no error"), Parsed->ErrorMessage, FString());
		TestTrue(TEXT("A caption with tags is not a failure"), Parsed->FailureReason == EAssetIndexFailureReason::None);
		TestEqual(TEXT("The caption comes from 'caption'"), Parsed->Caption, FString(TEXT("A_grey_cube")));
		TestTrue(TEXT("The keywords come from 'tags'"), Parsed->Keywords == TArray<FString>{TEXT("cube"), TEXT("grey")});
	}

	const TOptional<FCaptionResponse> TagsOnly = RequestEmbeddingProviderTestMockedCaption(*Provider, MockResponses, UrlPattern,
		TEXT("{\"caption\":\"\",\"tags\":[\"cube\"]}"));
	if (TestTrue(TEXT("An empty caption with tags completes"), TagsOnly.IsSet()))
	{
		TestTrue(TEXT("An empty caption with tags is not a failure"), TagsOnly->ErrorMessage.IsEmpty()
			&& TagsOnly->FailureReason == EAssetIndexFailureReason::None);
		TestTrue(TEXT("An empty caption keeps its tags"), TagsOnly->Keywords == TArray<FString>{TEXT("cube")});
	}

	const FEmbeddingProviderTestRejectedBody Cases[] = {
		{ TEXT("{\"tags\":[\"cube\"]}"), TEXT("Missing 'caption' in response") },
		{ TEXT("{\"caption\":\"\",\"tags\":[]}"), TEXT("Empty caption and tags (possible content filter hit)") },
	};
	for (const FEmbeddingProviderTestRejectedBody& Case : Cases)
	{
		TestEmbeddingProviderRejectedCaption(*this, RequestEmbeddingProviderTestMockedCaption(*Provider, MockResponses, UrlPattern, Case.Body), Case);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderFabConfigTest,
	"System.SemanticSearch.EmbeddingProvider.Fab.Config",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderFabConfigTest::RunTest(const FString& Parameters)
{
	const FFabEmbeddingProvider Provider;
	const uint32 Hash = Provider.GetConfigHash();
	const int32 Dimension = Provider.GetEmbeddingDimension();
	TestTrue(TEXT("Fab reports a usable embedding dimension"), Dimension > 0);
	TestTrue(TEXT("Two Fab providers report the same configuration hash"), FFabEmbeddingProvider().GetConfigHash() == Hash);

	// Fab's model is fixed by the service, so the OpenAI-compatible settings never change it.
	USemanticSearchSettings* Settings = GetMutableDefault<USemanticSearchSettings>();
	const TGuardValue<FString> Model(Settings->EmbeddingModel, FString(TEXT("embedding-provider-test-model-a")));
	const TGuardValue<int32> OtherDimension(Settings->EmbeddingDimension, Dimension + 64);
	const FFabEmbeddingProvider AfterSettingsChange;
	TestTrue(TEXT("The embedding model setting does not change the Fab hash"), AfterSettingsChange.GetConfigHash() == Hash);
	TestEqual(TEXT("The embedding dimension setting does not change the Fab dimension"), AfterSettingsChange.GetEmbeddingDimension(), Dimension);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderFabOversizedImageTest,
	"System.SemanticSearch.EmbeddingProvider.Fab.OversizedImage",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderFabOversizedImageTest::RunTest(const FString& Parameters)
{
	const TUniquePtr<FFabEmbeddingProvider> Provider = CreateEmbeddingProviderTestFab(/*bHoldAllRequests*/ true);

	const TSharedRef<TOptional<FCaptionResponse>> Oversized = RequestEmbeddingProviderTestCaption(*Provider,
		MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), GEmbeddingProviderTestFabMaxImageBytes + 1), nullptr);
	if (TestTrue(TEXT("An image above the Fab limit is rejected right away, without a request"), Oversized->IsSet()))
	{
		const FCaptionResponse& Response = Oversized->GetValue();
		TestTrue(TEXT("An oversized image is a permanent pre-processing failure"), Response.FailureReason == EAssetIndexFailureReason::PreProcessor);
		TestFalse(TEXT("An oversized image explains the failure"), Response.ErrorMessage.IsEmpty());
		TestFalse(TEXT("An oversized image is not a rate limit"), Response.bRateLimited);
		TestTrue(TEXT("An oversized image gets no caption"), Response.Caption.IsEmpty() && Response.Keywords.IsEmpty());
	}

	FCaptionRequest Mixed = MakeEmbeddingProviderTestCaptionRequest(TEXT("application/json"), 16);
	FAssetMedia& LargeImage = Mixed.AssetMedia.AddDefaulted_GetRef();
	LargeImage.MimeType = TEXT("image/jpeg");
	LargeImage.Data.SetNumZeroed(GEmbeddingProviderTestFabMaxImageBytes + 1);
	const TSharedRef<TOptional<FCaptionResponse>> MixedResult = RequestEmbeddingProviderTestCaption(*Provider, MoveTemp(Mixed), nullptr);
	if (TestTrue(TEXT("An oversized image after other media is rejected right away"), MixedResult->IsSet()))
	{
		TestTrue(TEXT("Any oversized image fails the whole request before pre-processing ends"),
			MixedResult->GetValue().FailureReason == EAssetIndexFailureReason::PreProcessor);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderCanceledOwnerTest,
	"System.SemanticSearch.EmbeddingProvider.CanceledOwner",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderCanceledOwnerTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}

	const TUniquePtr<FOpenAIEmbeddingProvider> OpenAI = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ true);
	const TUniquePtr<FFabEmbeddingProvider> Fab = CreateEmbeddingProviderTestFab(/*bHoldAllRequests*/ true);
	IEmbeddingProvider* const Providers[] = { OpenAI.Get(), Fab.Get() };
	for (IEmbeddingProvider* Provider : Providers)
	{
		DerivedData::FRequestOwner Owner(DerivedData::EPriority::Normal);
		Owner.Cancel();

		const TSharedRef<TOptional<FEmbeddingResponse>> Embedding = RequestEmbeddingProviderTestEmbedding(*Provider, &Owner);
		if (TestTrue(TEXT("An embedding for a canceled owner completes right away"), Embedding->IsSet()))
		{
			TestEqual(TEXT("An embedding for a canceled owner completes as canceled"), Embedding->GetValue().ErrorMessage, FString(TEXT("Request canceled")));
			TestTrue(TEXT("Cancellation is not an asset failure"), Embedding->GetValue().FailureReason == EAssetIndexFailureReason::None);
			TestFalse(TEXT("Cancellation is not a rate limit"), Embedding->GetValue().bRateLimited);
			TestTrue(TEXT("A canceled embedding has no vector"), Embedding->GetValue().Embedding.IsEmpty());
		}

		const TSharedRef<TOptional<FCaptionResponse>> Caption = RequestEmbeddingProviderTestCaption(*Provider,
			MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), 16), &Owner);
		if (TestTrue(TEXT("A caption for a canceled owner completes right away"), Caption->IsSet()))
		{
			TestEqual(TEXT("A caption for a canceled owner completes as canceled"), Caption->GetValue().ErrorMessage, FString(TEXT("Request canceled")));
			TestTrue(TEXT("Caption cancellation is not an asset failure"), Caption->GetValue().FailureReason == EAssetIndexFailureReason::None);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderSimulatedRateLimitTest,
	"System.SemanticSearch.EmbeddingProvider.SimulatedRateLimit",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderSimulatedRateLimitTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	// The simulated limit answers requests without sending them, and records a limit that this test lifts again.
	FScopedConsoleVariable Simulate(TEXT("SemanticSearch.Debug.SimulateRateLimitSeconds"), TEXT("30"));
	ON_SCOPE_EXIT
	{
		FSemanticSearchModule::ResetRateLimitForTesting();
	};
	if (!TestTrue(TEXT("The rate limit simulation CVar is registered"), Simulate.IsValid()))
	{
		return false;
	}
	AddExpectedMessagePlain(TEXT("rate limiting requests"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

	const TUniquePtr<FOpenAIEmbeddingProvider> OpenAI = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ true);
	const TUniquePtr<FFabEmbeddingProvider> Fab = CreateEmbeddingProviderTestFab(/*bHoldAllRequests*/ true);
	IEmbeddingProvider* const Providers[] = { OpenAI.Get(), Fab.Get() };
	for (IEmbeddingProvider* Provider : Providers)
	{
		const TSharedRef<TOptional<FEmbeddingResponse>> Embedding = RequestEmbeddingProviderTestEmbedding(*Provider, nullptr);
		if (TestTrue(TEXT("A rate-limited embedding completes right away"), Embedding->IsSet()))
		{
			const FEmbeddingResponse& Response = Embedding->GetValue();
			TestTrue(TEXT("A rate-limited embedding is marked rate limited"), Response.bRateLimited);
			TestTrue(TEXT("A rate limit is not an asset failure"), Response.FailureReason == EAssetIndexFailureReason::None);
			TestTrue(TEXT("A rate-limited embedding says the service is rate limiting"), Response.ErrorMessage.Contains(TEXT("rate limiting")));
			TestTrue(TEXT("A rate-limited embedding has no vector"), Response.Embedding.IsEmpty());
		}

		const TSharedRef<TOptional<FCaptionResponse>> Caption = RequestEmbeddingProviderTestCaption(*Provider,
			MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), 16), nullptr);
		if (TestTrue(TEXT("A rate-limited caption completes right away"), Caption->IsSet()))
		{
			const FCaptionResponse& Response = Caption->GetValue();
			TestTrue(TEXT("A rate-limited caption is marked rate limited"), Response.bRateLimited);
			TestTrue(TEXT("A rate-limited caption is not an asset failure"), Response.FailureReason == EAssetIndexFailureReason::None);
			TestTrue(TEXT("A rate-limited caption says the service is rate limiting"), Response.ErrorMessage.Contains(TEXT("rate limiting")));
			TestTrue(TEXT("A rate-limited caption has no caption"), Response.Caption.IsEmpty() && Response.Keywords.IsEmpty());
		}
	}

	// Media Fab accepts reaches the rate limit instead of the size check.
	const TSharedRef<TOptional<FCaptionResponse>> LimitImage = RequestEmbeddingProviderTestCaption(*Fab,
		MakeEmbeddingProviderTestCaptionRequest(TEXT("image/png"), GEmbeddingProviderTestFabMaxImageBytes), nullptr);
	if (TestTrue(TEXT("An image at the Fab limit completes right away under the simulated limit"), LimitImage->IsSet()))
	{
		TestTrue(TEXT("Fab accepts an image at its size limit"), LimitImage->GetValue().bRateLimited
			&& LimitImage->GetValue().FailureReason == EAssetIndexFailureReason::None);
	}
	const TSharedRef<TOptional<FCaptionResponse>> LargeText = RequestEmbeddingProviderTestCaption(*Fab,
		MakeEmbeddingProviderTestCaptionRequest(TEXT("application/json"), GEmbeddingProviderTestFabMaxImageBytes + 1), nullptr);
	if (TestTrue(TEXT("Large text media completes right away under the simulated limit"), LargeText->IsSet()))
	{
		TestTrue(TEXT("The Fab image size limit does not apply to other media"), LargeText->GetValue().bRateLimited
			&& LargeText->GetValue().FailureReason == EAssetIndexFailureReason::None);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderOpenAICancelPendingTest,
	"System.SemanticSearch.EmbeddingProvider.OpenAI.CancelAllPendingRequests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderOpenAICancelPendingTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	const TUniquePtr<FOpenAIEmbeddingProvider> Provider = CreateEmbeddingProviderTestOpenAI(/*bHoldAllRequests*/ true);
	TestEmbeddingProviderCancelAllPendingRequests(*this, *Provider);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderFabCancelPendingTest,
	"System.SemanticSearch.EmbeddingProvider.Fab.CancelAllPendingRequests",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderFabCancelPendingTest::RunTest(const FString& Parameters)
{
	if (IsFabConfigured())
	{
		// Requests only wait in the queue, but a target with a Fab URL would address the public service.
		AddInfo(TEXT("Skipped: this target has a Fab backend URL, and the test never addresses a real service."));
		return true;
	}
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	const TUniquePtr<FFabEmbeddingProvider> Provider = CreateEmbeddingProviderTestFab(/*bHoldAllRequests*/ true);
	TestEmbeddingProviderCancelAllPendingRequests(*this, *Provider);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderHttpSuccessTest,
	"System.SemanticSearch.EmbeddingProvider.HttpResponse.Success",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderHttpSuccessTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}

	const FEmbeddingProviderTestHttpOutcome Outcome = DispatchEmbeddingProviderTestResponse(
		MakeEmbeddingProviderTestResponse(200, TEXT("{\"model\":\"embedding-provider-test-model\"}")));
	TestEqual(TEXT("The request is sent once"), Outcome.StartCount, 1);
	TestEqual(TEXT("The request completes once"), Outcome.CompletionCount, 1);
	TestEqual(TEXT("A 200 JSON object reaches the body parser once"), Outcome.ParseCount, 1);
	TestEqual(TEXT("The body parser fills the response"), Outcome.Response.ModelVersion, FString(TEXT("embedding-provider-test-model")));
	TestTrue(TEXT("A parsed response has no error"), Outcome.Response.ErrorMessage.IsEmpty());
	TestTrue(TEXT("A parsed response has no failure reason"), Outcome.Response.FailureReason == EAssetIndexFailureReason::None);
	TestFalse(TEXT("A parsed response is not rate limited"), Outcome.Response.bRateLimited);
	TestEqual(TEXT("A completed request releases its queue slot"), Outcome.InFlightCountAfter, 0);

	const FEmbeddingProviderTestHttpOutcome ParserError = DispatchEmbeddingProviderTestResponse(
		MakeEmbeddingProviderTestResponse(200, TEXT("{\"parser_error\":\"Missing 'data' in embeddings response\"}")));
	TestEqual(TEXT("A body the parser rejects keeps the parser's message"), ParserError.Response.ErrorMessage,
		FString(TEXT("Missing 'data' in embeddings response")));
	TestTrue(TEXT("A body the parser rejects is a provider failure"), ParserError.Response.FailureReason == EAssetIndexFailureReason::Provider);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderHttpStatusTest,
	"System.SemanticSearch.EmbeddingProvider.HttpResponse.ErrorStatus",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderHttpStatusTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}

	const int32 Codes[] = { 400, 401, 404, 500, 503 };
	for (const int32 Code : Codes)
	{
		const FEmbeddingProviderTestHttpOutcome Outcome = DispatchEmbeddingProviderTestResponse(
			MakeEmbeddingProviderTestResponse(Code, TEXT("{\"model\":\"embedding-provider-test-model\",\"detail\":\"embedding provider test detail\"}")));
		const FString Context = FString::Printf(TEXT("HTTP %d"), Code);
		TestEqual(*FString::Printf(TEXT("%s completes once"), *Context), Outcome.CompletionCount, 1);
		TestEqual(*FString::Printf(TEXT("%s never reaches the body parser"), *Context), Outcome.ParseCount, 0);
		TestTrue(*FString::Printf(TEXT("%s is a provider failure"), *Context), Outcome.Response.FailureReason == EAssetIndexFailureReason::Provider);
		TestFalse(*FString::Printf(TEXT("%s is not a rate limit"), *Context), Outcome.Response.bRateLimited);
		TestTrue(*FString::Printf(TEXT("%s names the status code"), *Context), Outcome.Response.ErrorMessage.Contains(FString::FromInt(Code)));
		TestTrue(*FString::Printf(TEXT("%s shows what the service said"), *Context), Outcome.Response.ErrorMessage.Contains(TEXT("embedding provider test detail")));
		TestTrue(*FString::Printf(TEXT("%s fills no response data"), *Context), Outcome.Response.ModelVersion.IsEmpty());
		TestEqual(*FString::Printf(TEXT("%s releases its queue slot"), *Context), Outcome.InFlightCountAfter, 0);
	}

	const FString LongBody = FString::ChrN(1000, TEXT('x'));
	const FEmbeddingProviderTestHttpOutcome LongOutcome = DispatchEmbeddingProviderTestResponse(
		MakeEmbeddingProviderTestResponse(500, *LongBody));
	TestTrue(TEXT("A long error body is shortened in the message"), LongOutcome.Response.ErrorMessage.Len() < LongBody.Len());
	TestTrue(TEXT("A long error body is still a provider failure"), LongOutcome.Response.FailureReason == EAssetIndexFailureReason::Provider);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderHttpMalformedTest,
	"System.SemanticSearch.EmbeddingProvider.HttpResponse.MalformedBody",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderHttpMalformedTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}

	const TCHAR* const Bodies[] = { TEXT("{\"model\":"), TEXT("not json"), TEXT(""), TEXT("[1, 2, 3]") };
	for (const TCHAR* Body : Bodies)
	{
		const FEmbeddingProviderTestHttpOutcome Outcome = DispatchEmbeddingProviderTestResponse(MakeEmbeddingProviderTestResponse(200, Body));
		const FString Context = FString::Printf(TEXT("Body '%s'"), Body);
		TestEqual(*FString::Printf(TEXT("%s completes once"), *Context), Outcome.CompletionCount, 1);
		TestEqual(*FString::Printf(TEXT("%s never reaches the body parser"), *Context), Outcome.ParseCount, 0);
		TestTrue(*FString::Printf(TEXT("%s is a provider failure"), *Context), Outcome.Response.FailureReason == EAssetIndexFailureReason::Provider);
		TestFalse(*FString::Printf(TEXT("%s explains the failure"), *Context), Outcome.Response.ErrorMessage.IsEmpty());
		TestFalse(*FString::Printf(TEXT("%s is not a rate limit"), *Context), Outcome.Response.bRateLimited);
	}

	const FEmbeddingProviderTestHttpOutcome ServerError = DispatchEmbeddingProviderTestResponse(
		MakeEmbeddingProviderTestResponse(200, TEXT("{\"error\":\"embedding provider test outage\",\"model\":\"embedding-provider-test-model\"}")));
	TestEqual(TEXT("A server error field never reaches the body parser"), ServerError.ParseCount, 0);
	TestTrue(TEXT("A server error field is a provider failure"), ServerError.Response.FailureReason == EAssetIndexFailureReason::Provider);
	TestTrue(TEXT("A server error field shows the server's message"), ServerError.Response.ErrorMessage.Contains(TEXT("embedding provider test outage")));
	TestTrue(TEXT("A server error fills no response data"), ServerError.Response.ModelVersion.IsEmpty());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderHttpConnectionTest,
	"System.SemanticSearch.EmbeddingProvider.HttpResponse.ConnectionFailure",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderHttpConnectionTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}

	const FEmbeddingProviderTestHttpOutcome Outcome = DispatchEmbeddingProviderTestResponse(nullptr);
	TestEqual(TEXT("A failed connection completes once"), Outcome.CompletionCount, 1);
	TestEqual(TEXT("A failed connection never reaches the body parser"), Outcome.ParseCount, 0);
	TestTrue(TEXT("A failed connection is a provider failure"), Outcome.Response.FailureReason == EAssetIndexFailureReason::Provider);
	TestFalse(TEXT("A failed connection explains the failure"), Outcome.Response.ErrorMessage.IsEmpty());
	TestFalse(TEXT("A failed connection is not a rate limit"), Outcome.Response.bRateLimited);
	TestEqual(TEXT("A failed connection releases its queue slot"), Outcome.InFlightCountAfter, 0);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FSemanticSearchEmbeddingProviderHttpRateLimitTest,
	"System.SemanticSearch.EmbeddingProvider.HttpResponse.RateLimited",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FSemanticSearchEmbeddingProviderHttpRateLimitTest::RunTest(const FString& Parameters)
{
	const FEmbeddingProviderTestEnvironment Environment;
	if (!Environment.IsReady(*this))
	{
		return true;
	}
	ON_SCOPE_EXIT
	{
		FSemanticSearchModule::ResetRateLimitForTesting();
	};
	AddExpectedMessagePlain(TEXT("rate limiting requests"), ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 0);

	TMap<FString, FString> Headers;
	Headers.Add(TEXT("Retry-After"), TEXT("2"));
	const FEmbeddingProviderTestHttpOutcome Outcome = DispatchEmbeddingProviderTestResponse(
		MakeEmbeddingProviderTestResponse(429, TEXT("{\"model\":\"embedding-provider-test-model\"}"), MoveTemp(Headers)));
	TestEqual(TEXT("A 429 completes once"), Outcome.CompletionCount, 1);
	TestEqual(TEXT("A 429 never reaches the body parser"), Outcome.ParseCount, 0);
	TestTrue(TEXT("A 429 is marked rate limited"), Outcome.Response.bRateLimited);
	TestTrue(TEXT("A 429 is not an asset failure"), Outcome.Response.FailureReason == EAssetIndexFailureReason::None);
	TestTrue(TEXT("A 429 says the service is rate limiting"), Outcome.Response.ErrorMessage.Contains(TEXT("rate limiting")));
	TestEqual(TEXT("A 429 releases its queue slot"), Outcome.InFlightCountAfter, 0);

	const double Remaining = ISemanticSearchModule::GetRateLimitRemainingSeconds();
	TestTrue(TEXT("A 429 records the rate limit for its Retry-After"), Remaining > 0.0 && Remaining <= 2.5);
	return true;
}

} // namespace UE::SemanticSearch::Private::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
