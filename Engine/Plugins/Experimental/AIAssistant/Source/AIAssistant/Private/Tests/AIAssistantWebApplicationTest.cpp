// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include <atomic>
#include <limits>

#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "CoreGlobals.h"
#include "Delegates/Delegate.h"
#include "HAL/IConsoleManager.h"
#include "Internationalization/Culture.h"
#include "IWebBrowserWindow.h"
#include "Misc/AutomationTest.h"
#include "Misc/EngineVersion.h"
#include "Misc/OutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Misc/Optional.h"
#include "Misc/Paths.h"
#include "Templates/Function.h"
#include "Tasks/Task.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "Templates/UnrealTemplate.h"
#include "UObject/StrongObjectPtr.h"
#include "UObject/UObjectGlobals.h"

#if WITH_EDITOR
#include "Editor/TransBuffer.h"
#endif

#include "AIAssistantAgentProcessDelegate.h"
#include "AIAssistantAgentProcessHost.h"
#include "AIAssistantBackgroundableToolCall.h"
#include "AIAssistantConfig.h"
#include "AIAssistantHostAccessToken.h"
#include "AIAssistantLog.h"
#include "AIAssistantMessageUtils.h"
#include "AIAssistantMessages.h"
#include "AIAssistantToolCallToolset.h"
#include "AIAssistantToolResponse.h"
#include "AIAssistantWebApi.h"
#include "AIAssistantWebApplication.h"
#include "AIAssistantWebJavaScriptResultDelegate.h"
#include "ToolsetRegistry/Private/Tests/ToolsetRegistryTestFactory.h"
#include "ToolsetRegistry/ToolsetRegistryAnalytics.h"
#include "Tests/AIAssistantAgentProcessDelegateAccessor.h"
#include "Tests/AIAssistantFakeAgentProcess.h"
#include "Tests/AIAssistantFakeHostSignIn.h"
#include "Tests/AIAssistantFakeToolset.h"
#include "Tests/AIAssistantFakeWebJavaScriptDelegateBinder.h"
#include "Tests/AIAssistantFakeWebJavaScriptExecutor.h"
#include "Tests/AIAssistantFakeWebApi.h"
#include "Tests/AIAssistantProjectIdConsoleVar.h"
#include "Tests/AIAssistantTestFlags.h"
#include "Tests/AIAssistantUefnModeConsoleVar.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::AIAssistant
{
	// Create a user message.
	static FAddMessageToConversationOptions CreateUserMessage()
	{
		FAddMessageToConversationOptions Options;
		auto& Message = Options.Message;
		Message.MessageRole = EMessageRole::User;
		auto& MessageContentItem = Message.MessageContent.Emplace_GetRef();
		MessageContentItem.bVisibleToUser = true;
		MessageContentItem.ContentType = EMessageContentType::Text;
		MessageContentItem.Content.Emplace<FTextMessageContent>();
		MessageContentItem.Content.Get<FTextMessageContent>().Text = TEXT("hello");
		return Options;
	}

	// Build the page arguments for a messagesUpdated lookup.
	static FString MakeUpdateLookupArguments(const FConversationId& Id)
	{
		return Id.ToJson(false) + TEXT(R"json(, {"pendingToolCallsOnly":true})json");
	}

	// Parse a tool_outcome event's arguments. Return null for other content or invalid JSON.
	static TSharedPtr<FJsonObject> ParseToolOutcomeArguments(const FMessageContent& Content)
	{
		const FToolCallContent* Event = Content.Content.TryGet<FToolCallContent>();
		if (!Event || Event->Name != ToolOutcomeEventName)
		{
			return nullptr;
		}
		TSharedPtr<FJsonObject> Arguments;
		const TSharedRef<TJsonReader<>> Reader =
			TJsonReaderFactory<>::Create(Event->ArgumentsRawJson);
		FJsonSerializer::Deserialize(Reader, Arguments);
		return Arguments;
	}

	// Create a navigation request for opening a link in the main frame.
	static FWebNavigationRequest CreateWebNavigationRequestForLink()
	{
		FWebNavigationRequest Request;
		Request.bIsRedirect = false;
		Request.bIsMainFrame = true;
		Request.bIsExplicitTransition = false;
		Request.TransitionSource = EWebTransitionSource::Link;
		Request.TransitionSourceQualifier = EWebTransitionSourceQualifier::Unknown;
		return Request;
	}

	// Fake web API with a fake JavaScript execution environment.
	struct FFakeWebApiWithFakeJavaScriptEnvironment
	{
		FFakeWebApiWithFakeJavaScriptEnvironment() :
			WebApi(MakeShared<FFakeWebApi>(
				JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate))
		{
		}

		FFakeWebJavaScriptExecutor JavaScriptExecutor;
		FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
		FSimpleMulticastDelegate UnbindDelegate;
		TSharedPtr<FFakeWebApi> WebApi;
	};

	// Factory that tracks created FWebApi instances.
	struct FFakeWebApiTracker
	{
		TArray<TSharedPtr<FFakeWebApiWithFakeJavaScriptEnvironment>> WebApis;

		TFunction<TSharedPtr<FWebApi>()> CreateFactory()
		{
			return [this]() -> TSharedPtr<FWebApi>
				{
					auto WebApiContainer = MakeShared<FFakeWebApiWithFakeJavaScriptEnvironment>();
					WebApis.Add(WebApiContainer);
					return WebApiContainer->WebApi;
				};
		}
	};

	// Creates a web application with a default configuration while tracking web API instances.
	template <typename FWebApplicationType>
	struct TWebApplicationWithTracker
	{
		TWebApplicationWithTracker(FAutomationTestBase& InTestBase, const FString& DevOptionsRawJson = FString(), FWebHostServices HostServices = FWebHostServices()) :
			Config(FConfig::Load()),
			WebApplication(MakeShared<FWebApplicationType>(WebApiTracker.CreateFactory(), DevOptionsRawJson, MoveTemp(HostServices))),
			TestBase(InTestBase)
		{
		}

		// Navigate to the main URL.
		void NavigateToMainUrl()
		{
			WebApiCountBeforeNavigation = WebApiTracker.WebApis.Num();
			WebApplication->OnBeforeNavigation(
				Config.MainUrl, CreateWebNavigationRequestForLink());
			WebApplication->OnPageLoadComplete();
			TestBase.TestEqual(
				TEXT("PageLoaded"), WebApplication->GetLoadState(),
				FWebApplication::ELoadState::PageLoaded);
		}

		// Get the most recently created fake web API and report an error if one isn't found.
		TSharedPtr<FFakeWebApi> GetWebApi() const
		{
			TSharedPtr<FFakeWebApi> WebApi;
			int32 NumberOfWebApis = WebApiTracker.WebApis.Num();
			if (NumberOfWebApis > 0)
			{
				WebApi = WebApiTracker.WebApis[NumberOfWebApis - 1]->WebApi;
			}
			(void)TestBase.TestTrue(TEXT("HasWebApi"), WebApi ? true : false);
			return WebApi;
		}

		// Ensure IsInitialized() is called to make sure the web API is available.
		bool TestExpectIsInitialized()
		{
			auto FakeWebApi = GetWebApi();
			FWebApiAvailability Result;
			Result.bValue = true;
			return FakeWebApi && FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
				TestBase, TEXT(""), *FFakeWebApi::GetWebApiAvailableFunction(), TEXT(""),
				*Result.ToJson(false), false);
		}

		// Ensure the locale was updated and complete the execution.
		bool TestExpectUpdateGlobalLocale()
		{
			auto FakeWebApi = GetWebApi();
			return FakeWebApi && FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
				TestBase, nullptr, TEXT("updateGlobalLocale"),
				*FString::Printf(
					TEXT("\"%s\""), *FInternationalization::Get().GetCurrentLanguage()->GetName()),
				TEXT(""), false);
		}

		// Ensure the agent environment was added returning a reference to the fake handle if an agent
		// environment was added.
		TUniquePtr<FAgentEnvironmentHandle> TestExpectAddAgentEnvironment(
			TOptional<bool> ExpectedUefnMode = TOptional<bool>())
		{
			auto AgentEnvironmentHandle = MakeUnique<FAgentEnvironmentHandle>();
			AgentEnvironmentHandle->Hash.Hash = TEXT("fake_hash");
			AgentEnvironmentHandle->Id.Id = TEXT("fake_id");
			auto FakeWebApi = GetWebApi();
			bool bExpectedUefnMode =
				ExpectedUefnMode.IsSet() ? ExpectedUefnMode.GetValue() : IsUefnMode();
			return FakeWebApi && FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
				TestBase, nullptr, TEXT("addAgentEnvironment"),
				*WebApplication->GetAgentEnvironmentForTest(bExpectedUefnMode)->ToJson(false),
				*AgentEnvironmentHandle->ToJson(false), false)
				? MoveTemp(AgentEnvironmentHandle)
				: TUniquePtr<FAgentEnvironmentHandle>();
		}

		// Ensure an agent environment was set.
		bool TestExpectSetAgentEnvironment(const FAgentEnvironmentId& AgentEnvironmentId)
		{
			auto FakeWebApi = GetWebApi();
			return FakeWebApi && FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
				TestBase, nullptr, TEXT("setAgentEnvironment"), *AgentEnvironmentId.ToJson(false),
				TEXT(""), false);
		}

		// Verify the application was initialized.
		bool TestInitialized()
		{
			bool bIsInitialized =
				TestBase.TestEqual(TEXT("CreatedOneWebApi"), WebApiTracker.WebApis.Num(), WebApiCountBeforeNavigation + 1);
			bIsInitialized = TestExpectIsInitialized() && bIsInitialized;
			bIsInitialized = TestExpectUpdateGlobalLocale() && bIsInitialized;
			bIsInitialized = TestBase.TestEqual(
				TEXT("AvailableNotConfigured"), WebApplication->GetLoadState(),
				FWebApplication::ELoadState::Available) && bIsInitialized;

			auto AgentEnvironmentHandle = TestExpectAddAgentEnvironment();
			bIsInitialized =
				AgentEnvironmentHandle.IsValid() &&
				TestExpectSetAgentEnvironment(AgentEnvironmentHandle->Id) &&
				bIsInitialized;
			bIsInitialized = TestBase.TestEqual(
				TEXT("Loaded"), WebApplication->GetLoadState(),
				FWebApplication::ELoadState::Complete) && bIsInitialized;
			return bIsInitialized;
		}

		// Ensure the application is initialized by navigating to the main URL and verifying
		// initializers have been called.
		bool EnsureInitialized()
		{
			NavigateToMainUrl();
			return TestInitialized();
		}

		// Verify that a conversation was created and complete the method.
		bool TestExpectCreateConversation()
		{
			auto WebApi = GetWebApi();
			return WebApi && WebApi->TestExpectAsyncFunctionCallAndComplete(
				TestBase, nullptr, TEXT("createConversation"), TEXT("{}"), TEXT("{}"), false);
		}

		// Expect a JSON error 
		static const TCHAR* ExpectJavaScriptError(FAutomationTestBase& TestBase)
		{
			static const TCHAR* ErrorJson = TEXT(R"json({"error": "fake error"})json");
			TestBase.AddExpectedMessage(
				ErrorJson, EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			return ErrorJson;
		}

		FFakeWebApiTracker WebApiTracker;
		FConfig Config;
		TSharedPtr<FWebApplicationType> WebApplication;
		FAutomationTestBase& TestBase;
		int32 WebApiCountBeforeNavigation = 0;
	};

	class FSpyWebApplication : public FWebApplication
	{
	public:
		FSpyWebApplication(TFunction<TSharedPtr<FWebApi>()> InWebApiFactory, const FString& DevOptionsRawJson = FString(), FWebHostServices HostServices = FWebHostServices()) :
			FWebApplication(MoveTemp(InWebApiFactory), DevOptionsRawJson, MoveTemp(HostServices))
		{
		}

		// A held promise left unset would assert when it is destroyed.
		virtual ~FSpyWebApplication() override
		{
			DeliverHeldMessages();
			if (bResetStateOnDestruction)
			{
				ResetState();
			}
		}

		void DeliverHeldMessages()
		{
			TArray<TSharedRef<TPromise<TValueOrError<FConversationId, FString>>>> Promises =
				MoveTemp(HeldAddUserMessageToConversationPromises);
			for (const TSharedRef<TPromise<TValueOrError<FConversationId, FString>>>& Promise :
				Promises)
			{
				Promise->SetValue(MakeValue(FConversationId{}));
			}
		}

		TUniquePtr<FAgentEnvironment> GetAgentEnvironmentForTest(bool bUseUefnMode)
		{
			return GetAgentEnvironment(bUseUefnMode);
		}

		void OnAssetInfoRequestForTest(const TArray<FString>& AssetPaths)
		{
			OnAssetInfoRequest(AssetPaths);
		}

		static TFunction<TSharedPtr<FWebApi>()> CreateWebApiFactoryForTest(IWebJavaScriptExecutor& JavaScriptExecutor, IWebJavaScriptDelegateBinder& JavaScriptDelegateBinder, FSimpleMulticastDelegate& UnbindDelegate)
		{
			return CreateWebApiFactory(JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate);
		}

		static TFunction<TUniquePtr<FAgentProcessHost>()> CreateAgentProcessHostFactoryForTest(IWebJavaScriptExecutor& JavaScriptExecutor, FAgentProcessDelegateOwner& AgentProcessDelegateOwner, const FConfig& Config, FSimpleMulticastDelegate& UnbindDelegate, TFunction<TOptional<FString>()> FindEditorMcpServers)
		{
			return CreateAgentProcessHostFactory(JavaScriptExecutor, AgentProcessDelegateOwner, Config, UnbindDelegate, MoveTemp(FindEditorMcpServers));
		}

		void SetRegistry(TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> InRegistry)
		{
			Registry = InRegistry;
		}

		virtual UE::ToolsetRegistry::FToolsetRegistry* FindToolsetRegistry() override
		{
			return Registry.Get();
		}

		using FWebApplication::OnConversationUpdate;
		using FWebApplication::OnPendingFileDecision;
		using FWebApplication::OnStopGenerating;
		using FWebApplication::IsConversationCancelled;
		using FWebApplication::WebApplicationShutDownMessage;
		using FWebApplication::WebApplicationSupersededMessage;

		TFuture<TValueOrError<FConversationId, FString>> AddUserMessageToConversation(
			FAddMessageToConversationOptions&& Options) override {
			AddUserMessageToConversationCalls.Add(Options);
			if (bCallBaseAddUserMessageToConversation)
			{
				return FWebApplication::AddUserMessageToConversation(MoveTemp(Options));
			}
			if (bHoldAddUserMessageToConversation)
			{
				TSharedRef<TPromise<TValueOrError<FConversationId, FString>>> HeldPromise =
					MakeShared<TPromise<TValueOrError<FConversationId, FString>>>();
				HeldAddUserMessageToConversationPromises.Add(HeldPromise);
				return HeldPromise->GetFuture();
			}
			// Resolve immediately with the request's ConversationId (or empty) so tests
			// that disable the base call don't leave TPromises unset.
			TPromise<TValueOrError<FConversationId, FString>> Promise;
			Promise.SetValue(AddUserMessageToConversationResult.IsSet()
				? MoveTemp(*AddUserMessageToConversationResult)
				: TValueOrError<FConversationId, FString>(
					MakeValue(Options.ConversationId.Get(FConversationId{}))));
			AddUserMessageToConversationResult.Reset();
			return Promise.GetFuture();
		}

		bool ProcessMessage(const FMessage& Message, const FString& ConversationId) override
		{
			bool bProcessedMessage = true;
			if (bCallBaseProcessMessage)
			{
				bProcessedMessage = FWebApplication::ProcessMessage(Message, ConversationId);
			}
			if (bProcessedMessage) ProcessMessageCalls.Add(Message);
			return bProcessedMessage;
		}

		TFuture<TValueOrError<void, FString>> ProcessToolCallContent(
			const FToolCallContent& ToolCall,
			const FString& ConversationId,
			UE::ToolsetRegistry::FToolCancellationToken CancellationToken = {}) override
		{
			ProcessToolCallContentCalls.Add(ToolCall);
			ProcessToolCallContentTokens.Add(CancellationToken);
			if (bCallBaseProcessToolCallContent || ProcessToolCallContentFakeResults.IsEmpty())
			{
				return FWebApplication::ProcessToolCallContent(
					ToolCall, ConversationId, MoveTemp(CancellationToken));
			}
			TSharedPtr<TPromise<TValueOrError<void, FString>>> ResultPromise;
			bool Successful = ProcessToolCallContentFakeResults.Dequeue(ResultPromise);
			check(Successful);
			return ResultPromise->GetFuture();
		}

		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();

		// When cleared, destruction leaves the application's state to the base destructor,
		// as it does for an application that is not a spy.
		bool bResetStateOnDestruction = true;

		bool bCallBaseAddUserMessageToConversation = true;
		TArray<FAddMessageToConversationOptions> AddUserMessageToConversationCalls;
		// Consumed by the next call, when the base call is disabled.
		TOptional<TValueOrError<FConversationId, FString>>
			AddUserMessageToConversationResult;
		// When set and the base call is disabled, each message stays undelivered until the
		// test resolves its promise.
		bool bHoldAddUserMessageToConversation = false;
		TArray<TSharedRef<TPromise<TValueOrError<FConversationId, FString>>>>
			HeldAddUserMessageToConversationPromises;

		bool bCallBaseProcessMessage = true;
		TArray<FMessage> ProcessMessageCalls;

		bool bCallBaseProcessToolCallContent = true;
		TArray<FToolCallContent> ProcessToolCallContentCalls;
		// The token each dispatch carried, so a test can tell a scheduled call's live
		// token from the null one an unscheduled caller passes. Parallel to the array above.
		TArray<UE::ToolsetRegistry::FToolCancellationToken> ProcessToolCallContentTokens;
		TQueue<TSharedPtr<TPromise<TValueOrError<void, FString>>>>
			ProcessToolCallContentFakeResults;
	};

	using FWebApplicationWithTracker = TWebApplicationWithTracker<FSpyWebApplication>;
	using FSpyWebApplicationWithTracker = TWebApplicationWithTracker<FSpyWebApplication>;

	// Creates and initializes a spy web application with a toolset registry.
	struct FInitializedSpyWebApplication
	{
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry;
		FSpyWebApplicationWithTracker Tracker;
		TSharedPtr<FSpyWebApplication> WebApplication;

		explicit FInitializedSpyWebApplication(
				FAutomationTestBase& TestBase, const FString& DevOptionsRawJson = FString())
			: Registry(UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting()),
			  Tracker(TestBase, DevOptionsRawJson)
		{
			Tracker.WebApplication->SetRegistry(Registry);
			WebApplication = Tracker.WebApplication;
		}

		bool EnsureInitialized()
		{
			return Tracker.EnsureInitialized();
		}
	};

	class FAIAssistantWebApplicationAccessor
	{
	public:
		static TSharedPtr<IAgentStagingBackend> GetStagingBackend(const FWebApplication& App)
		{
			return App.StagingBackend;
		}

		static void SetStagingBackend(
			FWebApplication& App, TSharedPtr<IAgentStagingBackend> Backend)
		{
			App.StagingBackend = MoveTemp(Backend);
		}

		static EToolAccessMode GetToolAccessMode(FWebApplication& App, const FString& ToolName)
		{
			return App.GetToolAccessMode(ToolName);
		}

		// Whether any dispatched call's tool is still out.
		static bool HasDispatchedToolCalls(const FWebApplication& App)
		{
			return !App.DispatchedToolCalls.IsEmpty();
		}

		static bool IsLegalLoadTransition(
			FWebApplication::ELoadState From, FWebApplication::ELoadState To)
		{
			return FWebApplication::IsLegalLoadTransition(From, To);
		}

		static bool IsLoaded(const FWebApplication& App)
		{
			return App.IsLoaded();
		}

		// Whether the application is subscribed to ExpectedRegistry's changes.
		static bool HasToolsetRegistrySubscription(
			const FWebApplication& App,
			const UE::ToolsetRegistry::FToolsetRegistry& ExpectedRegistry)
		{
			return App.OnToolsetRegisteredCallbackHandle.IsValid()
				&& App.SubscribedToolsetRegistry == &ExpectedRegistry;
		}

		// The toolset the application registered, so a test can drive the same instance
		// the application records its kept results on. Null until RegisterToolCallToolset.
		static TSharedPtr<FToolCallToolset> GetToolCallToolset(const FWebApplication& App)
		{
			return App.ToolCallToolset;
		}

		// Leaves the application with no tool able to read a kept result back, which is
		// what a failed toolset registration leaves behind.
		static void DetachToolCallToolset(FWebApplication& App)
		{
			if (App.ToolCallToolset)
			{
				App.ToolCallToolset->Detach(App);
				App.ToolCallToolset.Reset();
			}
		}
	};

	// Verify that conversation ID options match the expected values.
	static bool TestConversationId(
		FAutomationTestBase& TestBase,
		const TOptional<FConversationId>& ConversationId,
		const FString& ExpectedId)
	{
		if (!TestBase.TestTrue(
			TEXT("ConversationId_IsSet"), ConversationId.IsSet()))
		{
			return false;
		}
		(void)TestBase.TestEqual(
			TEXT("ConversationId_Id"),
			ConversationId->Id, ExpectedId);
		(void)TestBase.TestEqual(
			TEXT("ConversationId_Type"),
			ConversationId->Type, TEXT("ConversationId"));
		return true;
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationTestCreateWebApiFactory,
		"AIAssistant.Assistant.WebApplication.CreateWebApiFactory",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationTestCreateWebApiFactory)

	void FAIAssistantWebApplicationTestCreateWebApiFactory::Define()
	{
		It(TEXT("should create a WebApi"), [this]
			{
				FFakeWebJavaScriptExecutor JavaScriptExecutor;
				FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
				FSimpleMulticastDelegate UnbindDelegate;
				auto Factory = FSpyWebApplication::CreateWebApiFactoryForTest(
					JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate);
				if (!TestTrue(TEXT("FactoryIsSet"), Factory.IsSet())) return;

				auto WebApi = Factory();
				if (!TestTrue(TEXT("FactoryCreatedWebApi"), WebApi.IsValid())) return;

				// Ensure the web API is bound to the JavaScript environment.
				(void)TestEqual(
					TEXT("BoundApiToJavaScriptEnvironment"),
					JavaScriptDelegateBinder.BoundObjects.Num(), 1);
				// Make sure the web API is using the supplied executor.
				WebApi->UpdateGlobalLocale(TEXT("us-en"));
				(void)TestNotEqual(
					TEXT("ExecutedFunction"), JavaScriptExecutor.ExecutedJavaScriptText.Num(), 0);
			});

		It(TEXT("should create a unique WebApi"), [this]
			{
				FFakeWebJavaScriptExecutor JavaScriptExecutor;
				FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
				FSimpleMulticastDelegate UnbindDelegate;
				auto Factory = FSpyWebApplication::CreateWebApiFactoryForTest(
					JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate);
				if (!TestTrue(TEXT("FactoryIsSet"), Factory.IsSet())) return;

				auto WebApi = Factory();
				(void)TestTrue(TEXT("FactoryCreatedWebApi"), WebApi.IsValid());

				auto AnotherWebApi = Factory();
				(void)TestTrue(TEXT("FactoryCreatedNewWebApi"), AnotherWebApi.IsValid());
				(void)TestNotEqual(TEXT("FactoryCreatesNewWebApis"), WebApi, AnotherWebApi);
			});

		It(TEXT("should create a WebApi with callbacks that can be canceled"), [this]
			{
				FFakeWebJavaScriptExecutor JavaScriptExecutor;
				FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
				FSimpleMulticastDelegate UnbindDelegate;
				auto Factory = FSpyWebApplication::CreateWebApiFactoryForTest(
					JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate);
				if (!TestTrue(TEXT("FactoryIsSet"), Factory.IsSet())) return;

				auto WebApi = Factory();
				if (!TestTrue(TEXT("FactoryCreatedWebApi"), WebApi.IsValid())) return;

				auto Result = WebApi->CreateConversation(FCreateConversationOptions{});
				UnbindDelegate.Broadcast();

				auto NothingOrError = Result.Consume();
				if (!TestTrue(TEXT("HasError"), NothingOrError.HasError())) return;
				(void)TestEqual(
					TEXT("Canceled"), NothingOrError.GetError(),
					UAIAssistantWebJavaScriptResultDelegate::CanceledError);
			});
	}

	FWebHostServices MakeHostServices(const TSharedRef<EAIAssistantToolAccessPreference>& Preference)
	{
		FWebHostServices HostServices;
		HostServices.GetDefaultToolAccessPreference = [Preference]() { return *Preference; };
		return HostServices;
	}

	const TCHAR* FirstProjectId = TEXT("2b0a5f1c-3d4e-4a6b-8c9d-0e1f2a3b4c5d");
	const TCHAR* SecondProjectId = TEXT("7f6e5d4c-3b2a-4190-8877-665544332211");
	const TCHAR* TestAnalyticsAppId = TEXT("UEEditor.Test.Release");
	const TCHAR* TestAnalyticsSessionId = TEXT("{4A1B2C3D-0000-1111-2222-333344445555}");
	const TCHAR* TestAnalyticsProjectId = TEXT("0123456789ABCDEF0123456789ABCDEF");

	FWebHostAnalyticsContext MakeTestAnalyticsContext()
	{
		FWebHostAnalyticsContext AnalyticsContext;
		AnalyticsContext.AppId = TestAnalyticsAppId;
		AnalyticsContext.SessionId = TestAnalyticsSessionId;
		AnalyticsContext.ProjectId = TestAnalyticsProjectId;
		return AnalyticsContext;
	}

	FWebHostServices MakeHostServicesWithAnalytics(const FWebHostAnalyticsContext& AnalyticsContext)
	{
		FWebHostServices HostServices;
		HostServices.GetAnalyticsContext = [AnalyticsContext]() { return AnalyticsContext; };
		return HostServices;
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationTestGetAgentEnvironment,
		"AIAssistant.Assistant.WebApplication.GetAgentEnvironment",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationTestGetAgentEnvironment)

	void FAIAssistantWebApplicationTestGetAgentEnvironment::Define()
	{
		It(TEXT("should return UEFN environment name when bUseUefnMode is true"), [this]
			{
				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				auto WebApplication = WebApplicationWithTracker.WebApplication;
				auto AgentEnvironment = WebApplication->GetAgentEnvironmentForTest(true);
				(void)TestEqual(
					TEXT("EnvironmentName"),
					AgentEnvironment->Descriptor.EnvironmentName, TEXT("UEFN"));
				(void)TestEqual(
					TEXT("EnvironmentVersion"),
					AgentEnvironment->Descriptor.EnvironmentVersion,
					FEngineVersion::Current().ToString());
			});

		It(TEXT("should return UE environment name when bUseUefnMode is false"), [this]
			{
				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				auto WebApplication = WebApplicationWithTracker.WebApplication;
				auto AgentEnvironment = WebApplication->GetAgentEnvironmentForTest(false);
				(void)TestEqual(
					TEXT("EnvironmentName"),
					AgentEnvironment->Descriptor.EnvironmentName, TEXT("UE"));
				(void)TestEqual(
					TEXT("EnvironmentVersion"),
					AgentEnvironment->Descriptor.EnvironmentVersion,
					FEngineVersion::Current().ToString());
			});

		It(TEXT("should return the host's environment name in either UEFN mode"), [this]
			{
				FWebHostServices HostServices;
				HostServices.AgentEnvironmentName = TEXT("TestHost");
				FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
				for (const bool bUseUefnMode : {false, true})
				{
					auto AgentEnvironment =
						WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(bUseUefnMode);
					(void)TestEqual(
						*FString::Printf(TEXT("EnvironmentName with bUseUefnMode %s"), bUseUefnMode ? TEXT("true") : TEXT("false")),
						AgentEnvironment->Descriptor.EnvironmentName, TEXT("TestHost"));
				}
			});

		It(TEXT("should handle devOptions"), [this]
			{
				// Create web application with devOptions.
				FString DevOptionsRawJson =
					TEXT(R"json({"testOption":"testValue","anotherOption":42})json");
				FFakeWebApiTracker WebApiTracker;
				auto WebApplication = MakeShared<FSpyWebApplication>(
					WebApiTracker.CreateFactory(),
					DevOptionsRawJson);

				// Verify the agent environment.
				auto AgentEnvironment = WebApplication->GetAgentEnvironmentForTest(false);
				(void)TestEqual(
					TEXT("EnvironmentName"),
					AgentEnvironment->Descriptor.EnvironmentName, TEXT("UE"));
				(void)TestEqual(
					TEXT("EnvironmentVersion"),
					AgentEnvironment->Descriptor.EnvironmentVersion,
					FEngineVersion::Current().ToString());
				(void)TestEqual(
					TEXT("DevOptions"),
					AgentEnvironment->Descriptor.DevOptionsRawJson,
					DevOptionsRawJson);
			});

		// Every mode the user can pick, so no case leans on whatever the ambient
		// EditorPerProjectUserSettings.ini happens to carry. Compared as wire strings so a
		// failure names the mode that actually reached the descriptor.
		for (const EAIAssistantToolAccessPreference Mode :
			{
				EAIAssistantToolAccessPreference::None,
				EAIAssistantToolAccessPreference::Read,
				EAIAssistantToolAccessPreference::Write,
				EAIAssistantToolAccessPreference::Execute,
				EAIAssistantToolAccessPreference::Auto,
			})
		{
			It(FString::Printf(
				TEXT("should send the %s tool access mode the user setting carries"),
				*LexToString(Mode)),
				[this, Mode]
				{
					TSharedRef<EAIAssistantToolAccessPreference> Preference = MakeShared<EAIAssistantToolAccessPreference>(Mode);
					FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostServices(Preference));

					auto AgentEnvironment =
						WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(false);

					(void)TestEqual(
						TEXT("ToolAccessMode"),
						LexToString(
							AgentEnvironment->Descriptor.UserPreferences.ToolAccessMode),
						LexToString(Mode));
				});
		}

		It(TEXT("should use the default tool access mode when the host callback is empty"), [this]
			{
				FWebHostServices HostServices;
				HostServices.GetDefaultToolAccessPreference = TFunction<EAIAssistantToolAccessPreference()>();
				FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
				const TUniquePtr<FAgentEnvironment> AgentEnvironment = WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(false);
				(void)TestEqual(TEXT("ToolAccessMode"), AgentEnvironment->Descriptor.UserPreferences.ToolAccessMode, EAIAssistantToolAccessPreference::None);
			});

		It(TEXT("should read the current tool access mode"), [this]
			{
				TSharedRef<EAIAssistantToolAccessPreference> Preference = MakeShared<EAIAssistantToolAccessPreference>(EAIAssistantToolAccessPreference::Read);
				FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostServices(Preference));
				*Preference = EAIAssistantToolAccessPreference::Execute;
				auto AgentEnvironment = WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(false);
				(void)TestEqual(TEXT("ToolAccessMode"), AgentEnvironment->Descriptor.UserPreferences.ToolAccessMode, EAIAssistantToolAccessPreference::Execute);
			});

		It(TEXT("should send the project id the host published"), [this]
			{
				IConsoleVariable* ProjectIdConsoleVariable = FindProjectIdConsoleVariable();
				if (!TestNotNull(TEXT("ProjectIdConsoleVariable"), ProjectIdConsoleVariable) ||
					!ProjectIdConsoleVariable)
				{
					return;
				}
				ScopedProjectIdConsoleVariableRestorer Restorer;
				ProjectIdConsoleVariable->Set(FirstProjectId);

				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true);

				TestEqual(
					TEXT("ProjectId"),
					AgentEnvironment->Descriptor.ProjectId, FirstProjectId);
			});

		// A UEFN session can open a different island without reloading the assistant page, so
		// the descriptor has to carry the project that is open when it is built, not the one
		// that was open when the assistant started.
		It(TEXT("should send the project id current when the environment is built"), [this]
			{
				IConsoleVariable* ProjectIdConsoleVariable = FindProjectIdConsoleVariable();
				if (!TestNotNull(TEXT("ProjectIdConsoleVariable"), ProjectIdConsoleVariable) ||
					!ProjectIdConsoleVariable)
				{
					return;
				}
				ScopedProjectIdConsoleVariableRestorer Restorer;
				ProjectIdConsoleVariable->Set(FirstProjectId);

				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				ProjectIdConsoleVariable->Set(SecondProjectId);
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true);

				TestEqual(
					TEXT("ProjectId"),
					AgentEnvironment->Descriptor.ProjectId, SecondProjectId);
			});

		It(TEXT("should send an empty project id when the host published none"), [this]
			{
				IConsoleVariable* ProjectIdConsoleVariable = FindProjectIdConsoleVariable();
				if (!TestNotNull(TEXT("ProjectIdConsoleVariable"), ProjectIdConsoleVariable) ||
					!ProjectIdConsoleVariable)
				{
					return;
				}
				ScopedProjectIdConsoleVariableRestorer Restorer;
				ProjectIdConsoleVariable->Set(TEXT(""));

				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true);

				TestTrue(
					TEXT("ProjectIdEmpty"),
					AgentEnvironment->Descriptor.ProjectId.IsEmpty());
			});

		It(TEXT("sends the analytics app id and session id the host reports in either UEFN mode"),
			[this]
			{
				FWebApplicationWithTracker WebApplicationWithTracker(
					*this, FString(), MakeHostServicesWithAnalytics(MakeTestAnalyticsContext()));
				for (const bool bUseUefnMode : {false, true})
				{
					FSpyWebApplication& WebApplication = *WebApplicationWithTracker.WebApplication;
					const TUniquePtr<FAgentEnvironment> AgentEnvironment =
						WebApplication.GetAgentEnvironmentForTest(bUseUefnMode);
					const FString ModeLabel = bUseUefnMode ? TEXT("UEFN") : TEXT("UE");
					TestEqual(
						*FString::Printf(TEXT("AppId in %s mode"), *ModeLabel),
						AgentEnvironment->Descriptor.AppId, FString(TestAnalyticsAppId));
					TestEqual(
						*FString::Printf(TEXT("SessionId in %s mode"), *ModeLabel),
						AgentEnvironment->Descriptor.SessionId, FString(TestAnalyticsSessionId));
				}
			});

		It(TEXT("sends an empty app id and session id when the host reports no analytics context"),
			[this]
			{
				FWebApplicationWithTracker WebApplicationWithTracker(*this);
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(false);

				TestTrue(TEXT("AppIdEmpty"), AgentEnvironment->Descriptor.AppId.IsEmpty());
				TestTrue(TEXT("SessionIdEmpty"), AgentEnvironment->Descriptor.SessionId.IsEmpty());
			});

		It(TEXT("sends the host's own project id outside UEFN mode"), [this]
			{
				IConsoleVariable* ProjectIdConsoleVariable = FindProjectIdConsoleVariable();
				if (!TestNotNull(TEXT("ProjectIdConsoleVariable"), ProjectIdConsoleVariable) ||
					!ProjectIdConsoleVariable)
				{
					return;
				}
				ScopedProjectIdConsoleVariableRestorer Restorer;
				ProjectIdConsoleVariable->Set(FirstProjectId);

				FWebApplicationWithTracker WebApplicationWithTracker(
					*this, FString(), MakeHostServicesWithAnalytics(MakeTestAnalyticsContext()));
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(false);

				TestEqual(
					TEXT("ProjectId"),
					AgentEnvironment->Descriptor.ProjectId, FString(TestAnalyticsProjectId));
			});

		It(TEXT("ignores the host's own project id in UEFN mode"), [this]
			{
				IConsoleVariable* ProjectIdConsoleVariable = FindProjectIdConsoleVariable();
				if (!TestNotNull(TEXT("ProjectIdConsoleVariable"), ProjectIdConsoleVariable) ||
					!ProjectIdConsoleVariable)
				{
					return;
				}
				ScopedProjectIdConsoleVariableRestorer Restorer;
				ProjectIdConsoleVariable->Set(TEXT(""));

				FWebApplicationWithTracker WebApplicationWithTracker(
					*this, FString(), MakeHostServicesWithAnalytics(MakeTestAnalyticsContext()));
				const TUniquePtr<FAgentEnvironment> AgentEnvironment =
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true);

				TestTrue(TEXT("ProjectIdEmpty"), AgentEnvironment->Descriptor.ProjectId.IsEmpty());
			});

		It(TEXT("rebuilds the environment when the host's analytics context changes"), [this]
			{
				TSharedRef<FWebHostAnalyticsContext> AnalyticsContext =
					MakeShared<FWebHostAnalyticsContext>(MakeTestAnalyticsContext());
				TSharedRef<TFunction<void()>> NotifyAnalyticsContextChanged =
					MakeShared<TFunction<void()>>();
				FWebHostServices HostServices;
				HostServices.GetAnalyticsContext = [AnalyticsContext]() -> FWebHostAnalyticsContext
				{
					return *AnalyticsContext;
				};
				HostServices.SubscribeToAnalyticsContextChanges =
					[NotifyAnalyticsContextChanged](TFunction<void()> OnChanged)
						-> TArray<UE::ToolsetRegistry::FDelegateHandleRaii>
					{
						*NotifyAnalyticsContextChanged = MoveTemp(OnChanged);
						return {};
					};
				FWebApplicationWithTracker WebApplicationWithTracker(
					*this, FString(), MoveTemp(HostServices));
				if (!WebApplicationWithTracker.EnsureInitialized())
				{
					return;
				}
				const bool bSubscribed = static_cast<bool>(*NotifyAnalyticsContextChanged);
				if (!TestTrue(TEXT("SubscribedToAnalyticsContextChanges"), bSubscribed))
				{
					return;
				}

				AnalyticsContext->SessionId = TEXT("{9F8E7D6C-5B4A-3928-1706-F5E4D3C2B1A0}");
				(*NotifyAnalyticsContextChanged)();
				FTSTicker::GetCoreTicker().Tick(10.0f);

				const TUniquePtr<FAgentEnvironmentHandle> AgentEnvironment =
					WebApplicationWithTracker.TestExpectAddAgentEnvironment();
				if (!TestTrue(TEXT("RebuiltEnvironment"), AgentEnvironment.IsValid())
					|| !AgentEnvironment)
				{
					return;
				}
				WebApplicationWithTracker.TestExpectSetAgentEnvironment(AgentEnvironment->Id);
			});
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageNoHiddenContext,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageNoHiddenContext",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageNoHiddenContext::RunTest(
		const FString& UnusedParameters)
	{
		const TCHAR* VisibleMessage = TEXT("hello");
		auto MessageOptions = CreateUserMessage(VisibleMessage, TEXT(""));
		(void)TestFalse(TEXT("ConversationId"), MessageOptions.ConversationId.IsSet());
		auto& Message = MessageOptions.Message;
		(void)TestEqual(TEXT("MessageRole"), Message.MessageRole, EMessageRole::User);
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 1)) return false;

		auto& MessageContent = Message.MessageContent[0];
		if (!(TestEqual(TEXT("ContentType"), MessageContent.ContentType,
				EMessageContentType::Text) &&
			TestTrue(TEXT("VisibleToUser"), MessageContent.bVisibleToUser)))
		{
			return false;
		}
		auto& TextMessageContent = MessageContent.Content.Get<FTextMessageContent>();
		(void)TestEqual(TEXT("VisibleText"), TextMessageContent.Text, VisibleMessage);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageHiddenContext,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageHiddenContext",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageHiddenContext::RunTest(
		const FString& UnusedParameters)
	{
		const TCHAR* VisibleMessage = TEXT("hello");
		const TCHAR* HiddenContext = TEXT("hidden context");
		auto MessageOptions = CreateUserMessage(VisibleMessage, HiddenContext);
		(void)TestFalse(TEXT("ConversationId"), MessageOptions.ConversationId.IsSet());
		auto& Message = MessageOptions.Message;
		(void)TestEqual(TEXT("MessageRole"), Message.MessageRole, EMessageRole::User);
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 2)) return false;

		auto& VisibleMessageContent = Message.MessageContent[0];
		auto& HiddenMessageContent = Message.MessageContent[1];
		if (!(
			TestEqual(
				TEXT("VisibleContentType"), VisibleMessageContent.ContentType,
				EMessageContentType::Text) &&
			TestTrue(TEXT("VisibleContentVisibleToUser"), VisibleMessageContent.bVisibleToUser) &&
			TestEqual(
				TEXT("HiddenContentType"), HiddenMessageContent.ContentType,
				EMessageContentType::Text) &&
			TestFalse(TEXT("HiddenContentVisibleToUser"), HiddenMessageContent.bVisibleToUser)))
		{
			return false;
		}
		auto& VisibleTextMessageContent = VisibleMessageContent.Content.Get<FTextMessageContent>();
		(void)TestEqual(TEXT("VisibleText"), VisibleTextMessageContent.Text, VisibleMessage);
	
		auto& HiddenTextMessageContent = HiddenMessageContent.Content.Get<FTextMessageContent>();
		(void)TestEqual(TEXT("HiddenText"), HiddenTextMessageContent.Text, HiddenContext);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageImageContent,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageImageContent",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageImageContent::RunTest(
		const FString& UnusedParameters)
	{
		// Mixed ordered content: text then image. Authored order must be preserved
		// and the image must serialize as an FImageMessageContent block.
		const TCHAR* VisibleText = TEXT("look at this");
		FAIAssistantContentItem ImageItem;
		ImageItem.Type = EAIAssistantContentItemType::Image;
		ImageItem.MimeType = TEXT("image/png");
		ImageItem.Data = TEXT("QUJD");
		auto MessageOptions = CreateUserMessage(
			{ FAIAssistantContentItem::MakeText(VisibleText), ImageItem }, TEXT(""));

		auto& Message = MessageOptions.Message;
		(void)TestEqual(TEXT("MessageRole"), Message.MessageRole, EMessageRole::User);
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 2)) return false;

		auto& TextContent = Message.MessageContent[0];
		auto& ImageContent = Message.MessageContent[1];
		if (!(
			TestEqual(TEXT("TextContentType"), TextContent.ContentType,
				EMessageContentType::Text) &&
			TestEqual(TEXT("ImageContentType"), ImageContent.ContentType,
				EMessageContentType::Image) &&
			TestTrue(TEXT("ImageVisibleToUser"), ImageContent.bVisibleToUser)))
		{
			return false;
		}
		(void)TestEqual(TEXT("TextText"),
			TextContent.Content.Get<FTextMessageContent>().Text, VisibleText);
		const FImageMessageContent& Image = ImageContent.Content.Get<FImageMessageContent>();
		(void)TestEqual(TEXT("ImageMimeType"), Image.MimeType, FString(TEXT("image/png")));
		(void)TestEqual(TEXT("ImageData"), Image.Data, FString(TEXT("QUJD")));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageImageWithHiddenContext,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageImageWithHiddenContext",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageImageWithHiddenContext::RunTest(
		const FString& UnusedParameters)
	{
		// [text, image] + hidden context -> 3 blocks: text (visible), image
		// (visible), then the hidden-context text block LAST and not visible.
		FAIAssistantContentItem ImageItem;
		ImageItem.Type = EAIAssistantContentItemType::Image;
		ImageItem.MimeType = TEXT("image/png");
		ImageItem.Data = TEXT("QUJD");
		auto MessageOptions = CreateUserMessage(
			{ FAIAssistantContentItem::MakeText(TEXT("look at this")), ImageItem },
			TEXT("hidden context"));

		auto& Message = MessageOptions.Message;
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 3)) return false;
		(void)TestEqual(TEXT("Block0Type"), Message.MessageContent[0].ContentType,
			EMessageContentType::Text);
		(void)TestTrue(TEXT("Block0Visible"), Message.MessageContent[0].bVisibleToUser);
		(void)TestEqual(TEXT("Block1Type"), Message.MessageContent[1].ContentType,
			EMessageContentType::Image);
		(void)TestTrue(TEXT("Block1Visible"), Message.MessageContent[1].bVisibleToUser);
		(void)TestEqual(TEXT("Block2Type"), Message.MessageContent[2].ContentType,
			EMessageContentType::Text);
		(void)TestFalse(TEXT("Block2Hidden"), Message.MessageContent[2].bVisibleToUser);
		(void)TestEqual(TEXT("HiddenText"),
			Message.MessageContent[2].Content.Get<FTextMessageContent>().Text,
			FString(TEXT("hidden context")));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageImageOnly,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageImageOnly",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageImageOnly::RunTest(
		const FString& UnusedParameters)
	{
		// A single image, no text, no hidden context -> exactly one image block.
		FAIAssistantContentItem ImageItem;
		ImageItem.Type = EAIAssistantContentItemType::Image;
		ImageItem.MimeType = TEXT("image/jpeg");
		ImageItem.Data = TEXT("QUJD");
		auto MessageOptions = CreateUserMessage({ ImageItem }, TEXT(""));

		auto& Message = MessageOptions.Message;
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 1)) return false;
		(void)TestEqual(TEXT("Block0Type"), Message.MessageContent[0].ContentType,
			EMessageContentType::Image);
		(void)TestTrue(TEXT("Block0Visible"), Message.MessageContent[0].bVisibleToUser);
		const FImageMessageContent& Img =
			Message.MessageContent[0].Content.Get<FImageMessageContent>();
		(void)TestEqual(TEXT("Mime"), Img.MimeType, FString(TEXT("image/jpeg")));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateUserMessageSkipsEmptyText,
		"AIAssistant.Assistant.WebApplication.CreateUserMessageSkipsEmptyText",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateUserMessageSkipsEmptyText::RunTest(
		const FString& UnusedParameters)
	{
		// An empty text item is skipped, matching the text-only overload. This is
		// what keeps SendTextMessageAndGetReply(""), which now routes through a
		// single empty MakeText item, producing only the hidden block as before.
		auto MessageOptions = CreateUserMessage(
			{ FAIAssistantContentItem::MakeText(TEXT("")) }, TEXT("hidden context"));

		auto& Message = MessageOptions.Message;
		if (!TestEqual(TEXT("MessageContentNum"), Message.MessageContent.Num(), 1)) return false;
		(void)TestEqual(TEXT("Block0Type"), Message.MessageContent[0].ContentType,
			EMessageContentType::Text);
		(void)TestFalse(TEXT("Block0Hidden"), Message.MessageContent[0].bVisibleToUser);
		(void)TestEqual(TEXT("HiddenText"),
			Message.MessageContent[0].Content.Get<FTextMessageContent>().Text,
			FString(TEXT("hidden context")));
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestConstruct,
		"AIAssistant.Assistant.WebApplication.Construct",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestConstruct::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		(void)TestEqual(
			TEXT("LoadState"),
			WebApplication->GetLoadState(),
			FWebApplication::ELoadState::NotLoaded);
		return TestEqual(
			TEXT("NoWebApis"),
			WebApplicationWithTracker.WebApiTracker.WebApis.Num(),
			0);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestOnBeforeNavigation,
		"AIAssistant.Assistant.WebApplication.OnBeforeNavigation",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestOnBeforeNavigation::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		(void)TestEqual(
			TEXT("StillLoading"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::NotLoaded);
	
		WebApplication->OnBeforeNavigation(
			TEXT("https://not.assistant.url"), CreateWebNavigationRequestForLink());
		(void)TestEqual(
			TEXT("StillLoading"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::NotLoaded);
		return true;
	}

	// Stands in for one browser window. Declare it before the web application so its fakes outlive
	// the application's host.
	struct FFakeAgentProcessHostEnvironment
	{
		FWebHostServices CreateHostServices()
		{
			FWebHostServices HostServices;
			HostServices.CreateAgentProcessHost = [this]() -> TUniquePtr<FAgentProcessHost>
				{
					FConfig Config;
					Config.Agent.Emplace().Command = TEXT("run-agent");
					return MakeUnique<FAgentProcessHost>(
						JavaScriptExecutor, AgentProcessDelegateOwner.Get(), MoveTemp(Config),
						ProcessFactory.Get(), UnbindDelegate);
				};
			return HostServices;
		}

		// Null until a host has needed the page object.
		UAIAssistantAgentProcessDelegate* GetPageObject() const
		{
			const FFakeWebJavaScriptDelegateBinder::BoundObject* Bound =
				JavaScriptDelegateBinder.BoundObjects.Find(UAIAssistantAgentProcessDelegate::Name);
			return Bound ? Cast<UAIAssistantAgentProcessDelegate>(Bound->Object.Get()) : nullptr;
		}

		// Return null when no page object is bound or the page call did not start an agent.
		FFakeAgentProcess* Open()
		{
			UAIAssistantAgentProcessDelegate* PageObject = GetPageObject();
			if (PageObject == nullptr)
			{
				return nullptr;
			}
			const int32 NumLaunchedBefore = ProcessFactory.LaunchedProcesses.Num();
			FAgentProcessDelegateAccessor::CallOpen(*PageObject, TEXT("1"));
			return ProcessFactory.LaunchedProcesses.Num() > NumLaunchedBefore
				? &ProcessFactory.LastLaunched()
				: nullptr;
		}

		FFakeWebJavaScriptExecutor JavaScriptExecutor;
		FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
		FSimpleMulticastDelegate UnbindDelegate;
		// Stands in for the browser's check of the page it shows now.
		bool bCurrentPageAllowed = true;
		FAgentProcessDelegateOwner AgentProcessDelegateOwner{
			JavaScriptDelegateBinder, [this]() -> bool { return bCurrentPageAllowed; }, UnbindDelegate};
		FFakeAgentProcessFactory ProcessFactory;
	};

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestOnBeforeNavigationEndsAgents,
		"AIAssistant.Assistant.WebApplication.OnBeforeNavigationEndsAgents",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestOnBeforeNavigationEndsAgents::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		FFakeAgentProcess* Agent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("Agent"), Agent))
		{
			return false;
		}

		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		TestEqual(TEXT("NumCloseCalls"), Agent->NumCloseCalls, 1);

		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		FFakeAgentProcess* NextAgent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("NextAgent"), NextAgent))
		{
			return false;
		}
		return TestEqual(TEXT("NextAgentNumCloseCalls"), NextAgent->NumCloseCalls, 0);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestSubFrameNavigationKeepsAgents,
		"AIAssistant.Assistant.WebApplication.SubFrameNavigationKeepsAgents",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestSubFrameNavigationKeepsAgents::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		FFakeAgentProcess* Agent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("Agent"), Agent))
		{
			return false;
		}

		FWebNavigationRequest Request = CreateWebNavigationRequestForLink();
		Request.bIsMainFrame = false;
		WebApplication->OnBeforeNavigation(TEXT("https://embedded.frame"), Request);
		return TestEqual(TEXT("NumCloseCalls"), Agent->NumCloseCalls, 0);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestSwitchAgentProcessHostInPlace,
		"AIAssistant.Assistant.WebApplication.SwitchAgentProcessHostInPlace",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestSwitchAgentProcessHostInPlace::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		const UAIAssistantAgentProcessDelegate* PageObject = AgentProcessHostEnvironment.GetPageObject();
		FFakeAgentProcess* Agent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("Agent"), Agent))
		{
			return false;
		}

		const TArray<FString>& Events = AgentProcessHostEnvironment.JavaScriptExecutor.ExecutedJavaScriptText;
		const int32 NumEventsBeforeService = Events.Num();
		WebApplication->SwitchAgentProcessHost(nullptr, {});
		TestEqual(TEXT("NumCloseCallsForService"), Agent->NumCloseCalls, 1);
		if (TestEqual(TEXT("NumEventsForService"), Events.Num(), NumEventsBeforeService + 1))
		{
			TestTrue(TEXT("ReportsExitForService"), Events.Last().Contains(TEXT("exited")));
		}
		TestNull(TEXT("AgentForService"), AgentProcessHostEnvironment.Open());

		FConfig Config;
		Config.Agent.Emplace().Command = TEXT("run-agent");
		WebApplication->SwitchAgentProcessHost(
			MakeShared<const FConfig>(Config),
			AgentProcessHostEnvironment.CreateHostServices().CreateAgentProcessHost);
		FFakeAgentProcess* NextAgent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("NextAgent"), NextAgent))
		{
			return false;
		}

		Config.Agent->Command = TEXT("run-other-agent");
		WebApplication->SwitchAgentProcessHost(
			MakeShared<const FConfig>(Config),
			AgentProcessHostEnvironment.CreateHostServices().CreateAgentProcessHost);
		TestEqual(TEXT("NumCloseCallsForOtherAgent"), NextAgent->NumCloseCalls, 1);
		TestTrue(TEXT("KeepsPageObject"), AgentProcessHostEnvironment.GetPageObject() == PageObject);
		TestEqual(TEXT("NumBinds"), AgentProcessHostEnvironment.JavaScriptDelegateBinder.NumBinds, 1);
		if (!TestNotNull(TEXT("OtherAgent"), AgentProcessHostEnvironment.Open()))
		{
			return false;
		}
		return TestEqual(
			TEXT("LastCommand"), AgentProcessHostEnvironment.ProcessFactory.RequestedCommands.Last(),
			FString(TEXT("run-other-agent")));
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestSwitchAgentProcessHostWaitsForMainUrl,
		"AIAssistant.Assistant.WebApplication.SwitchAgentProcessHostWaitsForMainUrl",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestSwitchAgentProcessHostWaitsForMainUrl::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		WebApplication->SwitchAgentProcessHost(nullptr, {});

		FConfig Config;
		Config.Agent.Emplace().Command = TEXT("run-agent");
		WebApplication->SwitchAgentProcessHost(
			MakeShared<const FConfig>(Config),
			AgentProcessHostEnvironment.CreateHostServices().CreateAgentProcessHost,
			/*bBindCurrentPage=*/false);
		TestNull(TEXT("AgentOutsideMainUrl"), AgentProcessHostEnvironment.Open());
		WebApplication->SwitchAgentProcessHost(
			MakeShared<const FConfig>(Config),
			AgentProcessHostEnvironment.CreateHostServices().CreateAgentProcessHost);
		return TestNotNull(TEXT("AgentInsideMainUrl"), AgentProcessHostEnvironment.Open());
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentProcessBridgeAnswersBeforePageLoad,
		"AIAssistant.Assistant.WebApplication.AgentProcessBridgeAnswersBeforePageLoad",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentProcessBridgeAnswersBeforePageLoad::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		const TMap<FString, FFakeWebJavaScriptDelegateBinder::BoundObject>& BoundObjects =
			AgentProcessHostEnvironment.JavaScriptDelegateBinder.BoundObjects;
		if (!TestTrue(TEXT("BoundOnLoad"), BoundObjects.Contains(UAIAssistantAgentProcessDelegate::Name)))
		{
			return false;
		}

		// A reloaded assistant page starts its agents before its load completes.
		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		TestTrue(TEXT("BoundWhileNavigating"), BoundObjects.Contains(UAIAssistantAgentProcessDelegate::Name));
		TestNotNull(TEXT("AgentBeforeLoad"), AgentProcessHostEnvironment.Open());
		return TestEqual(TEXT("NumBinds"), AgentProcessHostEnvironment.JavaScriptDelegateBinder.NumBinds, 1);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestRedirectDisallowsAgentProcessBridge,
		"AIAssistant.Assistant.WebApplication.RedirectDisallowsAgentProcessBridge",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestRedirectDisallowsAgentProcessBridge::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		UAIAssistantAgentProcessDelegate* PageObject = AgentProcessHostEnvironment.GetPageObject();
		if (!TestNotNull(TEXT("PageObject"), PageObject) || PageObject == nullptr)
		{
			return false;
		}

		FFakeAgentProcess* Agent = AgentProcessHostEnvironment.Open();
		if (!TestNotNull(TEXT("AgentBeforeRedirect"), Agent))
		{
			return false;
		}
		const TArray<FString>& Events = AgentProcessHostEnvironment.JavaScriptExecutor.ExecutedJavaScriptText;
		const int32 NumEventsBeforeRedirect = Events.Num();

		// A redirect the navigation callbacks do not see leaves the browser on another page.
		AgentProcessHostEnvironment.bCurrentPageAllowed = false;
		TestNull(TEXT("AgentAfterRedirect"), AgentProcessHostEnvironment.Open());
		FAgentProcessDelegateAccessor::CallEnvironment(*PageObject, TEXT("2"));
		TestEqual(TEXT("NumEventsAfterRedirect"), Events.Num(), NumEventsBeforeRedirect);

		// The earlier page's agent must not send its output to the page outside main_url.
		AddExpectedMessage(TEXT("agents are off until it returns to main_url"), ELogVerbosity::Warning);
		WebApplicationWithTracker.WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/false);
		return TestEqual(TEXT("NumCloseCalls"), Agent->NumCloseCalls, 1);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCurrentPageDecidesAgentProcessBridge,
		"AIAssistant.Assistant.WebApplication.CurrentPageDecidesAgentProcessBridge",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCurrentPageDecidesAgentProcessBridge::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}

		AddExpectedMessage(TEXT("agents are off until it returns to main_url"), ELogVerbosity::Warning);
		WebApplication->OnBeforeNavigation(
			TEXT("https://elsewhere.example/"), CreateWebNavigationRequestForLink());
		AgentProcessHostEnvironment.bCurrentPageAllowed = false;
		WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/false);
		// The page outside main_url still sees the permanent page object, which ignores it.
		TestNotNull(TEXT("PageObjectOutsideMainUrl"), AgentProcessHostEnvironment.GetPageObject());
		TestNull(TEXT("AgentOutsideMainUrl"), AgentProcessHostEnvironment.Open());

		// The browser's current page alone decides, before the main page finishes loading.
		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		AgentProcessHostEnvironment.bCurrentPageAllowed = true;
		return TestNotNull(TEXT("AgentOnMainUrl"), AgentProcessHostEnvironment.Open());
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadsBindAgentProcessBridgeOnce,
		"AIAssistant.Assistant.WebApplication.PageLoadsBindAgentProcessBridgeOnce",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadsBindAgentProcessBridgeOnce::RunTest(
		const FString& UnusedParameters)
	{
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		FWebApplicationWithTracker WebApplicationWithTracker(
			*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		// A frame inside the page also completes the loading state, without a main-frame navigation.
		WebApplication->OnPageLoadComplete();
		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		WebApplication->OnPageLoadComplete();

		const FFakeWebJavaScriptDelegateBinder& Binder = AgentProcessHostEnvironment.JavaScriptDelegateBinder;
		const FFakeWebJavaScriptDelegateBinder::BoundObject* Bound =
			Binder.BoundObjects.Find(UAIAssistantAgentProcessDelegate::Name);
		if (!TestNotNull(TEXT("Bound"), Bound))
		{
			return false;
		}
		TestTrue(TEXT("IsPermanent"), Bound->bIsPermanent);
		TestEqual(TEXT("NumBinds"), Binder.NumBinds, 1);
		TestEqual(TEXT("NumUnbinds"), Binder.NumUnbinds, 0);
		return TestNotNull(TEXT("Agent"), AgentProcessHostEnvironment.Open());
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentModeSwitchesReuseAgentProcessBridge,
		"AIAssistant.Assistant.WebApplication.AgentModeSwitchesReuseAgentProcessBridge",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentModeSwitchesReuseAgentProcessBridge::RunTest(
		const FString& UnusedParameters)
	{
		// One browser window replaces its web application on each switch, and only external agent
		// mode supplies a host factory.
		FFakeAgentProcessHostEnvironment AgentProcessHostEnvironment;
		const FFakeWebJavaScriptDelegateBinder& Binder = AgentProcessHostEnvironment.JavaScriptDelegateBinder;
		{
			FWebApplicationWithTracker Unbridged(*this);
			if (!Unbridged.EnsureInitialized())
			{
				return false;
			}
			TestNull(TEXT("PageObjectBeforeAnyHost"), AgentProcessHostEnvironment.GetPageObject());
		}

		UAIAssistantAgentProcessDelegate* PageObject = nullptr;
		{
			FWebApplicationWithTracker Bridged(*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
			if (!Bridged.EnsureInitialized())
			{
				return false;
			}
			PageObject = AgentProcessHostEnvironment.GetPageObject();
			TestNotNull(TEXT("FirstBridgedAgent"), AgentProcessHostEnvironment.Open());
		}
		if (!TestNotNull(TEXT("PageObject"), PageObject) || PageObject == nullptr)
		{
			return false;
		}

		{
			FWebApplicationWithTracker Unbridged(*this);
			if (!Unbridged.EnsureInitialized())
			{
				return false;
			}
			TestTrue(TEXT("SameObjectWithoutHost"), AgentProcessHostEnvironment.GetPageObject() == PageObject);
			TestNull(TEXT("AgentWithoutHost"), AgentProcessHostEnvironment.Open());
		}

		FWebApplicationWithTracker Bridged(*this, FString(), AgentProcessHostEnvironment.CreateHostServices());
		if (!Bridged.EnsureInitialized())
		{
			return false;
		}
		TestTrue(TEXT("SameObjectWithNextHost"), AgentProcessHostEnvironment.GetPageObject() == PageObject);
		TestNotNull(TEXT("NextBridgedAgent"), AgentProcessHostEnvironment.Open());
		TestEqual(TEXT("NumBinds"), Binder.NumBinds, 1);
		return TestEqual(TEXT("NumUnbinds"), Binder.NumUnbinds, 0);
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentProcessHostFactoryPassesMcpServers,
		"AIAssistant.Assistant.WebApplication.AgentProcessHostFactoryPassesMcpServers",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentProcessHostFactoryPassesMcpServers::RunTest(
		const FString& UnusedParameters)
	{
		const FString EditorMcpServers(TEXT("[{\"name\":\"unreal-mcp\"}]"));
		FFakeWebJavaScriptExecutor JavaScriptExecutor;
		FFakeWebJavaScriptDelegateBinder JavaScriptDelegateBinder;
		FSimpleMulticastDelegate UnbindDelegate;
		FAgentProcessDelegateOwner AgentProcessDelegateOwner(
			JavaScriptDelegateBinder, []() -> bool { return true; }, UnbindDelegate);
		FConfig Config;
		Config.Agent.Emplace().Command = TEXT("run-agent");
		const TUniquePtr<FAgentProcessHost> Host = FSpyWebApplication::CreateAgentProcessHostFactoryForTest(
			JavaScriptExecutor, AgentProcessDelegateOwner, Config, UnbindDelegate,
			[&EditorMcpServers]() -> TOptional<FString> { return EditorMcpServers; })();
		const FFakeWebJavaScriptDelegateBinder::BoundObject* Bound =
			JavaScriptDelegateBinder.BoundObjects.Find(UAIAssistantAgentProcessDelegate::Name);
		UAIAssistantAgentProcessDelegate* PageObject =
			Bound ? Cast<UAIAssistantAgentProcessDelegate>(Bound->Object.Get()) : nullptr;
		if (!TestNotNull(TEXT("PageObject"), PageObject) || PageObject == nullptr)
		{
			return false;
		}
		AddExpectedMessage(
			TEXT("given the editor's MCP server"),
			ELogVerbosity::Display, EAutomationExpectedMessageFlags::Contains,
			/*Occurrences=*/1, /*IsRegex=*/false);

		FAgentProcessDelegateAccessor::CallEnvironment(*PageObject, TEXT("1"));

		if (!TestEqual(TEXT("NumEvents"), JavaScriptExecutor.ExecutedJavaScriptText.Num(), 1))
		{
			return false;
		}
		return TestTrue(
			TEXT("CarriesEditorMcpServers"),
			JavaScriptExecutor.ExecutedJavaScriptText[0].Contains(TEXT("\"mcpServers\":") + EditorMcpServers));
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentEnvironmentRestoredAfterReload,
		"AIAssistant.Assistant.WebApplication.AgentEnvironmentRestoredAfterReload",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentEnvironmentRestoredAfterReload::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;

		// Initial load. Environment should be configured.
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Simulate the navigation triggered by sign-in.
		WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());

		// The page reloads after sign-in completes.
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestOnPageLoadError,
		"AIAssistant.Assistant.WebApplication.OnPageLoadError",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestOnPageLoadError::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		(void)WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		WebApplication->OnPageLoadError();
		(void)TestEqual(
			TEXT("ErrorOccurred"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::Error);
		return true;
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationLoadStateSpec,
		"AIAssistant.Assistant.WebApplication.LoadState",
		AIAssistantTest::Flags)

		using ELoadState = FWebApplication::ELoadState;

		TUniquePtr<FWebApplicationWithTracker> WebApplicationWithTracker;

		static bool IsLegal(ELoadState From, ELoadState To)
		{
			return FAIAssistantWebApplicationAccessor::IsLegalLoadTransition(From, To);
		}

		// Availability checks across every web API the application has created, since a reset
		// replaces the web API a later check would run on.
		int32 CountAvailabilityChecks() const
		{
			int32 Checks = 0;
			for (const TSharedPtr<FFakeWebApiWithFakeJavaScriptEnvironment>& Environment :
				WebApplicationWithTracker->WebApiTracker.WebApis)
			{
				Checks += Environment->WebApi->FindExecutedAsyncFunctions(
					TEXT(""), FFakeWebApi::GetWebApiAvailableFunction()).Num();
			}
			return Checks;
		}

		// Counts the errors and warnings logged to LogAIAssistant while it is in scope.
		class FScopedLogProblemCounter : public FOutputDevice
		{
		public:
			FScopedLogProblemCounter()
			{
				// Delivers what was logged before this scope to the devices already attached, so
				// none of it is counted here.
				GLog->Flush();
				GLog->AddOutputDevice(this);
				// Attaching replays the log's backlog while backlog capture is on, so counting
				// starts only once the device is attached.
				bCounting = true;
			}

			virtual ~FScopedLogProblemCounter() override
			{
				GLog->RemoveOutputDevice(this);
			}

			virtual void Serialize(
				const TCHAR* Message, ELogVerbosity::Type Verbosity, const FName& Category) override
			{
				if (bCounting
					&& (Verbosity & ELogVerbosity::VerbosityMask) <= ELogVerbosity::Warning
					&& Category == LogAIAssistant.GetCategoryName())
				{
					++Count;
				}
			}

			int32 GetCount() const
			{
				// The log reaches its output devices asynchronously.
				GLog->Flush();
				return Count;
			}

		private:
			std::atomic<int32> Count = 0;
			std::atomic<bool> bCounting = false;
		};

	END_DEFINE_SPEC(FAIAssistantWebApplicationLoadStateSpec)

	void FAIAssistantWebApplicationLoadStateSpec::Define()
	{
		BeforeEach([this]
		{
			WebApplicationWithTracker = MakeUnique<FWebApplicationWithTracker>(*this);
		});

		AfterEach([this]
		{
			WebApplicationWithTracker.Reset();
		});

		Describe(TEXT("IsLegalLoadTransition"), [this]
		{
			It(TEXT("allows each step of a load in order"), [this]
			{
				TestTrue(TEXT("NotLoadedToPageLoaded"),
					IsLegal(ELoadState::NotLoaded, ELoadState::PageLoaded));
				TestTrue(TEXT("PageLoadedToAvailable"),
					IsLegal(ELoadState::PageLoaded, ELoadState::Available));
				TestTrue(TEXT("PageLoadedToAwaitingChallenge"),
					IsLegal(ELoadState::PageLoaded, ELoadState::AwaitingChallenge));
				TestTrue(TEXT("AvailableToComplete"),
					IsLegal(ELoadState::Available, ELoadState::Complete));
				TestTrue(TEXT("CompleteToComplete"),
					IsLegal(ELoadState::Complete, ELoadState::Complete));
			});

			It(TEXT("allows a reset or a failure from any state"), [this]
			{
				for (ELoadState From : { ELoadState::NotLoaded, ELoadState::PageLoaded,
					ELoadState::AwaitingChallenge, ELoadState::Available, ELoadState::Complete,
					ELoadState::Error })
				{
					TestTrue(TEXT("ToNotLoaded"), IsLegal(From, ELoadState::NotLoaded));
					TestTrue(TEXT("ToError"), IsLegal(From, ELoadState::Error));
				}
			});

			It(TEXT("refuses a step that skips the one before it"), [this]
			{
				TestFalse(TEXT("NotLoadedToAvailable"),
					IsLegal(ELoadState::NotLoaded, ELoadState::Available));
				TestFalse(TEXT("PageLoadedToComplete"),
					IsLegal(ELoadState::PageLoaded, ELoadState::Complete));
				TestFalse(TEXT("ErrorToPageLoaded"),
					IsLegal(ELoadState::Error, ELoadState::PageLoaded));
				TestFalse(TEXT("ErrorToComplete"),
					IsLegal(ELoadState::Error, ELoadState::Complete));
				TestFalse(TEXT("AwaitingChallengeToComplete"),
					IsLegal(ELoadState::AwaitingChallenge, ELoadState::Complete));
			});
		});

		Describe(TEXT("OnPageLoadComplete"), [this]
		{
			It(TEXT("leaves a failed application failed when a frame inside its page loads"),
				[this]
			{
				const TSharedPtr<FSpyWebApplication> WebApplication =
					WebApplicationWithTracker->WebApplication;
				WebApplicationWithTracker->NavigateToMainUrl();
				WebApplication->OnPageLoadError();
				const int32 WebApisBeforeFrameLoad =
					WebApplicationWithTracker->WebApiTracker.WebApis.Num();
				const int32 ChecksBeforeFrameLoad = CountAvailabilityChecks();

				WebApplication->OnPageLoadComplete();

				TestEqual(TEXT("StillFailed"), WebApplication->GetLoadState(), ELoadState::Error);
				TestFalse(TEXT("NotLoaded"),
					FAIAssistantWebApplicationAccessor::IsLoaded(*WebApplication));
				TestEqual(TEXT("NoNewWebApi"),
					WebApplicationWithTracker->WebApiTracker.WebApis.Num(), WebApisBeforeFrameLoad);
				TestEqual(TEXT("NoNewAvailabilityCheck"),
					CountAvailabilityChecks(), ChecksBeforeFrameLoad);
			});
		});

		Describe(TEXT("TryUpdateAgentEnvironment"), [this]
		{
			It(TEXT("ignores the canceled configuration of a page that a navigation replaced"),
				[this]
			{
				const TSharedPtr<FSpyWebApplication> WebApplication =
					WebApplicationWithTracker->WebApplication;
				WebApplicationWithTracker->NavigateToMainUrl();
				if (!TestTrue(TEXT("Available"),
					WebApplicationWithTracker->TestExpectIsInitialized()
					&& WebApplicationWithTracker->TestExpectUpdateGlobalLocale()))
				{
					return;
				}
				const TSharedPtr<FFakeWebApi> FakeWebApi = WebApplicationWithTracker->GetWebApi();
				if (!TestTrue(TEXT("HasWebApi"), FakeWebApi.IsValid()))
				{
					return;
				}
				const TArray<FFakeWebApi::FExecutedAsyncFunction> Configurations =
					FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
				if (!TestEqual(TEXT("OneConfiguration"), Configurations.Num(), 1))
				{
					return;
				}

				WebApplication->OnBeforeNavigation(
					WebApplicationWithTracker->Config.MainUrl, CreateWebNavigationRequestForLink());
				FakeWebApi->CompleteAsyncFunction(
					Configurations[0], UAIAssistantWebJavaScriptResultDelegate::CanceledError,
					true);

				TestEqual(TEXT("NotLoaded"), WebApplication->GetLoadState(), ELoadState::NotLoaded);
			});

			It(TEXT("logs no problem when exit cancels the calls that would reset the page"), [this]
			{
				WebApplicationWithTracker->NavigateToMainUrl();
				if (!TestTrue(TEXT("Available"),
					WebApplicationWithTracker->TestExpectIsInitialized()
					&& WebApplicationWithTracker->TestExpectUpdateGlobalLocale()))
				{
					return;
				}
				const TSharedPtr<FFakeWebApiWithFakeJavaScriptEnvironment> Environment =
					WebApplicationWithTracker->WebApiTracker.WebApis.Last();
				if (!TestEqual(TEXT("OneConfiguration"),
					Environment->WebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("addAgentEnvironment")).Num(), 1))
				{
					return;
				}

				FScopedLogProblemCounter LogProblemCounter;
				Environment->UnbindDelegate.Broadcast();

				TestEqual(TEXT("NoErrorsOrWarnings"), LogProblemCounter.GetCount(), 0);
			});

			It(TEXT("logs no problem when exit cancels its optional page callback registrations"),
				[this]
			{
				// Every host service that registers an optional page callback.
				FWebHostServices HostServices;
				HostServices.RevealAsset = [](const FString&) {};
				HostServices.RevealFolder = [](const FString&) {};
				HostServices.LocateAsset = [](const FString&) {};
				HostServices.OpenFile = [](const FString&) {};
				HostServices.SelectAgent = [](const FString&) {};
				HostServices.GetAvailableAgents =
					[](const TOptional<FExternalAgentLaunch>&) { return FAvailableAgents(); };
				HostServices.OpenSettings = [](const FOpenSettingsRequest&) {};
				HostServices.OpenInCodeEditor = [](const FOpenInCodeEditorRequest&) {};
				HostServices.ShowNotification =
					[](const FShowNotificationRequest&, TFunction<void()>) {};
				WebApplicationWithTracker = MakeUnique<FWebApplicationWithTracker>(
					*this, FString(), MoveTemp(HostServices));
				if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker->EnsureInitialized()))
				{
					return;
				}
				// Answered, because canceling any of them resets the page, and a reset makes the
				// optional registrations ignore their results before they look at them.
				const TSharedPtr<FFakeWebApi> FakeWebApi = WebApplicationWithTracker->GetWebApi();
				for (const TCHAR* ResettingRegistration :
					{ TEXT("registerOnConversationUpdate"), TEXT("registerOnPendingFileDecision") })
				{
					const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
						FakeWebApi->FindExecutedAsyncFunctions(nullptr, ResettingRegistration);
					if (!TestEqual(ResettingRegistration, Registrations.Num(), 1))
					{
						return;
					}
					FakeWebApi->CompleteAsyncFunction(Registrations[0], TEXT(""), false);
				}
				for (const TCHAR* OptionalRegistration :
					{ TEXT("registerOnNotificationCounts"), TEXT("registerOnAssetOpen"),
						TEXT("registerOnFolderOpen"), TEXT("registerOnAssetLocate"),
						TEXT("registerOnFileOpen"),
						TEXT("registerOnAgentSelect"), TEXT("registerOnOpenSettings"),
						TEXT("registerOnOpenInCodeEditor"), TEXT("registerOnShowNotification") })
				{
					TestEqual(OptionalRegistration,
						FakeWebApi->FindExecutedAsyncFunctions(nullptr, OptionalRegistration).Num(),
						1);
				}

				const TSharedPtr<FFakeWebApiWithFakeJavaScriptEnvironment> Environment =
					WebApplicationWithTracker->WebApiTracker.WebApis.Last();
				FScopedLogProblemCounter LogProblemCounter;
				Environment->UnbindDelegate.Broadcast();

				TestEqual(TEXT("NoErrorsOrWarnings"), LogProblemCounter.GetCount(), 0);
				const TSharedPtr<FSpyWebApplication> WebApplication =
					WebApplicationWithTracker->WebApplication;
				TestEqual(
					TEXT("StillComplete"), WebApplication->GetLoadState(), ELoadState::Complete);
			});
		});
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadNonMainPage,
		"AIAssistant.Assistant.WebApplication.PageLoadNonMainPage",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadNonMainPage::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		const TCHAR* NonAssistantPage = TEXT("https://unrealengine.com");
		(void)WebApplication->OnBeforeNavigation(
			NonAssistantPage, CreateWebNavigationRequestForLink());
		WebApplication->OnPageLoadComplete();
		TestFalse(TEXT("NotLoaded"), FAIAssistantWebApplicationAccessor::IsLoaded(*WebApplication));
		TestEqual(
			TEXT("PageLoadedWithoutTheAssistant"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::PageLoaded);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadMainPage,
		"AIAssistant.Assistant.WebApplication.PageLoadMainPage",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadMainPage::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		return WebApplicationWithTracker.EnsureInitialized();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadMainPageIsInitializedFails,
		"AIAssistant.Assistant.WebApplication.PageLoadMainPageIsInitializedFails",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadMainPageIsInitializedFails::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;

		FWebApiAvailability Result;
		(void)FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, TEXT(""), *FFakeWebApi::GetWebApiAvailableFunction(),
			TEXT(""), *Result.ToJson(false), false);

		(void)TestEqual(
			TEXT("NotLoaded"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::NotLoaded);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadMainPageIsInitializedFailsWithError,
		"AIAssistant.Assistant.WebApplication.PageLoadMainPageIsInitializedFailsWithError",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadMainPageIsInitializedFailsWithError::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		const TCHAR* ErrorJson = FWebApplicationWithTracker::ExpectJavaScriptError(*this);
		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;

		(void)FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, TEXT(""), *FFakeWebApi::GetWebApiAvailableFunction(),
			TEXT(""), ErrorJson, true);

		(void)TestEqual(
			TEXT("FailedToLoad"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::Error);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadChallenge,
		"AIAssistant.Assistant.WebApplication.PageLoadChallenge",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadChallenge::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;

		FWebApiAvailability Challenge;
		Challenge.bIsChallenge = true;
		(void)FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, TEXT(""), *FFakeWebApi::GetWebApiAvailableFunction(),
			TEXT(""), *Challenge.ToJson(false), false);

		(void)TestEqual(
			TEXT("AwaitingChallenge"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::AwaitingChallenge);
		// The bot check is not the assistant, so no web API call may reach it.
		TestFalse(TEXT("NotLoaded"), FAIAssistantWebApplicationAccessor::IsLoaded(*WebApplication));

		// Passing the check loads the main URL again, which runs the assistant.
		return WebApplicationWithTracker.EnsureInitialized();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadReplacedPageCheck,
		"AIAssistant.Assistant.WebApplication.PageLoadReplacedPageCheck",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadReplacedPageCheck::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;
		const TArray<FFakeWebApi::FExecutedAsyncFunction> Checks =
			FakeWebApi->FindExecutedAsyncFunctions(TEXT(""), FFakeWebApi::GetWebApiAvailableFunction());
		if (!TestEqual(TEXT("OneCheck"), Checks.Num(), 1)) return false;

		// Loading the next page resets the page state, which cancels the check of the page it replaces.
		(void)WebApplication->OnBeforeNavigation(
			WebApplicationWithTracker.Config.MainUrl, CreateWebNavigationRequestForLink());
		FakeWebApi->CompleteAsyncFunction(
			Checks[0], UAIAssistantWebJavaScriptResultDelegate::CanceledError, true);

		(void)TestEqual(
			TEXT("NotLoaded"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::NotLoaded);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadSubFrameKeepsPage,
		"AIAssistant.Assistant.WebApplication.PageLoadSubFrameKeepsPage",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadSubFrameKeepsPage::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;
		const int32 NumWebApis = WebApplicationWithTracker.WebApiTracker.WebApis.Num();

		// A frame inside the page navigates and finishes loading while the page's check runs.
		FWebNavigationRequest FrameRequest = CreateWebNavigationRequestForLink();
		FrameRequest.bIsMainFrame = false;
		WebApplication->OnBeforeNavigation(TEXT("https://embedded.frame"), FrameRequest);
		WebApplication->OnPageLoadComplete();

		(void)TestEqual(
			TEXT("SameWebApi"), WebApplicationWithTracker.WebApiTracker.WebApis.Num(), NumWebApis);
		(void)TestEqual(
			TEXT("OneCheck"),
			FakeWebApi->FindExecutedAsyncFunctions(TEXT(""), FFakeWebApi::GetWebApiAvailableFunction()).Num(), 1);
		// The page's own check still completes its load.
		return WebApplicationWithTracker.TestInitialized();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadMainPageUpdateEnvironmentFails,
		"AIAssistant.Assistant.WebApplication.PageLoadMainPageUpdateEnvironmentFails",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestPageLoadMainPageUpdateEnvironmentFails::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();

		(void)WebApplicationWithTracker.TestExpectIsInitialized();
		(void)WebApplicationWithTracker.TestExpectUpdateGlobalLocale();

		const TCHAR* ErrorJson = FWebApplicationWithTracker::ExpectJavaScriptError(*this);
		auto FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi) return false;
	
		(void)FakeWebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, nullptr, TEXT("addAgentEnvironment"),
			*WebApplication->GetAgentEnvironmentForTest(IsUefnMode())->ToJson(false),
			ErrorJson, true);

		(void)TestEqual(
			TEXT("SetAgentEnvironmentNotCalled"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAgentEnvironment")).Num(), 0);

		(void)TestEqual(
			TEXT("FailedToLoad"), WebApplication->GetLoadState(),
			FWebApplication::ELoadState::Error);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestChangeUefnMode,
		"AIAssistant.Assistant.WebApplication.ChangeUefnMode",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestChangeUefnMode::RunTest(const FString& UnusedParameters)
	{
		auto UefnModeConsoleVariableRestorer = MakeShared<ScopedUefnModeConsoleVariableRestorer>();
		auto WebApplicationWithTracker = MakeShared<FWebApplicationWithTracker>(*this);
		if (!WebApplicationWithTracker->EnsureInitialized()) return false;

		// Clear executed functions.
		auto FakeWebApi = WebApplicationWithTracker->GetWebApi();
		if (!FakeWebApi) return false;
		FakeWebApi->ExecutedAsyncFunctions.Empty();

		// Change UEFN mode.
		bool bExpectedUefnMode = !IsUefnMode();
		auto* UefnModeVariable = FindUefnModeConsoleVariable();
		if (!TestTrue(TEXT("UEFNVar"), UefnModeVariable ? true : false)) return false;
		UefnModeVariable->Set(bExpectedUefnMode);

		// Wait for UEFN mode to change and make sure that it was updated.
		AddCommand(
			new FDelayedFunctionLatentCommand(
				[this, UefnModeConsoleVariableRestorer, WebApplicationWithTracker,
				bExpectedUefnMode]
				{
					auto AgentEnvironmentHandle =
						WebApplicationWithTracker->TestExpectAddAgentEnvironment(
							TOptional<bool>(bExpectedUefnMode));
					return AgentEnvironmentHandle.IsValid() &&
						WebApplicationWithTracker->TestExpectSetAgentEnvironment(
							AgentEnvironmentHandle->Id) &&
						TestEqual(
							TEXT("Loaded"),
							WebApplicationWithTracker->WebApplication->GetLoadState(),
							FWebApplication::ELoadState::Complete);
				},
				ConsoleVariableUpdateDelayInSeconds));
		return true;
	}

	BEGIN_DEFINE_SPEC(FAIAssistantWebApplicationHostModeTest,
		"AIAssistant.Assistant.WebApplication.HostMode", AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationHostModeTest)

	void FAIAssistantWebApplicationHostModeTest::Define()
	{
		for (bool bObsoleteCompletesFirst : {true, false})
		{
			It(bObsoleteCompletesFirst
				? TEXT("waits for the requested mode when the obsolete registration completes first")
				: TEXT("ignores an obsolete registration after the requested mode is configured"),
				[this, bObsoleteCompletesFirst]
				{
					IConsoleVariable* HostMode = FindUefnModeConsoleVariable();
					if (!TestNotNull(TEXT("Host mode variable"), HostMode)) return;
					ScopedUefnModeConsoleVariableRestorer Restorer;
					HostMode->Set(false);
					IConsoleManager::Get().CallAllConsoleVariableSinks();
					FWebApplicationWithTracker Tracker(*this);
					Tracker.NavigateToMainUrl();
					if (!Tracker.TestExpectIsInitialized() || !Tracker.TestExpectUpdateGlobalLocale()) return;
					TSharedPtr<FFakeWebApi> WebApi = Tracker.GetWebApi();
					if (!WebApi) return;

					HostMode->Set(true);
					IConsoleManager::Get().CallAllConsoleVariableSinks();
					const auto Registrations = WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
					if (!TestEqual(TEXT("Two environment registrations"), Registrations.Num(), 2)) return;
					TestEqual(TEXT("Original UE descriptor"), Registrations[0].Arguments,
						*Tracker.WebApplication->GetAgentEnvironmentForTest(false)->ToJson(false));
					TestEqual(TEXT("Requested UEFN descriptor"), Registrations[1].Arguments,
						*Tracker.WebApplication->GetAgentEnvironmentForTest(true)->ToJson(false));
					FAgentEnvironmentHandle ObsoleteHandle;
					ObsoleteHandle.Id.Id = TEXT("obsolete-ue");
					ObsoleteHandle.Hash.Hash = TEXT("obsolete-ue-hash");
					FAgentEnvironmentHandle RequestedHandle;
					RequestedHandle.Id.Id = TEXT("requested-uefn");
					RequestedHandle.Hash.Hash = TEXT("requested-uefn-hash");

					if (bObsoleteCompletesFirst)
					{
						WebApi->CompleteAsyncFunction(Registrations[0], *ObsoleteHandle.ToJson(false), false);
						TestEqual(TEXT("Obsolete mode not selected"),
							WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAgentEnvironment")).Num(), 0);
						TestEqual(TEXT("Page awaits requested mode"), Tracker.WebApplication->GetLoadState(), FWebApplication::ELoadState::Available);
					}

					WebApi->CompleteAsyncFunction(Registrations[1], *RequestedHandle.ToJson(false), false);
					Tracker.TestExpectSetAgentEnvironment(RequestedHandle.Id);
					if (!bObsoleteCompletesFirst)
					{
						WebApi->CompleteAsyncFunction(Registrations[0], *ObsoleteHandle.ToJson(false), false);
					}
					TestEqual(TEXT("No obsolete mode selected"),
						WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAgentEnvironment")).Num(), 0);
					TestEqual(TEXT("Requested mode configured"), Tracker.WebApplication->GetLoadState(), FWebApplication::ELoadState::Complete);
				});
		}

		It(TEXT("ignores the environment registration that a page reset cancels"), [this]
			{
				FWebApplicationWithTracker Tracker(*this);
				Tracker.NavigateToMainUrl();
				if (!Tracker.TestExpectIsInitialized() || !Tracker.TestExpectUpdateGlobalLocale()) return;
				{
					const TSharedPtr<FFakeWebApi> PreviousWebApi = Tracker.GetWebApi();
					if (!PreviousWebApi) return;
					// The page reset would also cancel these registrations. The test completes them
					// first, because their cancellation errors are not under test.
					for (const TCHAR* EventRegistration :
						{TEXT("registerOnConversationUpdate"), TEXT("registerOnNotificationCounts"), TEXT("registerOnPendingFileDecision")})
					{
						for (const auto& Call : PreviousWebApi->FindExecutedAsyncFunctions(nullptr, EventRegistration))
						{
							PreviousWebApi->CompleteAsyncFunction(Call, TEXT(R"json("handle")json"), false);
						}
					}
					if (!TestEqual(TEXT("Previous page registration"),
						PreviousWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment")).Num(), 1)) return;
				}

				// Dropping the tracker's reference leaves the application with the only one, so the
				// page reset in EnsureInitialized destroys the web API. The web API cancels its
				// pending calls before the page reset returns.
				Tracker.WebApiTracker.WebApis.Last()->WebApi.Reset();
				if (!Tracker.EnsureInitialized()) return;
				TestEqual(TEXT("Active page configured"), Tracker.WebApplication->GetLoadState(), FWebApplication::ELoadState::Complete);
			});
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCultureChanged,
		"AIAssistant.Assistant.WebApplication.CultureChanged",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCultureChanged::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;
		WebApi->ExecutedAsyncFunctions.Empty();

		FInternationalization::Get().OnCultureChanged().Broadcast();
		return WebApplicationWithTracker.TestExpectUpdateGlobalLocale();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateConversationNotLoaded,
		"AIAssistant.Assistant.WebApplication.CreateConversationNotLoaded",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateConversationNotLoaded::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		// If the application isn't loaded, creating a conversation should do nothing.
		WebApplication->CreateConversation();

		(void)TestEqual(
			TEXT("NoWebApis"), WebApplicationWithTracker.WebApiTracker.WebApis.Num(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateConversationSuccessful,
		"AIAssistant.Assistant.WebApplication.CreateConversationSuccessful",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateConversationSuccessful::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		WebApplication->CreateConversation();
		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;

		(void)WebApplicationWithTracker.TestExpectCreateConversation();
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestCreateConversationFailure,
		"AIAssistant.Assistant.WebApplication.CreateConversationFailure",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestCreateConversationFailure::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		WebApplication->CreateConversation();
		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;

		const TCHAR* ErrorJson = FWebApplicationWithTracker::ExpectJavaScriptError(*this);
		(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, nullptr, TEXT("createConversation"), TEXT("{}"), ErrorJson, true);
		return true;
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationCreateConversation,
		"AIAssistant.Assistant.WebApplication.CreateConversation",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationCreateConversation)

	void FAIAssistantWebApplicationCreateConversation::Define()
	{
		It(TEXT("should reject immediately when the application is not loaded"), [this]()
		{
			// Before the application is loaded there is no web API, so the JS call
			// cannot dispatch. The returned future must reject rather than hang.
			FWebApplicationWithTracker Tracker(*this);
			auto Future = Tracker.WebApplication->CreateConversation();
			(void)TestEqual(
				TEXT("NoWebApis"), Tracker.WebApiTracker.WebApis.Num(), 0);
			if (!TestTrue(TEXT("RejectedImmediately"), Future.IsReady())) return;
			(void)TestTrue(TEXT("HasError"), Future.Get().HasError());
		});

		It(TEXT("should resolve once the frontend call completes"), [this]()
		{
			FInitializedSpyWebApplication Spy(*this);
			if (!TestTrue(TEXT("Initialized"), Spy.EnsureInitialized())) return;

			auto Future = Spy.WebApplication->CreateConversation();
			(void)TestFalse(TEXT("PendingBeforeJsCompletion"), Future.IsReady());
			if (!TestTrue(
				TEXT("JsCallCompleted"), Spy.Tracker.TestExpectCreateConversation()))
			{
				return;
			}
			if (!TestTrue(TEXT("ResolvedAfterJsCompletion"), Future.IsReady())) return;
			(void)TestTrue(TEXT("HasValue"), Future.Get().HasValue());
		});

		It(TEXT("should serialize the options into the frontend call"), [this]()
		{
			FInitializedSpyWebApplication Spy(*this);
			if (!TestTrue(TEXT("Initialized"), Spy.EnsureInitialized())) return;
			auto WebApi = Spy.Tracker.GetWebApi();
			if (!WebApi) return;

			auto Future = Spy.WebApplication->CreateConversation(
				TEXT("Be helpful"), TEXT(R"json({"model":"x"})json"));
			(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("createConversation"),
				TEXT(R"json({"systemPrompt":"Be helpful","devOptions":{"model":"x"}})json"),
				TEXT("{}"), false);
			if (!TestTrue(TEXT("Resolved"), Future.IsReady())) return;
			(void)TestTrue(TEXT("HasValue"), Future.Get().HasValue());
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationOnConversationUpdate,
		"AIAssistant.Assistant.WebApplication.OnConversationUpdate",
		AIAssistantTest::Flags)

		// Create a conversation for these tests.
		static FConversation CreateConversation(bool bAddToolResponse)
		{
			FConversation Conversation;
			Conversation.Descriptor.ConversationId = MakeConversationId(1);
			Conversation.Messages.Add(MakeAgentTextMessage(0, TEXT("How are you today?")));
			FToolCallContent ToolCallContent =
				MakeToolCallContent(
					FString(ToolsetName) + TEXT(".") + ToolName,
					TEXT("{}"), MakeTuple(1, 0));
			Conversation.Messages.Add(MakeAgentToolCallMessage(1, { ToolCallContent }));
			if (bAddToolResponse)
			{
				Conversation.Messages.Add(MakeUserToolResponseMessage(
					2,
					{ MakeToolResponseContent(
						ToolCallContent.ToolCallId.GetValue(), ToolCallContent.Name,
						TEXT(R"json({"value":"hey"})json"),
						TOptional(true), TOptional<FString>()) }));
			}
			Conversation.Messages.Add(MakeUserTextMessage(3, TEXT("I'm fine, and you?")));
			return Conversation;
		}

		// Update the conversation.
		bool UpdateConversation(const FConversation& Conversation)
		{
			auto& MaybeConversationId = Conversation.Descriptor.ConversationId;
			if (!TestTrue(TEXT("Has Conversation ID"), MaybeConversationId.IsSet())) return false;
			const FConversationId& Id = Conversation.Descriptor.ConversationId.GetValue();
			return UpdateConversation(Conversation, Id);
		}

		// Update the conversation through a lookup by LookupId, which the page answers with
		// Conversation as it does for an earlier ID of a renamed conversation.
		bool UpdateConversation(const FConversation& Conversation, const FConversationId& LookupId)
		{
			if (!(WebApplication && WebApi)) return false;
			TFuture<TValueOrError<void, FString>> Future =
				WebApplication->OnConversationUpdate(LookupId);
			(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("getConversation"), *MakeUpdateLookupArguments(LookupId),
				*Conversation.ToJson(false), false);
			return TestTrue(TEXT("OnConversationUpdate_Success"), Future.Get().HasValue());
		}

		void EnsureToolCalled()
		{
			if (!FakeToolset) return;
			const auto& Results = FakeToolset->ToolResultsByName.Find(ToolName);
			TestTrue(TEXT("Tool called"), Results && Results->Num() == 1);
		}

		void EnsureToolNotCalled()
		{
			if (!FakeToolset) return;
			const auto& Results = FakeToolset->ToolResultsByName.Find(ToolName);
			TestTrue(TEXT("Tool not called"), !Results || Results->Num() == 0);
		}

	private:
		TSharedPtr<FFakeToolset> FakeToolset;
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> ToolResult;
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry;
		TOptional<FSpyWebApplicationWithTracker> WebApplicationWithTracker;
		TSharedPtr<FSpyWebApplication> WebApplication;
		TSharedPtr<FFakeWebApi> WebApi;

	private:
		static constexpr TCHAR ToolsetName[] = TEXT("Greet");
		static constexpr TCHAR ToolName[] = TEXT("Yo");
	END_DEFINE_SPEC(FAIAssistantWebApplicationOnConversationUpdate)

	void FAIAssistantWebApplicationOnConversationUpdate::Define()
	{
		Describe(TEXT("ProcessMessages"), [this]() -> void
		{
			BeforeEach([this]() -> void
			{
				Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				FakeToolset = MakeShared<FFakeToolset>(ToolsetName);
				// Registering reads the tool list once and disables a toolset that lists no tool,
				// so the tool has to exist before the toolset is registered.
				ToolResult = FakeToolset->AddFakeToolCall(ToolName);
				Registry->RegisterToolset(FakeToolset);

				WebApplicationWithTracker.Emplace(*this);
				WebApplication = WebApplicationWithTracker->WebApplication;
				WebApplication->SetRegistry(Registry);
				if (!WebApplicationWithTracker->EnsureInitialized()) return;
				WebApi = WebApplicationWithTracker->GetWebApi();
				TestTrue(TEXT("Has Web API"), WebApi.IsValid());
			});

			AfterEach([this]() -> void
			{
				WebApi.Reset();
				WebApplication.Reset();
				WebApplicationWithTracker.Reset();
				Registry.Reset();
				// Complete the tool promise otherwise it will check on destruction.
				if (!FakeToolset->ToolResultsByName.Find(ToolName))
				{
					ToolResult->EmplaceValue(MakeError(TEXT("canceled")));
				}
				FakeToolset.Reset();
			});

			It(TEXT("Should process messages"), [this]() -> void
			{
				FConversation Conversation = CreateConversation(true);
				// Trigger OnConversationUpdate and ensure that the correct messages are sent down.
				if (!UpdateConversation(Conversation)) return;

				if (WebApplication &&
					TestEqual(
						TEXT("OnConversationUpdate_CallCount"),
						WebApplication->ProcessMessageCalls.Num(), 4))
				{
					for (int i = 0; i < Conversation.Messages.Num(); ++i)
					{
						(void)TestEqual(
							*FString::Printf(TEXT("OnConversationUpdate_Message%d"), i),
							WebApplication->ProcessMessageCalls[i].ToJson(true),
							Conversation.Messages[i].ToJson(true));
					}
				}
				EnsureToolNotCalled();
			});

			It(TEXT("Should not process messages with no new messages"), [this]() -> void
			{
				FConversation Conversation = CreateConversation(true);
				if (!UpdateConversation(Conversation)) return;
				if (!WebApplication) return;
				WebApplication->ProcessMessageCalls.Empty();

				if (!UpdateConversation(Conversation)) return;
				TestEqual(
					TEXT("ProcessMessageCalls"), WebApplication->ProcessMessageCalls.Num(), 0);
				EnsureToolNotCalled();
			});

			It(TEXT("Should call tools with no response"), [this]() -> void
			{
				FConversation Conversation = CreateConversation(false);
				if (!ToolResult) return;
				ToolResult->SetValue(MakeValue(TEXT("{}")));
				if (!UpdateConversation(Conversation)) return;
				EnsureToolCalled();
			});

			It(TEXT("Should run only the unanswered call of a message the page reduced to its tool calls"),
				[this]() -> void
			{
				// The page returns this shape with PendingToolCallsOnly: the answered call stays
				// in its message, and AnsweredToolCallIds lists its ID.
				const FString FullToolName = FString(ToolsetName) + TEXT(".") + ToolName;
				FConversation Conversation;
				Conversation.Descriptor.ConversationId = MakeConversationId(1);
				Conversation.Messages.Add(MakeAgentToolCallMessage(1, {
					MakeToolCallContent(FullToolName, TEXT("{}"), MakeTuple(1, 0)),
					MakeToolCallContent(FullToolName, TEXT("{}"), MakeTuple(1, 1)) }));
				Conversation.AnsweredToolCallIds = TArray<FString>({ MakeToolCallId(1, 0) });
				if (!TestTrue(TEXT("HasFakeToolset"), FakeToolset.IsValid()))
				{
					return;
				}
				if (!UpdateConversation(Conversation))
				{
					return;
				}

				TestEqual(
					TEXT("ToolExecutions"),
					FakeToolset->ToolExecutionCountsByName.FindRef(ToolName), 1);
				TestEqual(
					TEXT("ToolCallId"),
					FakeToolset->LastToolCallContext.ToolCallId, MakeToolCallId(1, 1));
			});

			It(TEXT("Should file tool calls under the conversation ID the page returns"),
				[this]() -> void
			{
				// The tool's result stays unset, so the call is still running when it is looked up.
				const FConversation Conversation = CreateConversation(false);
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				if (!UpdateConversation(Conversation, MakeConversationId(TEXT("conv-earlier"))))
				{
					return;
				}

				TestEqual(
					TEXT("ToolCallConversation"),
					WebApplication->FindToolCallConversation(MakeToolCallId(1, 0))
						.Get(TEXT("")),
					Conversation.Descriptor.ConversationId->Id);
			});

			It(TEXT("Should not call tools a stale lookup returns after a stop"), [this]() -> void
			{
				const FConversation Conversation = CreateConversation(false);
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication && FakeToolset))
				{
					return;
				}
				WebApplication->OnStopGenerating(*Conversation.Descriptor.ConversationId);
				if (!UpdateConversation(Conversation, MakeConversationId(TEXT("conv-earlier"))))
				{
					return;
				}

				// Counts a call whose result never arrives, which EnsureToolNotCalled misses.
				TestEqual(
					TEXT("ToolExecutions"),
					FakeToolset->ToolExecutionCountsByName.FindRef(ToolName), 0);
			});
		});
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageTextContentMessage,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.TextContentMessage",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageTextContentMessage::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		WebApplication->ProcessMessage(
			MakeAgentTextMessage(0, TEXT("How are you today?")),
			TEXT("test_conversation"));
		WebApplication->ProcessMessage(
			MakeUserTextMessage(1, TEXT("I'm fine, and you?")),
			TEXT("test_conversation"));

		// No tool calls should be made for text content messages.
		TestTrue(TEXT("ProcessMessageTextContentMessage"),
			WebApplication->ProcessToolCallContentCalls.IsEmpty());

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageToolCallMessage,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.ToolCallMessage",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageToolCallMessage::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));
		FToolCallContent Jelly = MakeToolCallContent(
			TEXT("Sandwich.SpreadJelly"),
			TEXT(R"json({"flavor": "strawberry"})json"),
			MakeTuple(1, 2));

		FMessage AgentToolCallMessage = MakeAgentToolCallMessage(1, { PeanutButter, Jelly });

		WebApplication->bCallBaseProcessToolCallContent = false;
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			MakeShared<TPromise<TValueOrError<void, FString>>>(
				MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue())));
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			MakeShared<TPromise<TValueOrError<void, FString>>>(
				MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue())));
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));

		// Check that each tool call was processed.
		if (TestEqual(
			TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
			WebApplication->ProcessToolCallContentCalls.Num(), 2))
		{
			(void)TestEqual(
				TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
				WebApplication->ProcessToolCallContentCalls[0].ToJson(true),
				PeanutButter.ToJson(true));
			(void)TestEqual(
				TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
				WebApplication->ProcessToolCallContentCalls[1].ToJson(true),
				Jelly.ToJson(true));
		}

		// Running the same tools again should do nothing.
		WebApplication->ProcessToolCallContentCalls.Empty();
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));
		TestEqual(
			TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
			WebApplication->ProcessToolCallContentCalls.Num(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageOnlyProcessRequiredToolCalls,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.OnlyProcessRequiredToolCalls",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageOnlyProcessRequiredToolCalls::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));
		FToolCallContent Jelly = MakeToolCallContent(
			TEXT("Sandwich.SpreadJelly"),
			TEXT(R"json({"flavor": "strawberry"})json"),
			MakeTuple(1, 2));
		Jelly.ResponseRequired = false;

		FMessage AgentToolCallMessage = MakeAgentToolCallMessage(1, { PeanutButter, Jelly });

		WebApplication->bCallBaseProcessToolCallContent = false;
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			MakeShared<TPromise<TValueOrError<void, FString>>>(
				MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue())));
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			MakeShared<TPromise<TValueOrError<void, FString>>>(
				MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue())));
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));

		// Check that the tool that did not require a response was not processed.
		if (TestEqual(
			TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
			WebApplication->ProcessToolCallContentCalls.Num(), 1))
		{
			(void)TestEqual(
				TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
				WebApplication->ProcessToolCallContentCalls[0].ToJson(true),
				PeanutButter.ToJson(true));
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageProcessOnlyOnce,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.ProcessOnlyOnce",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageProcessOnlyOnce::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Message with tool call and valid ID.
		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));
		FMessage AgentToolCallMessage = MakeAgentToolCallMessage(1, { PeanutButter });

		// Set up fake ProcessToolCallContent result.
		WebApplication->bCallBaseProcessToolCallContent = false;
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			MakeShared<TPromise<TValueOrError<void, FString>>>(
				MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue())));

		// First call should process.
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));
		(void)TestEqual(
			TEXT("First ProcessMessage should call ProcessToolCallContent once"),
			WebApplication->ProcessToolCallContentCalls.Num(), 1);

		// Second call with same ID should be ignored.
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));
		if (TestEqual(
			TEXT("Second ProcessMessage with duplicate MessageId should be ignored"),
			WebApplication->ProcessToolCallContentCalls.Num(), 1))
		{
			(void)TestEqual(
				TEXT("ProcessToolCallContent should be passed the SpreadPeanutButter tool"),
				WebApplication->ProcessToolCallContentCalls[0].ToJson(true),
				PeanutButter.ToJson(true));
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageExitGracefullyOnError,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.ExitGracefullyOnError",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageExitGracefullyOnError::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Messages with tool calls and valid IDs.
		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));
		FToolCallContent Jelly = MakeToolCallContent(
			TEXT("Sandwich.SpreadJelly"),
			TEXT(R"json({"flavor": "strawberry"})json"),
			MakeTuple(1, 2));
		FMessage AgentToolCallMessage = MakeAgentToolCallMessage(1, { PeanutButter, Jelly });

		// Set up fake ProcessToolCallContent result, but leave the promise unfulfilled.
		auto PeanutButterPromise = MakeShared<TPromise<TValueOrError<void, FString>>>();
		WebApplication->bCallBaseProcessToolCallContent = false;
		WebApplication->bCallBaseAddUserMessageToConversation = false;
		WebApplication->ProcessToolCallContentFakeResults.Enqueue(PeanutButterPromise);

		// Process tool call and wait for it to complete.
		WebApplication->ProcessMessage(AgentToolCallMessage, TEXT("test_conversation"));

		// Fulfill the promise after the WebApplication has been shut down.
		PeanutButterPromise->SetValue(MakeError(TEXT("Peanut butter exploded")));

		if (TestEqual(
			TEXT("ProcessToolCallContent should only be called for the first message"),
			WebApplication->ProcessToolCallContentCalls.Num(), 1))
		{
			(void)TestEqual(
				TEXT("ProcessMessageWithToolCalls_ProcessToolCallContentCount"),
				WebApplication->ProcessToolCallContentCalls[0].ToJson(true),
				PeanutButter.ToJson(true));
		}

		// Jelly should receive an abort tool response.
		FString JellyToolCallId = MakeToolCallId(1, 2);
		TValueOrError<FString, FString> AbortResult =
			MakeError(FString(TEXT("Tool call aborted due to previous failure")));
		auto ExpectedAbortResponse = CreateToolResponseMessage(
			Jelly.Name, JellyToolCallId, TEXT("test_conversation"), AbortResult);
		if (TestEqual(
			TEXT("AddUserMessageToConversation should be called for Jelly's abort response"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			(void)TestEqual(
				TEXT("Abort response should match expected format"),
				WebApplication->AddUserMessageToConversationCalls[0].ToJson(true),
				ExpectedAbortResponse.ToJson(true));
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessMessageExitGracefullyOnShutdown,
		"AIAssistant.Assistant.WebApplication.ProcessMessage.ExitGracefullyOnShutdown",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessMessageExitGracefullyOnShutdown::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Messages with tool calls and valid IDs.
		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));
		FMessage AgentToolCallMessage = MakeAgentToolCallMessage(1, { PeanutButter });

		// Set up fake ProcessToolCallContent result.
		auto PeanutButterPromise = MakeShared<TPromise<TValueOrError<void, FString>>>();
		WebApplicationWithTracker.WebApplication->bCallBaseProcessToolCallContent = false;
		WebApplicationWithTracker.WebApplication->ProcessToolCallContentFakeResults.Enqueue(
			PeanutButterPromise);

		// Process tool call and wait for it to complete.
		WebApplicationWithTracker.WebApplication->ProcessMessage(
			AgentToolCallMessage, TEXT("test_conversation"));

		// Fulfill the promise after the WebApplication has been shut down.
		WebApplicationWithTracker.WebApplication.Reset();
		PeanutButterPromise->SetValue(MakeValue());

		// Since the object has already been torn down at this point, the best we can do is verify
		// that the engine does not crash.

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessToolCallContentSuccessfulCall,
		"AIAssistant.Assistant.WebApplication.ProcessToolCallContent.SuccessfulCall",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessToolCallContentSuccessfulCall::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Messages with tool calls and valid IDs.
		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));

		// Set up dummy toolset.
		auto SandwichToolset = MakeShared<FFakeToolset>("Sandwich");
		auto PeanutButterToolCall = SandwichToolset->AddFakeToolCall(TEXT("SpreadPeanutButter"));
		Registry->RegisterToolset(SandwichToolset);
		WebApplication->bCallBaseAddUserMessageToConversation = false;

		// Process tool call and fulfill the promise successfully.
		WebApplication->ProcessToolCallContent(PeanutButter, TEXT("test_conversation"));
		PeanutButterToolCall->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		// Expected response.
		FString ToolCallId = MakeToolCallId(1, 1);
		TValueOrError<FString, FString> ToolResult = MakeValue(FFakeToolset::SUCCESSFUL_RESULT);
		auto ExpectedResponse = CreateToolResponseMessage(
			PeanutButter.Name, ToolCallId, TEXT("test_conversation"), ToolResult);

		if (TestEqual(
			TEXT("ProcessToolCallContent should be called once"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			TestEqual(
				TEXT("ProcessToolCallContent should add the expected message to the conversation"),
				WebApplication->AddUserMessageToConversationCalls[0].ToJson(true),
				ExpectedResponse.ToJson(true));
		}

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAIAssistantWebApplicationProcessToolCallContentHostExecutionTakesPrecedence, "AIAssistant.Assistant.WebApplication.ProcessToolCallContent.HostExecutionTakesPrecedence", AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessToolCallContentHostExecutionTakesPrecedence::RunTest(const FString& UnusedParameters)
	{
		const FString ToolName = TEXT("Sandwich.SpreadPeanutButter");
		const FString ArgumentsRawJson = TEXT(R"json({"type": "crunchy"})json");
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();

		int32 HostExecutionCount = 0;
		FString HostToolName;
		FString HostArgumentsRawJson;
		TOptional<UE::ToolsetRegistry::FCallAttribution> Attribution;
		FWebHostServices HostServices;
		HostServices.ToolCallClientName = TEXT("EpicDeveloperAssistantStandalone");
		HostServices.ExecuteTool = [&HostExecutionCount, &HostToolName, &HostArgumentsRawJson, &Attribution](
			const FString& Name,
			const FString& JsonInput,
			UE::ToolsetRegistry::FToolCallContext Context)
		{
			++HostExecutionCount;
			HostToolName = Name;
			HostArgumentsRawJson = JsonInput;
			Attribution = MoveTemp(Context.Attribution);
			return MakeFulfilledPromise<TValueOrError<FString, FString>>(MakeValue(FFakeToolset::SUCCESSFUL_RESULT)).GetFuture();
		};

		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		auto SandwichToolset = MakeShared<FFakeToolset>(TEXT("Sandwich"));
		auto RegistryToolCallPromise = SandwichToolset->AddFakeToolCall(TEXT("SpreadPeanutButter"));
		Registry->RegisterToolset(SandwichToolset);
		WebApplication->bCallBaseAddUserMessageToConversation = false;

		FToolCallContent ToolCallContent = MakeToolCallContent(ToolName, ArgumentsRawJson, MakeTuple(1, 1));
		ToolCallContent.Model = TEXT("Test-Model");
		TFuture<TValueOrError<void, FString>> Result = WebApplication->ProcessToolCallContent(ToolCallContent, TEXT("test_conversation"));

		TestEqual(TEXT("Host executor should be called once"), HostExecutionCount, 1);
		TestEqual(TEXT("Host executor should receive the tool name"), HostToolName, ToolName);
		TestEqual(TEXT("Host executor should receive the tool arguments"), HostArgumentsRawJson, ArgumentsRawJson);
		if (TestTrue(TEXT("the host receives attribution"), Attribution.IsSet()))
		{
			using UE::ToolsetRegistry::Analytics::HashIdentifier;
			TestTrue(TEXT("the call route is EDA"), Attribution->CallRoute == UE::ToolsetRegistry::ECallRoute::EDA);
			TestTrue(TEXT("the client hash matches"), Attribution->ClientNameHash == HashIdentifier(TEXT("EpicDeveloperAssistantStandalone")));
			TestTrue(TEXT("the model hash matches"), Attribution->ModelNameHash == HashIdentifier(TEXT("Test-Model")));
		}
		TestTrue(TEXT("Host execution should complete without the registry promise"), Result.IsReady());
		TestEqual(TEXT("Registry tool should not execute"), SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadPeanutButter")), 0);
		RegistryToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationProcessToolCallContentErroneousCall,
		"AIAssistant.Assistant.WebApplication.ProcessToolCallContent.ErroneousCall",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationProcessToolCallContentErroneousCall::RunTest(
		const FString& UnusedParameters)
	{
		auto Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		FSpyWebApplicationWithTracker WebApplicationWithTracker(*this);
		WebApplicationWithTracker.WebApplication->SetRegistry(Registry);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		// Messages with tool calls and valid IDs.
		FToolCallContent PeanutButter = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT(R"json({"type": "crunchy"})json"),
			MakeTuple(1, 1));

		// Set up dummy toolset.
		auto SandwichToolset = MakeShared<FFakeToolset>("Sandwich");
		auto PeanutButterToolCallPromise =
			SandwichToolset->AddFakeToolCall(TEXT("SpreadPeanutButter"));
		Registry->RegisterToolset(SandwichToolset);

		// Process tool call and wait for it to complete.
		WebApplication->bCallBaseAddUserMessageToConversation = false;
		WebApplication->ProcessToolCallContent(PeanutButter, TEXT("test_conversation"));

		// Fulfill the promise with error value.
		FString ToolErrorJsonString = R"json({ "error": "Sandwich caught fire, somehow" })json";
		PeanutButterToolCallPromise->SetValue(MakeError(ToolErrorJsonString));

		// Verify that an error response was produced.
		FString ToolCallId = MakeToolCallId(1, 1);
		TValueOrError<FString, FString> ToolResult = MakeError(ToolErrorJsonString);
		auto ExpectedResponse = CreateToolResponseMessage(
			PeanutButter.Name, ToolCallId, TEXT("test_conversation"), ToolResult);
		if (TestEqual(
			TEXT("ProcessToolCallContent should not be called after shutdown"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			(void)TestEqual(
				TEXT("ProcessToolCallContent should not be called after shutdown"),
				WebApplication->AddUserMessageToConversationCalls[0].ToJson(true),
				ExpectedResponse.ToJson(true));
		}

		return true;
	}

	// Tool-call scope that reports lifecycle calls into counters owned by the
	// backend, so the counts survive the scope's destruction.
	class FFakeToolCallScope final : public IToolCallScope
	{
	public:
		FFakeToolCallScope(
			int32& InCompleteCount,
			int32& InAbortCount,
			const FString& InAbortNote,
			const TWeakObjectPtr<UTransactor>& InCaptureBuffer,
			int32& InCaptureBufferQueryCount)
			: CompleteCount(InCompleteCount)
			, AbortCount(InAbortCount)
			, AbortNote(InAbortNote)
			, CaptureBuffer(InCaptureBuffer)
			, CaptureBufferQueryCount(InCaptureBufferQueryCount)
		{
		}

		virtual void Complete() override
		{
			++CompleteCount;
		}

		virtual FString Abort() override
		{
			++AbortCount;
			return AbortNote;
		}

		virtual TWeakObjectPtr<UTransactor> GetCaptureBuffer() const override
		{
			++CaptureBufferQueryCount;
			return CaptureBuffer;
		}

	private:
		int32& CompleteCount;
		int32& AbortCount;
		const FString& AbortNote;
		TWeakObjectPtr<UTransactor> CaptureBuffer;
		int32& CaptureBufferQueryCount;
	};

	// Staging backend that records the tool-call scope lifecycle.
	class FFakeStagingBackend final : public IAgentStagingBackend
	{
	public:
		virtual FName GetBackendName() const override
		{
			return FName(TEXT("Fake"));
		}

		virtual TValueOrError<TUniquePtr<IToolCallScope>, FString> BeginToolCall(
			const FString& ToolCallName,
			const TOptional<FString>& ToolCallId,
			const FString& ConversationId) override
		{
			++BeginCount;
			LastToolCallName = ToolCallName;
			LastConversationId = ConversationId;
			if (BeginToolCallError.IsSet())
			{
				return MakeError(*BeginToolCallError);
			}
			return MakeValue(TUniquePtr<IToolCallScope>(
				MakeUnique<FFakeToolCallScope>(
					CompleteCount, AbortCount, AbortNote, CaptureBuffer,
					CaptureBufferQueryCount)));
		}

		virtual FPendingFileDecisionResult OnPendingFileDecision(
			const FOnPendingFileDecisionOptions& Options) override
		{
			DecidedConversationIds.Add(Options.ConversationId.Id);
			return DecisionResult;
		}

		virtual void SetOnUpdatePendingFileList(
			FOnUpdatePendingFileList InOnUpdatePendingFileList) override
		{
			OnUpdatePendingFileList = MoveTemp(InOnUpdatePendingFileList);
		}

		virtual TArray<FPendingFileMetadata> GetPendingFiles(
			const FString& ConversationId) const override
		{
			return {};
		}

		virtual void Reset() override
		{
		}

		int32 BeginCount = 0;
		int32 CompleteCount = 0;
		int32 AbortCount = 0;
		// What this backend's scopes tell the agent when aborted.
		FString AbortNote;
		// What this backend's scopes report as the buffer their call is captured into,
		// and how many times they were asked for it.
		TWeakObjectPtr<UTransactor> CaptureBuffer;
		int32 CaptureBufferQueryCount = 0;
		// Set to make BeginToolCall fail with this message instead of opening a scope.
		TOptional<FString> BeginToolCallError;
		FString LastToolCallName;
		FString LastConversationId;
		FOnUpdatePendingFileList OnUpdatePendingFileList;
		// What OnPendingFileDecision returns, and the conversations it was called for.
		FPendingFileDecisionResult DecisionResult;
		TArray<FString> DecidedConversationIds;
	};

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationPendingFileDecisionSpec,
		"AIAssistant.Assistant.WebApplication.PendingFileDecision",
		AIAssistantTest::Flags)
		TOptional<FInitializedSpyWebApplication> Application;
		TSharedPtr<FFakeStagingBackend> Backend;

		// The id of the handler the frontend was given for pending file decisions, or empty
		// when it was given none.
		FString FindDecisionHandlerId(const FFakeWebApi& WebApi) const
		{
			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi.FindExecutedAsyncFunctions(nullptr, TEXT("registerOnPendingFileDecision"));
			for (const FString& HandlerId : WebApi.RegisteredCallbackHandlerIds)
			{
				for (const FFakeWebApi::FExecutedAsyncFunction& Registration : Registrations)
				{
					if (Registration.Arguments.Contains(HandlerId))
					{
						return HandlerId;
					}
				}
			}
			return FString();
		}
	END_DEFINE_SPEC(FAIAssistantWebApplicationPendingFileDecisionSpec)

	void FAIAssistantWebApplicationPendingFileDecisionSpec::Define()
	{
		BeforeEach([this]
		{
			Application.Emplace(*this);
			Backend = MakeShared<FFakeStagingBackend>();
			if (!TestTrue(TEXT("Initialized"), Application->EnsureInitialized()))
			{
				return;
			}
			FAIAssistantWebApplicationAccessor::SetStagingBackend(
				*Application->WebApplication, Backend);
		});

		AfterEach([this]
		{
			Backend.Reset();
			Application.Reset();
		});

		It(TEXT("returns what the staging backend did with the decision"), [this]
		{
			Backend->DecisionResult.bApplied = true;
			Backend->DecisionResult.OutcomeNote = TEXT("rolled back");
			FOnPendingFileDecisionOptions Options;
			Options.ConversationId = MakeConversationId(TEXT("conv-1"));

			const FPendingFileDecisionResult Result =
				Application->WebApplication->OnPendingFileDecision(Options);

			TestTrue(TEXT("Applied"), Result.bApplied);
			TestEqualSensitive(
				TEXT("OutcomeNote"), Result.OutcomeNote.Get(FString()),
				FString(TEXT("rolled back")));
			TestEqual(
				TEXT("Decided"), Backend->DecidedConversationIds,
				TArray<FString>{ TEXT("conv-1") });
		});

		It(TEXT("returns the staging backend's result to the frontend's callback as JSON"), [this]
		{
			Backend->DecisionResult.bApplied = false;
			Backend->DecisionResult.ReasonCode = PendingFileDecisionReasonCode::ToolCallRunning;
			Backend->DecisionResult.OutcomeNote = TEXT("kept");
			const TSharedPtr<FFakeWebApi> WebApi = Application->Tracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			const FString HandlerId = FindDecisionHandlerId(*WebApi);
			if (!TestFalse(TEXT("Registered"), HandlerId.IsEmpty()))
			{
				return;
			}

			const FString Reply = WebApi->InvokeReplyingCallback(
				HandlerId,
				TEXT(R"js({ "conversationId": { "id": "conv-1", "type": "ConversationId" }, )js")
				TEXT(R"js("accepted": false })js"),
				false);

			TestEqualSensitive(
				TEXT("Reply"), Reply,
				FString(TEXT(R"json({"applied":false,"reasonCode":"toolCallRunning",)json")
					TEXT(R"json("outcomeNote":"kept"})json")));
			TestEqual(
				TEXT("Decided"), Backend->DecidedConversationIds,
				TArray<FString>{ TEXT("conv-1") });
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationToolCallContextSpec,
		"AIAssistant.Assistant.WebApplication.ProcessToolCallContent.ToolCallContext",
		AIAssistantTest::Flags)
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry;
		TSharedPtr<FFakeToolset> SandwichToolset;
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> ToolCallPromise;
		TSharedPtr<FFakeStagingBackend> Backend;
		TOptional<FSpyWebApplicationWithTracker> Tracker;
		TSharedPtr<FSpyWebApplication> WebApplication;

		// The context the host executor was handed. Written only when the application
		// was built with one.
		UE::ToolsetRegistry::FToolCallContext HostContext;

#if WITH_EDITOR
		// A real buffer for the fake scope to report, so an assertion on what reached
		// the tool distinguishes a forwarded buffer from a dropped one. UTransactor is
		// UnrealEd's, so this half of the coverage exists only in editor builds.
		TStrongObjectPtr<UTransBuffer> CaptureBuffer;

		// Give the backend's scopes a buffer to report.
		UTransactor* OpenCaptureWindow();
#endif

		// Stand up the application with a staging backend, optionally routing dispatch
		// through a host executor instead of the registry.
		void BuildApplication(bool bWithHostExecutor);
		void TearDownApplication();
		void DispatchOneToolCall(
			UE::ToolsetRegistry::FToolCancellationToken CancellationToken = {});

		static constexpr const TCHAR* ToolCallName = TEXT("SpreadPeanutButter");
		static constexpr const TCHAR* QualifiedToolName =
			TEXT("Sandwich.SpreadPeanutButter");
	END_DEFINE_SPEC(FAIAssistantWebApplicationToolCallContextSpec)

#if WITH_EDITOR
	UTransactor* FAIAssistantWebApplicationToolCallContextSpec::OpenCaptureWindow()
	{
		CaptureBuffer.Reset(NewObject<UTransBuffer>(GetTransientPackage()));
		CaptureBuffer->Initialize(1 * 1024 * 1024);
		Backend->CaptureBuffer = CaptureBuffer.Get();
		return CaptureBuffer.Get();
	}
#endif

	void FAIAssistantWebApplicationToolCallContextSpec::BuildApplication(
		bool bWithHostExecutor)
	{
		TearDownApplication();

		Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		SandwichToolset = MakeShared<FFakeToolset>(TEXT("Sandwich"));
		ToolCallPromise = SandwichToolset->AddFakeToolCall(ToolCallName);
		Registry->RegisterToolset(SandwichToolset);

		FWebHostServices HostServices;
		if (bWithHostExecutor)
		{
			HostServices.ExecuteTool = [this](
				const FString& Name,
				const FString& JsonInput,
				UE::ToolsetRegistry::FToolCallContext Context)
			{
				HostContext = MoveTemp(Context);
				return MakeFulfilledPromise<TValueOrError<FString, FString>>(
					MakeValue(FFakeToolset::SUCCESSFUL_RESULT)).GetFuture();
			};
		}

		Tracker.Emplace(*this, FString(), MoveTemp(HostServices));
		WebApplication = Tracker->WebApplication;
		WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("Initialized"), Tracker->EnsureInitialized()))
		{
			return;
		}
		WebApplication->bCallBaseAddUserMessageToConversation = false;

		Backend = MakeShared<FFakeStagingBackend>();
		FAIAssistantWebApplicationAccessor::SetStagingBackend(*WebApplication, Backend);
	}

	void FAIAssistantWebApplicationToolCallContextSpec::TearDownApplication()
	{
		// The registry path leaves its call outstanding, and a TPromise checks when it
		// is destroyed unfulfilled. A recorded result means it was already settled.
		if (SandwichToolset && ToolCallPromise
			&& !SandwichToolset->ToolResultsByName.Find(ToolCallName))
		{
			ToolCallPromise->EmplaceValue(MakeError(TEXT("canceled")));
		}
		ToolCallPromise.Reset();
		Backend.Reset();
		WebApplication.Reset();
		Tracker.Reset();
		Registry.Reset();
		SandwichToolset.Reset();
		// One spec instance serves every It, and this holds a token later assertions read
		// directly. Left behind, a run that never reaches the host executor would assert on
		// an earlier test's token.
		HostContext = UE::ToolsetRegistry::FToolCallContext();
#if WITH_EDITOR
		CaptureBuffer.Reset();
#endif
	}

	void FAIAssistantWebApplicationToolCallContextSpec::DispatchOneToolCall(
		UE::ToolsetRegistry::FToolCancellationToken CancellationToken)
	{
		WebApplication->ProcessToolCallContent(
			MakeToolCallContent(QualifiedToolName, TEXT("{}"), MakeTuple(1, 1)),
			TEXT("conv-1"),
			MoveTemp(CancellationToken));
	}

	void FAIAssistantWebApplicationToolCallContextSpec::Define()
	{
		AfterEach([this]
		{
			TearDownApplication();
		});

		It(TEXT("passes the call's context to the host executor"), [this]
		{
			BuildApplication(true);
			// No backend, so no window is open and there is nothing to capture into.
			// The tool runs uncaptured rather than aimed at a buffer nothing is going
			// to commit.
			FAIAssistantWebApplicationAccessor::SetStagingBackend(*WebApplication, nullptr);

			DispatchOneToolCall();

			TestEqual(
				TEXT("The context names the call being executed"),
				HostContext.ToolCallId,
				MakeToolCallId(1, 1));
			TestFalse(
				TEXT("No capture buffer without a staging backend"),
				HostContext.CaptureBuffer.IsValid());
		});

		It(TEXT("hands the host executor no token when the caller has none"), [this]
		{
			BuildApplication(true);
			FAIAssistantWebApplicationAccessor::SetStagingBackend(*WebApplication, nullptr);

			DispatchOneToolCall();

			TestFalse(
				TEXT("An unscheduled call cannot be stopped"),
				HostContext.CancellationToken.IsValid());
		});

		It(TEXT("lets the caller stop the tool through the token it passed"), [this]
		{
			BuildApplication(true);
			FAIAssistantWebApplicationAccessor::SetStagingBackend(*WebApplication, nullptr);
			const UE::ToolsetRegistry::FToolCancellationSource Source =
				MakeShared<UE::Tasks::FCancellationToken>();

			DispatchOneToolCall(Source);

			if (!TestTrue(
				TEXT("The host executor was handed a token"),
				HostContext.CancellationToken.IsValid()))
			{
				return;
			}
			TestFalse(
				TEXT("Untripped until the user asks"),
				HostContext.CancellationToken->IsCanceled());

			Source->Cancel();

			TestTrue(
				TEXT("The tool's token reports the request"),
				HostContext.CancellationToken->IsCanceled());
		});

#if WITH_EDITOR
		It(TEXT("hands the host executor the buffer the staging scope opened"), [this]
		{
			BuildApplication(true);
			const UTransactor* const OpenedBuffer = OpenCaptureWindow();

			DispatchOneToolCall();

			if (TestTrue(
				TEXT("The host executor was handed a buffer"),
				HostContext.CaptureBuffer.IsValid()))
			{
				TestTrue(
					TEXT("It is the buffer the scope opened"),
					HostContext.CaptureBuffer.Get() == OpenedBuffer);
			}
		});

		It(TEXT("hands the registry the buffer the staging scope opened"), [this]
		{
			BuildApplication(false);
			const UTransactor* const OpenedBuffer = OpenCaptureWindow();

			DispatchOneToolCall();

			const UE::ToolsetRegistry::FToolCallContext& ToolContext =
				SandwichToolset->LastToolCallContext;
			if (TestTrue(
				TEXT("The tool was handed a buffer"), ToolContext.CaptureBuffer.IsValid()))
			{
				TestTrue(
					TEXT("It is the buffer the scope opened"),
					ToolContext.CaptureBuffer.Get() == OpenedBuffer);
			}

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});
#endif
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadOutsideMainUrlReplacesConnectedPage,
		"AIAssistant.Assistant.WebApplication.PageLoadOutsideMainUrlReplacesConnectedPage",
		AIAssistantTest::Flags);

	// Page loads outside and under main_url disconnect and reconnect the API, even without navigation callbacks.
	bool FAIAssistantWebApplicationTestPageLoadOutsideMainUrlReplacesConnectedPage::RunTest(const FString& UnusedParameters)
	{
		FWebHostServices HostServices;
		HostServices.CreateStagingBackend = [](const FString&) -> TSharedPtr<IAgentStagingBackend>
		{
			return MakeShared<FFakeStagingBackend>();
		};
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
		const TSharedPtr<FSpyWebApplication> WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}

		AddExpectedMessage(TEXT("so the editor does not connect it to the assistant"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
		WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/true, /*bIsAssistantPage=*/false);
		TestEqual(TEXT("PageLoadedOutsideMainUrl"),
			WebApplication->GetLoadState(), FWebApplication::ELoadState::PageLoaded);

		WebApplicationWithTracker.WebApiCountBeforeNavigation = WebApplicationWithTracker.WebApiTracker.WebApis.Num();
		WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/true, /*bIsAssistantPage=*/true);
		TestTrue(TEXT("HasStagingBackend"), FAIAssistantWebApplicationAccessor::GetStagingBackend(*WebApplication).IsValid());
		return WebApplicationWithTracker.TestInitialized();
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestPageLoadOutsideMainUrlCancelsCheck,
		"AIAssistant.Assistant.WebApplication.PageLoadOutsideMainUrlCancelsCheck",
		AIAssistantTest::Flags);

	// A load outside main_url invalidates the earlier page's availability check, even without a navigation callback.
	bool FAIAssistantWebApplicationTestPageLoadOutsideMainUrlCancelsCheck::RunTest(const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		const TSharedPtr<FSpyWebApplication> WebApplication = WebApplicationWithTracker.WebApplication;
		WebApplicationWithTracker.NavigateToMainUrl();
		const TSharedPtr<FFakeWebApi> FakeWebApi = WebApplicationWithTracker.GetWebApi();
		if (!FakeWebApi)
		{
			return false;
		}
		const TArray<FFakeWebApi::FExecutedAsyncFunction> Checks =
			FakeWebApi->FindExecutedAsyncFunctions(TEXT(""), FFakeWebApi::GetWebApiAvailableFunction());
		if (!TestEqual(TEXT("OneCheck"), Checks.Num(), 1))
		{
			return false;
		}

		AddExpectedMessage(TEXT("so the editor does not connect it to the assistant"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
		WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/true, /*bIsAssistantPage=*/false);
		FWebApiAvailability Available;
		Available.bValue = true;
		FakeWebApi->CompleteAsyncFunction(Checks[0], Available.ToJson(false), false);

		TestEqual(TEXT("PageLoadedOutsideMainUrl"),
			WebApplication->GetLoadState(), FWebApplication::ELoadState::PageLoaded);
		return TestEqual(TEXT("NoLocaleUpdate"), FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("updateGlobalLocale")).Num(), 0);
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationStagingScopeSpec,
		"AIAssistant.Assistant.WebApplication.StagingScope",
		AIAssistantTest::Flags)
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry;
		TOptional<FSpyWebApplicationWithTracker> Tracker;
		TSharedPtr<FSpyWebApplication> WebApplication;
		TSharedPtr<FFakeStagingBackend> Backend;
		TSharedPtr<FFakeToolset> SandwichToolset;
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> ToolCallPromise;

		TArray<TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>>
			RegisteredToolCalls;

		// Build the application under test. Rebuilding is how a test changes dev options.
		// ExtraToolNames are added to the toolset before it is registered, because the
		// registry reads the tool list once and never sees a tool added afterwards.
		void BuildApplication(
			const FString& DevOptionsRawJson, const TArray<FString>& ExtraToolNames = {});

		// How many of the conversation's active tool calls are in State.
		int32 CountActiveCallsInState(const FString& ConversationId, EToolCallState State) const;

		// Send one agent message holding the first CallCount of SpreadPeanutButter,
		// SpreadJelly and SpreadHoney as sibling calls.
		void ProcessSiblingToolCalls(int32 CallCount = 2);

		// Background the SpreadPeanutButter call, settle it with ToolResult, and return the
		// arguments of the one tool_outcome event that follows. Return null after a failed
		// assertion, or when the message is not a tool_outcome event with JSON arguments.
		TSharedPtr<FJsonObject> SettleBackgroundedCall(TValueOrError<FString, FString> ToolResult);

		// Run the SpreadPeanutButter call past the blocking window and return the raw JSON of
		// the one response that follows. Return an empty string after a failed assertion.
		FString ReadRunningResponse();

		// Start the SpreadPeanutButter call with BlockingWindowMs as its own blocking window,
		// then clear the recorded messages.
		void StartCallWithBlockingWindow(double BlockingWindowMs);

		// Assert that two sibling read-only calls run together when
		// FToolCallScheduler::DefaultMaxConcurrentCalls allows it, with any remainder waiting.
		void TestSiblingReadsRunUpToTheDefaultLimit();

		// Publish SpreadPeanutButter, SpreadJelly and SpreadHoney as read-only, which is what
		// lets sibling calls run side by side. Call after BuildApplication.
		void DeclareSandwichToolsRead();

		// Expect the one warning an unusable MaxConcurrentToolCalls produces.
		void ExpectMaxConcurrentToolCallsWarning();

		// Tear the application down in the order its parts depend on each other. A
		// rebuild must do this first: the application holds bare references into the
		// tracker's fake JavaScript environment, so destroying the tracker while this
		// spec still holds the application leaves it unbinding through freed memory.
		void TearDownApplication();

		TSharedPtr<TPromise<TValueOrError<FString, FString>>> AddToolCall(
			const FString& ToolCallName);

		// The promise behind a tool registered by BuildApplication or AddToolCall.
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> FindToolCallPromise(
			const FString& ToolCallName) const;

		// Resolve every registered tool call a test left unresolved; an unset TPromise
		// checks when it is destroyed.
		void DrainToolCalls();

		static constexpr const TCHAR* ToolName = TEXT("SpreadPeanutButter");
	END_DEFINE_SPEC(FAIAssistantWebApplicationStagingScopeSpec)

	TSharedPtr<TPromise<TValueOrError<FString, FString>>>
	FAIAssistantWebApplicationStagingScopeSpec::AddToolCall(const FString& ToolCallName)
	{
		TSharedPtr<TPromise<TValueOrError<FString, FString>>> Promise =
			SandwichToolset->AddFakeToolCall(ToolCallName);
		RegisteredToolCalls.Emplace(ToolCallName, Promise);
		return Promise;
	}

	TSharedPtr<TPromise<TValueOrError<FString, FString>>>
	FAIAssistantWebApplicationStagingScopeSpec::FindToolCallPromise(
		const FString& ToolCallName) const
	{
		const TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>* Found =
			RegisteredToolCalls.FindByPredicate(
				[&ToolCallName](
					const TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>&
						RegisteredToolCall)
				{
					return RegisteredToolCall.Key == ToolCallName;
				});
		return Found ? Found->Value : nullptr;
	}

	void FAIAssistantWebApplicationStagingScopeSpec::DrainToolCalls()
	{
		if (SandwichToolset)
		{
			for (const TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>&
					RegisteredToolCall : RegisteredToolCalls)
			{
				// A recorded result means the promise was already set; setting it twice checks.
				if (!SandwichToolset->ToolResultsByName.Find(RegisteredToolCall.Key))
				{
					RegisteredToolCall.Value->EmplaceValue(MakeError(TEXT("canceled")));
				}
			}
		}
		RegisteredToolCalls.Empty();
	}

	void FAIAssistantWebApplicationStagingScopeSpec::TearDownApplication()
	{
		DrainToolCalls();
		Backend.Reset();
		WebApplication.Reset();
		Tracker.Reset();
		Registry.Reset();
		SandwichToolset.Reset();
	}

	int32 FAIAssistantWebApplicationStagingScopeSpec::CountActiveCallsInState(
		const FString& ConversationId, EToolCallState State) const
	{
		int32 Count = 0;
		for (const FToolCallScheduler::FActiveToolCall& Call :
			WebApplication->GetActiveToolCalls(ConversationId))
		{
			if (Call.State == State)
			{
				++Count;
			}
		}
		return Count;
	}

	void FAIAssistantWebApplicationStagingScopeSpec::ProcessSiblingToolCalls(int32 CallCount)
	{
		const TCHAR* ToolNames[] = {
			TEXT("Sandwich.SpreadPeanutButter"),
			TEXT("Sandwich.SpreadJelly"),
			TEXT("Sandwich.SpreadHoney")};
		TArray<FToolCallContent> ToolCalls;
		for (int32 Index = 0; Index < CallCount; ++Index)
		{
			ToolCalls.Add(MakeToolCallContent(
				ToolNames[Index], TEXT("{}"), MakeTuple(1, Index + 1)));
		}
		WebApplication->ProcessMessage(MakeAgentToolCallMessage(1, ToolCalls), TEXT("conv-1"));
	}

	void FAIAssistantWebApplicationStagingScopeSpec::TestSiblingReadsRunUpToTheDefaultLimit()
	{
		// Derived from the constant rather than hardcoded, so changing the compiled-in
		// limit stays a one-line change.
		const int32 ExpectedRunning =
			FMath::Min(2, FToolCallScheduler::DefaultMaxConcurrentCalls);
		TestEqual(TEXT("RunningPerDefault"),
			CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), ExpectedRunning);
		TestEqual(TEXT("WaitingPerDefault"),
			CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending),
			2 - ExpectedRunning);
	}

	void FAIAssistantWebApplicationStagingScopeSpec::DeclareSandwichToolsRead()
	{
		const TArray<FString> SandwichToolNames = {
			TEXT("SpreadPeanutButter"), TEXT("SpreadJelly"), TEXT("SpreadHoney")};
		for (const FString& SandwichToolName : SandwichToolNames)
		{
			SandwichToolset->SetToolAccessMode(SandwichToolName, EToolAccessMode::Read);
		}
	}

	void FAIAssistantWebApplicationStagingScopeSpec::ExpectMaxConcurrentToolCallsWarning()
	{
		AddExpectedMessage(
			TEXT("MaxConcurrentToolCalls"),
			EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
	}

	void FAIAssistantWebApplicationStagingScopeSpec::BuildApplication(
		const FString& DevOptionsRawJson, const TArray<FString>& ExtraToolNames)
	{
		TearDownApplication();

		Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		SandwichToolset = MakeShared<FFakeToolset>(TEXT("Sandwich"));
		ToolCallPromise = AddToolCall(ToolName);
		for (const FString& ExtraToolName : ExtraToolNames)
		{
			AddToolCall(ExtraToolName);
		}
		Registry->RegisterToolset(SandwichToolset);

		Tracker.Emplace(*this, DevOptionsRawJson);
		WebApplication = Tracker->WebApplication;
		WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("Initialized"), Tracker->EnsureInitialized())) return;
		WebApplication->bCallBaseAddUserMessageToConversation = false;
		// As Create does in the editor. Without the toolset no tool reads a backgrounded call's
		// result back by id, and no outcome message marks a result `retained`.
		WebApplication->RegisterToolCallToolset();

		Backend = MakeShared<FFakeStagingBackend>();
		FAIAssistantWebApplicationAccessor::SetStagingBackend(*WebApplication, Backend);
	}

	TSharedPtr<FJsonObject> FAIAssistantWebApplicationStagingScopeSpec::SettleBackgroundedCall(
		TValueOrError<FString, FString> ToolResult)
	{
		WebApplication->ProcessToolCallContent(
			MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
			TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		WebApplication->AddUserMessageToConversationCalls.Reset();

		ToolCallPromise->SetValue(MoveTemp(ToolResult));

		if (!TestEqual(TEXT("OneOutcomeMessage"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			return nullptr;
		}
		return ParseToolOutcomeArguments(
			WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0]);
	}

	FString FAIAssistantWebApplicationStagingScopeSpec::ReadRunningResponse()
	{
		WebApplication->ProcessToolCallContent(
			MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
			TEXT("conv-1"));
		WebApplication->AddUserMessageToConversationCalls.Reset();

		FTSTicker::GetCoreTicker().Tick(10.0f);

		if (!TestEqual(TEXT("AnsweredOnce"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			return FString();
		}
		const FMessageContent& Content =
			WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
		const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
		if (!TestNotNull(TEXT("Response"), Response) || !Response)
		{
			return FString();
		}
		return Response->ResponseRawJson;
	}

	void FAIAssistantWebApplicationStagingScopeSpec::StartCallWithBlockingWindow(
		double BlockingWindowMs)
	{
		FToolCallContent ToolCall = MakeToolCallContent(
			TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1));
		ToolCall.BlockingWindowMs = BlockingWindowMs;
		WebApplication->ProcessToolCallContent(ToolCall, TEXT("conv-1"));
		WebApplication->AddUserMessageToConversationCalls.Reset();
	}

	void FAIAssistantWebApplicationStagingScopeSpec::Define()
	{
		BeforeEach([this]
		{
			// Backgrounding is off unless asked for, and most of this spec is about what
			// happens once a call has been backgrounded.
			BuildApplication(TEXT(R"({"EnableToolCallBackgrounding": true})"));
		});

		AfterEach([this]
		{
			TearDownApplication();
		});

		It(TEXT("completes the scope when the tool succeeds"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));

			(void)TestEqual(TEXT("BeginToolCallCount"), Backend->BeginCount, 1);
			(void)TestEqual(
				TEXT("BeginToolCallName"),
				Backend->LastToolCallName, TEXT("Sandwich.SpreadPeanutButter"));
			(void)TestEqual(
				TEXT("BeginConversationId"), Backend->LastConversationId, TEXT("conv-1"));

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			(void)TestEqual(TEXT("CompleteCount"), Backend->CompleteCount, 1);
			(void)TestEqual(TEXT("AbortCount"), Backend->AbortCount, 0);
		});

		It(TEXT("puts the staging scope's capture buffer on the tool call's context"), [this]
		{
			// The scope is the only thing that knows whether a window opened for this
			// call, so the dispatch has to ask it. UTransactor lives in the editor
			// module, so the fake reports a null buffer and the query is what pins the
			// wiring here; the agent-undo spec covers a real buffer's identity.
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));

			TestEqual(TEXT("AskedTheScopeOnce"), Backend->CaptureBufferQueryCount, 1);
			TestEqual(
				TEXT("ContextNamesTheCall"),
				SandwichToolset->LastToolCallContext.ToolCallId,
				MakeToolCallId(1, 1));
			TestTrue(
				TEXT("ContextCarriesWhatTheScopeReported"),
				SandwichToolset->LastToolCallContext.CaptureBuffer == Backend->CaptureBuffer);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("aborts the scope when the tool fails"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));

			ToolCallPromise->SetValue(MakeError(TEXT("Sandwich caught fire, somehow")));

			(void)TestEqual(TEXT("AbortCount"), Backend->AbortCount, 1);
			(void)TestEqual(TEXT("CompleteCount"), Backend->CompleteCount, 0);
		});

		It(TEXT("tells the agent what the scope rolled back after the tool fails"), [this]
		{
			Backend->AbortNote = TEXT("The editor rolled back 1 of 1 change(s).");
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));

			ToolCallPromise->SetValue(MakeError(TEXT("Sandwich caught fire, somehow")));

			const FAddMessageToConversationOptions ExpectedResponse = CreateToolResponseMessage(
				TEXT("Sandwich.SpreadPeanutButter"), MakeToolCallId(1, 1), TEXT("conv-1"),
				MakeError(FString(TEXT(
					"Sandwich caught fire, somehow\n\nThe editor rolled back 1 of 1 change(s)."))));
			if (TestEqual(
				TEXT("OneResponse"), WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				TestEqual(
					TEXT("ResponseCarriesTheNote"),
					WebApplication->AddUserMessageToConversationCalls[0].ToJson(true),
					ExpectedResponse.ToJson(true));
			}
		});

		It(TEXT("stops tracking a dispatched call as running when its staging scope fails"),
			[this]
		{
			// The tool never starts, so nothing marks the call settled. Whatever the
			// dispatch tracked has to be released here or it is held for good: the running
			// set is deliberately kept across page resets and never cleared wholesale.
			Backend->BeginToolCallError = FString(TEXT("Scope unavailable"));

			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));

			if (!TestEqual(TEXT("BeginToolCallCount"), Backend->BeginCount, 1))
			{
				return;
			}
			TestFalse(TEXT("NoCallsTrackedAsRunning"),
				FAIAssistantWebApplicationAccessor::HasDispatchedToolCalls(*WebApplication));
		});

		It(TEXT("answers a tool call normally when it settles inside the blocking window"), [this]
		{
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			if (!TestEqual(TEXT("OneMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1)) return;
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			(void)TestEqual(
				TEXT("IsToolResponse"), Content.ContentType, EMessageContentType::ToolResponse);
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Response"), Response)) return;
			(void)TestEqual(TEXT("Succeeded"), Response->Success.Get(false), true);
			(void)TestFalse(TEXT("NotBackgrounded"),
				Response->ResponseRawJson.Contains(TEXT("running")));
			(void)TestConversationId(*this,
				WebApplication->AddUserMessageToConversationCalls[0].ConversationId,
				TEXT("conv-1"));
		});

		It(TEXT("answers a tool call that outlasts the blocking window as still running"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// Push past the window without resolving the tool.
			FTSTicker::GetCoreTicker().Tick(10.0f);

			if (!TestEqual(TEXT("AnsweredOnce"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1)) return;
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Response"), Response)) return;
			(void)TestEqual(TEXT("ReportedAsSuccess"), Response->Success.Get(false), true);
			(void)TestTrue(TEXT("SaysItIsRunning"),
				Response->ResponseRawJson.Contains(TEXT("background")));
			(void)TestConversationId(*this,
				WebApplication->AddUserMessageToConversationCalls[0].ConversationId,
				TEXT("conv-1"));

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("tells the agent to wait and to read a large result by id"), [this]
		{
			const FString Running = ReadRunningResponse();
			if (!TestFalse(TEXT("HasARunningResponse"), Running.IsEmpty()))
			{
				return;
			}
			TestTrue(TEXT("SaysToReadALargeResultById"), Running.Contains(TEXT("by id")));
			TestTrue(TEXT("SaysNotToPoll"), Running.Contains(TEXT("do not poll")));

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("does not tell the agent to ask by id when no tool can fetch a result"), [this]
		{
			FAIAssistantWebApplicationAccessor::DetachToolCallToolset(*WebApplication);

			const FString Running = ReadRunningResponse();
			if (!TestFalse(TEXT("HasARunningResponse"), Running.IsEmpty()))
			{
				return;
			}
			TestFalse(TEXT("DoesNotSayToAskById"), Running.Contains(TEXT("by id")));
			TestTrue(TEXT("SaysNotToPoll"), Running.Contains(TEXT("do not poll")));

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("answers with parseable JSON when the tool name contains a quote"), [this]
		{
			// The name is the agent's text and reaches the response body, so it has to be
			// escaped rather than pasted into a JSON literal.
			const FString QuotedToolName = TEXT(R"(Say"Hi)");
			TSharedPtr<TPromise<TValueOrError<FString, FString>>> QuotedPromise =
				AddToolCall(QuotedToolName);

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					FString::Printf(TEXT("Sandwich.%s"), *QuotedToolName), TEXT("{}"),
					MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			FTSTicker::GetCoreTicker().Tick(10.0f);

			if (!TestEqual(TEXT("AnsweredOnce"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Response"), Response) || !Response)
			{
				return;
			}

			TSharedPtr<FJsonObject> Parsed;
			const TSharedRef<TJsonReader<>> Reader =
				TJsonReaderFactory<>::Create(Response->ResponseRawJson);
			if (!TestTrue(TEXT("ResponseIsValidJson"),
				FJsonSerializer::Deserialize(Reader, Parsed) && Parsed.IsValid()))
			{
				return;
			}
			(void)TestTrue(TEXT("DetailNamesTheTool"),
				Parsed->GetStringField(TEXT("detail")).Contains(QuotedToolName));
		});

		It(TEXT("reports a backgrounded call's outcome as a hidden tool_outcome event"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			if (!TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			TestEqual(TEXT("IsToolCall"), Content.ContentType, EMessageContentType::ToolCall);
			TestFalse(TEXT("HiddenFromUser"), Content.bVisibleToUser);
			const FToolCallContent* Event = Content.Content.TryGet<FToolCallContent>();
			if (!TestNotNull(TEXT("Event"), Event))
			{
				return;
			}
			// The literal checks the protocol name independently of the implementation's constant.
			TestEqual(TEXT("Name"), Event->Name, FString(TEXT("tool_outcome")));
			TestFalse(TEXT("WithoutAToolCallId"), Event->ToolCallId.IsSet());
			TestTrue(TEXT("ResponseNotRequired"),
				Event->ResponseRequired.IsSet() && !Event->ResponseRequired.GetValue());

			const TSharedPtr<FJsonObject> Arguments = ParseToolOutcomeArguments(Content);
			if (!TestTrue(TEXT("ArgumentsAreJson"), Arguments.IsValid()))
			{
				return;
			}
			TestEqual(TEXT("NamesTheCall"),
				Arguments->GetStringField(TEXT("toolCallId")), MakeToolCallId(1, 1));
			TestEqual(TEXT("NamesTheTool"),
				Arguments->GetStringField(TEXT("toolName")),
				FString(TEXT("Sandwich.SpreadPeanutButter")));
			TestTrue(TEXT("Succeeded"), Arguments->GetBoolField(TEXT("succeeded")));
			TestEqual(TEXT("IncludesTheResult"),
				Arguments->GetStringField(TEXT("result")),
				FString(FFakeToolset::SUCCESSFUL_RESULT));
			TestFalse(TEXT("NotRetained"), Arguments->HasField(TEXT("retained")));
		});

		It(TEXT("answers every unfinished call when the page resets"), [this]
		{
			// The scheduler's records do not survive the page they belong to, so the reset
			// has to drain them while the answers can still be posted.
			AddToolCall(TEXT("SpreadJelly"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->OnBeforeNavigation(
				TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());

			// Only the call that never started. The running one is not cancelled by the
			// reset, so it still owes its own real answer and must not be answered here too.
			if (!TestEqual(TEXT("AnsweredCount"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const FToolResponseContent* Abandoned =
				WebApplication->AddUserMessageToConversationCalls[0]
					.Message.MessageContent[0].Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Abandoned"), Abandoned))
			{
				return;
			}
			TestEqual(TEXT("AnsweredThePendingCall"), Abandoned->ToolCallId, MakeToolCallId(1, 2));
			// A navigation is not a stop gesture, and the agent is told which one it was.
			TestEqual(TEXT("AbandonedReason"), Abandoned->ErrorMessage.Get(FString()),
				FString(TEXT("Tool call aborted: the assistant page was reset")));

			// The running tool lands afterwards and answers for itself.
			WebApplication->AddUserMessageToConversationCalls.Reset();
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			if (!TestEqual(TEXT("AnsweredOnCompletion"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const FToolResponseContent* Landed =
				WebApplication->AddUserMessageToConversationCalls[0]
					.Message.MessageContent[0].Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Landed"), Landed))
			{
				return;
			}
			TestEqual(TEXT("AnsweredTheRunningCall"), Landed->ToolCallId, MakeToolCallId(1, 1));
		});

		It(TEXT("sends no tool answer to a page outside main_url that replaced the page without a navigation"), [this]
		{
			// Complete the environment update queued by toolset registration so tool answers can execute.
			FTSTicker::GetCoreTicker().Tick(10.0f);
			const TUniquePtr<FAgentEnvironmentHandle> AgentEnvironment = Tracker->TestExpectAddAgentEnvironment();
			if (!AgentEnvironment.IsValid() || !Tracker->TestExpectSetAgentEnvironment(AgentEnvironment->Id))
			{
				return;
			}
			AddToolCall(TEXT("SpreadJelly"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
				TEXT("conv-1"));
			const TSharedPtr<FFakeWebApi> FakeWebApi = Tracker->GetWebApi();
			if (!FakeWebApi)
			{
				return;
			}
			WebApplication->bCallBaseAddUserMessageToConversation = true;
			WebApplication->AddUserMessageToConversationCalls.Reset();

			AddExpectedMessage(TEXT("so the editor does not connect it to the assistant"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			WebApplication->OnPageLoadComplete(/*bAllowAgentProcessBridge=*/true, /*bIsAssistantPage=*/false);
			// The reset answers the queued call. The running call produces a response when its tool completes.
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			TestEqual(TEXT("AnsweredCount"), WebApplication->AddUserMessageToConversationCalls.Num(), 2);
			TestEqual(TEXT("NoAnswerToThePage"), FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 0);
		});

		It(TEXT("answers a running call abandoned by a page reset once, when its tool lands"),
			[this]
		{
			// The reset abandons the call in the scheduler but does not answer it, because
			// the tool is not cancelled and still finishes: the one answer is the tool's
			// own. The backend takes one response per tool call id and no more.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->OnBeforeNavigation(
				TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			int32 ResponsesForTheCall = 0;
			for (const FAddMessageToConversationOptions& Answered :
				WebApplication->AddUserMessageToConversationCalls)
			{
				const FToolResponseContent* Response =
					Answered.Message.MessageContent[0].Content.TryGet<FToolResponseContent>();
				if (Response && Response->ToolCallId == MakeToolCallId(1, 1))
				{
					++ResponsesForTheCall;
				}
			}
			TestEqual(TEXT("ResponsesForTheCall"), ResponsesForTheCall, 1);
		});

		It(TEXT("names no culprit when a call is cancelled rather than reset"), [this]
		{
			AddToolCall(TEXT("SpreadJelly"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));

			// Both the running call and the one still queued behind it: a stop is owed an
			// answer now, rather than whenever a cooperative tool notices it was asked.
			if (!TestEqual(TEXT("AnsweredCount"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 2))
			{
				return;
			}
			// By id, so answering one call twice cannot stand in for answering both.
			TArray<FString> AnsweredIds;
			for (const FAddMessageToConversationOptions& Answered :
				WebApplication->AddUserMessageToConversationCalls)
			{
				const FToolResponseContent* Abandoned =
					Answered.Message.MessageContent[0].Content
						.TryGet<FToolResponseContent>();
				if (!TestNotNull(TEXT("Abandoned"), Abandoned))
				{
					return;
				}
				TestEqual(TEXT("AbandonedReason"), Abandoned->ErrorMessage.Get(FString()),
					FString(TEXT("Tool call aborted: it was stopped before it finished")));
				AnsweredIds.Add(Abandoned->ToolCallId);
			}
			TestTrue(TEXT("RunningCallAnswered"),
				AnsweredIds.Contains(MakeToolCallId(1, 1)));
			TestTrue(TEXT("QueuedCallAnswered"),
				AnsweredIds.Contains(MakeToolCallId(1, 2)));
		});

		It(TEXT("asks a running tool to stop through the token it was dispatched with"),
			[this]
		{
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));

			// At the dispatch boundary first: the scheduler is what mints the source, and
			// handing it to ProcessToolCallContent is what gets it as far as the tool.
			if (!TestEqual(TEXT("DispatchCount"),
				WebApplication->ProcessToolCallContentTokens.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("DispatchedWithALiveToken"),
				WebApplication->ProcessToolCallContentTokens[0].IsValid());

			const UE::ToolsetRegistry::FToolCancellationToken Token =
				SandwichToolset->LastToolCallContext.CancellationToken;
			if (!TestTrue(TEXT("ToolWasHandedAToken"), Token.IsValid()))
			{
				return;
			}
			TestFalse(TEXT("UntrippedBeforeTheStop"), Token->IsCanceled());

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));

			TestTrue(TEXT("TrippedByTheStop"), Token->IsCanceled());

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("keeps a cancelled call's changes instead of rolling them back"), [this]
		{
			// Stopping the agent asks it to stop working, not to undo what it already did.
			// Reverting is the pending-change review's job, at the user's request.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			ToolCallPromise->SetValue(
				MakeError(TEXT("CancelledError: the tool call was canceled")));

			TestEqual(TEXT("AbortCount"), Backend->AbortCount, 0);
			TestEqual(TEXT("CompleteCount"), Backend->CompleteCount, 1);
		});

		It(TEXT("answers a cancelled call once, not again when its tool lands"), [this]
		{
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			const int32 AnswersAfterStop =
				WebApplication->AddUserMessageToConversationCalls.Num();

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			TestEqual(TEXT("AnswersAfterStop"), AnswersAfterStop, 1);
			TestEqual(
				TEXT("AnswersOnceTheToolLanded"),
				WebApplication->AddUserMessageToConversationCalls.Num(),
				1);
		});

		It(TEXT("answers a stopped call once, not again when its blocking window expires"),
			[this]
		{
			// A tool that has not noticed the stop still outlasts its window. The call was
			// answered when the user asked, so the expiry has no answer left to post.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			TestEqual(
				TEXT("AnswersOnceTheWindowExpired"),
				WebApplication->AddUserMessageToConversationCalls.Num(),
				1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("holds a stopped call's slot until its tool settles"), [this]
		{
			// Stopping is cooperative, so a stopped tool may still be editing - for as long
			// as it likes, window or no window. Handing its slot on would start the next
			// call beside it, over the same edits. Only the tool actually settling says the
			// edits are finished. A second conversation, because a stop cancels the queued
			// calls in its own. One slot, so that the second call has to wait for the first.
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 1})"));
			AddToolCall(TEXT("SpreadJelly"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(2, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(2, 1))}),
				TEXT("conv-2"));
			if (!TestEqual(TEXT("OnlyTheFirstDispatched"),
				WebApplication->ProcessToolCallContentCalls.Num(), 1))
			{
				return;
			}

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			TestEqual(
				TEXT("StillHeldWhileTheStoppedToolRuns"),
				WebApplication->ProcessToolCallContentCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			TestEqual(
				TEXT("HandedOnOnceTheStoppedToolFinished"),
				WebApplication->ProcessToolCallContentCalls.Num(), 2);
		});

		It(TEXT("hands on a stopped call's slot when its tool settles inside the window"), [this]
		{
			// The stop answered the call, so the tool settling inside its window is the only
			// thing left to release the slot. One slot and a second conversation, as above.
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 1})"));
			AddToolCall(TEXT("SpreadJelly"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(2, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(2, 1))}),
				TEXT("conv-2"));
			if (!TestEqual(TEXT("OnlyTheFirstDispatched"),
				WebApplication->ProcessToolCallContentCalls.Num(), 1))
			{
				return;
			}

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			TestEqual(
				TEXT("HandedOnOnceTheStoppedToolFinished"),
				WebApplication->ProcessToolCallContentCalls.Num(), 2);
		});

		It(TEXT("leaves a backgrounded tool running when the user stops generating"), [this]
		{
			// Stop ends the generation, not the work the agent put in the background. The
			// conversation was answered for this call when its window expired and has moved
			// on; the tool may have been running since an earlier turn, so stopping a
			// follow-up question must not kill it. The agent stops those itself.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			const UE::ToolsetRegistry::FToolCancellationToken Token =
				SandwichToolset->LastToolCallContext.CancellationToken;
			if (!TestTrue(TEXT("ToolWasHandedAToken"), Token.IsValid()))
			{
				return;
			}

			FTSTicker::GetCoreTicker().Tick(10.0f);

			TestFalse(TEXT("UntrippedWhileBackgrounded"), Token->IsCanceled());

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));

			TestFalse(TEXT("StillUntrippedAfterTheStop"), Token->IsCanceled());

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("still reports a backgrounded call's outcome after the user stops"), [this]
		{
			// The spy records delivery to the page, independently of frontend turn scheduling.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			TestEqual(TEXT("OutcomeStillReported"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);
		});

		It(TEXT("keeps a backgrounded call's changes when the agent stops it"), [this]
		{
			// The same rule as a stop inside the blocking window: stopping asks the tool to
			// stop working, not to undo what it already did.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			WebApplication->RequestCancelToolCall(MakeToolCallId(1, 1));
			ToolCallPromise->SetValue(
				MakeError(TEXT("CancelledError: the tool call was canceled")));

			TestEqual(TEXT("AbortCount"), Backend->AbortCount, 0);
			TestEqual(TEXT("CompleteCount"), Backend->CompleteCount, 1);
		});

		It(TEXT("keeps a backgrounded call running when the reloaded page dispatches it again"),
			[this]
		{
			// The reset empties the processed ids, so the reloaded page's next fetch of the
			// conversation dispatches the call again, and the window's answer already in the
			// conversation answers it at once. Its tool is still out, so it must still be
			// running for the agent to ask after.
			const FString ToolCallId = MakeToolCallId(1, 1);
			const FToolCallContent ToolCall = MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, { ToolCall }), TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			if (!TestTrue(TEXT("Backgrounded"),
				WebApplication->HasRunningToolCall(TEXT("conv-1"), ToolCallId)))
			{
				return;
			}

			if (!TestTrue(TEXT("Reloaded"), Tracker->EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = Tracker->GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			FConversation Conversation;
			Conversation.Descriptor.ConversationId = MakeConversationId(TEXT("conv-1"));
			Conversation.Messages.Add(MakeAgentToolCallMessage(1, { ToolCall }));
			Conversation.Messages.Add(MakeUserToolResponseMessage(2, {
				MakeToolResponseContent(
					ToolCallId, ToolCall.Name, TEXT("{}"), TOptional(true),
					TOptional<FString>()) }));
			TFuture<TValueOrError<void, FString>> Update =
				WebApplication->OnConversationUpdate(MakeConversationId(TEXT("conv-1")));
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("getConversation"),
				*MakeConversationId(TEXT("conv-1")).ToJson(false), *Conversation.ToJson(false),
				false);
			if (!TestTrue(TEXT("Updated"), Update.IsReady() && Update.Get().HasValue()))
			{
				return;
			}

			TestTrue(TEXT("StillRunning"),
				WebApplication->HasRunningToolCall(TEXT("conv-1"), ToolCallId));
			TestEqual(TEXT("ActiveToolCalls"),
				WebApplication->GetActiveToolCalls(TEXT("conv-1")).Num(), 1);
		});

		It(TEXT("reads every message under another conversation ID while a tool outlives the reload"),
			[this]
		{
			// The ID of a lookup can differ from the ID the call was dispatched under.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			if (!TestTrue(TEXT("Reloaded"), Tracker->EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = Tracker->GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}

			FConversation Conversation;
			Conversation.Descriptor.ConversationId = MakeConversationId(TEXT("conv-2"));
			TFuture<TValueOrError<void, FString>> Update =
				WebApplication->OnConversationUpdate(MakeConversationId(TEXT("conv-2")));
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("getConversation"),
				*MakeConversationId(TEXT("conv-2")).ToJson(false), *Conversation.ToJson(false),
				false);
			TestTrue(TEXT("Updated"), Update.IsReady() && Update.Get().HasValue());
		});

		It(TEXT("asks a backgrounded tool to stop at its time limit after the reloaded page "
			"dispatches its call again"), [this]
		{
			// The reloaded page's dispatch mints a source of its own and is answered at once,
			// so no tool polls that source. The time limit still has to reach the tool that is
			// actually running.
			AddExpectedMessage(
				TEXT("time limit"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "ToolCallTimeLimitSeconds": 30.0})"));
			const FString ToolCallId = MakeToolCallId(1, 1);
			const FToolCallContent ToolCall = MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, { ToolCall }), TEXT("conv-1"));
			const UE::ToolsetRegistry::FToolCancellationToken Token =
				SandwichToolset->LastToolCallContext.CancellationToken;
			if (!TestTrue(TEXT("ToolWasHandedAToken"), Token.IsValid()))
			{
				return;
			}
			FTSTicker::GetCoreTicker().Tick(10.0f);

			if (!TestTrue(TEXT("Reloaded"), Tracker->EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = Tracker->GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			FConversation Conversation;
			Conversation.Descriptor.ConversationId = MakeConversationId(TEXT("conv-1"));
			Conversation.Messages.Add(MakeAgentToolCallMessage(1, { ToolCall }));
			Conversation.Messages.Add(MakeUserToolResponseMessage(2, {
				MakeToolResponseContent(
					ToolCallId, ToolCall.Name, TEXT("{}"), TOptional(true),
					TOptional<FString>()) }));
			TFuture<TValueOrError<void, FString>> Update =
				WebApplication->OnConversationUpdate(MakeConversationId(TEXT("conv-1")));
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("getConversation"),
				*MakeConversationId(TEXT("conv-1")).ToJson(false), *Conversation.ToJson(false),
				false);
			if (!TestTrue(TEXT("Updated"), Update.IsReady() && Update.Get().HasValue()))
			{
				return;
			}
			TestFalse(TEXT("UntrippedBeforeTheLimit"), Token->IsCanceled());

			FTSTicker::GetCoreTicker().Tick(30.0f);

			TestTrue(TEXT("TrippedByTheLimit"), Token->IsCanceled());
		});

		It(TEXT("keeps a stopped call's changes when the page resets before its tool lands"),
			[this]
		{
			// A stop has to mean the same thing however long the tool takes to notice it.
			// The reset drains the record that would otherwise say the call was stopping, so
			// without the id being remembered the tool's error reads as an ordinary failure
			// and takes the rollback path that a failure deserves and a stop does not.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			WebApplication->RequestCancelToolCall(MakeToolCallId(1, 1));
			WebApplication->OnBeforeNavigation(
				TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());
			ToolCallPromise->SetValue(
				MakeError(TEXT("CancelledError: the tool call was canceled")));

			TestEqual(TEXT("AbortCount"), Backend->AbortCount, 0);
			TestEqual(TEXT("CompleteCount"), Backend->CompleteCount, 1);
		});

		It(TEXT("reports the error as not retained when no tool is registered to fetch it"),
			[this]
		{
			FAIAssistantWebApplicationAccessor::DetachToolCallToolset(*WebApplication);

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// The error is longer than the limit, so only the missing tool keeps the editor
			// from marking the error retained.
			const FString Error = FString::ChrN(MaxForwardedToolOutputLength + 1, TEXT('!'));
			ToolCallPromise->SetValue(MakeError(Error));

			if (!TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Arguments = ParseToolOutcomeArguments(
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0]);
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestFalse(TEXT("Failed"), Arguments->GetBoolField(TEXT("succeeded")));
			TestEqual(TEXT("IncludesTheError"),
				Arguments->GetStringField(TEXT("error")), Error);
			TestFalse(TEXT("NotRetained"), Arguments->HasField(TEXT("retained")));
		});

		It(TEXT("reports the result as not retained when no tool is registered to fetch it"),
			[this]
		{
			FAIAssistantWebApplicationAccessor::DetachToolCallToolset(*WebApplication);

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// The result is longer than the limit, so only the missing tool keeps the editor
			// from marking the result retained.
			const FString Result = FString::ChrN(MaxForwardedToolOutputLength + 1, TEXT('x'));
			ToolCallPromise->SetValue(MakeValue(Result));

			if (!TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Arguments = ParseToolOutcomeArguments(
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0]);
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestTrue(TEXT("Succeeded"), Arguments->GetBoolField(TEXT("succeeded")));
			TestEqual(TEXT("IncludesTheResult"),
				Arguments->GetStringField(TEXT("result")), Result);
			TestFalse(TEXT("NotRetained"), Arguments->HasField(TEXT("retained")));
		});

		It(TEXT("reports a backgrounded call the agent stopped"), [this]
		{
			// Cancellation after the running response still permits a completion event.
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			// The agent's own stop, which is what RequestCancelToolCall does for it.
			WebApplication->RequestCancelToolCall(MakeToolCallId(1, 1));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			TestEqual(TEXT("OutcomeStillReported"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);
		});

		It(TEXT("reports a backgrounded call's failure as a tool_outcome event"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeError(TEXT("Sandwich caught fire, somehow")));

			if (!TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const TSharedPtr<FJsonObject> Arguments = ParseToolOutcomeArguments(
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0]);
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestFalse(TEXT("Failed"), Arguments->GetBoolField(TEXT("succeeded")));
			TestEqual(TEXT("NamesTheCall"),
				Arguments->GetStringField(TEXT("toolCallId")), MakeToolCallId(1, 1));
			TestEqual(TEXT("IncludesTheError"),
				Arguments->GetStringField(TEXT("error")),
				FString(TEXT("Sandwich caught fire, somehow")));
			TestFalse(TEXT("NotRetained"), Arguments->HasField(TEXT("retained")));
		});

		It(TEXT("does not mark a result at the limit retained"), [this]
		{
			const FString Result = FString::ChrN(MaxForwardedToolOutputLength, TEXT('x'));
			const TSharedPtr<FJsonObject> Arguments = SettleBackgroundedCall(MakeValue(Result));
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestEqual(TEXT("IncludesTheResult"),
				Arguments->GetStringField(TEXT("result")), Result);
			TestFalse(TEXT("NotRetained"), Arguments->HasField(TEXT("retained")));
		});

		It(TEXT("marks a result longer than the limit retained"), [this]
		{
			const FString Result = FString::ChrN(MaxForwardedToolOutputLength + 1, TEXT('x'));
			const TSharedPtr<FJsonObject> Arguments = SettleBackgroundedCall(MakeValue(Result));
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestEqual(TEXT("IncludesTheResult"),
				Arguments->GetStringField(TEXT("result")), Result);
			TestTrue(TEXT("MarksTheResultRetained"), Arguments->GetBoolField(TEXT("retained")));
		});

		It(TEXT("marks an error longer than the limit retained"), [this]
		{
			const FString Error = FString::ChrN(MaxForwardedToolOutputLength + 1, TEXT('!'));
			const TSharedPtr<FJsonObject> Arguments = SettleBackgroundedCall(MakeError(Error));
			if (!TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
			{
				return;
			}
			TestEqual(TEXT("IncludesTheError"),
				Arguments->GetStringField(TEXT("error")), Error);
			TestTrue(TEXT("MarksTheErrorRetained"), Arguments->GetBoolField(TEXT("retained")));
		});

		It(TEXT("tells the agent what the scope rolled back after a backgrounded tool fails"),
			[this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true})"), {TEXT("SpreadJelly")});
			Backend->AbortNote = TEXT("The editor rolled back 1 of 1 change(s).");
			const FString ExpectedError = TEXT(
				"Sandwich caught fire, somehow\n\nThe editor rolled back 1 of 1 change(s).");
			// Jelly is the call that reads Peanut Butter's kept result back, so it has to be
			// running in the conversation when it asks.
			ProcessSiblingToolCalls(2);
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeError(TEXT("Sandwich caught fire, somehow")));

			if (TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				const TSharedPtr<FJsonObject> Arguments = ParseToolOutcomeArguments(
					WebApplication->AddUserMessageToConversationCalls[0]
						.Message.MessageContent[0]);
				if (TestTrue(TEXT("IsAToolOutcomeEvent"), Arguments.IsValid()))
				{
					TestEqual(TEXT("OutcomeCarriesTheNote"),
						Arguments->GetStringField(TEXT("error")), ExpectedError);
				}
			}

			const TSharedPtr<FToolCallToolset> ToolCallToolset =
				FAIAssistantWebApplicationAccessor::GetToolCallToolset(*WebApplication);
			if (!TestTrue(TEXT("ToolsetRegistered"), ToolCallToolset.IsValid()))
			{
				return;
			}
			UE::ToolsetRegistry::FToolCallContext Context;
			Context.ToolCallId = MakeToolCallId(1, 2);
			TFuture<TValueOrError<FString, FString>> Future = ToolCallToolset->ExecuteTool(
				TEXT("GetResult"),
				FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
				MoveTemp(Context));
			if (!TestTrue(TEXT("AnsweredInline"), Future.IsReady())
				|| !TestFalse(TEXT("GetResultSucceeded"), Future.Get().HasError()))
			{
				return;
			}
			TSharedPtr<FJsonObject> Answer;
			const TSharedRef<TJsonReader<>> Reader =
				TJsonReaderFactory<>::Create(Future.Get().GetValue());
			if (!TestTrue(TEXT("AnswerIsJson"),
				FJsonSerializer::Deserialize(Reader, Answer) && Answer.IsValid()))
			{
				return;
			}
			TestEqual(TEXT("RecordedResultCarriesTheNote"),
				Answer->GetStringField(TEXT("result")), ExpectedError);
		});

		It(TEXT("completes staging when a backgrounded tool actually finishes"), [this]
		{
			// Attribution follows the work, not the reply.
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			(void)TestEqual(TEXT("NotCompletedYet"), Backend->CompleteCount, 0);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			(void)TestEqual(TEXT("CompletedOnFinish"), Backend->CompleteCount, 1);
		});

		It(TEXT("lets the next tool call in the message start once a call is backgrounded"),
			[this]
		{
			TSharedPtr<TPromise<TValueOrError<FString, FString>>> JellyPromise =
				AddToolCall(TEXT("SpreadJelly"));

			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, {
					MakeToolCallContent(
						TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
					MakeToolCallContent(
						TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
				TEXT("conv-1"));

			if (!TestEqual(TEXT("OnlyFirstDispatched"),
				WebApplication->ProcessToolCallContentCalls.Num(), 1)) return;

			// Push past the window.
			FTSTicker::GetCoreTicker().Tick(10.0f);

			(void)TestEqual(TEXT("SecondDispatched"),
				WebApplication->ProcessToolCallContentCalls.Num(), 2);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			JellyPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("addresses a backgrounded call's outcome to the call's own conversation"),
			[this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);
			WebApplication->AddUserMessageToConversationCalls.Reset();

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			if (!TestEqual(TEXT("OneOutcomeMessage"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1)) return;
			const TOptional<FConversationId>& OutcomeConversationId =
				WebApplication->AddUserMessageToConversationCalls[0].ConversationId;
			if (!TestTrue(TEXT("ConversationIdSet"), OutcomeConversationId.IsSet())) return;
			(void)TestEqual(
				TEXT("AddressedToTheCallsConversation"),
				OutcomeConversationId->Id, TEXT("conv-1"));
		});

		It(TEXT("warns when a backgrounded call's outcome cannot be delivered"), [this]
		{
			// Delivery failures must be visible in the editor log.
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			WebApplication->AddUserMessageToConversationResult.Emplace(
				MakeError(FString(TEXT("no conversation selected"))));
			AddExpectedMessage(
				TEXT("outcome(s) could not be delivered"),
				EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		Describe(TEXT("HasUndeliveredToolResults"), [this]
		{
			It(TEXT("reports a stopped call's result undelivered until its aborted answer "
				"reaches the page"),
				[this]
			{
				WebApplication->bHoldAddUserMessageToConversation = true;
				WebApplication->ProcessMessage(
					MakeAgentToolCallMessage(1, {
						MakeToolCallContent(
							TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
					TEXT("conv-1"));

				WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestTrue(TEXT("UndeliveredWhileTheAnswerIsInFlight"),
					WebApplication->HasUndeliveredToolResults());

				WebApplication->DeliverHeldMessages();

				TestFalse(TEXT("UndeliveredOnceTheAnswerArrived"),
					WebApplication->HasUndeliveredToolResults());
			});

			It(TEXT("reports a stopped call's result undelivered while its tool still runs"), [this]
			{
				// The tool still records its result and completes its staging scope when it
				// settles, and both go with the application that dispatched it.
				WebApplication->ProcessMessage(
					MakeAgentToolCallMessage(1, {
						MakeToolCallContent(
							TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
					TEXT("conv-1"));

				WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));

				TestTrue(TEXT("UndeliveredWhileTheToolRuns"),
					WebApplication->HasUndeliveredToolResults());

				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestFalse(TEXT("UndeliveredOnceTheToolSettled"),
					WebApplication->HasUndeliveredToolResults());
			});

			It(TEXT("reports a backgrounded call's result undelivered until its tool settles"),
				[this]
			{
				WebApplication->ProcessMessage(
					MakeAgentToolCallMessage(1, {
						MakeToolCallContent(
							TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
					TEXT("conv-1"));
				FTSTicker::GetCoreTicker().Tick(10.0f);

				TestTrue(TEXT("UndeliveredWhileTheBackgroundedToolRuns"),
					WebApplication->HasUndeliveredToolResults());

				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				// The outcome is posted as its own message, counted until its delivery settles.
				TestFalse(TEXT("UndeliveredOnceTheToolSettled"),
					WebApplication->HasUndeliveredToolResults());
			});

			It(TEXT("reports an ordinary call's result undelivered until its answer reaches "
				"the page"),
				[this]
			{
				WebApplication->bHoldAddUserMessageToConversation = true;
				WebApplication->ProcessMessage(
					MakeAgentToolCallMessage(1, {
						MakeToolCallContent(
							TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
					TEXT("conv-1"));
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestTrue(TEXT("UndeliveredWhileTheAnswerIsInFlight"),
					WebApplication->HasUndeliveredToolResults());

				WebApplication->DeliverHeldMessages();

				TestFalse(TEXT("UndeliveredOnceTheAnswerArrived"),
					WebApplication->HasUndeliveredToolResults());
			});
		});

		Describe(TEXT("HasPendingBackgroundedCall"), [this]
		{
			BeforeEach([this]
			{
				WebApplication->ProcessMessage(
					MakeAgentToolCallMessage(1, {
						MakeToolCallContent(
							TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
					TEXT("conv-1"));
			});

			It(TEXT("reports a backgrounded call pending until its outcome reaches the page"),
				[this]
			{
				FTSTicker::GetCoreTicker().Tick(10.0f);

				TestTrue(TEXT("PendingWhileTheToolRuns"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));
				TestFalse(TEXT("NotPendingForAnotherConversation"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-2")));

				WebApplication->bHoldAddUserMessageToConversation = true;
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestTrue(TEXT("PendingWhileTheOutcomeIsInFlight"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));
				TestFalse(TEXT("OutcomeInFlightIsNotPendingForAnotherConversation"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-2")));

				WebApplication->DeliverHeldMessages();

				TestFalse(TEXT("NotPendingOnceTheOutcomeArrived"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));
			});

			It(TEXT("reports a backgrounded call that the agent cancelled until its tool stops"),
				[this]
			{
				FTSTicker::GetCoreTicker().Tick(10.0f);

				WebApplication->RequestCancelToolCall(MakeToolCallId(1, 1));

				TestTrue(TEXT("PendingWhileTheToolStops"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));

				ToolCallPromise->SetValue(
					MakeError(TEXT("CancelledError: the tool call was canceled")));

				TestFalse(TEXT("NotPendingOnceTheToolStopped"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));
			});

			It(TEXT("does not report a tool response that the page has not acknowledged"),
				[this]
			{
				// An ordinary tool response is not counted: the page acknowledges it only when
				// the next round starts, and after a stop no round starts.
				WebApplication->bHoldAddUserMessageToConversation = true;
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestTrue(TEXT("ResponseIsInFlight"), WebApplication->HasUndeliveredToolResults());
				TestFalse(TEXT("NotPending"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));

				WebApplication->DeliverHeldMessages();
			});

			It(TEXT("does not report a call that the user stopped inside its blocking window"),
				[this]
			{
				WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));
				FTSTicker::GetCoreTicker().Tick(10.0f);

				TestFalse(TEXT("NotPendingOnceStopped"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));

				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			});
		});

		Describe(TEXT("when backgrounded outcomes land"), [this]
		{
			BeforeEach([this]
			{
				BuildApplication(
					TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 2,)"
						R"( "ToolCallBlockingWindowSeconds": 1.0})"),
					{TEXT("SpreadJelly")});
				DeclareSandwichToolsRead();
				ProcessSiblingToolCalls(2);
				FTSTicker::GetCoreTicker().Tick(2.0f);
				WebApplication->AddUserMessageToConversationCalls.Reset();
			});

			It(TEXT("sends each outcome as soon as its call finishes"), [this]
			{
				// Assert delivery before advancing the ticker to detect an added delay.
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestEqual(TEXT("FirstSentOnLanding"),
					WebApplication->AddUserMessageToConversationCalls.Num(), 1);

				FindToolCallPromise(TEXT("SpreadJelly"))->SetValue(
					MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				TestEqual(TEXT("SecondSentOnLanding"),
					WebApplication->AddUserMessageToConversationCalls.Num(), 2);
			});

			It(TEXT("reports the conversation pending until each outcome in flight arrives"),
				[this]
			{
				WebApplication->bHoldAddUserMessageToConversation = true;
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
				FindToolCallPromise(TEXT("SpreadJelly"))->SetValue(
					MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

				if (!TestEqual(TEXT("OutcomesInFlight"),
					WebApplication->HeldAddUserMessageToConversationPromises.Num(), 2))
				{
					return;
				}
				const TSharedRef<TPromise<TValueOrError<FConversationId, FString>>> FirstOutcome =
					WebApplication->HeldAddUserMessageToConversationPromises[0];
				WebApplication->HeldAddUserMessageToConversationPromises.RemoveAt(0);
				FirstOutcome->SetValue(MakeValue(FConversationId{}));

				TestTrue(TEXT("PendingWhileTheSecondOutcomeIsInFlight"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));

				WebApplication->DeliverHeldMessages();

				TestFalse(TEXT("NotPendingOnceBothArrived"),
					WebApplication->HasPendingBackgroundedCall(TEXT("conv-1")));
			});
		});

		It(TEXT("follows the compiled-in default when backgrounding is unconfigured"), [this]
		{
			// An absent option leaves DefaultEnableToolCallBackgrounding to decide, so the
			// expectation is derived from the constant rather than hardcoded: flipping the
			// default stays a one-line change.
			BuildApplication(FString());

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// Far past DefaultToolCallBlockingWindowSeconds.
			FTSTicker::GetCoreTicker().Tick(60.0f);

			const int32 ExpectedEarlyAnswers =
				FWebApplication::DefaultEnableToolCallBackgrounding ? 1 : 0;
			TestEqual(TEXT("BackgroundedPerDefault"),
				WebApplication->AddUserMessageToConversationCalls.Num(),
				ExpectedEarlyAnswers);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("runs a tool call to completion when backgrounding is disabled"), [this]
		{
			// An explicit false wins over a configured window; the window is inert, not a
			// fallback. Independent of the compiled-in default.
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": false, "ToolCallBlockingWindowSeconds": 1.0})"));

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// Well past the configured 1s window, which must never fire.
			FTSTicker::GetCoreTicker().Tick(10.0f);

			TestEqual(TEXT("NeverBackgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

			if (!TestEqual(TEXT("AnsweredOnceOnCompletion"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				return;
			}
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Response"), Response))
			{
				return;
			}
			TestEqual(TEXT("CarriesTheToolsResult"),
				Response->ResponseRawJson, FFakeToolset::SUCCESSFUL_RESULT);
		});

		It(TEXT("keeps a tool call blocking for the default window when unconfigured"), [this]
		{
			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// Short of DefaultToolCallBlockingWindowSeconds.
			FTSTicker::GetCoreTicker().Tick(4.0f);

			(void)TestEqual(TEXT("NotBackgroundedYet"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("backgrounds a tool call after the window set in dev options"), [this]
		{
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "ToolCallBlockingWindowSeconds": 1.0})"));

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			// Past the configured 1s but well short of DefaultToolCallBlockingWindowSeconds.
			FTSTicker::GetCoreTicker().Tick(2.0f);

			if (!TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1)) return;
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (!TestNotNull(TEXT("Response"), Response)) return;
			(void)TestTrue(TEXT("SaysItIsRunning"),
				Response->ResponseRawJson.Contains(TEXT("background")));

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("holds a tool call for a window longer than the default when configured"), [this]
		{
			// The configured value replaces the default rather than capping it.
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "ToolCallBlockingWindowSeconds": 100.0})"));

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			FTSTicker::GetCoreTicker().Tick(10.0f);

			(void)TestEqual(TEXT("StillBlocking"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("answers a tool call that outlasts its time limit with an error naming the limit"),
			[this]
		{
			AddExpectedMessage(
				TEXT("time limit"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": false, "ToolCallTimeLimitSeconds": 2.0})"));

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			FTSTicker::GetCoreTicker().Tick(1.0f);
			TestEqual(TEXT("BlockingInsideTheLimit"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			FTSTicker::GetCoreTicker().Tick(2.0f);

			if (!TestEqual(TEXT("AnsweredAtTheLimit"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1))
			{
				ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
				return;
			}
			const FMessageContent& Content =
				WebApplication->AddUserMessageToConversationCalls[0].Message.MessageContent[0];
			const FToolResponseContent* Response = Content.Content.TryGet<FToolResponseContent>();
			if (TestNotNull(TEXT("Response"), Response))
			{
				TestFalse(TEXT("Failed"), Response->Success.Get(true));
				TestEqual(TEXT("NamesTheLimit"), Response->ErrorMessage.Get(FString()),
					FBackgroundableToolCall::MakeTimeLimitMessage(2.0f));
			}
			// Kept like a stop rather than rolled back like a failure: the tool may still be
			// editing.
			TestEqual(TEXT("ChangesKept"), Backend->CompleteCount, 1);
			TestEqual(TEXT("ChangesNotRolledBack"), Backend->AbortCount, 0);

			// The tool landing afterwards must not become a second response to the same call.
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			TestEqual(TEXT("LateResultDropped"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);
		});

		It(TEXT("skips the writes queued behind a stopped write that reaches its time limit"),
			[this]
		{
			// The stopped tool ignores its token, so it may still be editing when the limit
			// answers its call. Starting the next write would run it alongside.
			AddExpectedMessage(
				TEXT("time limit"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": false, "ToolCallTimeLimitSeconds": 30.0})"),
				{TEXT("SpreadJelly")});
			ProcessSiblingToolCalls(2);
			WebApplication->RequestCancelToolCall(MakeToolCallId(1, 1));

			FTSTicker::GetCoreTicker().Tick(31.0f);

			TestEqual(TEXT("QueuedWriteNeverRan"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadJelly")), 0);
		});

		It(TEXT("asks a tool to stop at its time limit after a reloaded page's run of the same "
			"call settles first"), [this]
		{
			// Both runs belong to one call id. The newer run settling must not take away what
			// the older run's time limit needs to reach its own tool.
			AddExpectedMessage(
				TEXT("time limit"), EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": false, "ToolCallTimeLimitSeconds": 30.0})"));
			const FToolCallContent ToolCall = MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, { ToolCall }), TEXT("conv-1"));
			const UE::ToolsetRegistry::FToolCancellationToken FirstRunToken =
				SandwichToolset->LastToolCallContext.CancellationToken;
			if (!TestTrue(TEXT("FirstRunWasHandedAToken"), FirstRunToken.IsValid()))
			{
				return;
			}
			const TSharedPtr<TPromise<TValueOrError<FString, FString>>> SecondRunPromise =
				AddToolCall(ToolName);
			FTSTicker::GetCoreTicker().Tick(10.0f);

			if (!TestTrue(TEXT("Reloaded"), Tracker->EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = Tracker->GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			FConversation Conversation;
			Conversation.Descriptor.ConversationId = MakeConversationId(TEXT("conv-1"));
			Conversation.Messages.Add(MakeAgentToolCallMessage(1, { ToolCall }));
			TFuture<TValueOrError<void, FString>> Update =
				WebApplication->OnConversationUpdate(MakeConversationId(TEXT("conv-1")));
			WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("getConversation"),
				*MakeConversationId(TEXT("conv-1")).ToJson(false), *Conversation.ToJson(false),
				false);
			if (!TestTrue(TEXT("Updated"), Update.IsReady() && Update.Get().HasValue()))
			{
				return;
			}
			if (!TestEqual(TEXT("DispatchedAgain"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(ToolName), 2))
			{
				return;
			}
			SecondRunPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			TestFalse(TEXT("UntrippedBeforeTheLimit"), FirstRunToken->IsCanceled());

			FTSTicker::GetCoreTicker().Tick(21.0f);

			TestTrue(TEXT("TrippedByTheLimit"), FirstRunToken->IsCanceled());
			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("falls back to the default when the configured window is negative"), [this]
		{
			AddExpectedMessage(
				TEXT("ToolCallBlockingWindowSeconds"),
				EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			BuildApplication(TEXT(
				R"({"EnableToolCallBackgrounding": true, "ToolCallBlockingWindowSeconds": -1.0})"));

			WebApplication->ProcessToolCallContent(
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				TEXT("conv-1"));
			WebApplication->AddUserMessageToConversationCalls.Reset();

			FTSTicker::GetCoreTicker().Tick(4.0f);

			(void)TestEqual(TEXT("DefaultWindowStillApplies"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("backgrounds a tool call after a window the call sets below the default"), [this]
		{
			StartCallWithBlockingWindow(1000.0);

			// Past the call's 1s but short of DefaultToolCallBlockingWindowSeconds.
			FTSTicker::GetCoreTicker().Tick(2.0f);

			TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("holds a tool call for a window the call sets above the default"), [this]
		{
			StartCallWithBlockingWindow(10000.0);

			// Past DefaultToolCallBlockingWindowSeconds but short of the call's 10s.
			FTSTicker::GetCoreTicker().Tick(6.0f);
			TestEqual(TEXT("StillBlocking"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			FTSTicker::GetCoreTicker().Tick(5.0f);
			TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("raises a call's window of zero to the shortest window a call can set"), [this]
		{
			StartCallWithBlockingWindow(0.0);

			// Short of MinPerCallBlockingWindowMs.
			FTSTicker::GetCoreTicker().Tick(0.1f);
			TestEqual(TEXT("StillBlocking"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			FTSTicker::GetCoreTicker().Tick(0.2f);
			TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("lowers a call's window to the longest window a call can set"), [this]
		{
			StartCallWithBlockingWindow(100000.0);

			// Short of MaxPerCallBlockingWindowMs.
			FTSTicker::GetCoreTicker().Tick(29.0f);
			TestEqual(TEXT("StillBlocking"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			// Past MaxPerCallBlockingWindowMs but well short of the call's 100s.
			FTSTicker::GetCoreTicker().Tick(2.0f);
			TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("keeps the default window for a call whose own window is not finite"), [this]
		{
			StartCallWithBlockingWindow(std::numeric_limits<double>::quiet_NaN());

			// Short of DefaultToolCallBlockingWindowSeconds.
			FTSTicker::GetCoreTicker().Tick(4.0f);
			TestEqual(TEXT("StillBlocking"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 0);

			FTSTicker::GetCoreTicker().Tick(2.0f);
			TestEqual(TEXT("Backgrounded"),
				WebApplication->AddUserMessageToConversationCalls.Num(), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("applies a call's own window to a call that arrives in an agent message"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true})"), {TEXT("SpreadJelly")});
			SandwichToolset->SetToolAccessMode(
				TEXT("SpreadPeanutButter"), EToolAccessMode::Write);
			SandwichToolset->SetToolAccessMode(TEXT("SpreadJelly"), EToolAccessMode::Write);

			TArray<FToolCallContent> ToolCalls;
			ToolCalls.Add(MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)));
			ToolCalls[0].BlockingWindowMs = 1000.0;
			ToolCalls.Add(MakeToolCallContent(
				TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2)));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, ToolCalls), TEXT("conv-1"));
			TestEqual(TEXT("JellyWaitsBehindPeanutButter"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadJelly")), 0);

			// Past Peanut Butter's 1s but short of DefaultToolCallBlockingWindowSeconds.
			// Backgrounding Peanut Butter lets Jelly start.
			FTSTicker::GetCoreTicker().Tick(2.0f);
			TestEqual(TEXT("JellyStarted"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadJelly")), 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

		It(TEXT("runs sibling read-only tool calls side by side but no more than "
			"MaxConcurrentToolCalls"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 2})"),
				{TEXT("SpreadJelly"), TEXT("SpreadHoney")});
			DeclareSandwichToolsRead();

			ProcessSiblingToolCalls(3);

			TestEqual(TEXT("TwoRunning"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 2);
			TestEqual(TEXT("OneWaiting"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending), 1);
		});

		It(TEXT("runs sibling tool calls that are not read-only one at a time however "
			"high MaxConcurrentToolCalls is"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 3})"),
				{TEXT("SpreadJelly"), TEXT("SpreadHoney")});
			SandwichToolset->SetToolAccessMode(TEXT("SpreadJelly"), EToolAccessMode::Write);

			ProcessSiblingToolCalls(3);

			TestEqual(TEXT("OneRunning"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 1);
			TestEqual(TEXT("TwoWaiting"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending), 2);
		});

		It(TEXT("runs a read-only tool call after the call before it fails"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true})"), {TEXT("SpreadJelly")});
			SandwichToolset->SetToolAccessMode(TEXT("SpreadJelly"), EToolAccessMode::Read);

			ProcessSiblingToolCalls();
			ToolCallPromise->SetValue(MakeError(FString(TEXT("Peanut butter exploded"))));

			TestEqual(TEXT("JellyRunning"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 1);
		});

		It(TEXT("skips a tool call that is not read-only after the call before it fails"),
			[this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true})"), {TEXT("SpreadJelly")});
			SandwichToolset->SetToolAccessMode(TEXT("SpreadJelly"), EToolAccessMode::Write);

			ProcessSiblingToolCalls();
			ToolCallPromise->SetValue(MakeError(FString(TEXT("Peanut butter exploded"))));

			TestEqual(TEXT("NothingRunning"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 0);
			TestEqual(TEXT("JellyExecutions"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadJelly")), 0);
		});

		It(TEXT("runs sibling read-only tool calls up to the compiled-in limit when "
			"MaxConcurrentToolCalls is absent"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true})"), {TEXT("SpreadJelly")});
			DeclareSandwichToolsRead();

			ProcessSiblingToolCalls();

			TestSiblingReadsRunUpToTheDefaultLimit();
		});

		It(TEXT("falls back to the compiled-in limit when MaxConcurrentToolCalls is "
			"not a number"), [this]
		{
			ExpectMaxConcurrentToolCallsWarning();
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": "two"})"),
				{TEXT("SpreadJelly")});
			DeclareSandwichToolsRead();

			ProcessSiblingToolCalls();

			TestSiblingReadsRunUpToTheDefaultLimit();
		});

		It(TEXT("falls back to the compiled-in limit when MaxConcurrentToolCalls is "
			"below one"), [this]
		{
			ExpectMaxConcurrentToolCallsWarning();
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 0})"),
				{TEXT("SpreadJelly")});
			DeclareSandwichToolsRead();

			ProcessSiblingToolCalls();

			TestSiblingReadsRunUpToTheDefaultLimit();
		});

		It(TEXT("falls back to the compiled-in limit when MaxConcurrentToolCalls is "
			"fractional"), [this]
		{
			ExpectMaxConcurrentToolCallsWarning();
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 2.9})"),
				{TEXT("SpreadJelly")});
			DeclareSandwichToolsRead();

			ProcessSiblingToolCalls();

			TestSiblingReadsRunUpToTheDefaultLimit();
		});

		It(TEXT("runs a call that manages tool calls without waiting for the round's writes"),
			[this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true, "MaxConcurrentToolCalls": 3})"));
			SandwichToolset->SetToolAccessMode(
				TEXT("SpreadPeanutButter"), EToolAccessMode::Write);

			TArray<FToolCallContent> ToolCalls;
			ToolCalls.Add(MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)));
			ToolCalls.Add(MakeToolCallContent(
				TEXT("ToolCalls.CancelAll"), TEXT("{}"), MakeTuple(1, 2)));
			WebApplication->ProcessMessage(
				MakeAgentToolCallMessage(1, ToolCalls), TEXT("conv-1"));

			TestEqual(TEXT("WriteStillRunning"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 1);
			TestEqual(TEXT("CancelAllNotWaiting"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending), 0);
		});

		It(TEXT("skips a pending write when a backgrounded write then fails"), [this]
		{
			BuildApplication(
				TEXT(R"({"EnableToolCallBackgrounding": true,)"
					R"( "ToolCallBlockingWindowSeconds": 1.0})"),
				{TEXT("SpreadJelly"), TEXT("SpreadHoney")});
			SandwichToolset->SetToolAccessMode(
				TEXT("SpreadPeanutButter"), EToolAccessMode::Write);
			SandwichToolset->SetToolAccessMode(TEXT("SpreadJelly"), EToolAccessMode::Write);
			SandwichToolset->SetToolAccessMode(TEXT("SpreadHoney"), EToolAccessMode::Write);

			// Backgrounding Peanut Butter lets Jelly start, which keeps Honey waiting behind it.
			ProcessSiblingToolCalls(3);
			FTSTicker::GetCoreTicker().Tick(2.0f);
			TestEqual(TEXT("JellyStarted"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Running), 1);
			TestEqual(TEXT("HoneyWaiting"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending), 1);

			ToolCallPromise->SetValue(MakeError(FString(TEXT("Peanut butter exploded"))));
			FTSTicker::GetCoreTicker().Tick(0.1f);

			TestEqual(TEXT("HoneyNoLongerWaiting"),
				CountActiveCallsInState(TEXT("conv-1"), EToolCallState::Pending), 0);
			TestEqual(TEXT("HoneyExecutions"),
				SandwichToolset->ToolExecutionCountsByName.FindRef(TEXT("SpreadHoney")), 0);
		});

		Describe(TEXT("GetToolAccessMode"), [this]
		{
			It(TEXT("reports the mode a tool's schema declares"), [this]
			{
				BuildApplication(FString());
				SandwichToolset->SetToolAccessMode(
					TEXT("SpreadPeanutButter"), EToolAccessMode::Read);

				TestEqual(TEXT("Mode"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("Sandwich.SpreadPeanutButter")),
					EToolAccessMode::Read);
			});

			It(TEXT("reports Execute for a tool whose schema declares no mode"), [this]
			{
				BuildApplication(FString());

				TestEqual(TEXT("Mode"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("Sandwich.SpreadPeanutButter")),
					EToolAccessMode::Execute);
			});

			It(TEXT("reports Execute for a tool no toolset publishes"), [this]
			{
				BuildApplication(FString());
				SandwichToolset->SetToolAccessMode(
					TEXT("SpreadPeanutButter"), EToolAccessMode::Read);

				TestEqual(TEXT("Mode"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("Sandwich.SpreadMarmalade")),
					EToolAccessMode::Execute);
			});

			It(TEXT("reports Read for the tools that manage tool calls"), [this]
			{
				BuildApplication(FString());

				TestEqual(TEXT("CancelAll"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("ToolCalls.CancelAll")),
					EToolAccessMode::Read);
				TestEqual(TEXT("Cancel"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("ToolCalls.Cancel")),
					EToolAccessMode::Read);
			});

			It(TEXT("reports the mode of the tool a name in a different case resolves to"), [this]
			{
				BuildApplication(FString());
				SandwichToolset->SetToolAccessMode(
					TEXT("SpreadPeanutButter"), EToolAccessMode::Read);

				TestEqual(TEXT("Mode"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("Sandwich.spreadpeanutbutter")),
					EToolAccessMode::Read);
			});

			It(TEXT("reports the mode of the tool that runs when two toolsets publish the "
				"same tool name"), [this]
			{
				BuildApplication(FString());
				// "Sandwich" publishing Deli.Reuben and "Sandwich.Deli" publishing Reuben both
				// name the tool Sandwich.Deli.Reuben, and the call runs in Sandwich.Deli.
				AddToolCall(TEXT("Deli.Reuben"));
				SandwichToolset->SetToolAccessMode(TEXT("Deli.Reuben"), EToolAccessMode::Write);
				const TSharedRef<FFakeToolset> DeliToolset =
					MakeShared<FFakeToolset>(TEXT("Sandwich.Deli"));
				const TSharedPtr<TPromise<TValueOrError<FString, FString>>> DeliPromise =
					DeliToolset->AddFakeToolCall(TEXT("Reuben"));
				DeliToolset->SetToolAccessMode(TEXT("Reuben"), EToolAccessMode::Read);
				Registry->RegisterToolset(DeliToolset);

				TestEqual(TEXT("Mode"),
					FAIAssistantWebApplicationAccessor::GetToolAccessMode(
						*WebApplication, TEXT("Sandwich.Deli.Reuben")),
					EToolAccessMode::Read);

				// This toolset is not the spec's, so its promise is not drained for it.
				DeliPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
			});
		});

		It(TEXT("treats a backgrounded call as answered, so it is not run again"), [this]
		{
			FToolCallContent ToolCall = MakeToolCallContent(
				TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1));
			WebApplication->ProcessToolCallContent(ToolCall, TEXT("conv-1"));
			FTSTicker::GetCoreTicker().Tick(10.0f);

			// The staging backend sees every call that gets as far as dispatch.
			WebApplication->ProcessToolCallContent(ToolCall, TEXT("conv-1"));

			(void)TestEqual(TEXT("DispatchedOnce"), Backend->BeginCount, 1);

			ToolCallPromise->SetValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));
		});

	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAddUserMessageToConversationNotLoaded,
		"AIAssistant.Assistant.WebApplication.AddUserMessageToConversationNotLoaded",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAddUserMessageToConversationNotLoaded::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;

		WebApplication->AddUserMessageToConversation(CreateUserMessage());
		(void)TestEqual(
			TEXT("NoWebApis"), WebApplicationWithTracker.WebApiTracker.WebApis.Num(), 0);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAddUserMessageToConversation,
		"AIAssistant.Assistant.WebApplication.AddUserMessageToConversation",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAddUserMessageToConversation::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		WebApplication->AddUserMessageToConversation(CreateUserMessage());
		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;

		(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, nullptr, TEXT("addMessageToConversation"), *CreateUserMessage().ToJson(false),
			TEXT("{}"), false);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAddUserMessageToConversationBeforeLoad,
		"AIAssistant.Assistant.WebApplication.AddUserMessageToConversationBeforeLoad",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAddUserMessageToConversationBeforeLoad::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;

		// Messages queued before the page begins loading are drained with cancellation
		// when navigation starts, so the caller's TFuture resolves with an error.
		TFuture<TValueOrError<FConversationId, FString>> Future =
			WebApplication->AddUserMessageToConversation(CreateUserMessage());

		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;

		(void)TestEqual(
			TEXT("NoMessageDispatched"),
			WebApi->FindExecutedAsyncFunctions(
				nullptr, TEXT("addMessageToConversation")).Num(), 0);
		(void)TestTrue(TEXT("FutureResolved"), Future.IsReady());
		if (Future.IsReady())
		{
			(void)TestTrue(TEXT("FutureHasError"), Future.Get().HasError());
		}
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAddUserMessageToConversationAfterNewConversation,
		"AIAssistant.Assistant.WebApplication.AddUserMessageToConversationAfterNewConversation",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAddUserMessageToConversationAfterNewConversation::RunTest(
		const FString& UnusedParameters)
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized()) return false;

		WebApplication->CreateConversation();
		WebApplication->AddUserMessageToConversation(CreateUserMessage());

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!WebApi) return false;

		(void)TestEqual(
			TEXT("NoMessageAddedToConversation"),
			WebApi->FindExecutedAsyncFunctions(
				nullptr, TEXT("addMessageToConversation")).Num(), 0);

		(void)WebApplicationWithTracker.TestExpectCreateConversation();

		(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
			*this, nullptr, TEXT("addMessageToConversation"), *CreateUserMessage().ToJson(false),
			TEXT("{}"), false);
		return true;
	}
	
	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestStaleEnvironmentUpdateIgnored,
		"AIAssistant.Assistant.WebApplication.StaleEnvironmentUpdateIgnored",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestStaleEnvironmentUpdateIgnored::RunTest(
		const FString& UnusedParameters)
	{
		FInitializedSpyWebApplication Setup(*this);
		if (!Setup.EnsureInitialized()) return false;

		const TSharedPtr<FFakeWebApi> FakeWebApi = Setup.Tracker.GetWebApi();
		if (!FakeWebApi) return false;
		FakeWebApi->ExecutedAsyncFunctions.Empty();

		// Separate ticks send two updates whose acknowledgements can arrive out of order.
		Setup.Registry->RegisterToolset(MakeShared<FFakeToolset>(TEXT("First")));
		FTSTicker::GetCoreTicker().Tick(0.0f);
		Setup.Registry->RegisterToolset(MakeShared<FFakeToolset>(TEXT("Second")));
		FTSTicker::GetCoreTicker().Tick(0.0f);

		auto AddCalls = FakeWebApi->FindExecutedAsyncFunctions(
			nullptr, TEXT("addAgentEnvironment"));
		if (!TestEqual(TEXT("TwoAddCalls"), AddCalls.Num(), 2)) return false;

		// message should be blocked while reconfiguring environment
		Setup.WebApplication->AddUserMessageToConversation(CreateUserMessage());

		// block on stale environment update
		FakeWebApi->CompleteAsyncFunction(AddCalls[0], *FAgentEnvironmentHandle().ToJson(false), false);
		(void)TestEqual(TEXT("MessageStillBlocked"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 0);

		// unblock on last environment update
		FakeWebApi->CompleteAsyncFunction(AddCalls[1], *FAgentEnvironmentHandle().ToJson(false), false);
		(void)TestEqual(TEXT("MessageSentAfterLatest"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 1);

		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestInFlightEnvironmentIgnoredAfterRegistration,
		"AIAssistant.Assistant.WebApplication.InFlightEnvironmentIgnoredAfterRegistration",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestInFlightEnvironmentIgnoredAfterRegistration::RunTest(
		const FString& UnusedParameters)
	{
		FInitializedSpyWebApplication Setup(*this);
		if (!Setup.EnsureInitialized()) return false;

		const TSharedPtr<FFakeWebApi> FakeWebApi = Setup.Tracker.GetWebApi();
		if (!FakeWebApi) return false;
		FakeWebApi->ExecutedAsyncFunctions.Empty();

		Setup.Registry->RegisterToolset(MakeShared<FFakeToolset>(TEXT("First")));
		FTSTicker::GetCoreTicker().Tick(0.0f);
		Setup.Registry->RegisterToolset(MakeShared<FFakeToolset>(TEXT("Second")));
		Setup.WebApplication->AddUserMessageToConversation(CreateUserMessage());

		auto AddCalls = FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
		if (!TestEqual(TEXT("OneEnvironmentInFlight"), AddCalls.Num(), 1)) return false;

		FakeWebApi->CompleteAsyncFunction(AddCalls[0], *FAgentEnvironmentHandle().ToJson(false), false);
		(void)TestEqual(TEXT("MessageBlockedUntilNewEnvironment"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 0);

		// CompleteAsyncFunction removes the completed call from the fake's pending calls.
		FTSTicker::GetCoreTicker().Tick(0.0f);
		AddCalls = FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
		if (!TestEqual(TEXT("NewEnvironmentSent"), AddCalls.Num(), 1)) return false;
		FakeWebApi->CompleteAsyncFunction(AddCalls[0], *FAgentEnvironmentHandle().ToJson(false), false);
		(void)TestEqual(TEXT("MessageSentAfterNewEnvironment"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 1);
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestToolsetBurstSendsOneEnvironment,
		"AIAssistant.Assistant.WebApplication.ToolsetBurstSendsOneEnvironment",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestToolsetBurstSendsOneEnvironment::RunTest(
		const FString& UnusedParameters)
	{
		FInitializedSpyWebApplication Setup(*this);
		if (!Setup.EnsureInitialized()) return false;

		const TSharedPtr<FFakeWebApi> FakeWebApi = Setup.Tracker.GetWebApi();
		if (!FakeWebApi) return false;
		FakeWebApi->ExecutedAsyncFunctions.Empty();

		for (const TCHAR* Name : { TEXT("First"), TEXT("Second"), TEXT("Third") })
		{
			Setup.Registry->RegisterToolset(MakeShared<FFakeToolset>(Name));
		}
		Setup.WebApplication->AddUserMessageToConversation(CreateUserMessage());
		(void)TestEqual(TEXT("NoEnvironmentBeforeTick"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment")).Num(), 0);
		(void)TestEqual(TEXT("MessageBlockedBeforeTick"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 0);

		FTSTicker::GetCoreTicker().Tick(0.0f);
		auto AddCalls = FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
		if (!TestEqual(TEXT("OneEnvironmentForThreeToolsets"), AddCalls.Num(), 1)) return false;

		FakeWebApi->CompleteAsyncFunction(AddCalls[0], *FAgentEnvironmentHandle().ToJson(false), false);
		(void)TestEqual(TEXT("MessageSentAfterEnvironment"),
			FakeWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation")).Num(), 1);
		return true;
	}

	// Reports engine exit for the duration of the scope, restoring the previous value on the
	// way out so a failing test cannot exit the editor hosting the automation suite. The flag
	// is written directly because RequestEngineExit() has no counterpart that un-requests it.
	struct FScopedEngineExitRequest
	{
		FScopedEngineExitRequest()
		{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
			bWasExitRequested = GIsRequestingExit;
			GIsRequestingExit = true;
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		}

		~FScopedEngineExitRequest()
		{
PRAGMA_DISABLE_DEPRECATION_WARNINGS
			GIsRequestingExit = bWasExitRequested;
PRAGMA_ENABLE_DEPRECATION_WARNINGS
		}

	private:
		bool bWasExitRequested = false;
	};

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestToolsetChangeDuringExitIgnored,
		"AIAssistant.Assistant.WebApplication.ToolsetChangeDuringExitIgnored",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestToolsetChangeDuringExitIgnored::RunTest(
		const FString& UnusedParameters)
	{
		FInitializedSpyWebApplication Setup(*this);

		// Registered before the page loads so the environment push it would otherwise trigger
		// is folded into initialization, leaving the dispatch log clean.
		TSharedPtr<FFakeToolset> Toolset = MakeShared<FFakeToolset>(TEXT("Departing"));
		if (!TestTrue(TEXT("ToolsetRegistered"), Setup.Registry->RegisterToolset(Toolset)))
		{
			return false;
		}
		if (!Setup.EnsureInitialized())
		{
			return false;
		}

		const TSharedPtr<FFakeWebApi> FakeWebApi = Setup.Tracker.GetWebApi();
		if (!FakeWebApi)
		{
			return false;
		}
		FakeWebApi->ExecutedAsyncFunctions.Empty();

		{
			const FScopedEngineExitRequest ExitRequest;
			TestTrue(TEXT("ToolsetUnregistered"), Setup.Registry->UnregisterToolset(Toolset));
		}

		return TestEqual(
			TEXT("NoAgentEnvironmentPushed"),
			FakeWebApi->FindExecutedAsyncFunctions(
				nullptr, TEXT("addAgentEnvironment")).Num(),
			0);
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationToolsetRegistryLifetime,
		"AIAssistant.Assistant.WebApplication.ToolsetRegistryLifetime",
		AIAssistantTest::Flags)

		// How the application under test finds its registry and how it is destroyed.
		struct FApplicationOptions
		{
			// Supply the registry through the host services, which the base destructor's
			// lookup reads, as well as through the spy's lookup.
			bool bSupplyRegistryThroughHost = false;
			// Skip the spy's ResetState() so the base destructor does the unsubscribing.
			bool bSkipResetStateOnDestruction = false;
		};

		// Creates and initializes an application, and checks that it subscribed to Registry
		// and that nothing else did. Returns false after a failed assertion.
		bool CreateSubscribedApplication(
			TOptional<FSpyWebApplicationWithTracker>& Tracker,
			const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry>& Registry,
			const FApplicationOptions& Options)
		{
			if (!TestFalse(TEXT("RegistryUnboundBeforeInitialization"),
				Registry->OnToolsetRegistryChanged().IsBound()))
			{
				return false;
			}
			FWebHostServices HostServices;
			if (Options.bSupplyRegistryThroughHost)
			{
				HostServices.ToolsetRegistry = Registry;
			}
			Tracker.Emplace(*this, FString(), MoveTemp(HostServices));
			Tracker->WebApplication->SetRegistry(Registry);
			Tracker->WebApplication->bResetStateOnDestruction =
				!Options.bSkipResetStateOnDestruction;
			if (!TestTrue(TEXT("Initialized"), Tracker->EnsureInitialized()))
			{
				return false;
			}
			if (!TestTrue(TEXT("SubscribedToRegistry"),
				FAIAssistantWebApplicationAccessor::HasToolsetRegistrySubscription(
					*Tracker->WebApplication, *Registry)))
			{
				return false;
			}
			return TestTrue(TEXT("RegistryBoundAfterInitialization"),
				Registry->OnToolsetRegistryChanged().IsBound());
		}

		// Destroys the application. Returns false after a failed assertion.
		bool DestroyApplication(TOptional<FSpyWebApplicationWithTracker>& Tracker)
		{
			const TWeakPtr<FSpyWebApplication> WeakWebApplication = Tracker->WebApplication;
			Tracker.Reset();
			return TestFalse(TEXT("ApplicationDestroyed"), WeakWebApplication.IsValid());
		}

	END_DEFINE_SPEC(FAIAssistantWebApplicationToolsetRegistryLifetime)

	void FAIAssistantWebApplicationToolsetRegistryLifetime::Define()
	{
		// At editor exit the module owning the registry can shut down, destroying it, before
		// the last reference to the application is dropped, so the application leaves a
		// registry it can no longer find untouched.
		Describe(TEXT("when the application is destroyed"), [this]
		{
			It(TEXT("unsubscribes from a registry it can still find when reset"), [this]
			{
				const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				TOptional<FSpyWebApplicationWithTracker> Tracker;
				if (!CreateSubscribedApplication(Tracker, Registry, FApplicationOptions())
					|| !DestroyApplication(Tracker))
				{
					return;
				}
				TestFalse(TEXT("RegistryBound"), Registry->OnToolsetRegistryChanged().IsBound());
			});

			It(TEXT("unsubscribes from a host-supplied registry without a reset"), [this]
			{
				const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				FApplicationOptions Options;
				Options.bSupplyRegistryThroughHost = true;
				Options.bSkipResetStateOnDestruction = true;
				TOptional<FSpyWebApplicationWithTracker> Tracker;
				if (!CreateSubscribedApplication(Tracker, Registry, Options)
					|| !DestroyApplication(Tracker))
				{
					return;
				}
				TestFalse(TEXT("RegistryBound"), Registry->OnToolsetRegistryChanged().IsBound());
			});

			It(TEXT("leaves a registry it can no longer find bound when reset"), [this]
			{
				const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				TOptional<FSpyWebApplicationWithTracker> Tracker;
				if (!CreateSubscribedApplication(Tracker, Registry, FApplicationOptions()))
				{
					return;
				}
				Tracker->WebApplication->SetRegistry(nullptr);
				if (!DestroyApplication(Tracker))
				{
					return;
				}
				TestTrue(TEXT("RegistryBound"), Registry->OnToolsetRegistryChanged().IsBound());
			});

			// Without host services the base destructor's lookup returns the module's
			// registry, never the one the spy's lookup supplied.
			It(TEXT("leaves a registry it can no longer find bound without a reset"), [this]
			{
				const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				FApplicationOptions Options;
				Options.bSkipResetStateOnDestruction = true;
				TOptional<FSpyWebApplicationWithTracker> Tracker;
				if (!CreateSubscribedApplication(Tracker, Registry, Options))
				{
					return;
				}
				Tracker->WebApplication->SetRegistry(nullptr);
				if (!DestroyApplication(Tracker))
				{
					return;
				}
				TestTrue(TEXT("RegistryBound"), Registry->OnToolsetRegistryChanged().IsBound());
			});
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationConversationUpdateRouting,
		"AIAssistant.Assistant.WebApplication.ConversationUpdateRouting",
		AIAssistantTest::Flags)

		// Invoke the registered conversation-update callback with a JSON event payload.
		// Must be called after EnsureInitialized() so that the handler is registered.
		void FireConversationUpdateEvent(
			const FString& ConversationId,
			EAIAssistantConversationUpdateType UpdateType)
		{
			FireConversationUpdateEventRaw(ConversationId, *LexToString(UpdateType));
		}

		// Overload for tests that deliberately send an unrecognized type string.
		void FireConversationUpdateEvent(
			const FString& ConversationId,
			const TCHAR* UpdateTypeString)
		{
			FireConversationUpdateEventRaw(ConversationId, UpdateTypeString);
		}

		// Fail the pending registration of a frontend callback, as a frontend without it does.
		// @return whether the registration had been requested.
		bool FailRegistration(const TCHAR* FunctionName)
		{
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return false;
			}
			TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, FunctionName);
			if (!TestEqual(
				FString::Printf(TEXT("%s_Requested"), FunctionName), Registrations.Num(), 1))
			{
				return false;
			}
			AddExpectedMessage(
				FString::Printf(TEXT("%s unavailable"), FunctionName),
				EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			WebApi->CompleteAsyncFunction(
				Registrations[0], FString(TEXT("TypeError: the function is not defined")), true);
			return true;
		}

	private:
		void FireConversationUpdateEventRaw(
			const FString& ConversationId,
			const TCHAR* UpdateTypeString)
		{
			TSharedPtr<FFakeWebApi> FakeWebApi = WebApplicationWithTracker->GetWebApi();
			if (!FakeWebApi) return;
			FString EventJson = MakeConversationUpdateEventJson(*ConversationId, UpdateTypeString);
			// RegisteredCallbackHandlerIds[0] is the conversation-update handler;
			// it is registered synchronously during RegisterForConversationUpdates().
			if (!TestTrue(TEXT("HasConversationUpdateHandler"),
				FakeWebApi->RegisteredCallbackHandlerIds.Num() > 0))
			{
				return;
			}
			FakeWebApi->InvokeCallback(
				FakeWebApi->RegisteredCallbackHandlerIds[0], EventJson, false);
		}

	private: 
		// Held here so the registry outlives the application, as the module-owned registry
		// normally does in the editor.
		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> ToolsetRegistry;
		TOptional<FSpyWebApplicationWithTracker> WebApplicationWithTracker;
		TSharedPtr<FSpyWebApplication> WebApplication;
		TSharedPtr<FFakeWebApi> WebApi;

	END_DEFINE_SPEC(FAIAssistantWebApplicationConversationUpdateRouting)

	void FAIAssistantWebApplicationConversationUpdateRouting::Define()
	{
		BeforeEach([this]()
		{
			ToolsetRegistry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
			WebApplicationWithTracker.Emplace(*this);
			WebApplication = WebApplicationWithTracker->WebApplication;
			WebApplication->SetRegistry(ToolsetRegistry);
			if (!WebApplicationWithTracker->EnsureInitialized()) return;
			WebApi = WebApplicationWithTracker->GetWebApi();
			TestTrue(TEXT("HasWebApi"), WebApi.IsValid());
		});

		AfterEach([this]()
		{
			WebApi.Reset();
			WebApplication.Reset();
			WebApplicationWithTracker.Reset();
			ToolsetRegistry.Reset();
		});

		Describe(TEXT("when a stopped event arrives"), [this]
		{
			It(TEXT("should mark the conversation as cancelled"), [this]
			{
				FString ConversationId = TEXT("conv-123");
				FireConversationUpdateEvent(ConversationId, EAIAssistantConversationUpdateType::Stopped);
				if (!WebApplication) return;
				(void)TestTrue(
					TEXT("ConversationCancelled"),
					WebApplication->IsConversationCancelled(ConversationId));
			});

			It(TEXT("should not trigger getConversation"), [this]
			{
				if (!WebApi) return;
				WebApi->ExecutedAsyncFunctions.Empty();
				FireConversationUpdateEvent(
					FString(TEXT("conv-123")), EAIAssistantConversationUpdateType::Stopped);
				(void)TestEqual(
					TEXT("GetConversationNotCalled"),
					WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("getConversation")).Num(),
					0);
			});
		});

		Describe(TEXT("when a messagesUpdated event arrives"), [this]
		{
			It(TEXT("should trigger getConversation"), [this]
			{
				if (!WebApi) return;
				WebApi->ExecutedAsyncFunctions.Empty();
				FString ConversationId = TEXT("conv-456");
				FireConversationUpdateEvent(
					ConversationId, EAIAssistantConversationUpdateType::MessagesUpdated);
				(void)TestEqual(
					TEXT("GetConversationCalled"),
					WebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("getConversation")).Num(),
					1);
			});

			It(TEXT("should not mark the conversation as cancelled"), [this]
			{
				if (!WebApplication || !WebApi) return;
				FString ConversationId = TEXT("conv-456");
				FireConversationUpdateEvent(
					ConversationId, EAIAssistantConversationUpdateType::MessagesUpdated);
				(void)TestFalse(
					TEXT("ConversationNotCancelled"),
					WebApplication->IsConversationCancelled(ConversationId));
			});

			It(TEXT("should clear a prior cancellation once the conversation fetch completes"),
				[this]
			{
				if (!WebApplication || !WebApi) return;
				FString ConversationId = TEXT("conv-456");

				// Simulate a prior stop-generation for this conversation.
				FireConversationUpdateEvent(ConversationId, EAIAssistantConversationUpdateType::Stopped);
				if (!TestTrue(TEXT("CancelledBeforeUpdate"),
					WebApplication->IsConversationCancelled(ConversationId)))
				{
					return;
				}

				// Now a new messagesUpdated event arrives (new generation round).
				WebApi->ExecutedAsyncFunctions.Empty();
				FireConversationUpdateEvent(
					ConversationId, EAIAssistantConversationUpdateType::MessagesUpdated);

				// Complete the getConversation call with an empty conversation.
				FConversationId Id;
				Id.Id = ConversationId;
				Id.Type = TEXT("ConversationId");
				FConversation EmptyConversation;
				EmptyConversation.Descriptor.ConversationId.Emplace(Id);
				(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"), *MakeUpdateLookupArguments(Id),
					*EmptyConversation.ToJson(false), false);

				(void)TestFalse(
					TEXT("CancellationCleared"),
					WebApplication->IsConversationCancelled(ConversationId));
			});
		});

		Describe(TEXT("when the conversation lookup fails"), [this]
		{
			It(TEXT("should stay loaded and stop the conversation when the page no longer has it"),
				[this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication && WebApi))
				{
					return;
				}
				const FConversationId Id = MakeConversationId(TEXT("conv-gone"));
				AddExpectedMessage(
					TEXT("Stopping a conversation the page no longer has"),
					ELogVerbosity::Display);

				FireConversationUpdateEvent(
					Id.Id, EAIAssistantConversationUpdateType::MessagesUpdated);
				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"), *MakeUpdateLookupArguments(Id),
					TEXT(R"json("Error: Model {\"id\":\"conv-gone\",\"type\":\"ConversationId\"} not found.")json"),
					true);

				TestEqual(
					TEXT("StillLoaded"), WebApplication->GetLoadState(),
					FWebApplication::ELoadState::Complete);
				TestTrue(TEXT("Stopped"), WebApplication->IsConversationCancelled(Id.Id));
			});

			It(TEXT("should also stop the current ID an earlier lookup returned"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication && WebApi))
				{
					return;
				}
				const FConversationId EarlierId = MakeConversationId(TEXT("conv-earlier"));
				AddExpectedMessage(
					TEXT("Stopping a conversation the page no longer has"),
					ELogVerbosity::Display);

				FireConversationUpdateEvent(
					EarlierId.Id, EAIAssistantConversationUpdateType::MessagesUpdated);
				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"),
					*MakeUpdateLookupArguments(EarlierId),
					TEXT(R"json({
						"descriptor": {
							"id": {"id": "conv-current", "type": "ConversationId"},
							"displayName": "Renamed",
							"createdAt": "2026-11-08T12:00:00.000Z",
							"updatedAt": "2026-11-08T12:00:00.000Z"
						},
						"messages": []
					})json"),
					false);
				WebApi->ExecutedAsyncFunctions.Empty();
				FireConversationUpdateEvent(
					EarlierId.Id, EAIAssistantConversationUpdateType::MessagesUpdated);
				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"),
					*MakeUpdateLookupArguments(EarlierId),
					TEXT(R"json("Error: Model {\"id\":\"conv-earlier\",\"type\":\"ConversationId\"} not found.")json"),
					true);

				TestTrue(
					TEXT("CurrentIdStopped"),
					WebApplication->IsConversationCancelled(TEXT("conv-current")));
			});

			It(TEXT("should enter the error state for any other error"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication && WebApi))
				{
					return;
				}
				const FConversationId Id = MakeConversationId(TEXT("conv-456"));
				const TCHAR* ErrorJson = TEXT(R"json("Error: Conversation {\"id\":\"conv-456\",\"type\":\"ConversationId\"} could not be loaded.")json");
				AddExpectedMessage(
					TEXT("could not be loaded"),
					EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);

				FireConversationUpdateEvent(
					Id.Id, EAIAssistantConversationUpdateType::MessagesUpdated);
				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"), *MakeUpdateLookupArguments(Id),
					ErrorJson, true);

				TestEqual(
					TEXT("ErrorState"), WebApplication->GetLoadState(),
					FWebApplication::ELoadState::Error);
			});
		});

		Describe(TEXT("when an unknown event kind arrives"), [this]
		{
			It(TEXT("should not trigger getConversation"), [this]
			{
				if (!WebApi) return;
				WebApi->ExecutedAsyncFunctions.Empty();
				FireConversationUpdateEvent(TEXT("conv-789"), TEXT("someUnknownKind"));
				(void)TestEqual(
					TEXT("GetConversationNotCalled"),
					WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("getConversation")).Num(),
					0);
			});

			It(TEXT("should not mark the conversation as cancelled"), [this]
			{
				if (!WebApplication) return;
				FString ConversationId = TEXT("conv-789");
				FireConversationUpdateEvent(ConversationId, TEXT("someUnknownKind"));
				(void)TestFalse(
					TEXT("ConversationNotCancelled"),
					WebApplication->IsConversationCancelled(ConversationId));
			});
		});

		Describe(TEXT("when a complete event arrives"), [this]
		{
			It(TEXT("should broadcast OnConversationUpdated with the event"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid())) return;
				int32 FireCount = 0;
				FConversationUpdateEvent CapturedEvent;
				FDelegateHandle Handle = WebApplication->OnConversationUpdated.AddLambda(
					[&FireCount, &CapturedEvent](
						FWebApplication&, const FConversationUpdateEvent& Event)
					{
						++FireCount;
						CapturedEvent = Event;
					});
				FireConversationUpdateEvent(
					TEXT("conv-complete"), EAIAssistantConversationUpdateType::Complete);
				(void)TestEqual(TEXT("FireCount"), FireCount, 1);
				(void)TestEqual(
					TEXT("CapturedId"), CapturedEvent.ConversationId.Id,
					FString(TEXT("conv-complete")));
				(void)TestTrue(
					TEXT("CapturedType"),
					CapturedEvent.UpdateType == EAIAssistantConversationUpdateType::Complete);
				WebApplication->OnConversationUpdated.Remove(Handle);
			});

			It(TEXT("should not trigger getConversation"), [this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid())) return;
				WebApi->ExecutedAsyncFunctions.Empty();
				FireConversationUpdateEvent(
					TEXT("conv-complete"), EAIAssistantConversationUpdateType::Complete);
				(void)TestEqual(
					TEXT("GetConversationNotCalled"),
					WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("getConversation")).Num(),
					0);
			});
		});

		Describe(TEXT("when a non-complete event arrives"), [this]
		{
			It(TEXT("should broadcast OnConversationUpdated with the event"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid())) return;
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid())) return;
				int32 FireCount = 0;
				FConversationUpdateEvent CapturedEvent;
				FDelegateHandle Handle = WebApplication->OnConversationUpdated.AddLambda(
					[&FireCount, &CapturedEvent](
						FWebApplication&, const FConversationUpdateEvent& Event)
					{
						++FireCount;
						CapturedEvent = Event;
					});
				FireConversationUpdateEvent(
					TEXT("conv-other"), EAIAssistantConversationUpdateType::MessagesUpdated);
				(void)TestEqual(TEXT("FireCount"), FireCount, 1);
				(void)TestTrue(
					TEXT("CapturedType"),
					CapturedEvent.UpdateType == EAIAssistantConversationUpdateType::MessagesUpdated);
				WebApplication->OnConversationUpdated.Remove(Handle);
			});
		});

		Describe(TEXT("when the frontend lacks the notification counts callback"), [this]
		{
			It(TEXT("should keep the application usable"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				if (FailRegistration(TEXT("registerOnNotificationCounts")))
				{
					TestTrue(
						TEXT("LoadStateNotError"),
						WebApplication->GetLoadState() != FWebApplication::ELoadState::Error);
				}
			});
		});

		Describe(TEXT("when the frontend reports notification counts"), [this]
		{
			It(TEXT("should broadcast OnNotificationCounts with the counts"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()) ||
					!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				// Handlers register in order: conversation update, notification counts.
				if (!TestTrue(
					TEXT("HasCountsHandler"), WebApi->RegisteredCallbackHandlerIds.Num() > 1))
				{
					return;
				}
				int32 FireCount = 0;
				int32 CapturedUnread = -1;
				int32 CapturedAttention = -1;
				FDelegateHandle Handle = WebApplication->OnNotificationCounts.AddLambda(
					[&FireCount, &CapturedUnread, &CapturedAttention](
						FWebApplication&, int32 UnreadCount, int32 AttentionCount)
					{
						++FireCount;
						CapturedUnread = UnreadCount;
						CapturedAttention = AttentionCount;
					});
				WebApi->InvokeCallback(
					WebApi->RegisteredCallbackHandlerIds[1],
					TEXT(R"js({"unreadConversationCount":2,"attentionConversationCount":1})js"),
					false);
				TestEqual(TEXT("FireCount"), FireCount, 1);
				TestEqual(TEXT("Unread"), CapturedUnread, 2);
				TestEqual(TEXT("Attention"), CapturedAttention, 1);
				WebApplication->OnNotificationCounts.Remove(Handle);
			});
		});

		Describe(TEXT("when told whether the host is active"), [this]
		{
			It(TEXT("should pass it on to the frontend"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()) ||
					!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				WebApi->ExecutedAsyncFunctions.Empty();
				WebApplication->SetHostActive(true);
				TArray<FFakeWebApi::FExecutedAsyncFunction> Calls =
					WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostActive"));
				if (TestEqual(TEXT("SetHostActiveCalls"), Calls.Num(), 1))
				{
					TestEqual(TEXT("Arguments"), Calls[0].Arguments, FString(TEXT("true")));
				}
			});

			It(TEXT("should send an activity state given before the page loaded once it has"), [this]
			{
				// Declared before the application, which must not hold the last reference to it.
				TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> LocalRegistry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				TOptional<FSpyWebApplicationWithTracker> Fresh;
				Fresh.Emplace(*this);
				Fresh->WebApplication->SetRegistry(LocalRegistry);
				Fresh->WebApplication->SetHostActive(true);
				if (!Fresh->EnsureInitialized())
				{
					return;
				}
				TSharedPtr<FFakeWebApi> FreshWebApi = Fresh->GetWebApi();
				if (!TestTrue(TEXT("HasWebApi"), FreshWebApi.IsValid()))
				{
					return;
				}

				TArray<FFakeWebApi::FExecutedAsyncFunction> Calls =
					FreshWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostActive"));
				if (TestEqual(TEXT("SetHostActiveCalls"), Calls.Num(), 1))
				{
					TestEqual(TEXT("Arguments"), Calls[0].Arguments, FString(TEXT("true")));
				}
			});
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationFutures,
		"AIAssistant.Assistant.WebApplication.Futures",
		AIAssistantTest::Flags)

		TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> ToolsetRegistry;
		TOptional<FSpyWebApplicationWithTracker> WebApplicationWithTracker;
		TSharedPtr<FSpyWebApplication> WebApplication;
		TSharedPtr<FFakeWebApi> WebApi;
	END_DEFINE_SPEC(FAIAssistantWebApplicationFutures)

	void FAIAssistantWebApplicationFutures::Define()
	{
		Describe(TEXT("AddUserMessageToConversation"), [this]
		{
			BeforeEach([this]
			{
				ToolsetRegistry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				WebApplicationWithTracker.Emplace(*this);
				WebApplication = WebApplicationWithTracker->WebApplication;
				WebApplication->SetRegistry(ToolsetRegistry);
				if (!WebApplicationWithTracker->EnsureInitialized()) return;
				WebApi = WebApplicationWithTracker->GetWebApi();
				TestTrue(TEXT("HasWebApi"), WebApi.IsValid());
			});

			AfterEach([this]
			{
				WebApi.Reset();
				WebApplication.Reset();
				WebApplicationWithTracker.Reset();
				ToolsetRegistry.Reset();
			});

			It(TEXT("should resolve with the canonical ID returned by the web API"), [this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid())) return;
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid())) return;
				TFuture<TValueOrError<FConversationId, FString>> Future =
					WebApplication->AddUserMessageToConversation(CreateUserMessage());
				(void)TestFalse(TEXT("NotReadyBeforeFakeCompletion"), Future.IsReady());

				FConversationId CanonicalId = MakeConversationId(TEXT("canonical-abc"));
				(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("addMessageToConversation"),
					*CreateUserMessage().ToJson(false),
					*CanonicalId.ToJson(false), false);

				if (!TestTrue(TEXT("ReadyAfterFakeCompletion"), Future.IsReady())) return;
				const TValueOrError<FConversationId, FString>& Result = Future.Get();
				if (!TestTrue(TEXT("HasValue"), Result.HasValue())) return;
				(void)TestEqual(
					TEXT("CanonicalId"), Result.GetValue().Id, FString(TEXT("canonical-abc")));
			});

			It(TEXT("sends addressed messages queued while another conversation was created"),
				[this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				TFuture<TValueOrError<void, FString>> Creation =
					WebApplication->CreateConversation();
				TestFalse(TEXT("CreationPending"), Creation.IsReady());

				FAddMessageToConversationOptions First = CreateUserMessage();
				First.ConversationId.Emplace(MakeConversationId(TEXT("conv-a")));
				First.Message.MessageContent[0].Content.Get<FTextMessageContent>().Text =
					TEXT("first");
				FAddMessageToConversationOptions Second = CreateUserMessage();
				Second.ConversationId.Emplace(MakeConversationId(TEXT("conv-a")));
				Second.Message.MessageContent[0].Content.Get<FTextMessageContent>().Text =
					TEXT("second");
				// Sent once the new conversation exists, they leave it selected.
				FAddMessageToConversationOptions ExpectedFirst = First;
				ExpectedFirst.KeepSelection = true;
				FAddMessageToConversationOptions ExpectedSecond = Second;
				ExpectedSecond.KeepSelection = true;
				const FString FirstJson = ExpectedFirst.ToJson(false);
				const FString SecondJson = ExpectedSecond.ToJson(false);

				TFuture<TValueOrError<FConversationId, FString>> FirstDelivery =
					WebApplication->AddUserMessageToConversation(MoveTemp(First));
				TFuture<TValueOrError<FConversationId, FString>> SecondDelivery =
					WebApplication->AddUserMessageToConversation(MoveTemp(Second));
				TestFalse(TEXT("FirstWaitsForCreation"), FirstDelivery.IsReady());
				TestFalse(TEXT("SecondWaitsForCreation"), SecondDelivery.IsReady());
				TestEqual(
					TEXT("NothingSentDuringCreation"),
					WebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("addMessageToConversation")).Num(),
					0);

				if (!TestTrue(
					TEXT("CreationCompleted"),
					WebApplicationWithTracker->TestExpectCreateConversation()))
				{
					return;
				}
				TArray<FFakeWebApi::FExecutedAsyncFunction> Sent =
					WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addMessageToConversation"));
				if (!TestEqual(TEXT("BothSentAfterCreation"), Sent.Num(), 2))
				{
					return;
				}
				TestEqual(TEXT("FirstSentFirst"), Sent[0].Arguments, FirstJson);
				TestEqual(TEXT("SecondSentSecond"), Sent[1].Arguments, SecondJson);

				const FString ConversationIdJson = MakeConversationId(TEXT("conv-a")).ToJson(false);
				WebApi->CompleteAsyncFunction(Sent[0], ConversationIdJson, false);
				WebApi->CompleteAsyncFunction(Sent[1], ConversationIdJson, false);
				if (TestTrue(TEXT("FirstDelivered"), FirstDelivery.IsReady()))
				{
					TestTrue(TEXT("FirstHasValue"), FirstDelivery.Get().HasValue());
				}
				if (TestTrue(TEXT("SecondDelivered"), SecondDelivery.IsReady()))
				{
					TestTrue(TEXT("SecondHasValue"), SecondDelivery.Get().HasValue());
				}
			});

			It(TEXT("fails a selected-conversation message superseded while a conversation starts"),
				[this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				TFuture<TValueOrError<void, FString>> Creation =
					WebApplication->CreateConversation();
				TestFalse(TEXT("CreationPending"), Creation.IsReady());

				TFuture<TValueOrError<FConversationId, FString>> FirstDelivery =
					WebApplication->AddUserMessageToConversation(CreateUserMessage());
				TestFalse(TEXT("FirstWaitsForCreation"), FirstDelivery.IsReady());
				TFuture<TValueOrError<FConversationId, FString>> SecondDelivery =
					WebApplication->AddUserMessageToConversation(CreateUserMessage());
				TestFalse(TEXT("SecondWaitsForCreation"), SecondDelivery.IsReady());

				if (!TestTrue(TEXT("FirstSettled"), FirstDelivery.IsReady()))
				{
					return;
				}
				const TValueOrError<FConversationId, FString>& FirstResult = FirstDelivery.Get();
				if (!TestTrue(TEXT("FirstHasError"), FirstResult.HasError()))
				{
					return;
				}
				TestEqual(
					TEXT("FirstSuperseded"), FirstResult.GetError(),
					FSpyWebApplication::WebApplicationSupersededMessage);
			});

			It(TEXT("keeps a queued prompt when an addressed file list update is queued after it"),
				[this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				TFuture<TValueOrError<void, FString>> Creation =
					WebApplication->CreateConversation();
				TestFalse(TEXT("CreationPending"), Creation.IsReady());

				TFuture<TValueOrError<FConversationId, FString>> Prompt =
					WebApplication->AddUserMessageToConversation(CreateUserMessage());
				FUpdatePendingFileListOptions FileList;
				FileList.ConversationId.Emplace(MakeConversationId(TEXT("conv-a")));
				WebApplication->UpdatePendingFileList(MoveTemp(FileList));
				TestFalse(TEXT("PromptWaitsForCreation"), Prompt.IsReady());

				if (!TestTrue(
					TEXT("CreationCompleted"),
					WebApplicationWithTracker->TestExpectCreateConversation()))
				{
					return;
				}
				TestEqual(
					TEXT("PromptSentAfterCreation"),
					WebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("addMessageToConversation")).Num(),
					1);
			});

			It(TEXT("cancels addressed messages queued while a conversation fails to start"),
				[this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
				{
					return;
				}
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid()))
				{
					return;
				}
				TFuture<TValueOrError<void, FString>> Creation =
					WebApplication->CreateConversation();
				TestFalse(TEXT("CreationPending"), Creation.IsReady());

				FAddMessageToConversationOptions Addressed = CreateUserMessage();
				Addressed.ConversationId.Emplace(MakeConversationId(TEXT("conv-a")));
				TFuture<TValueOrError<FConversationId, FString>> Delivery =
					WebApplication->AddUserMessageToConversation(MoveTemp(Addressed));
				TestFalse(TEXT("WaitsForCreation"), Delivery.IsReady());

				const TCHAR* ErrorJson =
					FSpyWebApplicationWithTracker::ExpectJavaScriptError(*this);
				if (!TestTrue(
					TEXT("CreationFailed"),
					WebApi->TestExpectAsyncFunctionCallAndComplete(
						*this, nullptr, TEXT("createConversation"), TEXT("{}"), ErrorJson, true)))
				{
					return;
				}
				TestEqual(
					TEXT("NothingSentAfterFailedCreation"),
					WebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("addMessageToConversation")).Num(),
					0);
				if (!TestTrue(TEXT("DeliverySettled"), Delivery.IsReady()))
				{
					return;
				}
				TestTrue(TEXT("DeliveryFailed"), Delivery.Get().HasError());
			});
		});

		Describe(TEXT("AddUserMessageToConversation before load"), [this]
		{
			It(TEXT("should resolve with an error when shut down before the deferred lambda runs"),
				[this]
			{
				auto LocalRegistry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				TFuture<TValueOrError<FConversationId, FString>> Future;
				{
					FSpyWebApplicationWithTracker Local(*this);
					Local.WebApplication->SetRegistry(LocalRegistry);
					Future = Local.WebApplication->AddUserMessageToConversation(
						CreateUserMessage());
					(void)TestFalse(TEXT("NotReadyBeforeShutdown"), Future.IsReady());
				}
				if (!TestTrue(TEXT("ReadyAfterShutdown"), Future.IsReady())) return;
				const TValueOrError<FConversationId, FString>& Result = Future.Get();
				(void)TestTrue(TEXT("HasError"), Result.HasError());
			});

			It(TEXT("selects the addressed conversation when it waited only for configuration"),
				[this]
			{
				TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> LocalRegistry =
					UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				FSpyWebApplicationWithTracker Local(*this);
				Local.WebApplication->SetRegistry(LocalRegistry);
				FAddMessageToConversationOptions Message = CreateUserMessage();
				Message.ConversationId.Emplace(MakeConversationId(TEXT("conv-a")));
				const FString ExpectedJson = Message.ToJson(false);

				// Queued once the page is available, before its agent environment is set.
				Local.NavigateToMainUrl();
				TFuture<TValueOrError<FConversationId, FString>> Delivery =
					Local.WebApplication->AddUserMessageToConversation(MoveTemp(Message));
				TestFalse(TEXT("HeldUntilConfigured"), Delivery.IsReady());
				if (!TestTrue(TEXT("Initialized"), Local.TestInitialized()))
				{
					return;
				}
				TSharedPtr<FFakeWebApi> LocalWebApi = Local.GetWebApi();
				if (!TestTrue(TEXT("HasWebApi"), LocalWebApi.IsValid()))
				{
					return;
				}
				TArray<FFakeWebApi::FExecutedAsyncFunction> Sent =
					LocalWebApi->FindExecutedAsyncFunctions(
						nullptr, TEXT("addMessageToConversation"));
				if (!TestEqual(TEXT("SentOnce"), Sent.Num(), 1))
				{
					return;
				}
				TestEqual(TEXT("SelectsConversation"), Sent[0].Arguments, ExpectedJson);
			});
		});

		Describe(TEXT("GetConversation"), [this]
		{
			BeforeEach([this]
			{
				ToolsetRegistry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
				WebApplicationWithTracker.Emplace(*this);
				WebApplication = WebApplicationWithTracker->WebApplication;
				WebApplication->SetRegistry(ToolsetRegistry);
				if (!WebApplicationWithTracker->EnsureInitialized()) return;
				WebApi = WebApplicationWithTracker->GetWebApi();
				TestTrue(TEXT("HasWebApi"), WebApi.IsValid());
			});

			AfterEach([this]
			{
				WebApi.Reset();
				WebApplication.Reset();
				WebApplicationWithTracker.Reset();
				ToolsetRegistry.Reset();
			});

			It(TEXT("should resolve with the conversation returned by the web API"), [this]
			{
				if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid())) return;
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication.IsValid())) return;
				FConversationId Id = MakeConversationId(TEXT("conv-get"));
				// As the page's ConversationApiService.getConversation shapes it.
				const TCHAR* PageConversationJson = TEXT(R"json({
					"descriptor": {
						"id": {"id": "conv-get", "type": "ConversationId"},
						"displayName": "Greeting",
						"createdAt": "2026-11-08T12:00:00.000Z",
						"updatedAt": "2026-11-08T12:00:00.000Z"
					},
					"messages": []
				})json");

				TFuture<TValueOrError<FConversation, FString>> Future =
					WebApplication->GetConversation(Id);
				(void)TestFalse(TEXT("NotReadyBeforeFakeCompletion"), Future.IsReady());

				(void)WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"), *Id.ToJson(false),
					PageConversationJson, false);

				if (!TestTrue(TEXT("ReadyAfterFakeCompletion"), Future.IsReady())) return;
				const TValueOrError<FConversation, FString>& Result = Future.Get();
				if (!TestTrue(TEXT("HasValue"), Result.HasValue())) return;
				const TOptional<FConversationId>& ResultId =
					Result.GetValue().Descriptor.ConversationId;
				if (!TestTrue(TEXT("HasConversationId"), ResultId.IsSet())) return;
				(void)TestEqual(TEXT("Id"), ResultId->Id, FString(TEXT("conv-get")));
			});

			It(TEXT("Should pass the options to the web API"), [this]
			{
				if (!TestTrue(TEXT("HasWebApplication"), WebApplication && WebApi))
				{
					return;
				}
				FGetConversationOptions Options;
				Options.FromLastUserMessage = true;

				TFuture<TValueOrError<FConversation, FString>> Future =
					WebApplication->GetConversation(MakeConversationId(TEXT("conv-get")), Options);

				WebApi->TestExpectAsyncFunctionCallAndComplete(
					*this, nullptr, TEXT("getConversation"),
					TEXT(R"json({"id":"conv-get","type":"ConversationId"}, {"fromLastUserMessage":true})json"),
					*FConversation().ToJson(false), false);
				TestTrue(TEXT("Resolved"), Future.IsReady() && Future.Get().HasValue());
			});
		});

	}

BEGIN_DEFINE_SPEC(
	FAIAssistantWebApplicationTestDispatchAssetsDropped,
	"AIAssistant.Assistant.WebApplication.DispatchAssetsDropped",
	AIAssistantTest::Flags)
END_DEFINE_SPEC(FAIAssistantWebApplicationTestDispatchAssetsDropped)

void FAIAssistantWebApplicationTestDispatchAssetsDropped::Define()
{
	// These assert the emitted JSON literally rather than round-tripping through FDragAndDropPayload, so they pin the wire mapping the frontend's AssetReference reads.
	It(TEXT("sends a dropped asset to the frontend as an asset reference"), [this]
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		FAssistantAssetRef Asset;
		Asset.Name = TEXT("MyMaterial");
		Asset.Path = TEXT("/Game/Materials/MyMaterial.MyMaterial");
		Asset.AssetType = TEXT("Material");
		WebApplicationWithTracker.WebApplication->DispatchAssetsDropped({ Asset });

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestTrue(
			TEXT("Expected consumeDragAndDropPayload call"),
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("consumeDragAndDropPayload"),
				TEXT(R"json({"assets":[{"name":"MyMaterial",)json")
				TEXT(R"json("path":"/Game/Materials/MyMaterial.MyMaterial",)json")
				TEXT(R"json("assetType":"Material"}],"files":[]})json")).IsValid());
	});

	It(TEXT("sends every dropped asset in the order it was dropped"), [this]
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		FAssistantAssetRef First;
		First.Name = TEXT("A");
		First.Path = TEXT("/Game/A.A");
		First.AssetType = TEXT("Material");
		FAssistantAssetRef Second;
		Second.Name = TEXT("B");
		Second.Path = TEXT("/Game/B.B");
		Second.AssetType = TEXT("Texture2D");
		WebApplicationWithTracker.WebApplication->DispatchAssetsDropped({ First, Second });

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestTrue(
			TEXT("Expected consumeDragAndDropPayload call"),
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("consumeDragAndDropPayload"),
				TEXT(R"json({"assets":[)json")
				TEXT(R"json({"name":"A","path":"/Game/A.A","assetType":"Material"},)json")
				TEXT(R"json({"name":"B","path":"/Game/B.B","assetType":"Texture2D"}],"files":[]})json"))
				.IsValid());
	});

	It(TEXT("sends an empty asset list rather than failing"), [this]
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		// SAIAssistantWebBrowser::OnDrop filters empty drops out before they reach here,
		// but an empty payload must still be harmless rather than a crash.
		WebApplicationWithTracker.WebApplication->DispatchAssetsDropped({});

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestTrue(
			TEXT("Expected consumeDragAndDropPayload call"),
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("consumeDragAndDropPayload"),
				TEXT(R"json({"assets":[],"files":[]})json")).IsValid());
	});
}

BEGIN_DEFINE_SPEC(
	FAIAssistantWebApplicationTestOnAssetInfoRequest,
	"AIAssistant.Assistant.WebApplication.OnAssetInfoRequest",
	AIAssistantTest::Flags)
END_DEFINE_SPEC(FAIAssistantWebApplicationTestOnAssetInfoRequest)

void FAIAssistantWebApplicationTestOnAssetInfoRequest::Define()
{
	It(TEXT("asks the host about each path and sends the details of the assets that exist"), [this]
	{
		TArray<FString> AskedPaths;
		FWebHostServices HostServices;
		HostServices.GetAssetInfo = [&AskedPaths](const FString& AssetPath) -> TOptional<FAssistantAssetInfo>
		{
			AskedPaths.Add(AssetPath);
			if (AssetPath != TEXT("/Game/Materials/MyMaterial"))
			{
				return {};
			}
			FAssistantAssetInfo Info;
			Info.FullPath = AssetPath;
			Info.AssetType = TEXT("Material");
			Info.Thumbnail = TEXT("data:image/png;base64,AAAA");
			return Info;
		};
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		WebApplicationWithTracker.WebApplication->OnAssetInfoRequestForTest(
			{ TEXT("/Game/Materials/MyMaterial"), TEXT("/Game/Missing") });

		(void)TestEqual(
			TEXT("AskedPaths"), AskedPaths,
			TArray<FString>{ TEXT("/Game/Materials/MyMaterial"), TEXT("/Game/Missing") });
		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestTrue(
			TEXT("Expected setAssetInfo call"),
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("setAssetInfo"),
				TEXT(R"json({"assets":[{"fullPath":"/Game/Materials/MyMaterial",)json")
				TEXT(R"json("assetType":"Material",)json")
				TEXT(R"json("thumbnail":"data:image/png;base64,AAAA",)json")
				TEXT(R"json("opensInContentBrowser":false,"hiddenInContentBrowser":false}]})json")).IsValid());
	});

	It(TEXT("sends nothing when none of the paths names an asset"), [this]
	{
		FWebHostServices HostServices;
		HostServices.GetAssetInfo = [](const FString&) { return TOptional<FAssistantAssetInfo>(); };
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		WebApplicationWithTracker.WebApplication->OnAssetInfoRequestForTest({ TEXT("/Game/Missing") });

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestEqual(
			TEXT("NoSetAssetInfo"),
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAssetInfo")).Num(), 0);
	});

	It(TEXT("sends the details again for the paths the host says changed once the page asks for details"), [this]
	{
		TSharedRef<TFunction<void(const TArray<FString>&)>> OnChanged = MakeShared<TFunction<void(const TArray<FString>&)>>();
		FWebHostServices HostServices;
		HostServices.GetAssetInfo = [](const FString& AssetPath) -> TOptional<FAssistantAssetInfo>
		{
			FAssistantAssetInfo Info;
			Info.FullPath = AssetPath;
			Info.bOpensInContentBrowser = true;
			return Info;
		};
		HostServices.SubscribeToAssetInfoChanges = [OnChanged](TFunction<void(const TArray<FString>&)> Callback)
		{
			*OnChanged = MoveTemp(Callback);
			return TArray<UE::ToolsetRegistry::FDelegateHandleRaii>();
		};
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}
		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		TestFalse(TEXT("SubscribedBeforeRegistration"), static_cast<bool>(*OnChanged));
		const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnAssetInfoRequest"));
		if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
		{
			return;
		}
		WebApi->CompleteAsyncFunction(Registrations[0], TEXT("1"), false);
		if (!TestTrue(TEXT("Subscribed"), static_cast<bool>(*OnChanged)))
		{
			return;
		}

		(*OnChanged)({ TEXT("/Game/Maps/Other.Other:PersistentLevel.Torch_3") });

		(void)TestTrue(
			TEXT("Expected setAssetInfo call"),
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("setAssetInfo"),
				TEXT(R"json({"assets":[{"fullPath":"/Game/Maps/Other.Other:PersistentLevel.Torch_3",)json")
				TEXT(R"json("assetType":"","thumbnail":"","opensInContentBrowser":true,"hiddenInContentBrowser":false}]})json")).IsValid());
	});

	It(TEXT("ignores the request when the host can't describe assets"), [this]
	{
		FWebApplicationWithTracker WebApplicationWithTracker(*this);
		if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
		{
			return;
		}

		WebApplicationWithTracker.WebApplication->OnAssetInfoRequestForTest({ TEXT("/Game/Materials/MyMaterial") });

		auto WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return;
		}
		(void)TestEqual(
			TEXT("NoSetAssetInfo"),
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAssetInfo")).Num(), 0);
	});
}

BEGIN_DEFINE_SPEC(
	FAIAssistantToolCallToolsetSpec,
	"AIAssistant.Assistant.ToolCallToolset",
	AIAssistantTest::Flags)

	TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> Registry;
	TOptional<FSpyWebApplicationWithTracker> Tracker;
	TSharedPtr<FSpyWebApplication> WebApplication;
	TSharedPtr<FFakeToolset> SandwichToolset;
	TSharedPtr<FToolCallToolset> Toolset;
	// The call a test settles to make a tool land. The other fake tool is only ever left in
	// flight, so its promise is held by RegisteredToolCalls for teardown and nothing else.
	TSharedPtr<TPromise<TValueOrError<FString, FString>>> PeanutButterCall;

	TArray<TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>>
		RegisteredToolCalls;

	// What one of the toolset's tools answered: its parsed JSON, or the error it failed with.
	struct FToolAnswer
	{
		TSharedPtr<FJsonObject> Json;
		TOptional<FString> Error;
	};

	void BuildApplication(FWebHostServices HostServices = FWebHostServices());
	void TearDownApplication();

	// Register a fake tool the scheduler can dispatch, leaving its promise unresolved so the
	// call stays in flight until a test settles it.
	TSharedPtr<TPromise<TValueOrError<FString, FString>>> AddToolCall(const FString& ToolName);

	// Dispatch one fake tool call into a conversation. MessageIndex also indexes the call's
	// id, so each one is distinguishable.
	void DispatchCall(
		int MessageIndex, const FString& ToolName, const FString& ConversationId);

	// Run one of the toolset's tools as though CallerToolCallId had invoked it.
	FToolAnswer Invoke(
		const FString& ToolName, const FString& JsonInput, const FString& CallerToolCallId);

	// The ids in a "toolCalls" or "canceled" array, so an assertion reads as a set of ids.
	TArray<FString> IdsIn(const TSharedPtr<FJsonObject>& Json, const FString& Field);

END_DEFINE_SPEC(FAIAssistantToolCallToolsetSpec)

TSharedPtr<TPromise<TValueOrError<FString, FString>>>
FAIAssistantToolCallToolsetSpec::AddToolCall(const FString& ToolName)
{
	TSharedPtr<TPromise<TValueOrError<FString, FString>>> Promise =
		SandwichToolset->AddFakeToolCall(ToolName);
	RegisteredToolCalls.Emplace(ToolName, Promise);
	return Promise;
}

void FAIAssistantToolCallToolsetSpec::BuildApplication(FWebHostServices HostServices)
{
	TearDownApplication();

	Registry = UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
	SandwichToolset = MakeShared<FFakeToolset>(TEXT("Sandwich"));
	// Both tools exist before the toolset is registered: the registry takes the schema as it
	// stands, so a tool added afterwards is never found and its call fails before it runs.
	PeanutButterCall = AddToolCall(TEXT("SpreadPeanutButter"));
	AddToolCall(TEXT("SpreadJelly"));
	Registry->RegisterToolset(SandwichToolset);

	Tracker.Emplace(
		*this, FString(R"({"EnableToolCallBackgrounding": true})"), MoveTemp(HostServices));
	WebApplication = Tracker->WebApplication;
	WebApplication->SetRegistry(Registry);

	// Registered as production does, rather than built standalone: the application only
	// keeps a settled call's result when it has a toolset able to read one back, and it
	// records onto that toolset. A separate instance would be invoked by these tests and
	// written to by nothing, so every answer that depends on a kept result would be wrong.
	//
	// Before the initialization check, which returns early on failure: an It still runs
	// after a failed BeforeEach, so leaving this null turns that failure into a crash.
	WebApplication->RegisterToolCallToolset();
	Toolset = FAIAssistantWebApplicationAccessor::GetToolCallToolset(*WebApplication);
	if (!TestTrue(TEXT("ToolsetRegistered"), Toolset.IsValid()))
	{
		return;
	}

	if (!TestTrue(TEXT("Initialized"), Tracker->EnsureInitialized()))
	{
		return;
	}
	WebApplication->bCallBaseAddUserMessageToConversation = false;

}

void FAIAssistantToolCallToolsetSpec::TearDownApplication()
{
	if (SandwichToolset)
	{
		// An unset TPromise checks when it is destroyed, and these tests deliberately
		// leave calls in flight.
		for (const TTuple<FString, TSharedPtr<TPromise<TValueOrError<FString, FString>>>>&
				Registered : RegisteredToolCalls)
		{
			if (!SandwichToolset->ToolResultsByName.Find(Registered.Key))
			{
				Registered.Value->EmplaceValue(MakeError(TEXT("canceled")));
			}
		}
	}
	RegisteredToolCalls.Empty();
	PeanutButterCall.Reset();
	Toolset.Reset();
	WebApplication.Reset();
	Tracker.Reset();
	Registry.Reset();
	SandwichToolset.Reset();
}

void FAIAssistantToolCallToolsetSpec::DispatchCall(
	int MessageIndex, const FString& ToolName, const FString& ConversationId)
{
	WebApplication->ProcessMessage(
		MakeAgentToolCallMessage(MessageIndex, {
			MakeToolCallContent(
				TEXT("Sandwich.") + ToolName, TEXT("{}"),
				MakeTuple(MessageIndex, 1))}),
		ConversationId);
}

FAIAssistantToolCallToolsetSpec::FToolAnswer FAIAssistantToolCallToolsetSpec::Invoke(
	const FString& ToolName, const FString& JsonInput, const FString& CallerToolCallId)
{
	// Every failure leaves Error set, never both fields empty: callers guard on Error and
	// then dereference Json, so a failure that left both unset would crash the run instead
	// of failing the test that caused it.
	FToolAnswer Answer;
	if (!Toolset)
	{
		Answer.Error = TEXT("The fixture has no toolset; BuildApplication did not finish.");
		AddError(*Answer.Error);
		return Answer;
	}

	UE::ToolsetRegistry::FToolCallContext Context;
	Context.ToolCallId = CallerToolCallId;
	TFuture<TValueOrError<FString, FString>> Future =
		Toolset->ExecuteTool(ToolName, JsonInput, MoveTemp(Context));
	if (!Future.IsReady())
	{
		Answer.Error = TEXT("The toolset answered asynchronously; these tools answer inline.");
		AddError(*Answer.Error);
		return Answer;
	}

	const TValueOrError<FString, FString>& Result = Future.Get();
	if (Result.HasError())
	{
		Answer.Error = Result.GetError();
		return Answer;
	}
	const TSharedRef<TJsonReader<>> Reader = TJsonReaderFactory<>::Create(Result.GetValue());
	if (!FJsonSerializer::Deserialize(Reader, Answer.Json) || !Answer.Json.IsValid())
	{
		Answer.Json.Reset();
		Answer.Error = FString::Printf(
			TEXT("A tool answered with something that is not JSON: %s"), *Result.GetValue());
		AddError(*Answer.Error);
	}
	return Answer;
}

TArray<FString> FAIAssistantToolCallToolsetSpec::IdsIn(
	const TSharedPtr<FJsonObject>& Json, const FString& Field)
{
	TArray<FString> Ids;
	const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
	if (!Json.IsValid() || !Json->TryGetArrayField(Field, Entries) || !Entries)
	{
		return Ids;
	}
	for (const TSharedPtr<FJsonValue>& Entry : *Entries)
	{
		if (const TSharedPtr<FJsonObject>* Object = nullptr; Entry->TryGetObject(Object))
		{
			FString Id;
			if ((*Object)->TryGetStringField(TEXT("id"), Id))
			{
				Ids.Add(Id);
			}
			continue;
		}
		Ids.Add(Entry->AsString());
	}
	return Ids;
}

void FAIAssistantToolCallToolsetSpec::Define()
{
	BeforeEach([this] { BuildApplication(); });
	AfterEach([this] { TearDownApplication(); });

	It(TEXT("advertises every tool it dispatches, with the fields the service requires"), [this]
	{
		// The schema is written by hand here rather than generated from reflection, so
		// nothing but this keeps it in step with what the tools actually are. A missing
		// field is rejected for the whole environment schema, taking down every other
		// toolset with it rather than only this one.
		//
		// A caller is dispatched up front because every tool refuses before it is dispatched
		// at all unless its caller names a conversation. Invoked without one, each tool
		// fails on that first and the unknown-tool branch is never reached, so the check
		// below that advertised and dispatched are the same set would pass for anything.
		if (!TestTrue(TEXT("HasToolset"), Toolset.IsValid()))
		{
			return;
		}
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		const FString Caller = MakeToolCallId(1, 1);

		const TSharedPtr<FJsonObject> Schema = Toolset->GetJsonSchema().GetJsonObject();
		if (!TestTrue(TEXT("HasSchema"), Schema.IsValid()))
		{
			return;
		}
		for (const TCHAR* Field : {TEXT("name"), TEXT("version"), TEXT("description")})
		{
			TestTrue(
				FString::Printf(TEXT("Toolset has %s"), Field),
				Schema->HasTypedField<EJson::String>(Field));
		}

		const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
		TestTrue(TEXT("HasTools"), Schema->TryGetArrayField(TEXT("tools"), Tools));
		if (Tools == nullptr)
		{
			return;
		}
		TestTrue(TEXT("AdvertisesSomeTools"), Tools->Num() > 0);
		for (const TSharedPtr<FJsonValue>& Entry : *Tools)
		{
			const TSharedPtr<FJsonObject> Tool = Entry->AsObject();
			if (!TestTrue(TEXT("ToolIsAnObject"), Tool.IsValid()))
			{
				return;
			}
			const FString Name = Tool->GetStringField(TEXT("name"));
			TestTrue(Name + TEXT(" has description"),
				Tool->HasTypedField<EJson::String>(TEXT("description")));
			TestTrue(Name + TEXT(" has inputSchema"),
				Tool->HasTypedField<EJson::Object>(TEXT("inputSchema")));
			TestTrue(Name + TEXT(" has outputSchema"),
				Tool->HasTypedField<EJson::Object>(TEXT("outputSchema")));
			TestTrue(Name + TEXT(" has annotations"),
				Tool->HasTypedField<EJson::Object>(TEXT("annotations")));

			// Advertised and dispatched have to be the same set. A tool this toolset knows
			// either answers or refuses on its arguments; one it does not know says so
			// instead, which is what the agent would hit for a tool only the schema has.
			FString ToolsetName;
			FString ShortName;
			Name.Split(TEXT("."), &ToolsetName, &ShortName);
			const FToolAnswer Answer = Invoke(ShortName, TEXT("{}"), Caller);
			TestFalse(
				Name + TEXT(" is dispatched"),
				Answer.Error.IsSet() && Answer.Error->Contains(TEXT("Unknown tool")));
		}
	});

	It(TEXT("answers only for the host that dispatched the call"), [this]
	{
		// What keeps these tools out of the editor's MCP server, which shares this registry
		// and whose clients dispatch calls carrying no tool call id to answer for.
		if (!TestTrue(TEXT("Toolset"), Toolset.IsValid()))
		{
			return;
		}
		TestFalse(TEXT("AnswersUnattributedCalls"), Toolset->AnswersUnattributedCalls());
	});

	It(TEXT("reaches its tools through the registry the application installed it in"), [this]
	{
		// Dispatched through the registry by its registered name, which is how the agent
		// reaches it. Every other test here invokes the toolset directly, so this is the
		// one that fails if the application's registration leaves it out of the schema.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		UE::ToolsetRegistry::FToolCallContext Context;
		Context.ToolCallId = MakeToolCallId(2, 1);
		TFuture<TValueOrError<FString, FString>> Future =
			Registry->ExecuteTool(TEXT("ToolCalls.ListRunning"), TEXT("{}"), MoveTemp(Context));
		if (!TestTrue(TEXT("AnsweredInline"), Future.IsReady()))
		{
			return;
		}
		TestFalse(TEXT("TheRegistryFoundTheTool"), Future.Get().HasError());
	});

	It(TEXT("keeps its tools reachable once the application that registered it has gone"), [this]
	{
		// A reconnect builds the replacement application before releasing the one it
		// replaces, so two are briefly live at once. The name a toolset registers under is
		// global: one toolset per application means the replacement's registration is
		// refused, and the agent loses these tools when the original lets go.
		//
		// The original has to be gone before this asks anything. While it is still alive its
		// own registration answers, so a query made then passes either way and the test
		// would pin nothing.
		FSpyWebApplicationWithTracker Replacement(*this, FString());
		Replacement.WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("ReplacementInitialized"), Replacement.EnsureInitialized()))
		{
			return;
		}
		Replacement.WebApplication->bCallBaseAddUserMessageToConversation = false;
		Replacement.WebApplication->RegisterToolCallToolset();

		WebApplication.Reset();
		Tracker.Reset();

		// A call the replacement made, so the caller id can only resolve through it.
		Replacement.WebApplication->ProcessMessage(
			MakeAgentToolCallMessage(1, {
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1))}),
			TEXT("conv-1"));

		UE::ToolsetRegistry::FToolCallContext Context;
		Context.ToolCallId = MakeToolCallId(1, 1);
		TFuture<TValueOrError<FString, FString>> Future =
			Registry->ExecuteTool(TEXT("ToolCalls.ListRunning"), TEXT("{}"), MoveTemp(Context));
		if (!TestTrue(TEXT("AnsweredInline"), Future.IsReady()))
		{
			return;
		}
		TestFalse(TEXT("StillReachable"), Future.Get().HasError());
	});

	It(TEXT("keeps a recorded result when it is replaced with no application in common"),
		[this]
	{
		// Backgrounded, so its result is kept here instead of being delivered to the
		// conversation, and the message announcing it names only the id.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		PeanutButterCall->EmplaceValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		// Released before the replacement exists, which is what closing the assistant tab
		// and reopening it does. With every application gone the toolset reads as invalid,
		// so the registry stops offering it and the replacement cannot be handed the same
		// one - it builds its own, and has to be given what this one recorded.
		Toolset.Reset();
		WebApplication.Reset();
		Tracker.Reset();

		// Asked about while nothing is attached, because the registry is the only thing
		// still holding the toolset the results are on: an entry dropped for reading as
		// invalid would take them with it, and the replacement below would find nothing to
		// take over from. Both of the ways the registry is read are exercised.
		TestFalse(TEXT("NotOfferedWhileDetached"), Registry->Find(TEXT("ToolCalls")).IsValid());
		for (const UE::ToolsetRegistry::FToolsetJsonSchema& Schema :
			Registry->GetToolsetJsonSchemas())
		{
			TestNotEqual(TEXT("NotInTheSchema"), Schema.GetToolsetName(), FString(TEXT("ToolCalls")));
		}

		FSpyWebApplicationWithTracker Replacement(*this, FString());
		Replacement.WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("ReplacementInitialized"), Replacement.EnsureInitialized()))
		{
			return;
		}
		Replacement.WebApplication->bCallBaseAddUserMessageToConversation = false;
		Replacement.WebApplication->RegisterToolCallToolset();
		Toolset =
			FAIAssistantWebApplicationAccessor::GetToolCallToolset(*Replacement.WebApplication);
		if (!TestTrue(TEXT("ReplacementRegistered"), Toolset.IsValid()))
		{
			return;
		}

		// A call of the replacement's own, reopening the same conversation: the caller's id
		// is what resolves both the application to ask and the conversation to answer for.
		Replacement.WebApplication->ProcessMessage(
			MakeAgentToolCallMessage(2, {
				MakeToolCallContent(
					TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(2, 1))}),
			TEXT("conv-1"));

		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("Finished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("Succeeded"), Answer.Json->GetBoolField(TEXT("succeeded")));
		TestEqual(TEXT("Result"), Answer.Json->GetStringField(TEXT("result")),
			FFakeToolset::SUCCESSFUL_RESULT);
	});

	It(TEXT("sends an outcome through the application that is replacing its own"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);

		// Both applications remain alive when the call finishes.
		FSpyWebApplicationWithTracker Replacement(*this, FString());
		Replacement.WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("ReplacementInitialized"), Replacement.EnsureInitialized()))
		{
			return;
		}
		Replacement.WebApplication->bCallBaseAddUserMessageToConversation = false;
		Replacement.WebApplication->RegisterToolCallToolset();
		WebApplication->AddUserMessageToConversationCalls.Reset();
		PeanutButterCall->EmplaceValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		TestEqual(TEXT("NotSentByTheReplacedApplication"),
			WebApplication->AddUserMessageToConversationCalls.Num(), 0);
		if (!TestEqual(TEXT("SentByTheReplacement"),
			Replacement.WebApplication->AddUserMessageToConversationCalls.Num(), 1))
		{
			return;
		}
		TestEqual(TEXT("IsTheOutcome"),
			Replacement.WebApplication->AddUserMessageToConversationCalls[0]
				.Message.MessageContent[0].ContentType,
			EMessageContentType::ToolCall);
	});

	It(TEXT("leaves a toolset that still has an application holding its own results"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		PeanutButterCall->EmplaceValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		// Withdrawn so the next attach cannot confirm this toolset through the registry,
		// which is the one path on which a replacement takes its predecessor's results.
		// Reached in earnest when a destroyed registry's address is reused while one of its
		// applications is still alive - not something a test can arrange, so the condition
		// is made rather than waited for. The application is still attached either way,
		// which is what has to stop the results being taken.
		TestTrue(TEXT("Unregistered"), Registry->UnregisterToolset(Toolset));

		FSpyWebApplicationWithTracker Second(*this, FString());
		Second.WebApplication->SetRegistry(Registry);
		if (!TestTrue(TEXT("SecondInitialized"), Second.EnsureInitialized()))
		{
			return;
		}
		Second.WebApplication->bCallBaseAddUserMessageToConversation = false;
		Second.WebApplication->RegisterToolCallToolset();
		TestTrue(TEXT("SecondBuiltItsOwn"),
			FAIAssistantWebApplicationAccessor::GetToolCallToolset(*Second.WebApplication)
				!= Toolset);

		// Still answered by the toolset that recorded it, for the application that made it.
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestEqual(TEXT("Result"), Answer.Json->GetStringField(TEXT("result")),
			FFakeToolset::SUCCESSFUL_RESULT);
	});

	It(TEXT("lists the conversation's unfinished calls with their names and states"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		// Invoked as the queued call, which is how the agent reaches these tools: from a
		// call of its own in the same conversation.
		const FToolAnswer Answer =
			Invoke(TEXT("ListRunning"), TEXT("{}"), MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		const TArray<FString> Ids = IdsIn(Answer.Json, TEXT("toolCalls"));
		if (!TestTrue(TEXT("ListsTheRunningCall"), Ids.Contains(MakeToolCallId(1, 1))))
		{
			return;
		}

		const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
		TestTrue(TEXT("HasEntries"), Answer.Json->TryGetArrayField(TEXT("toolCalls"), Entries));
		if (Entries == nullptr)
		{
			return;
		}
		const TSharedPtr<FJsonObject> Entry = (*Entries)[0]->AsObject();
		if (!TestTrue(TEXT("EntryIsAnObject"), Entry.IsValid()))
		{
			return;
		}
		TestEqual(TEXT("Name"), Entry->GetStringField(TEXT("name")),
			FString(TEXT("Sandwich.SpreadPeanutButter")));
		TestEqual(TEXT("State"), Entry->GetStringField(TEXT("state")), FString(TEXT("Running")));
	});

	It(TEXT("gives a second registry a toolset of its own"), [this]
	{
		// Sharing is per registry, so an application on another one must not be handed the
		// first registry's toolset: its agent would get tools answering for applications
		// that are not on its registry at all.
		//
		// This does not cover the address-reuse guard in AttachShared. Both registries are
		// alive here, so they cannot share an address and the cache holds no entry for the
		// second - the fresh-registration path is the only one taken, and the identity
		// check would not be missed if it went. Reproducing that needs a registry destroyed
		// and a new one allocated over it, which a test cannot ask for.
		const TSharedPtr<UE::ToolsetRegistry::FToolsetRegistry> SecondRegistry =
			UE::ToolsetRegistry::FToolsetRegistryTestFactory::CreateForTesting();
		SecondRegistry->RegisterToolset(SandwichToolset);

		FSpyWebApplicationWithTracker Second(*this, FString());
		Second.WebApplication->SetRegistry(SecondRegistry);
		if (!TestTrue(TEXT("SecondInitialized"), Second.EnsureInitialized()))
		{
			return;
		}
		Second.WebApplication->bCallBaseAddUserMessageToConversation = false;
		Second.WebApplication->RegisterToolCallToolset();

		// Registered in its own right, not borrowed from the first registry.
		TestTrue(TEXT("SecondRegistryHasTheToolset"),
			SecondRegistry->Find(TEXT("ToolCalls")).IsValid());
		TestTrue(TEXT("FirstRegistryStillHasItsOwn"),
			Registry->Find(TEXT("ToolCalls")).IsValid());
	});

	It(TEXT("stops a sibling from inside a call the scheduler is still dispatching"), [this]
	{
		// The re-entrant path, which invoking the toolset directly never reaches: Pump ->
		// Dispatch -> the tool -> Cancel -> RequestCancel -> Pump, all before the outer
		// Pump has returned. The scheduler is built for it - PumpOnce finishes reading
		// DispatchOrder before it dispatches anything, works from its own copy, re-finds
		// each record by id, and hands the sink a record by value - but nothing exercised
		// it until here.
		// Left unresolved so the first call is genuinely still out when the second cancels
		// it; a tool that answers inline would never be in flight to cancel.
		const TSharedPtr<TPromise<TValueOrError<FString, FString>>> StillRunning =
			MakeShared<TPromise<TValueOrError<FString, FString>>>();

		FWebHostServices HostServices;
		HostServices.ExecuteTool =
			[this, StillRunning](const FString& ToolName, const FString&,
				UE::ToolsetRegistry::FToolCallContext Context)
			{
				if (ToolName != TEXT("Sandwich.SpreadJelly"))
				{
					return StillRunning->GetFuture();
				}
				// Cancels the sibling while this call is still being dispatched.
				Registry->ExecuteTool(
					TEXT("ToolCalls.CancelAll"), TEXT("{}"), MoveTemp(Context));
				return MakeFulfilledPromise<TValueOrError<FString, FString>>(
					MakeValue(FFakeToolset::SUCCESSFUL_RESULT)).GetFuture();
			};
		BuildApplication(MoveTemp(HostServices));
		if (!TestTrue(TEXT("HasToolset"), Toolset.IsValid()))
		{
			StillRunning->SetValue(MakeValue(FString()));
			return;
		}

		// Backgrounded first, so it is still in flight and its slot is free for the call
		// that cancels it.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		// The cancel landed on the sibling, and the scheduler came back from the nesting
		// with its records intact.
		const TArray<FToolCallScheduler::FActiveToolCall> Active =
			WebApplication->GetActiveToolCalls(TEXT("conv-1"));
		const FToolCallScheduler::FActiveToolCall* Sibling = Active.FindByPredicate(
			[](const FToolCallScheduler::FActiveToolCall& Call)
			{
				return Call.ToolCallId == FName(*MakeToolCallId(1, 1));
			});
		if (TestNotNull(TEXT("SiblingStillHeld"), Sibling) && Sibling)
		{
			TestEqual(TEXT("SiblingWasStopped"), Sibling->State, EToolCallState::Canceling);
		}

		StillRunning->SetValue(MakeValue(FString()));
	});

	It(TEXT("lists a backgrounded call, which is the one these tools exist for"), [this]
	{
		// The shape the editor actually produces: a call outlasts its window and is
		// backgrounded, and a later call in the conversation runs while it is still going.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		const FToolAnswer Answer =
			Invoke(TEXT("ListRunning"), TEXT("{}"), MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		const TArray<TSharedPtr<FJsonValue>>* Entries = nullptr;
		TestTrue(TEXT("HasEntries"), Answer.Json->TryGetArrayField(TEXT("toolCalls"), Entries));
		if (Entries == nullptr)
		{
			return;
		}
		if (!TestEqual(TEXT("OnlyTheBackgroundedCall"), Entries->Num(), 1))
		{
			return;
		}
		const TSharedPtr<FJsonObject> Entry = (*Entries)[0]->AsObject();
		if (!TestTrue(TEXT("EntryIsAnObject"), Entry.IsValid()))
		{
			return;
		}
		TestEqual(TEXT("Id"), Entry->GetStringField(TEXT("id")), MakeToolCallId(1, 1));
		TestEqual(TEXT("State"), Entry->GetStringField(TEXT("state")),
			FString(TEXT("Backgrounded")));
	});

	It(TEXT("leaves the calling tool out of the list"), [this]
	{
		// Reporting the caller invites the agent to stop the call it is waiting on.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		const FToolAnswer Answer =
			Invoke(TEXT("ListRunning"), TEXT("{}"), MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		// The sibling has to be there for the caller's absence to mean anything: an empty
		// listing, or one that failed, leaves the caller absent too.
		const TArray<FString> Ids = IdsIn(Answer.Json, TEXT("toolCalls"));
		TestTrue(TEXT("SiblingIsListed"), Ids.Contains(MakeToolCallId(1, 1)));
		TestFalse(TEXT("CallerIsAbsent"), Ids.Contains(MakeToolCallId(2, 1)));
	});

	It(TEXT("refuses to answer when it was not invoked by a scheduled tool call"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));

		// No caller id, so there is no conversation to answer for. Guessing one would let
		// it list or stop work that is not its own.
		const FToolAnswer Answer = Invoke(TEXT("ListRunning"), TEXT("{}"), FString());

		TestTrue(TEXT("Failed"), Answer.Error.IsSet());
	});

	It(TEXT("reports a finished call's result by id"), [this]
	{
		// Backgrounded first, because that is the call whose result is kept here: one
		// answered inside its window carries its result in the conversation instead.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		PeanutButterCall->EmplaceValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("Finished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("Succeeded"), Answer.Json->GetBoolField(TEXT("succeeded")));
		TestEqual(TEXT("Result"), Answer.Json->GetStringField(TEXT("result")),
			FFakeToolset::SUCCESSFUL_RESULT);
	});

	It(TEXT("reports a call still running after a page reset as unfinished"), [this]
	{
		// The reset drains the scheduler while the tool carries on, so the record that would
		// say the call is running is gone. Answering that nothing is kept would send the
		// agent away from an outcome that is still coming.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		WebApplication->OnBeforeNavigation(
			TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());

		// Asked by a call of the reloaded page's own, in the conversation that carries on.
		// Each fake tool answers once - a second call of the same one is answered inline as
		// unknown, which would settle this caller before it could ask anything.
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("NotFinished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("SaysWhy"), Answer.Json->HasTypedField<EJson::String>(TEXT("detail")));
	});

	It(TEXT("reports a call still running when the page reset came before its window"),
		[this]
	{
		// The reset first, the window after. The drain leaves the record terminal, so the
		// window's answer cannot be recorded on it, and the dispatch continuation would
		// read that as the tool's own result and retire a call whose tool is still running.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		WebApplication->OnBeforeNavigation(
			TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());
		FTSTicker::GetCoreTicker().Tick(10.0f);

		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("NotFinished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("SaysWhy"), Answer.Json->HasTypedField<EJson::String>(TEXT("detail")));
	});

	It(TEXT("says a call still running after a page reset can no longer be stopped"), [this]
	{
		// Its record carried the cancellation source, so the reset left nothing to stop it
		// with. Refusing as "not running in this conversation" would be the wrong answer to
		// a call that is running and was this conversation's.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		WebApplication->OnBeforeNavigation(
			TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());

		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("NotCanceled"), Answer.Json->GetBoolField(TEXT("canceled")));
		TestTrue(TEXT("SaysWhy"), Answer.Json->HasTypedField<EJson::String>(TEXT("reason")));
	});

	It(TEXT("refuses an id another conversation is still running after a page reset"), [this]
	{
		// The conversation is carried alongside the id for exactly this: one conversation
		// must not learn about another's work, however its record was lost.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-other"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		WebApplication->OnBeforeNavigation(
			TEXT("https://localhost/other"), CreateWebNavigationRequestForLink());

		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));

		TestTrue(TEXT("Refused"), Answer.Error.IsSet());
	});

	It(TEXT("reports an unfinished call as unfinished, with a null result"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("NotFinished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("ResultIsNull"),
			Answer.Json->HasTypedField<EJson::Null>(TEXT("result")));
	});

	It(TEXT("reports a call that ended before its tool ran as finished, with no result"), [this]
	{
		// A queued call the user stopped never reached its tool, so no result was kept for
		// it and none is coming. Refusing the id would tell the agent it had named someone
		// else's call, when the call is its own and simply has nothing to show.
		//
		// Both calls in one round, so the second is still queued when the stop arrives.
		WebApplication->ProcessMessage(
			MakeAgentToolCallMessage(1, {
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				MakeToolCallContent(
					TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
			TEXT("conv-1"));
		WebApplication->OnStopGenerating(MakeConversationId(TEXT("conv-1")));

		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 2)),
			MakeToolCallId(1, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("Finished"), Answer.Json->GetBoolField(TEXT("finished")));
		TestTrue(TEXT("ResultIsNull"),
			Answer.Json->HasTypedField<EJson::Null>(TEXT("result")));
	});

	It(TEXT("refuses to report on an id this conversation never made"), [this]
	{
		// Answering "not finished" would be indistinguishable from a call still running,
		// leaving the agent waiting on work that does not exist.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));

		const FToolAnswer Answer = Invoke(
			TEXT("GetResult"),
			TEXT(R"({"toolCallId":"no-such-call"})"),
			MakeToolCallId(1, 1));

		TestTrue(TEXT("Failed"), Answer.Error.IsSet());
	});

	It(TEXT("refuses a tool call id from another conversation"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-2"));

		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(2, 1)),
			MakeToolCallId(1, 1));

		TestTrue(TEXT("Failed"), Answer.Error.IsSet());
	});

	It(TEXT("refuses to stop the calling tool"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));

		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(1, 1));

		TestTrue(TEXT("Failed"), Answer.Error.IsSet());
	});

	It(TEXT("asks a named call in the conversation to stop"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		const UE::ToolsetRegistry::FToolCancellationToken Token =
			SandwichToolset->LastToolCallContext.CancellationToken;
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		if (!TestTrue(TEXT("RunningCallHasAToken"), Token.IsValid()))
		{
			return;
		}

		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("Canceled"), Answer.Json->GetBoolField(TEXT("canceled")));
		TestTrue(TEXT("ToolWasAskedToStop"), Token->IsCanceled());
	});

	It(TEXT("stops a call already stopping without asking its scheduler twice"), [this]
	{
		// The agent can stop the same call as often as it likes. A second ask is not a
		// second stop, and passing it on would be an illegal transition out of Canceling.
		//
		// That is what the name pins, and it is checked rather than assumed: the scheduler
		// logs `cannot move from Canceling to Canceling` on that edge, and an unexpected
		// warning fails the test unless it was declared with AddExpectedMessage. None is
		// declared here, so forwarding the second ask turns this red.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		const FString Arguments =
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1));
		const FToolAnswer First =
			Invoke(TEXT("Cancel"), Arguments, MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("FirstStopSucceeded"), First.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("FirstCanceled"), First.Json->GetBoolField(TEXT("canceled")));

		const FToolAnswer Answer =
			Invoke(TEXT("Cancel"), Arguments, MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestTrue(TEXT("StillCanceled"), Answer.Json->GetBoolField(TEXT("canceled")));
	});

	It(TEXT("says a call it is asked to stop has already finished"), [this]
	{
		// A finished call is one this conversation made, so refusing the id would read as
		// having named the wrong call. Answered instead, so the agent goes and reads the
		// result rather than asking again. Backgrounded first, so there is a kept result
		// for it to go and read.
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));
		PeanutButterCall->EmplaceValue(MakeValue(FFakeToolset::SUCCESSFUL_RESULT));

		const FToolAnswer Answer = Invoke(
			TEXT("Cancel"),
			FString::Printf(TEXT(R"({"toolCallId":"%s"})"), *MakeToolCallId(1, 1)),
			MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("NotCanceled"), Answer.Json->GetBoolField(TEXT("canceled")));
		TestTrue(TEXT("SaysWhy"), Answer.Json->HasTypedField<EJson::String>(TEXT("reason")));
	});

	It(TEXT("leaves a backgrounded call from the caller's own round alone"), [this]
	{
		// A round of [StartBuild, CancelAll], both writes, so the stop waits for the build.
		// The build outlasts its window and gives up its slot, which is the only reason the
		// stop dispatches at all - so reading "backgrounded" as work the agent means to stop
		// would have this round kill the build it asked for in the same breath.
		WebApplication->ProcessMessage(
			MakeAgentToolCallMessage(1, {
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				MakeToolCallContent(
					TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
			TEXT("conv-1"));
		FTSTicker::GetCoreTicker().Tick(10.0f);

		const FToolAnswer Answer =
			Invoke(TEXT("CancelAll"), TEXT("{}"), MakeToolCallId(1, 2));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("LeftTheBackgroundedRoundMateAlone"),
			IdsIn(Answer.Json, TEXT("canceled")).Contains(MakeToolCallId(1, 1)));
	});

	It(TEXT("leaves a round-mate that has not started alone"), [this]
	{
		// A round of [CancelAll, StartBuild], both writes, so StartBuild is still queued
		// when the stop runs, and the agent asked for it in the same breath. Aborting it
		// would throw away a request the agent had just made.
		WebApplication->ProcessMessage(
			MakeAgentToolCallMessage(1, {
				MakeToolCallContent(
					TEXT("Sandwich.SpreadPeanutButter"), TEXT("{}"), MakeTuple(1, 1)),
				MakeToolCallContent(
					TEXT("Sandwich.SpreadJelly"), TEXT("{}"), MakeTuple(1, 2))}),
			TEXT("conv-1"));

		const FToolAnswer Answer =
			Invoke(TEXT("CancelAll"), TEXT("{}"), MakeToolCallId(1, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		TestFalse(TEXT("LeftTheUnstartedRoundMateAlone"),
			IdsIn(Answer.Json, TEXT("canceled")).Contains(MakeToolCallId(1, 2)));
	});

	It(TEXT("asks every call in the conversation except the caller to stop"), [this]
	{
		DispatchCall(1, TEXT("SpreadPeanutButter"), TEXT("conv-1"));
		DispatchCall(2, TEXT("SpreadJelly"), TEXT("conv-1"));

		const FToolAnswer Answer =
			Invoke(TEXT("CancelAll"), TEXT("{}"), MakeToolCallId(2, 1));
		if (!TestFalse(TEXT("NoError"), Answer.Error.IsSet()))
		{
			return;
		}
		const TArray<FString> Canceled = IdsIn(Answer.Json, TEXT("canceled"));
		TestTrue(TEXT("StoppedTheOtherCall"), Canceled.Contains(MakeToolCallId(1, 1)));
		TestFalse(TEXT("LeftTheCallerAlone"), Canceled.Contains(MakeToolCallId(2, 1)));
	});
}

	// Host services that follow HostSignIn's sign-in.
	static FWebHostServices MakeHostSignInServices(const TSharedRef<FFakeHostSignIn>& HostSignIn)
	{
		FWebHostServices HostServices;
		HostServices.HostSignIn = HostSignIn;
		return HostServices;
	}

	// A host access token that holds no token and answers a request only when the test says so.
	class FWaitingHostAccessToken : public IHostAccessToken
	{
	public:
		// Answer the requests still waiting with no token, as a host that cannot make one does.
		void AnswerRequests()
		{
			TArray<TFunction<void(const FString& AccessToken)>> AnsweredRequests = MoveTemp(Requests);
			Requests.Reset();
			for (const TFunction<void(const FString& AccessToken)>& Request : AnsweredRequests)
			{
				Request(FString());
			}
		}

		//~ Begin IHostAccessToken interface
		virtual void RequestToken(TFunction<void(const FString& AccessToken)> Callback) override
		{
			Requests.Add(MoveTemp(Callback));
		}

		virtual FString GetToken() const override
		{
			return FString();
		}

		virtual void Invalidate() override
		{
		}

		virtual FSimpleMulticastDelegate& OnChanged() override
		{
			return ChangedDelegate;
		}
		//~ End IHostAccessToken interface

	private:
		TArray<TFunction<void(const FString& AccessToken)>> Requests;
		FSimpleMulticastDelegate ChangedDelegate;
	};

	// Complete the page's registration for host sign-in requests with a handle, returning the
	// callback's handler ID, or an empty string if the page did not register exactly once.
	static FString CompleteHostSignInRequestRegistration(
		FAutomationTestBase& Test, FFakeWebApi& WebApi, const TCHAR* HandleJson)
	{
		const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
			WebApi.FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest"));
		if (!Test.TestEqual(TEXT("HostSignInRequestRegistrations"), Registrations.Num(), 1))
		{
			return FString();
		}

		// The registration's arguments are the callback, which names its handler.
		const FFakeWebApi::FExecutedAsyncFunction& Registration = Registrations[0];
		const FString* HandlerId = WebApi.RegisteredCallbackHandlerIds.FindByPredicate(
			[&Registration](const FString& Id)
			{
				return !Id.IsEmpty() && Registration.Arguments.Contains(Id);
			});
		if (!Test.TestNotNull(TEXT("HostSignInRequestHandlerId"), HandlerId))
		{
			return FString();
		}

		const FString FoundHandlerId = *HandlerId;
		WebApi.CompleteAsyncFunction(Registration, HandleJson, false);
		return FoundHandlerId;
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationHostSignIn,
		"AIAssistant.Assistant.WebApplication.HostSignIn",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationHostSignIn)

	void FAIAssistantWebApplicationHostSignIn::Define()
	{
		It(TEXT("does nothing for a host without a sign-in of its own"), [this]
		{
			FWebApplicationWithTracker WebApplicationWithTracker(*this);
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			TestEqual(TEXT("StatePushes"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostSignInState")).Num(), 0);
			TestEqual(TEXT("Registrations"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 0);
		});

		It(TEXT("does nothing while the host reports no sign-in"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			TestEqual(TEXT("StatePushes"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostSignInState")).Num(), 0);
			TestEqual(TEXT("Registrations"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 0);
		});

		// Adding the agent environment is scoped to the signed-in user, so a signed-out page
		// must learn the host's state without waiting for it.
		It(TEXT("sends the host's state as soon as the page is available"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			WebApplicationWithTracker.NavigateToMainUrl();
			if (!TestTrue(TEXT("Available"), WebApplicationWithTracker.TestExpectIsInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			TestTrue(
				TEXT("StatePushed"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":false,"canSignIn":true})json")).IsValid());
			TestEqual(TEXT("Registrations"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 1);
			TestEqual(
				TEXT("AgentEnvironmentPending"), WebApplicationWithTracker.WebApplication->GetLoadState(),
				FWebApplication::ELoadState::Available);
		});

		It(TEXT("sends the state again when the host's sign-in changes"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedIn);
			TestTrue(
				TEXT("StatePushed"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":true,"canSignIn":false})json")).IsValid());
		});

		It(TEXT("holds a sign-in back from the frontend until the host answers a request for its access token"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			TSharedRef<FWaitingHostAccessToken> HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = HostAccessToken;
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedIn);
			TestEqual(
				TEXT("StatePushesBeforeAnswer"),
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostSignInState")).Num(), 0);

			HostAccessToken->AnswerRequests();
			TestTrue(
				TEXT("StatePushed"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":true,"canSignIn":false})json")).IsValid());
		});

		It(TEXT("registers for sign-in requests once per page"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			// Changes while the registration is in flight, then after it completes.
			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			HostSignIn->SetState(FFakeHostSignIn::EState::SigningIn);
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			if (CompleteHostSignInRequestRegistration(*this, *WebApi, TEXT("\"handle\"")).IsEmpty())
			{
				return;
			}
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedIn);

			TestEqual(TEXT("Registrations"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 0);
		});

		It(TEXT("starts the host's sign-in when the frontend asks and the host can"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			const FString HandlerId = CompleteHostSignInRequestRegistration(*this, *WebApi, TEXT("\"handle\""));
			if (HandlerId.IsEmpty())
			{
				return;
			}

			// The started sign-in reports its own change, so the state goes out once.
			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("StartSignInCount"), HostSignIn->StartSignInCount, 1);
			const TArray<FFakeWebApi::FExecutedAsyncFunction> StatePushes =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostSignInState"));
			if (TestEqual(TEXT("StatePushes"), StatePushes.Num(), 1))
			{
				TestEqual(
					TEXT("StatePushed"), StatePushes[0].Arguments,
					FString(TEXT(R"json({"isSignedIn":false,"canSignIn":false})json")));
			}
		});

		It(TEXT("sends the state again when the host's sign-in does not start"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			HostSignIn->bStartSignInSucceeds = false;
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			const FString HandlerId = CompleteHostSignInRequestRegistration(*this, *WebApi, TEXT("\"handle\""));
			if (HandlerId.IsEmpty())
			{
				return;
			}

			// A host that did not start reports no change, so the frontend would otherwise wait.
			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("StartSignInCount"), HostSignIn->StartSignInCount, 1);
			TestTrue(
				TEXT("StatePushedAgain"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":false,"canSignIn":true})json")).IsValid());
		});

		It(TEXT("ignores a request the host cannot start and sends the state again"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SigningIn);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			const FString HandlerId = CompleteHostSignInRequestRegistration(*this, *WebApi, TEXT("\"handle\""));
			if (HandlerId.IsEmpty())
			{
				return;
			}

			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);
			TestEqual(TEXT("StartSignInCount"), HostSignIn->StartSignInCount, 0);
			TestTrue(
				TEXT("StatePushedAgain"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":false,"canSignIn":false})json")).IsValid());
		});

		It(TEXT("stops following the host's sign-in when destroyed"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()) ||
				!TestTrue(TEXT("Following"), HostSignIn->OnChanged().IsBound()))
			{
				return;
			}

			WebApplicationWithTracker.WebApplication.Reset();
			TestFalse(TEXT("StillFollowing"), HostSignIn->OnChanged().IsBound());
		});

		It(TEXT("picks up a host sign-in reported after the page loaded"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			TestTrue(
				TEXT("StatePushed"),
				WebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":false,"canSignIn":true})json")).IsValid());
			TestEqual(TEXT("Registrations"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 1);
		});

		It(TEXT("stops following a host that no longer reports a sign-in"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			const FString HandlerId = CompleteHostSignInRequestRegistration(*this, *WebApi, TEXT("\"handle\""));
			if (HandlerId.IsEmpty())
			{
				return;
			}

			WebApi->RemoveAsyncFunctions(TEXT("setHostSignInState"));
			HostSignIn->SetState(FFakeHostSignIn::EState::None);
			AddExpectedMessage(TEXT("the host has no sign-in of its own"), ELogVerbosity::Warning);
			WebApi->InvokeCallback(HandlerId, TEXT("{}"), false);

			TestEqual(TEXT("StatePushes"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setHostSignInState")).Num(), 0);
			TestEqual(TEXT("StartSignInCount"), HostSignIn->StartSignInCount, 0);
		});

		It(TEXT("keeps the application loaded when the frontend lacks host sign-in"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			AddExpectedMessage(TEXT("setHostSignInState unavailable"), ELogVerbosity::Warning);
			AddExpectedMessage(TEXT("registerOnHostSignInRequest unavailable"), ELogVerbosity::Warning);
			if (!WebApi->TestExpectAsyncFunctionCallAndComplete(
				*this, nullptr, TEXT("setHostSignInState"),
				TEXT(R"json({"isSignedIn":false,"canSignIn":true})json"),
				TEXT("window.eda.setHostSignInState is not a function"), true))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest"));
			if (!TestEqual(TEXT("Registrations"), Registrations.Num(), 1))
			{
				return;
			}
			WebApi->CompleteAsyncFunction(
				Registrations[0], TEXT("window.eda.registerOnHostSignInRequest is not a function"), true);

			TestEqual(
				TEXT("StillLoaded"), WebApplicationWithTracker.WebApplication->GetLoadState(),
				FWebApplication::ELoadState::Complete);

			// The frontend spec promises another attempt after the next state change.
			HostSignIn->SetState(FFakeHostSignIn::EState::SigningIn);
			TestEqual(TEXT("Retried"), WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 1);
		});

		It(TEXT("unregisters from the old page and registers with the new one on reload"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> OldWebApi = WebApplicationWithTracker.GetWebApi();
			if (CompleteHostSignInRequestRegistration(*this, *OldWebApi, TEXT("\"handle\"")).IsEmpty())
			{
				return;
			}

			WebApplicationWithTracker.NavigateToMainUrl();
			TestTrue(
				TEXT("UnregisteredFromOldPage"),
				OldWebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("unregisterOnHostSignInRequest"), TEXT("\"handle\"")).IsValid());
			if (!TestTrue(TEXT("NewPageAvailable"), WebApplicationWithTracker.TestExpectIsInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> NewWebApi = WebApplicationWithTracker.GetWebApi();
			TestTrue(TEXT("NewWebApi"), NewWebApi != OldWebApi);
			TestTrue(
				TEXT("StatePushedToNewPage"),
				NewWebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("setHostSignInState"),
					TEXT(R"json({"isSignedIn":false,"canSignIn":true})json")).IsValid());
			TestEqual(TEXT("NewPageRegistrations"), NewWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest")).Num(), 1);
		});

		It(TEXT("keeps the new page's registration when the old page's result arrives late"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			// The tracker keeps the old page's web API alive, so its registration is still in
			// flight after the reload, as when anything else holds that API.
			TSharedPtr<FFakeWebApi> OldWebApi = WebApplicationWithTracker.GetWebApi();
			const TArray<FFakeWebApi::FExecutedAsyncFunction> OldRegistrations =
				OldWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnHostSignInRequest"));
			if (!TestEqual(TEXT("OldPageRegistrations"), OldRegistrations.Num(), 1))
			{
				return;
			}
			WebApplicationWithTracker.NavigateToMainUrl();
			if (!TestTrue(TEXT("NewPageAvailable"), WebApplicationWithTracker.TestExpectIsInitialized()))
			{
				return;
			}

			// The old page's result arrives last, where it would replace the new page's handle.
			TSharedPtr<FFakeWebApi> NewWebApi = WebApplicationWithTracker.GetWebApi();
			if (CompleteHostSignInRequestRegistration(*this, *NewWebApi, TEXT("\"new-handle\"")).IsEmpty())
			{
				return;
			}
			OldWebApi->CompleteAsyncFunction(OldRegistrations[0], TEXT("\"old-handle\""), false);

			WebApplicationWithTracker.NavigateToMainUrl();
			TestTrue(
				TEXT("UnregisteredNewPageHandle"),
				NewWebApi->TestExpectAsyncFunctionCall(
					*this, nullptr, TEXT("unregisterOnHostSignInRequest"), TEXT("\"new-handle\"")).IsValid());
		});
	}

	namespace
	{
		struct FAgentSelectionHostServices
		{
			TArray<FString> Selected;
			int32 NumListRequests = 0;
			bool bListAgents = true;

			FWebHostServices Create()
			{
				FWebHostServices HostServices;
				HostServices.SelectAgent = [this](const FString& AgentId) { Selected.Add(AgentId); };
				HostServices.GetAvailableAgents =
					[this](const TOptional<FExternalAgentLaunch>&) -> FAvailableAgents
					{
						++NumListRequests;
						FAvailableAgents Agents;
						if (bListAgents)
						{
							FAvailableAgent Service;
							Service.Id = TEXT("eda");
							Service.Label = TEXT("Assistant");
							Service.Kind = TEXT("eda");
							Service.bSelectable = true;
							Agents.Agents.Add(Service);
							Agents.SelectedId = Service.Id;
						}
						return Agents;
					};
				return HostServices;
			}
		};
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentSelection,
		"AIAssistant.Assistant.WebApplication.AgentSelection",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentSelection::RunTest(const FString& UnusedParameters)
	{
		FAgentSelectionHostServices Host;
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), Host.Create());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return false;
		}

		// Until the page accepts the callback it has no selector, so nothing is sent.
		WebApplication->UpdateAvailableAgents();
		TestFalse(TEXT("SupportsSelectionBeforeRegistration"), WebApplication->SupportsAgentSelection());
		TestEqual(TEXT("NumListRequestsBeforeRegistration"), Host.NumListRequests, 0);

		const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnAgentSelect"));
		if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
		{
			return false;
		}
		WebApi->CompleteAsyncFunction(Registrations[0], TEXT("1"), false);
		TestTrue(TEXT("SupportsSelection"), WebApplication->SupportsAgentSelection());
		TestEqual(
			TEXT("ListSentOnRegistration"),
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAvailableAgents")).Num(), 1);

		// A host that lists no agents for the current page sends nothing.
		Host.bListAgents = false;
		WebApplication->UpdateAvailableAgents();
		TestEqual(
			TEXT("NothingSentWithoutAgents"),
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("setAvailableAgents")).Num(), 1);

		// The page's pick reaches the host.
		if (!TestTrue(TEXT("HasCallback"), WebApi->RegisteredCallbackHandlerIds.Num() > 0))
		{
			return false;
		}
		WebApi->InvokeCallback(WebApi->RegisteredCallbackHandlerIds.Last(), TEXT("{\"id\":\"codex\"}"), false);
		return TestEqual(TEXT("Selected"), Host.Selected, TArray<FString>{ TEXT("codex") });
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(
		FAIAssistantWebApplicationTestAgentSelectionWithoutFrontendSupport,
		"AIAssistant.Assistant.WebApplication.AgentSelectionWithoutFrontendSupport",
		AIAssistantTest::Flags);

	bool FAIAssistantWebApplicationTestAgentSelectionWithoutFrontendSupport::RunTest(const FString& UnusedParameters)
	{
		FAgentSelectionHostServices Host;
		FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), Host.Create());
		auto WebApplication = WebApplicationWithTracker.WebApplication;
		if (!WebApplicationWithTracker.EnsureInitialized())
		{
			return false;
		}
		const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
		if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
		{
			return false;
		}
		const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
			WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnAgentSelect"));
		if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
		{
			return false;
		}

		// An older frontend has no registerOnAgentSelect. The panel keeps working and an agent
		// change replaces the browser, as before.
		AddExpectedMessage(
			TEXT("registerOnAgentSelect unavailable"),
			EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
		WebApi->CompleteAsyncFunction(
			Registrations[0], FString(TEXT("TypeError: the function is not defined")), true);
		WebApplication->UpdateAvailableAgents();
		TestFalse(TEXT("SupportsSelection"), WebApplication->SupportsAgentSelection());
		TestEqual(TEXT("NumListRequests"), Host.NumListRequests, 0);
		return TestNotEqual(
			TEXT("LoadStateNotError"),
			static_cast<int32>(WebApplication->GetLoadState()),
			static_cast<int32>(FWebApplication::ELoadState::Error));
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationOpenSettingsSpec,
		"AIAssistant.Assistant.WebApplication.OpenSettings",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationOpenSettingsSpec)

	void FAIAssistantWebApplicationOpenSettingsSpec::Define()
	{
		It(TEXT("registers with the page and forwards its request to the host"), [this]
		{
			TArray<FOpenSettingsRequest> Opened;
			FWebHostServices HostServices;
			HostServices.OpenSettings = [&Opened](const FOpenSettingsRequest& Request)
			{
				Opened.Add(Request);
			};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}

			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenSettings"));
			if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
			{
				return;
			}
			WebApi->CompleteAsyncFunction(Registrations[0], TEXT("1"), false);

			// The page's request reaches the host.
			if (!TestTrue(TEXT("HasCallback"), WebApi->RegisteredCallbackHandlerIds.Num() > 0))
			{
				return;
			}
			WebApi->InvokeCallback(
				WebApi->RegisteredCallbackHandlerIds.Last(),
				TEXT(R"({"container":"Editor","category":"General",)")
				TEXT(R"("section":"Unreal Assistant"})"),
				false);
			if (!TestEqual(TEXT("NumOpened"), Opened.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("Container"), Opened[0].Container, FString(TEXT("Editor")));
			TestEqual(TEXT("Category"), Opened[0].Category, FString(TEXT("General")));
			TestEqual(TEXT("Section"), Opened[0].Section, FString(TEXT("Unreal Assistant")));
		});

		It(TEXT("ignores a registration that completes after its page was replaced"), [this]
		{
			TArray<FOpenSettingsRequest> Opened;
			FWebHostServices HostServices;
			HostServices.OpenSettings = [&Opened](const FOpenSettingsRequest& Request)
			{
				Opened.Add(Request);
			};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> FirstWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasFirstWebApi"), FirstWebApi.IsValid()))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> FirstRegistrations =
				FirstWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenSettings"));
			if (!TestEqual(TEXT("NumFirstRegistrations"), FirstRegistrations.Num(), 1))
			{
				return;
			}

			// The page reloads while its registration is pending, and the old page's answer
			// arrives after the new page has started loading but before it registers. Taken as
			// current, it would fill the handle and the new page would never be asked to register.
			WebApplicationWithTracker.NavigateToMainUrl();
			FirstWebApi->CompleteAsyncFunction(FirstRegistrations[0], TEXT("1"), false);
			if (!TestTrue(TEXT("Reinitialized"), WebApplicationWithTracker.TestInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> SecondWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasSecondWebApi"), SecondWebApi.IsValid())
				|| !TestTrue(TEXT("SecondPageHasItsOwnWebApi"), SecondWebApi != FirstWebApi))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> SecondRegistrations =
				SecondWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenSettings"));
			if (!TestEqual(TEXT("NumSecondRegistrations"), SecondRegistrations.Num(), 1))
			{
				return;
			}
			SecondWebApi->CompleteAsyncFunction(SecondRegistrations[0], TEXT("2"), false);
			SecondWebApi->InvokeCallback(
				SecondWebApi->RegisteredCallbackHandlerIds.Last(),
				TEXT(R"({"container":"Editor","category":"General",)")
				TEXT(R"("section":"AIAssistantContextUser"})"),
				false);
			TestEqual(TEXT("NumOpened"), Opened.Num(), 1);
		});

		It(TEXT("does not register with the page when the host cannot show settings"), [this]
		{
			// A host without settings, such as a test host, leaves the page without the callback.
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), FWebHostServices());
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			TestEqual(
				TEXT("NumRegistrations"),
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenSettings")).Num(),
				0);
		});

		It(TEXT("keeps the panel usable with a page that lacks the callback"), [this]
		{
			FWebHostServices HostServices;
			HostServices.OpenSettings = [](const FOpenSettingsRequest&) {};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenSettings"));
			if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
			{
				return;
			}

			// An older frontend has no registerOnOpenSettings. The panel keeps working without it.
			AddExpectedMessage(
				TEXT("registerOnOpenSettings unavailable"),
				EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			WebApi->CompleteAsyncFunction(
				Registrations[0], FString(TEXT("TypeError: the function is not defined")), true);
			TestNotEqual(
				TEXT("LoadStateNotError"),
				static_cast<int32>(WebApplicationWithTracker.WebApplication->GetLoadState()),
				static_cast<int32>(FWebApplication::ELoadState::Error));
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationOpenInCodeEditorSpec,
		"AIAssistant.Assistant.WebApplication.OpenInCodeEditor",
		AIAssistantTest::Flags)
	END_DEFINE_SPEC(FAIAssistantWebApplicationOpenInCodeEditorSpec)

	void FAIAssistantWebApplicationOpenInCodeEditorSpec::Define()
	{
		It(TEXT("registers with the page and forwards its request to the host"), [this]
		{
			TArray<FOpenInCodeEditorRequest> Opened;
			FWebHostServices HostServices;
			HostServices.OpenInCodeEditor = [&Opened](const FOpenInCodeEditorRequest& Request)
			{
				Opened.Add(Request);
			};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}

			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenInCodeEditor"));
			if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
			{
				return;
			}
			WebApi->CompleteAsyncFunction(Registrations[0], TEXT("1"), false);

			// The page's request reaches the host.
			if (!TestTrue(TEXT("HasCallback"), WebApi->RegisteredCallbackHandlerIds.Num() > 0))
			{
				return;
			}
			WebApi->InvokeCallback(
				WebApi->RegisteredCallbackHandlerIds.Last(),
				TEXT(R"js({"content":"Print(\"Hi\")","language":"verse"})js"),
				false);
			if (!TestEqual(TEXT("NumOpened"), Opened.Num(), 1))
			{
				return;
			}
			TestEqual(TEXT("Content"), Opened[0].Content, FString(TEXT("Print(\"Hi\")")));
			TestEqual(TEXT("Language"), Opened[0].Language, FString(TEXT("verse")));
		});

		It(TEXT("ignores a registration that completes after its page was replaced"), [this]
		{
			TArray<FOpenInCodeEditorRequest> Opened;
			FWebHostServices HostServices;
			HostServices.OpenInCodeEditor = [&Opened](const FOpenInCodeEditorRequest& Request)
			{
				Opened.Add(Request);
			};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> FirstWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasFirstWebApi"), FirstWebApi.IsValid()))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> FirstRegistrations =
				FirstWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenInCodeEditor"));
			if (!TestEqual(TEXT("NumFirstRegistrations"), FirstRegistrations.Num(), 1))
			{
				return;
			}

			// The page reloads while its registration is pending, and the old page's answer
			// arrives after the new page has started loading but before it registers. Taken as
			// current, it would fill the handle and the new page would never be asked to register.
			WebApplicationWithTracker.NavigateToMainUrl();
			FirstWebApi->CompleteAsyncFunction(FirstRegistrations[0], TEXT("1"), false);
			if (!TestTrue(TEXT("Reinitialized"), WebApplicationWithTracker.TestInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> SecondWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasSecondWebApi"), SecondWebApi.IsValid())
				|| !TestTrue(TEXT("SecondPageHasItsOwnWebApi"), SecondWebApi != FirstWebApi))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> SecondRegistrations =
				SecondWebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenInCodeEditor"));
			if (!TestEqual(TEXT("NumSecondRegistrations"), SecondRegistrations.Num(), 1))
			{
				return;
			}
			SecondWebApi->CompleteAsyncFunction(SecondRegistrations[0], TEXT("2"), false);
			SecondWebApi->InvokeCallback(
				SecondWebApi->RegisteredCallbackHandlerIds.Last(),
				TEXT(R"js({"content":"Print(\"Hi\")","language":"verse"})js"),
				false);
			TestEqual(TEXT("NumOpened"), Opened.Num(), 1);
		});

		It(TEXT("does not register with the page when the host cannot open a code editor"), [this]
		{
			// A host without a code editor, such as a test host, leaves the page without the callback.
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), FWebHostServices());
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			TestEqual(
				TEXT("NumRegistrations"),
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenInCodeEditor")).Num(),
				0);
		});

		It(TEXT("keeps the panel usable with a page that lacks the callback"), [this]
		{
			FWebHostServices HostServices;
			HostServices.OpenInCodeEditor = [](const FOpenInCodeEditorRequest&) {};
			FWebApplicationWithTracker WebApplicationWithTracker(
				*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("registerOnOpenInCodeEditor"));
			if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
			{
				return;
			}

			// An older frontend has no registerOnOpenInCodeEditor. The panel keeps working without it.
			AddExpectedMessage(
				TEXT("registerOnOpenInCodeEditor unavailable"),
				EAutomationExpectedMessageFlags::MatchType::Contains, 1, false);
			WebApi->CompleteAsyncFunction(
				Registrations[0], FString(TEXT("TypeError: the function is not defined")), true);
			TestNotEqual(
				TEXT("LoadStateNotError"),
				static_cast<int32>(WebApplicationWithTracker.WebApplication->GetLoadState()),
				static_cast<int32>(FWebApplication::ELoadState::Error));
		});
	}

	BEGIN_DEFINE_SPEC(
		FAIAssistantWebApplicationShowNotificationSpec,
		"AIAssistant.Assistant.WebApplication.ShowNotification",
		AIAssistantTest::Flags)

		TArray<FShowNotificationRequest> Shown;
		TArray<TFunction<void()>> Confirms;

		FWebHostServices MakeHostServices()
		{
			FWebHostServices HostServices;
			HostServices.ShowNotification = [this](const FShowNotificationRequest& Request, TFunction<void()> OnConfirm)
			{
				Shown.Add(Request);
				Confirms.Add(MoveTemp(OnConfirm));
			};
			return HostServices;
		}

		// Completes the page's registration and returns the callback the page calls, or empty if it did not register.
		FString Register(FFakeWebApi& WebApi, const TCHAR* Handle)
		{
			const TArray<FFakeWebApi::FExecutedAsyncFunction> Registrations =
				WebApi.FindExecutedAsyncFunctions(nullptr, TEXT("registerOnShowNotification"));
			if (!TestEqual(TEXT("NumRegistrations"), Registrations.Num(), 1))
			{
				return FString();
			}
			WebApi.CompleteAsyncFunction(Registrations[0], Handle, false);
			return WebApi.RegisteredCallbackHandlerIds.IsEmpty() ? FString() : WebApi.RegisteredCallbackHandlerIds.Last();
		}

		static int32 NumConfirmed(const FFakeWebApi& WebApi)
		{
			return WebApi.FindExecutedAsyncFunctions(nullptr, TEXT("notificationConfirmed")).Num();
		}

	END_DEFINE_SPEC(FAIAssistantWebApplicationShowNotificationSpec)

	void FAIAssistantWebApplicationShowNotificationSpec::Define()
	{
		BeforeEach([this]
		{
			Shown.Reset();
			Confirms.Reset();
		});

		It(TEXT("forwards the page's request and tells the page when the user confirms"), [this]
		{
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostServices());
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasWebApi"), WebApi.IsValid()))
			{
				return;
			}
			const FString Callback = Register(*WebApi, TEXT("1"));
			if (!TestFalse(TEXT("HasCallback"), Callback.IsEmpty()))
			{
				return;
			}

			WebApi->InvokeCallback(
				Callback,
				TEXT(R"({"id":"conversation-1","message":"Chat needs your attention",)")
				TEXT(R"("confirmLabel":"Open conversation","autoCloseSeconds":8})"),
				false);
			WebApi->InvokeCallback(Callback, TEXT(R"({"id":"credits","message":"Credits are low"})"), false);
			if (!TestEqual(TEXT("NumShown"), Shown.Num(), 2))
			{
				return;
			}
			TestEqual(TEXT("Id"), Shown[0].Id, FString(TEXT("conversation-1")));
			TestEqual(TEXT("Message"), Shown[0].Message, FString(TEXT("Chat needs your attention")));
			TestEqual(TEXT("ConfirmLabel"), Shown[0].ConfirmLabel, FString(TEXT("Open conversation")));
			TestEqual(TEXT("AutoCloseSeconds"), Shown[0].AutoCloseSeconds, 8.0);
			TestEqual(TEXT("DefaultAutoCloseSeconds"), Shown[1].AutoCloseSeconds, 0.0);
			TestTrue(TEXT("DefaultConfirmLabel"), Shown[1].ConfirmLabel.IsEmpty());

			TestEqual(TEXT("ConfirmedBeforeClick"), NumConfirmed(*WebApi), 0);
			Confirms[0]();
			WebApi->TestExpectAsyncFunctionCall(
				*this, nullptr, TEXT("notificationConfirmed"), TEXT(R"({"id":"conversation-1"})"));
		});

		It(TEXT("does not tell a later page about an earlier page's pop-up"), [this]
		{
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostServices());
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> FirstWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasFirstWebApi"), FirstWebApi.IsValid()))
			{
				return;
			}
			const FString Callback = Register(*FirstWebApi, TEXT("1"));
			if (!TestFalse(TEXT("HasCallback"), Callback.IsEmpty()))
			{
				return;
			}
			FirstWebApi->InvokeCallback(Callback, TEXT(R"({"id":"conversation-1","message":"Needs you"})"), false);
			if (!TestEqual(TEXT("NumShown"), Shown.Num(), 1))
			{
				return;
			}

			WebApplicationWithTracker.NavigateToMainUrl();
			if (!TestTrue(TEXT("Reinitialized"), WebApplicationWithTracker.TestInitialized()))
			{
				return;
			}
			const TSharedPtr<FFakeWebApi> SecondWebApi = WebApplicationWithTracker.GetWebApi();
			if (!TestTrue(TEXT("HasSecondWebApi"), SecondWebApi.IsValid()))
			{
				return;
			}
			if (!TestFalse(TEXT("SecondPageRegistered"), Register(*SecondWebApi, TEXT("2")).IsEmpty()))
			{
				return;
			}
			Confirms[0]();
			TestEqual(TEXT("FirstPageConfirmed"), NumConfirmed(*FirstWebApi), 0);
			TestEqual(TEXT("SecondPageConfirmed"), NumConfirmed(*SecondWebApi), 0);
		});

		It(TEXT("reports the host access token capability for a host with a sign-in and an access token in either UEFN mode"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			for (const bool bUseUefnMode : {false, true})
			{
				TestTrue(
					*FString::Printf(TEXT("HostAccessToken with bUseUefnMode %s"), bUseUefnMode ? TEXT("true") : TEXT("false")),
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(bUseUefnMode)->Descriptor.Capabilities.bHostAccessToken);
			}
		});

		It(TEXT("reports the host access token capability while the host is signed in"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedIn);
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			TestTrue(
				TEXT("HostAccessToken"),
				WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true)->Descriptor.Capabilities.bHostAccessToken);
		});

		It(TEXT("reports no host access token capability for a host with an access token and no sign-in service"), [this]
		{
			FWebHostServices HostServices;
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			TestFalse(
				TEXT("HostAccessToken"),
				WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true)->Descriptor.Capabilities.bHostAccessToken);
		});

		It(TEXT("reports no host access token capability for a host with an access token whose sign-in has no account"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			TestFalse(
				TEXT("HostAccessToken"),
				WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true)->Descriptor.Capabilities.bHostAccessToken);
		});

		It(TEXT("reports no host access token capability for a host with a sign-in and no access token"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MakeHostSignInServices(HostSignIn));
			TestFalse(
				TEXT("HostAccessToken"),
				WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true)->Descriptor.Capabilities.bHostAccessToken);
		});

		It(TEXT("reports no host access token capability for a host with neither"), [this]
		{
			FWebApplicationWithTracker WebApplicationWithTracker(*this);
			TestFalse(
				TEXT("HostAccessToken"),
				WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(true)->Descriptor.Capabilities.bHostAccessToken);
		});

		It(TEXT("resends the environment with the host access token capability when the host's sign-in appears"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			WebApi->RemoveAsyncFunctions(TEXT("addAgentEnvironment"));
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FTSTicker::GetCoreTicker().Tick(10.0f);

			const TArray<FFakeWebApi::FExecutedAsyncFunction> Adds =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
			if (!TestEqual(TEXT("Resends"), Adds.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("ReportsHostAccessToken"), Adds[0].Arguments.Contains(TEXT("\"hostAccessToken\":true")));
		});

		It(TEXT("resends the environment without the host access token capability when the host's sign-in goes away"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			WebApi->RemoveAsyncFunctions(TEXT("addAgentEnvironment"));
			HostSignIn->SetState(FFakeHostSignIn::EState::None);
			FTSTicker::GetCoreTicker().Tick(10.0f);

			const TArray<FFakeWebApi::FExecutedAsyncFunction> Adds =
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment"));
			if (!TestEqual(TEXT("Resends"), Adds.Num(), 1))
			{
				return;
			}
			TestTrue(TEXT("ReportsNoHostAccessToken"), Adds[0].Arguments.Contains(TEXT("\"hostAccessToken\":false")));
		});

		It(TEXT("does not resend the environment when the host signs in"), [this]
		{
			TSharedRef<FFakeHostSignIn> HostSignIn = MakeShared<FFakeHostSignIn>();
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedOut);
			FWebHostServices HostServices = MakeHostSignInServices(HostSignIn);
			HostServices.HostAccessToken = MakeShared<FWaitingHostAccessToken>();
			FWebApplicationWithTracker WebApplicationWithTracker(*this, FString(), MoveTemp(HostServices));
			if (!TestTrue(TEXT("Initialized"), WebApplicationWithTracker.EnsureInitialized()))
			{
				return;
			}

			TSharedPtr<FFakeWebApi> WebApi = WebApplicationWithTracker.GetWebApi();
			WebApi->RemoveAsyncFunctions(TEXT("addAgentEnvironment"));
			HostSignIn->SetState(FFakeHostSignIn::EState::SignedIn);
			FTSTicker::GetCoreTicker().Tick(10.0f);

			TestEqual(
				TEXT("Resends"),
				WebApi->FindExecutedAsyncFunctions(nullptr, TEXT("addAgentEnvironment")).Num(), 0);
		});

		It(TEXT("reports the agentic assistant capability in either UEFN mode"), [this]
		{
			FWebApplicationWithTracker WebApplicationWithTracker(*this);
			for (const bool bUseUefnMode : {false, true})
			{
				TestTrue(
					*FString::Printf(TEXT("AgenticAssistant with bUseUefnMode %s"), bUseUefnMode ? TEXT("true") : TEXT("false")),
					WebApplicationWithTracker.WebApplication->GetAgentEnvironmentForTest(bUseUefnMode)->Descriptor.Capabilities.bAgenticAssistant);
			}
		});
	}

}

#endif
