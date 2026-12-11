// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AIAssistantWebApplication.h"
#include "ToolsetRegistry/ToolsetRegistryAnalytics.h"

#include "Async/UniqueLock.h"
#include "CoreGlobals.h"
#include "Dom/JsonObject.h"
#include "Internationalization/Culture.h"
#include "Misc/EngineVersion.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Tasks/Task.h"
#include "Templates/UnrealTemplate.h"

#include "AIAssistantAgentProcess.h"
#include "AIAssistantAgentProcessDelegate.h"
#include "AIAssistantAgentProcessHost.h"
#include "AIAssistantBackgroundableToolCall.h"
#include "AIAssistantConfig.h"
#include "AIAssistantConsole.h"
#include "AIAssistantAgentEnvironmentTypes.h"
#include "AIAssistantConversationReadyExecutor.h"
#include "AIAssistantHostAccessToken.h"
#include "AIAssistantHostSignIn.h"
#include "AIAssistantLog.h"
#include "AIAssistantWebApi.h"
#include "AIAssistantWebJavaScriptDelegateBinder.h"
#include "AIAssistantWebJavaScriptExecutor.h"
#include "AIAssistantWebJavaScriptResultDelegate.h"
#include "AIAssistantMessages.h"
#include "AIAssistantToolCallToolset.h"
#include "AIAssistantToolResponse.h"

#include "ToolsetRegistry/ToolHashMapping.h"
#include "ToolsetRegistry/Toolset.h"
#include "ToolsetRegistry/ToolsetJsonSchema.h"

namespace UE::AIAssistant
{
	namespace
	{
		// A canceled call is one the page can no longer answer, because the web API that made it
		// was released or unbound: on a page reset, or for every pending call at exit. That is
		// expected, so it is not reported as an error or a warning.
		template<typename ValueType>
		bool IsCanceled(const TValueOrError<ValueType, FString>& Result)
		{
			return Result.HasError()
				&& Result.GetError() == UAIAssistantWebJavaScriptResultDelegate::CanceledError;
		}
	}

	template<typename ValueType>
	bool FWebApplication::HandleErrorResult(const FString& HandlerContext, const TValueOrError<ValueType, FString>& Result)
	{
		if (Result.HasError())
		{
			if (IsCanceled(Result))
			{
				UE_LOGF(LogAIAssistant, Log, "JavaScript Execution Canceled %ls", *HandlerContext);
			}
			else
			{
				UE_LOGF(
					LogAIAssistant, Error, "JavaScript Execution Failed %ls: '%ls'",
					*HandlerContext, *Result.GetError());
			}
			ResetState(ELoadState::Error);
			return true;
		}
		return false;
	}

	template<typename T>
	void FWebApplication::WithWebApiOrFailPromise(const TSharedRef<TPromise<TValueOrError<T, FString>>>& Promise, TFunction<void(FWebApi&)>&& UsingWebApi)
	{
		if (!WithWebApi(MoveTemp(UsingWebApi)))
		{
			Promise->SetValue(MakeError(WebApplicationShutDownMessage));
		}
	}

	namespace
	{
		const TCHAR* DescribeLoadState(FWebApplication::ELoadState LoadState)
		{
			switch (LoadState)
			{
			case FWebApplication::ELoadState::NotLoaded:
				return TEXT("NotLoaded");
			case FWebApplication::ELoadState::Error:
				return TEXT("Error");
			case FWebApplication::ELoadState::Complete:
				return TEXT("Complete");
			case FWebApplication::ELoadState::AwaitingChallenge:
				return TEXT("AwaitingChallenge");
			case FWebApplication::ELoadState::PageLoaded:
				return TEXT("PageLoaded");
			case FWebApplication::ELoadState::Available:
				return TEXT("Available");
			}
			return TEXT("Unknown");
		}

		/**
		 * Queue target of an operation on ConversationId. An operation on the selected
		 * conversation is superseded when a conversation starts, because the new one becomes
		 * selected; an operation naming its conversation still goes there.
		 * @param ConversationId Conversation the operation names, if any.
		 * @return Addressed when ConversationId is set, Selected otherwise.
		 */
		FConversationReadyExecutor::EConversationTarget ConversationTargetOf(
			const TOptional<FConversationId>& ConversationId)
		{
			return ConversationId.IsSet()
				? FConversationReadyExecutor::EConversationTarget::Addressed
				: FConversationReadyExecutor::EConversationTarget::Selected;
		}
	}

	const FString FWebApplication::WebApplicationShutDownMessage = TEXT("WebApplication Shut Down");
	const FString FWebApplication::WebApplicationSupersededMessage =
		TEXT("Superseded by a new conversation");
	const FString FWebApplication::WebApplicationNotLoadedMessage =
		TEXT("WebApplication is not loaded");

	namespace
	{
		/**
		 * The result to report for a settled tool call, with what its staging scope rolled
		 * back after the failure appended to the error.
		 *
		 * @param ToolResult The tool's own result.
		 * @param RollbackNote What the scope's Abort() returned; empty when the scope was
		 *        not aborted or recorded no changes for the call.
		 * @return ToolResult, its error extended by RollbackNote when there is one.
		 */
		TValueOrError<FString, FString> AddRollbackNote(
			const TValueOrError<FString, FString>& ToolResult, const FString& RollbackNote)
		{
			if (ToolResult.HasValue())
			{
				return MakeValue(ToolResult.GetValue());
			}
			if (RollbackNote.IsEmpty())
			{
				return MakeError(ToolResult.GetError());
			}
			return MakeError(ToolResult.GetError() + TEXT("\n\n") + RollbackNote);
		}

		/**
		 * Parse the dev options JSON, warning once when a non-empty string is not valid JSON.
		 *
		 * @param DevOptionsRawJson The raw dev options string; may be empty.
		 * @return The parsed object, or null when the JSON is empty or invalid.
		 */
		TSharedPtr<FJsonObject> ParseDevOptions(const FString& DevOptionsRawJson)
		{
			if (DevOptionsRawJson.IsEmpty())
			{
				return nullptr;
			}

			TSharedPtr<FJsonObject> DevOptions;
			const TSharedRef<TJsonReader<>> Reader =
				TJsonReaderFactory<>::Create(DevOptionsRawJson);
			if (!FJsonSerializer::Deserialize(Reader, DevOptions) || !DevOptions.IsValid())
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev options are not valid JSON; using the default for every dev option");
				return nullptr;
			}
			return DevOptions;
		}

		/**
		 * Read a duration in seconds from the parsed dev options.
		 *
		 * @param DevOptions The parsed dev options; may be null.
		 * @param OptionName The dev option's field name.
		 * @param Default The value used when the option is absent or unusable.
		 * @return The configured duration in seconds, or Default when absent, unparseable,
		 *         negative or not finite. Zero is honored.
		 */
		float ReadSecondsDevOption(
			const TSharedPtr<FJsonObject>& DevOptions, const TCHAR* OptionName, float Default)
		{
			if (!DevOptions.IsValid())
			{
				return Default;
			}

			// Absent is the ordinary case; only a present-but-unusable option warrants a warning.
			if (!DevOptions->HasField(OptionName))
			{
				return Default;
			}

			double Configured = 0.0;
			if (!DevOptions->TryGetNumberField(OptionName, Configured))
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev option %ls is not a number; using the default %.1fs",
					OptionName, Default);
				return Default;
			}

			if (Configured < 0.0 || !FMath::IsFinite(Configured))
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev option %ls is not a usable duration (%.2f); using the default %.1fs",
					OptionName, Configured, Default);
				return Default;
			}

			UE_LOGF(LogAIAssistant, Verbose,
				"Dev option %ls set to %.2fs", OptionName, Configured);
			return static_cast<float>(Configured);
		}

		/**
		 * Read whether tool call backgrounding is enabled from the parsed dev options.
		 *
		 * @param DevOptions The parsed dev options; may be null.
		 * @return The configured value, or DefaultEnableToolCallBackgrounding when absent
		 *         or not a boolean.
		 */
		bool ReadEnableToolCallBackgrounding(const TSharedPtr<FJsonObject>& DevOptions)
		{
			const bool Default = FWebApplication::DefaultEnableToolCallBackgrounding;
			if (!DevOptions.IsValid())
			{
				return Default;
			}

			// Absent is the ordinary case; only a present-but-unusable option warrants a warning.
			if (!DevOptions->HasField(TEXT("EnableToolCallBackgrounding")))
			{
				return Default;
			}

			bool bConfigured = false;
			if (!DevOptions->TryGetBoolField(
				TEXT("EnableToolCallBackgrounding"), bConfigured))
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev option EnableToolCallBackgrounding is not a boolean; using the "
					"default (%ls)",
					Default ? TEXT("enabled") : TEXT("disabled"));
				return Default;
			}

			UE_LOGF(LogAIAssistant, Verbose,
				"Tool call backgrounding %ls by dev options",
				bConfigured ? TEXT("enabled") : TEXT("disabled"));
			return bConfigured;
		}

		/**
		 * Read the maximum number of concurrently running tool calls from the parsed dev
		 * options.
		 *
		 * @param DevOptions The parsed dev options; may be null.
		 * @return The configured limit, or FToolCallScheduler::DefaultMaxConcurrentCalls
		 *         when absent or unusable.
		 */
		int32 ReadMaxConcurrentToolCalls(const TSharedPtr<FJsonObject>& DevOptions)
		{
			const int32 Default = FToolCallScheduler::DefaultMaxConcurrentCalls;
			if (!DevOptions.IsValid())
			{
				return Default;
			}

			// Absent is the ordinary case; only a present-but-unusable option warrants a warning.
			if (!DevOptions->HasField(TEXT("MaxConcurrentToolCalls")))
			{
				return Default;
			}

			double Configured = 0.0;
			if (!DevOptions->TryGetNumberField(TEXT("MaxConcurrentToolCalls"), Configured))
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev option MaxConcurrentToolCalls is not a number; using the "
					"default %d",
					Default);
				return Default;
			}

			if (Configured < 1.0 || Configured > static_cast<double>(MAX_int32)
				|| Configured != FMath::FloorToDouble(Configured))
			{
				UE_LOGF(LogAIAssistant, Warning,
					"Dev option MaxConcurrentToolCalls is not a usable limit (%.2f); "
					"using the default %d",
					Configured, Default);
				return Default;
			}

			UE_LOGF(LogAIAssistant, Verbose,
				"Maximum concurrent tool calls set to %d by dev options",
				static_cast<int32>(Configured));
			return static_cast<int32>(Configured);
		}

		/**
		 * What to tell the agent about a call the scheduler abandoned.
		 *
		 * @param State The record's state. Only Skipped is distinguishable on its own:
		 *        a page reset drains through Canceled, which is also what a user's stop
		 *        leaves behind.
		 * @param bPageWasReset Whether the abandonment came from a page reset.
		 * @return The abort text for the tool response.
		 */
		FString AbortReasonFor(EToolCallState State, bool bPageWasReset)
		{
			if (State == EToolCallState::Skipped)
			{
				return TEXT("Tool call aborted due to previous failure");
			}
			if (bPageWasReset)
			{
				return TEXT("Tool call aborted: the assistant page was reset");
			}
			// Worded without a culprit because the record does not carry one: the user's
			// stop and the agent stopping one of its own calls arrive here identically.
			return TEXT("Tool call aborted: it was stopped before it finished");
		}

		/**
		 * Read a tool's access mode from the schema its toolset publishes.
		 *
		 * The toolset is the one FToolsetRegistry::ExecuteTool would run the call in, so the
		 * mode is that of the tool that runs.
		 *
		 * @param Registry The registry the tool is called through.
		 * @param ToolName The fully-qualified "ToolsetName.ToolName" the agent called. Compared
		 *        case-sensitively, because tools that differ only in case are different tools.
		 * @param ToolCallToolset The toolset whose tools manage this application's tool calls.
		 *        They act on the scheduler and never on the editor, and Cancel exists to stop a
		 *        call that may be in the same round, so they count as reads: none waits behind
		 *        a write or is skipped because one failed.
		 * @return annotations.accessMode of the tool. Execute when the name does not resolve to
		 *         a toolset, when that toolset does not publish the tool, or when the mode it
		 *         declares is not one the registry recognizes.
		 */
		EToolAccessMode FindToolAccessMode(
			UE::ToolsetRegistry::FToolsetRegistry& Registry, const FString& ToolName,
			const UE::ToolsetRegistry::FToolset* ToolCallToolset)
		{
			const TValueOrError<UE::ToolsetRegistry::FToolDescriptor, FString> Descriptor =
				UE::ToolsetRegistry::FToolDescriptor::FromString(ToolName);
			if (Descriptor.HasError())
			{
				return EToolAccessMode::Execute;
			}
			const TSharedPtr<UE::ToolsetRegistry::FToolset> Toolset =
				Registry.Find(Descriptor.GetValue().ToolsetName);
			if (!Toolset.IsValid())
			{
				return EToolAccessMode::Execute;
			}
			if (Toolset.Get() == ToolCallToolset)
			{
				return EToolAccessMode::Read;
			}
			// Held by value: the schema owns the object the reads below go through.
			const UE::ToolsetRegistry::FToolsetJsonSchema Schema = Toolset->GetJsonSchema();
			const TSharedPtr<FJsonObject>& SchemaObject = Schema.GetJsonObject();
			const TArray<TSharedPtr<FJsonValue>>* Tools = nullptr;
			if (!SchemaObject.IsValid() || !SchemaObject->TryGetArrayField(TEXT("tools"), Tools))
			{
				return EToolAccessMode::Execute;
			}
			for (const TSharedPtr<FJsonValue>& ToolValue : *Tools)
			{
				const TOptional<FString> Name =
					UE::ToolsetRegistry::FToolsetJsonSchema::TryGetToolName(ToolValue);
				if (!Name.IsSet() || !Name->Equals(ToolName, ESearchCase::CaseSensitive))
				{
					continue;
				}
				const TSharedPtr<FJsonObject> Tool = ToolValue->AsObject();
				const TSharedPtr<FJsonObject>* Annotations = nullptr;
				FString ModeString;
				if (Tool->TryGetObjectField(TEXT("annotations"), Annotations)
					&& (*Annotations)->TryGetStringField(TEXT("accessMode"), ModeString))
				{
					return UE::ToolsetRegistry::ParseAccessMode(ModeString)
						.Get(EToolAccessMode::Execute);
				}
				return EToolAccessMode::Execute;
			}
			return EToolAccessMode::Execute;
		}
	}

	FWebApplication::FWebApplication() :
		FWebApplication([]() -> TSharedPtr<FWebApi> { return nullptr; })
	{
	}

	FWebApplication::FWebApplication(
		TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory,
		const FString& InDevOptionsRawJson) :
		FWebApplication(MoveTemp(WebApiFactory), InDevOptionsRawJson, FWebHostServices())
	{
	}

	FWebApplication::FWebApplication(
		TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory,
		const FString& InDevOptionsRawJson,
		FWebHostServices InHostServices) :
		ConversationReadyExecutor(MakeUnique<FConversationReadyExecutor>(
			[this]() -> FExecuteWhenReady::EExecuteWhenReadyState
			{
				// Extend the conversation ready executor to query the current URL and block
				// execution if an error has occurred.
				return GetLoadState() == ELoadState::Error
					? FExecuteWhenReady::EExecuteWhenReadyState::Reject
					: IsLoaded()
						? FExecuteWhenReady::EExecuteWhenReadyState::Execute
						: FExecuteWhenReady::EExecuteWhenReadyState::Wait;
			})),
		CreateWebApi(MoveTemp(WebApiFactory)),
		DevOptionsRawJson(InDevOptionsRawJson),
		HostServices(MoveTemp(InHostServices))
	{
		const TSharedPtr<FJsonObject> DevOptions = ParseDevOptions(InDevOptionsRawJson);
		bEnableToolCallBackgrounding = ReadEnableToolCallBackgrounding(DevOptions);
		ToolCallBlockingWindowSeconds = ReadSecondsDevOption(
			DevOptions, TEXT("ToolCallBlockingWindowSeconds"),
			DefaultToolCallBlockingWindowSeconds);
		ToolCallTimeLimitSeconds = ReadSecondsDevOption(
			DevOptions, TEXT("ToolCallTimeLimitSeconds"), DefaultToolCallTimeLimitSeconds);
		ToolCallScheduler.SetMaxConcurrentCalls(ReadMaxConcurrentToolCalls(DevOptions));
	}

	TSharedPtr<FWebApplication> FWebApplication::Create(TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory, const FString& DevOptionsRawJson, FWebHostServices HostServices)
	{
		const TSharedPtr<FWebApplication> Application = MakeShareable(
			new FWebApplication(MoveTemp(WebApiFactory), DevOptionsRawJson, MoveTemp(HostServices)));
		// After construction: the toolset holds a weak pointer back here, which cannot be
		// taken until a shared reference owns it.
		Application->RegisterToolCallToolset();
		return Application;
	}

	FWebApplication::~FWebApplication()
	{
		UnsubscribeFromToolsetRegistry(FWebApplication::FindToolsetRegistry());
		// Detached rather than simply dropped: the toolset is shared with any other live
		// application, so it has to be told this one is going. Once the last of them has,
		// it reads as invalid and the registry stops offering it - it is never unregistered.
		if (ToolCallToolset)
		{
			ToolCallToolset->Detach(*this);
			ToolCallToolset.Reset();
		}
		OnShutdown.Broadcast();
	}

	TFuture<TValueOrError<void, FString>> FWebApplication::CreateConversation()
	{
		return CreateConversation(FString(), FString());
	}

	TFuture<TValueOrError<void, FString>> FWebApplication::CreateConversation(
		const FString& SystemPrompt, const FString& DevOptionsJson)
	{
		FCreateConversationOptions Options;
		if (!SystemPrompt.IsEmpty())
		{
			Options.SystemPrompt = SystemPrompt;
		}
		Options.DevOptionsRawJson = DevOptionsJson;

		// The promise is owned by the JS continuation; the unbind broadcast fails
		// in-flight JS futures on teardown, so it cannot be left unresolved.
		TSharedPtr<TPromise<TValueOrError<void, FString>>> Promise =
			MakeShared<TPromise<TValueOrError<void, FString>>>();
		TFuture<TValueOrError<void, FString>> Future = Promise->GetFuture();

		bool bCalled = WithWebApi(
			[this, &Options, &Promise](FWebApi& WebApi) -> void
			{
				UE_LOGF(LogAIAssistant, Display, "Create conversation...");
				if (ConversationReadyExecutor->SetCreatingConversation(true))
				{
					// Another creation is already in flight; skip the JS call.
					Promise->SetValue(MakeError(FString(TEXT(
						"A conversation is already being created; retry after "
						"the in-flight creation completes."))));
					return;
				}
				WebApi.CreateConversation(Options).Next(
					[WeakThis = SharedThis(this).ToWeakPtr(), Promise](
						const TValueOrError<void, FString>& Result) -> void
					{
						auto This = WeakThis.Pin();
						if (This)
						{
							UE_LOGF(
								LogAIAssistant, Display, "Create conversation %s",
								Result.HasError() ? "failed" : "succeeded");
							// A failure resets the page below. Operations queued during
							// creation are cancelled rather than sent to that page, while the
							// reset's own answers to pending tool calls still reach it.
							if (Result.HasError())
							{
								This->ConversationReadyExecutor->FailConversationCreation();
							}
							else
							{
								This->ConversationReadyExecutor->SetCreatingConversation(false);
							}
							This->HandleErrorResult(TEXT("CreateConversation"), Result);
						}
						if (Result.HasError())
						{
							Promise->SetValue(MakeError(Result.GetError()));
						}
						else
						{
							Promise->SetValue(MakeValue());
						}
					});
			});

		if (!bCalled)
		{
			Promise->SetValue(MakeError(FString(WebApplicationNotLoadedMessage)));
		}
		return Future;
	}

	TFuture<TValueOrError<void, FString>> FWebApplication::SelectConversation(
		const FConversationId& ConversationId)
	{
		auto Promise = MakeShared<TPromise<TValueOrError<void, FString>>>();
		ConversationReadyExecutor->ExecuteWhenReady(
			[WeakThis = SharedThis(this).ToWeakPtr(), ConversationId, Promise](EExecuteWhenReadyResult Result)
			{
				if (Result != EExecuteWhenReadyResult::Execute)
				{
					Promise->SetValue(MakeError(
						Result == EExecuteWhenReadyResult::Superseded
							? WebApplicationSupersededMessage
							: WebApplicationShutDownMessage));
					return;
				}
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This.IsValid())
				{
					Promise->SetValue(MakeError(WebApplicationShutDownMessage));
					return;
				}
				This->WithWebApiOrFailPromise<void>(Promise,
					[ConversationId, Promise](FWebApi& WebApi)
					{
						WebApi.SelectConversation(ConversationId).Next(
							[Promise](TValueOrError<void, FString> Result)
							{
								Promise->SetValue(MoveTemp(Result));
							});
					});
			});
		return Promise->GetFuture();
	}

	TFuture<TValueOrError<FConversation, FString>> FWebApplication::GetConversation(
		const TOptional<FConversationId>& ConversationId,
		const FGetConversationOptions& Options)
	{
		auto Promise = MakeShared<TPromise<TValueOrError<FConversation, FString>>>();
		WithWebApiOrFailPromise(Promise,
			[ConversationId, Options, Promise](FWebApi& WebApi) -> void
			{
				WebApi.GetConversation(ConversationId, Options).Next(
					[Promise](const TValueOrError<FConversation, FString>& Result) -> void
					{
						if (Result.HasError())
						{
							Promise->SetValue(MakeError(Result.GetError()));
							return;
						}
						Promise->SetValue(MakeValue(Result.GetValue()));
					});
			});
		return Promise->GetFuture();
	}

	TFuture<TValueOrError<FConversationId, FString>> FWebApplication::AddUserMessageToConversation(
		FAddMessageToConversationOptions&& Options)
	{
		UE_LOGF(LogAIAssistant, Verbose, "Add message to conversation, waiting...");
		auto Promise = MakeShared<TPromise<TValueOrError<FConversationId, FString>>>();
		const FConversationReadyExecutor::EConversationTarget Target =
			ConversationTargetOf(Options.ConversationId);
		const uint32 CreationGenerationWhenQueued =
			ConversationReadyExecutor->GetConversationCreationGeneration();
		ConversationReadyExecutor->ExecuteWhenReady(
			[WeakThis = SharedThis(this).ToWeakPtr(),
			 Options = MoveTemp(Options),
			 Promise,
			 Target,
			 CreationGenerationWhenQueued](EExecuteWhenReadyResult Result) mutable -> void
			{
				if (Result != EExecuteWhenReadyResult::Execute)
				{
					Promise->SetValue(MakeError(
						Result == EExecuteWhenReadyResult::Superseded
							? WebApplicationSupersededMessage
							: WebApplicationShutDownMessage));
					return;
				}
				auto This = WeakThis.Pin();
				UE_LOGF(
					LogAIAssistant, Verbose, "Add message to conversation %s",
					This ? "ready" : "aborted");
				if (!This)
				{
					Promise->SetValue(MakeError(WebApplicationShutDownMessage));
					return;
				}
				// A conversation created while this message waited is selected now;
				// selecting the message's own target would move the user off it.
				if (Target == FConversationReadyExecutor::EConversationTarget::Addressed
					&& This->ConversationReadyExecutor->GetConversationCreationGeneration()
						!= CreationGenerationWhenQueued)
				{
					Options.KeepSelection = true;
				}
				This->WithWebApiOrFailPromise(Promise,
					[&Options, Promise](FWebApi& WebApi) -> void
					{
						WebApi.AddMessageToConversation(Options).Next(
							[Promise](TValueOrError<FConversationId, FString> Result)
							{
								if (Result.HasError())
								{
									Promise->SetValue(MakeError(Result.GetError()));
								}
								else
								{
									Promise->SetValue(MakeValue(Result.GetValue()));
								}
							});
					});
			},
			Target);
		return Promise->GetFuture();
	}

	void FWebApplication::UpdatePendingFileList(
		FUpdatePendingFileListOptions&& Options)
	{
		const TOptional<FConversationId> ConversationId = Options.ConversationId;
		WithWebApiWhenConversationReady(
			ConversationId,
			[WeakThis = SharedThis(this).ToWeakPtr(),
			 Options = MoveTemp(Options)](FWebApi& WebApi) -> void
			{
				auto This = WeakThis.Pin();
				if (This) WebApi.UpdatePendingFileList(Options);
			});
	}

	void FWebApplication::OnBeforeNavigation(
		const FString& Url, const FWebNavigationRequest& Request)
	{
		(void)Url;
		// A frame inside the page, such as a bot check's widget, leaves the page, its agents and its web API in place.
		if (!Request.bIsMainFrame)
		{
			return;
		}
		// ResetPageState() also runs while the same page remains loaded and can still use its
		// channels, so the agents end here.
		if (AgentProcessHost.IsValid())
		{
			AgentProcessHost->CloseAllChannels();
		}
		UE::TUniqueLock StateLock(StateMutex);
		ResetPageState();
	}

	void FWebApplication::OnPageLoadComplete(bool bAllowAgentProcessBridge, bool bIsAssistantPage)
	{
		// The page polls for the bridge, so a host created after ue:ready is still found.
		UpdateAgentProcessBinding(bAllowAgentProcessBridge);
		uint32 CheckedPageStateGeneration = 0;
		{
			UE::TUniqueLock StateLock(StateMutex);
			// A failed application answers nothing until a main-frame navigation resets it or the
			// browser replaces it, so a frame that finishes loading inside the failed page leaves
			// it failed.
			if (LoadState == ELoadState::Error)
			{
				return;
			}
			// The browser reports a load again whenever a frame inside the page finishes loading. The page itself
			// was checked already, or is being checked.
			if (HasPageLoaded() && bLoadedPageIsAssistantPage == bIsAssistantPage)
			{
				return;
			}
			// If a load changes whether the page is under main_url, discard the earlier page's state.
			// The browser already displays the replacement page. Disable API calls before draining queued tool responses.
			if (HasPageLoaded())
			{
				SetLoadState(ELoadState::NotLoaded);
				ResetPageState();
			}
			SetLoadState(ELoadState::PageLoaded);
			bLoadedPageIsAssistantPage = bIsAssistantPage;
			CheckedPageStateGeneration = PageStateGeneration;
		}
		// Recreate the staging backend after ResetPageState clears it.
		EnsureInitialized();
		// API setup shares the agent environment and registers callbacks that can supply tool calls.
		// Only pages under main_url receive this setup.
		if (!bIsAssistantPage)
		{
			UE_LOGF(LogAIAssistant, Warning, "The assistant panel loaded a page outside main_url, so the editor does not connect it to the assistant");
			return;
		}

		UE_LOGF(LogAIAssistant, Log, "Page load complete, waiting...");
		EnsureWebApi()->IsAvailable().Next(
			[WeakThis = SharedThis(this).ToWeakPtr(), CheckedPageStateGeneration](const auto& IsAvailable) mutable
			{
				auto This = WeakThis.Pin();
				UE_LOGF(
					LogAIAssistant, Log, "Page load complete %s", This ? "ready" : "aborted");
				if (!This) return;

				{
					// A reset or a navigation since the check started cancels it, and the page it checked is gone,
					// so its result must not reset or fail the page that replaced it.
					UE::TUniqueLock StateLock(This->StateMutex);
					if (This->PageStateGeneration != CheckedPageStateGeneration)
					{
						UE_LOGF(LogAIAssistant, Log, "Ignored the availability check of a page that was replaced");
						return;
					}
				}
				// If the assistant isn't loaded, reset the application's state.
				if (This->HandleErrorResult(TEXT("IsAvailable"), IsAvailable))
				{
					return;
				}
				if (IsAvailable.GetValue().bIsChallenge)
				{
					// Resetting would hide the check behind the Reconnect button and reload it, so it could never pass.
					UE_LOGF(LogAIAssistant, Display, "The page is a bot check. Showing it until it passes");
					UE::TUniqueLock StateLock(This->StateMutex);
					This->SetLoadState(ELoadState::AwaitingChallenge);
					return;
				}
				if (!(IsAvailable.HasValue() && IsAvailable.GetValue()))
				{
					UE_LOGF(LogAIAssistant, Display, "Assistant not available, resetting...");
					This->ResetState();
					return;
				}

				UE::TUniqueLock StateLock(This->StateMutex);
				This->SetLoadState(ELoadState::Available);

				// Configure the assistant and execute any pending operations.
				This->OnCultureChanged();
				This->TryUpdateAgentEnvironment(This->bRequestedAgentEnvironmentIsUefn);
				This->ConversationReadyExecutor->UpdateExecuteWhenReady();

				This->RegisterForConversationUpdates();

				// Not held back for the agent environment: adding one is scoped to the signed-in
				// user, so it may not complete until the host's sign-in does.
				This->UpdateHostSignIn();
			});
	}

	void FWebApplication::OnPageLoadError()
	{
		ResetState(ELoadState::Error);
	}

	FWebApplication::ELoadState FWebApplication::GetLoadState() const
	{
		UE::TUniqueLock StateLock(StateMutex);
		return LoadState;
	}

	void FWebApplication::OnCultureChanged()
	{
		(void)WithWebApi(
			[](FWebApi& WebApi) -> void
			{
				const FString& Language =
					FInternationalization::Get().GetCurrentLanguage()->GetName();
				UE_LOGF(LogAIAssistant, Verbose, "Update locale to %ls", *Language);
				WebApi.UpdateGlobalLocale(Language);
			});
	}

	void FWebApplication::TryUpdateAgentEnvironment(bool bUseUefnMode, bool bForce)
	{
		// Most callers hold the lock already; the mode subscription's does not.
		UE::TUniqueLock StateLock(StateMutex);
		bRequestedAgentEnvironmentIsUefn = bUseUefnMode;
		// If the mode hasn't changed and the agent environment has been configured, do nothing.
		bool bUefnModeChanged =
			!bAgentEnvironmentIsUefn.IsSet() ||
			bAgentEnvironmentIsUefn.GetValue() != bRequestedAgentEnvironmentIsUefn;
		if (!bForce && !bUefnModeChanged && ConversationReadyExecutor->IsAgentEnvironmentConfigured()) return;

		// Block responses until the backend has the updated agent environment
		ConversationReadyExecutor->NotifyAgentEnvironmentReconfiguring();

		const uint32 AgentUpdateGeneration = ++AgentEnvironmentUpdateGeneration;
		const uint32 CheckedPageStateGeneration = PageStateGeneration;

		if (!WithWebApi(
			[this, bUseUefnMode, AgentUpdateGeneration, CheckedPageStateGeneration](
				FWebApi& WebApi) -> void
			{
				UE_LOGF(LogAIAssistant, Log, "Update agent environment...");
				// Configure the agent's environment.
				const TUniquePtr<FAgentEnvironment> Environment = GetAgentEnvironment(bUseUefnMode);
				bAgentEnvironmentHasHostAccessToken = Environment->Descriptor.Capabilities.bHostAccessToken;
				WebApi.AddAgentEnvironment(*Environment).Next(
					[WeakThis = SharedThis(this).ToWeakPtr(), bUseUefnMode, AgentUpdateGeneration,
						CheckedPageStateGeneration](const auto& Result) mutable -> void
					{
						auto This = WeakThis.Pin();
						UE_LOGF(
							LogAIAssistant, Log, "Update agent environment %s",
							This ? "complete" : "aborted");
						if (!This) return;

						UE::TUniqueLock StateLock(This->StateMutex);
						// A reset since the update started replaced the page it configured,
						// so its environment and its failure belong to that page alone.
						if (This->PageStateGeneration != CheckedPageStateGeneration)
						{
							UE_LOGF(
								LogAIAssistant, Log,
								"Ignored the agent environment of a page that was replaced");
							return;
						}
						// A later registration increments the generation. This check runs before
						// HandleErrorResult, so a superseded registration's failure does not put
						// the page in the error state.
						if (AgentUpdateGeneration != This->AgentEnvironmentUpdateGeneration)
						{
							return;
						}

						if (This->HandleErrorResult(TEXT("UpdateAgentEnvironment"), Result))
						{
							return;
						}
						const auto& EnvironmentId = Result.GetValue().Id;
						if (!This->WithWebApi(
							[&This, bUseUefnMode, &EnvironmentId](FWebApi& WebApi)
							{
								UE_LOGF(
									LogAIAssistant, Log,
									"Set agent environment to %ls", *EnvironmentId.Id);
								WebApi.SetAgentEnvironment(EnvironmentId);
								UE::TUniqueLock StateLock(This->StateMutex);
								This->bAgentEnvironmentIsUefn.Emplace(bUseUefnMode);

								This->ConversationReadyExecutor->NotifyAgentEnvironmentConfigured();
								This->SetLoadState(ELoadState::Complete);
							}))
						{
							This->ResetState(ELoadState::Error);
						}
					});
			}))
		{
			// revert the executor block if the web api is not available
			ConversationReadyExecutor->NotifyAgentEnvironmentConfigured();
		}
	}

	void FWebApplication::ScheduleAgentEnvironmentUpdate(const TCHAR* Reason)
	{
		UE::TUniqueLock StateLock(StateMutex);
		// Defer serialization until the next tick to combine registrations in the same frame.
		// Registration invalidates the environment already in flight, so its completion must not release waiting messages.
		ConversationReadyExecutor->NotifyAgentEnvironmentReconfiguring();
		++AgentEnvironmentUpdateGeneration;
		if (AgentEnvironmentUpdateTickerHandle.IsValid())
		{
			return;
		}
		UE_LOGF(LogAIAssistant, Display, "%ls, reloading environment", Reason);
		AgentEnvironmentUpdateTickerHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateLambda(
			[WeakThis = SharedThis(this).ToWeakPtr()](float) -> bool
			{
				if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
				{
					UE::TUniqueLock StateLock(This->StateMutex);
					This->AgentEnvironmentUpdateTickerHandle.Reset();
					This->TryUpdateAgentEnvironment(This->bRequestedAgentEnvironmentIsUefn, true);
				}
				return false;
			}));
	}

	UE::ToolsetRegistry::FToolsetRegistry* FWebApplication::FindToolsetRegistry()
	{
		if (HostServices.ToolsetRegistry.IsValid())
		{
			return HostServices.ToolsetRegistry.Get();
		}
		return UE::ToolsetRegistry::FToolsetRegistry::Get();
	}

	UE::ToolsetRegistry::FToolsetRegistry& FWebApplication::GetToolsetRegistry()
	{
		UE::ToolsetRegistry::FToolsetRegistry* ToolsetRegistry = FindToolsetRegistry();
		check(ToolsetRegistry);
		return *ToolsetRegistry;
	}

	void FWebApplication::UnsubscribeFromToolsetRegistry(
		UE::ToolsetRegistry::FToolsetRegistry* CurrentRegistry)
	{
		if (SubscribedToolsetRegistry && SubscribedToolsetRegistry == CurrentRegistry)
		{
			SubscribedToolsetRegistry->OnToolsetRegistryChanged().Remove(
				OnToolsetRegisteredCallbackHandle);
		}
		OnToolsetRegisteredCallbackHandle.Reset();
		SubscribedToolsetRegistry = nullptr;
	}

	TFuture<TValueOrError<void, FString>> FWebApplication::OnConversationUpdate(
		const FConversationId& ConversationId)
	{
		auto Promise = MakeShared<TPromise<TValueOrError<void, FString>>>();
		// An update reads the tool calls to run and the IDs of the answered ones. With this
		// option the page leaves out the rest of the conversation, whose size grows with every
		// message.
		//
		// After a page reset that a tool outlived, the update reads every message. The page
		// would leave out the tool's call when the call has a response, and dispatching that
		// call again is what returns its record to the scheduler. A tool of any conversation
		// counts, because a lookup can use an earlier ID of the tool's conversation.
		FGetConversationOptions Options;
		if (!HasToolCallWithoutSchedulerRecord())
		{
			Options.PendingToolCallsOnly = true;
		}
		WithWebApiOrFailPromise(Promise,
			[this, ConversationId, Options, Promise](FWebApi& WebApi) -> void
			{
				WebApi.GetConversation(ConversationId, Options).Next(
					[WeakThis = SharedThis(this).ToWeakPtr(), ConversationId, Promise](
						const auto& Result) -> void
					{
						auto This = WeakThis.Pin();
						if (!This)
						{
							Promise->SetValue(MakeError(WebApplicationShutDownMessage));
							return;
						}
						if (Result.HasError())
						{
							Promise->SetValue(MakeError(Result.GetError()));
							return;
						}
						const auto& Conversation = Result.GetValue();
						// A lookup by an earlier ID returns the conversation under its current ID.
						// A stop and the agent's tools for its calls look calls up by that ID.
						const FString& CurrentConversationId =
							Conversation.Descriptor.ConversationId.Get(ConversationId).Id;
						// Track tool calls that have already been handled. A lookup without
						// PendingToolCallsOnly returns their responses as messages.
						This->TrackToolResponses(Conversation.Messages);
						if (Conversation.AnsweredToolCallIds.IsSet())
						{
							This->ProcessedToolCallIds.Append(*Conversation.AnsweredToolCallIds);
						}
						// A new conversation update means a new generation round;
						// clear any previous cancellation for this conversation.
						{
							UE::TUniqueLock StateLock(This->StateMutex);
							This->CancelledConversationIds.Remove(ConversationId.Id);
							if (CurrentConversationId != ConversationId.Id)
							{
								This->CurrentConversationIdsByEarlierId.Add(
									ConversationId.Id, CurrentConversationId);
							}
						}
						// Process each message in the conversation.
						for (const FMessage& Message : Conversation.Messages)
						{
							This->ProcessMessage(Message, CurrentConversationId);
						}
						Promise->SetValue(MakeValue());
					});
			});
		return Promise->GetFuture();
	}

	void FWebApplication::Dispatch(FToolCallRecord Record)
	{
		const FString ConversationId = Record.ConversationId.ToString();

		// A stop pressed before this round arrived left nothing for the scheduler to
		// cancel, so the veto has to happen here, as the call is about to start.
		if (IsConversationCancelled(ConversationId))
		{
			ToolCallScheduler.RequestCancel(Record.ToolCallId);
			// Nothing was started, so nothing will ever acknowledge for it.
			ToolCallScheduler.NotifyCancelAcknowledged(Record.ToolCallId);
			return;
		}

		// Copied because the continuation below outlives this call and captures the id.
		const FName ToolCallId = Record.ToolCallId;
		// A page reset empties the processed ids, so the reloaded page can dispatch a call whose
		// tool is still out again. Its record keeps what is known of that call: a fresh one would
		// forget an early answer or a stop the tool has not noticed yet.
		DispatchedToolCalls.FindOrAdd(ToolCallId.ToString()).ConversationId =
			Record.ConversationId.ToString();
		if (Record.CancellationSource.IsSet())
		{
			// Pruned of the entries nothing holds any more, which have no tool left to stop.
			for (auto It = RunCancellationSources.CreateIterator(); It; ++It)
			{
				if (!It->Value.IsValid())
				{
					It.RemoveCurrent();
				}
			}
			const UE::ToolsetRegistry::FToolCancellationSource& Source =
				*Record.CancellationSource;
			RunCancellationSources.Add(
				&Source.Get(), TWeakPtr<UE::Tasks::FCancellationToken>(Source));
		}

		FToolCallContent ToolCall;
		ToolCall.Name = Record.ToolName;
		ToolCall.ArgumentsRawJson = Record.ArgumentsRawJson;
		ToolCall.Model = Record.Model;
		ToolCall.BlockingWindowMs = Record.BlockingWindowMs;
		ToolCall.ToolCallId = ToolCallId.ToString();
		ToolCall.ResponseRequired = true;

		ProcessToolCallContent(
			ToolCall,
			ConversationId,
			Record.CancellationSource.IsSet()
				? UE::ToolsetRegistry::FToolCancellationToken(*Record.CancellationSource)
				: UE::ToolsetRegistry::FToolCancellationToken()).Next(
			[WeakThis = SharedThis(this).ToWeakPtr(), ToolCallId](
				const TValueOrError<void, FString>& Result)
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				// Answered by something other than its tool - its blocking window, or the
				// user's stop - so the tool is still out and the record stays until
				// OnToolCallSettled retires it once the tool really lands. That is what
				// lets the agent still see and stop a backgrounded call, and what keeps a
				// stopped call's slot held while its tool may still be editing: retiring it
				// here would start the next call beside it, over the same edits.
				//
				// Read from this object's record rather than from the scheduler's: a page
				// reset drains that one, and after one the answer would not be readable
				// there. The handler that recorded the answer ran before the future that
				// brought this continuation here was set (see FBackgroundableToolCall::Run),
				// so the record is current. A tool that settled took its record out in
				// OnToolCallSettled, so none is found for it and the scheduler is told.
				const FDispatchedToolCall* DispatchedCall =
					This->DispatchedToolCalls.Find(ToolCallId.ToString());
				if (DispatchedCall && DispatchedCall->EarlyAnswer != EEarlyToolCallAnswer::None)
				{
					return;
				}
				// Paired with the FindOrAdd above rather than left to OnToolCallSettled, which
				// ProcessToolCallContent's early returns never reach. The map is never
				// cleared wholesale, so an id dropped here would stay for good.
				This->DispatchedToolCalls.Remove(ToolCallId.ToString());
				// Always the game thread: FBackgroundableToolCall settles the answer
				// inside RunOnGameThread, and the scheduler is game-thread only.
				// The scheduler only needs to know whether the round may continue;
				// the tool's own output was already answered by OnToolCallSettled.
				This->ToolCallScheduler.NotifyToolSettled(
					ToolCallId,
					Result.HasError()
						? TValueOrError<FString, FString>(MakeError(Result.GetError()))
						: TValueOrError<FString, FString>(MakeValue(FString())));
			});
	}

	void FWebApplication::Answer(FToolCallRecord Record)
	{
		// Two states are answered by the path that produced them: Completed by
		// OnToolCallSettled, which has the tool's result, and Backgrounded by
		// OnToolCallBackgrounded, which reports that the work continues. Only an
		// abandoned call needs an answer from here.
		if (Record.State == EToolCallState::Completed
			|| Record.State == EToolCallState::Backgrounded)
		{
			return;
		}
		const FString ToolCallId = Record.ToolCallId.ToString();
		FDispatchedToolCall* DispatchedCall = DispatchedToolCalls.Find(ToolCallId);
		const bool bToolStillRunning = DispatchedCall != nullptr;

		// A page reset is not a request to be answered. The tool outlives the page and
		// posts its own result, and the conversation takes one response per call.
		if (bToolStillRunning && bDrainingForPageReset)
		{
			return;
		}

		// The user asked to stop, so the answer is owed now rather than whenever a
		// cooperative tool gets round to noticing. Its late result is dropped instead of
		// becoming a second response to the same call.
		if (bToolStillRunning)
		{
			DispatchedCall->EarlyAnswer = EEarlyToolCallAnswer::Stop;
		}

		PostToolResponse(CreateToolResponseMessage(
			Record.ToolName, ToolCallId, Record.ConversationId.ToString(),
			MakeError(AbortReasonFor(Record.State, bDrainingForPageReset))));
	}

	EToolAccessMode FWebApplication::GetToolAccessMode(const FString& ToolName)
	{
		return FindToolAccessMode(GetToolsetRegistry(), ToolName, ToolCallToolset.Get());
	}

	void FWebApplication::ReportOutcome(FToolCallRecord Record)
	{
		// Backgrounded outcomes are still reported by OnToolCallSettled.
	}

	void FWebApplication::TrackToolResponses(const TArray<FMessage>& Messages)
	{
		for (const FMessage& Message : Messages)
		{
			for (const FMessageContent& Content : Message.MessageContent)
			{
				const FToolResponseContent* ToolResponse = Content.Content.TryGet<FToolResponseContent>();
				if (ToolResponse) ProcessedToolCallIds.Add(ToolResponse->ToolCallId);
			}
		}
	}

	bool FWebApplication::ProcessMessage(const FMessage& Message, const FString& ConversationId)
	{
		// In order to process a message, it must have an ID and not have been processed before.
		if (!Message.MessageId.IsSet() || ProcessedMessageIds.Contains(*Message.MessageId))
		{
			return false;
		}
		ProcessedMessageIds.Add(*Message.MessageId);

		// Extract tool calls from the message.
		TArray<FToolCallContent> ToolCalls;
		Algo::TransformIf(
			Message.MessageContent,
			ToolCalls,
			[](const auto& Item) {
				const FToolCallContent* ToolCall = Item.Content.template TryGet<FToolCallContent>();
				return ToolCall && ToolCall->ResponseRequired.Get(false);
			},
			[](const auto& Item) { return Item.Content.template Get<FToolCallContent>(); });

		ToolCallScheduler.EnqueueRound(
			FName(*Message.MessageId->Id), FName(*ConversationId), MoveTemp(ToolCalls));
		return true;
	}

	TFuture<TValueOrError<void, FString>> FWebApplication::ProcessToolCallContent(
		const FToolCallContent& ToolCall,
		const FString& ConversationId,
		UE::ToolsetRegistry::FToolCancellationToken CancellationToken)
	{
		UE::ToolsetRegistry::FToolsetRegistry& ToolsetRegistry = GetToolsetRegistry();
		const TOptional<FString> ToolCallId = ToolCall.ToolCallId;
		const FString Name = ToolCall.Name;
		// Tool call must have an ID if a response is required.
		if (!ToolCallId.IsSet())
		{
			FString ErrorMessage = FString::Printf(
				TEXT("Tool call '%s' with arguments '%s' requires a response but has no ID"),
				*Name, *ToolCall.ArgumentsRawJson);
			return MakeFulfilledPromise<TValueOrError<void, FString>>(
				MakeError(ErrorMessage)).GetFuture();
		}
		// A response has already been provided.
		if (ProcessedToolCallIds.Contains(ToolCallId.GetValue()))
		{
			return MakeFulfilledPromise<TValueOrError<void, FString>>(MakeValue()).GetFuture();
		}

		// Begin a staging scope before executing the tool. The backend captures the
		// pre-call state it needs; Complete() later attributes only the agent's delta.
		TUniquePtr<IToolCallScope> ToolScope;
		if (StagingBackend)
		{
			TValueOrError<TUniquePtr<IToolCallScope>, FString> ScopeResult =
				StagingBackend->BeginToolCall(Name, ToolCallId, ConversationId);
			if (ScopeResult.HasError())
			{
				return MakeFulfilledPromise<TValueOrError<void, FString>>(
					MakeError(ScopeResult.GetError())).GetFuture();
			}
			UE_LOGF(LogAIAssistant, Verbose, "Staging backend '%ls' ready for tool call '%ls'",
				*StagingBackend->GetBackendName().ToString(), *Name);
			ToolScope = ScopeResult.StealValue();
		}

		// Kept for the time limit, which must stop this run's tool and no other: the record it
		// looks the source up in is shared with any later dispatch of the same call.
		const UE::ToolsetRegistry::FToolCancellationToken RunToken = CancellationToken;

		UE::ToolsetRegistry::FToolCallContext ToolCallContext;
		ToolCallContext.ToolCallId = *ToolCallId;
		ToolCallContext.CancellationToken = MoveTemp(CancellationToken);
		UE::ToolsetRegistry::FCallAttribution& Attribution = ToolCallContext.Attribution.Emplace();
		Attribution.CallRoute = UE::ToolsetRegistry::ECallRoute::EDA;
		if (!HostServices.ToolCallClientName.IsEmpty())
		{
			Attribution.ClientNameHash = UE::ToolsetRegistry::Analytics::HashIdentifier(HostServices.ToolCallClientName);
		}
		if (ToolCall.Model.IsSet() && !ToolCall.Model->IsEmpty() && ToolCall.Model->Len() <= UE::ToolsetRegistry::Analytics::MaximumAttributionCharacters)
		{
			Attribution.ModelNameHash = UE::ToolsetRegistry::Analytics::HashIdentifier(ToolCall.Model.GetValue());
		}
		if (ToolScope)
		{
			ToolCallContext.CaptureBuffer = ToolScope->GetCaptureBuffer();
		}

		TFuture<TValueOrError<FString, FString>> ToolFuture;
		if (HostServices.ExecuteTool)
		{
			ToolFuture = HostServices.ExecuteTool(
				Name, ToolCall.ArgumentsRawJson, MoveTemp(ToolCallContext));
		}
		else
		{
			ToolFuture = ToolsetRegistry.ExecuteTool(
				Name, ToolCall.ArgumentsRawJson, MoveTemp(ToolCallContext));
		}

		const bool bHasOwnBlockingWindow = ToolCall.BlockingWindowMs.IsSet()
			&& FMath::IsFinite(ToolCall.BlockingWindowMs.GetValue());
		const float BlockingWindowSeconds = bHasOwnBlockingWindow
			? static_cast<float>(FMath::Clamp(
				ToolCall.BlockingWindowMs.GetValue(),
				MinPerCallBlockingWindowMs, MaxPerCallBlockingWindowMs) / 1000.0)
			: ToolCallBlockingWindowSeconds;

		return FBackgroundableToolCall::Run(
			MoveTemp(ToolFuture),
			bEnableToolCallBackgrounding,
			BlockingWindowSeconds,
			ToolCallTimeLimitSeconds,
			[WeakThis = SharedThis(this).ToWeakPtr(), Name, ToolCallId, ConversationId,
				BlockingWindowSeconds]()
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				This->OnToolCallBackgrounded(
					Name, *ToolCallId, ConversationId, BlockingWindowSeconds);
			},
			[WeakThis = SharedThis(this).ToWeakPtr(), Name, ToolCallId, RunToken]()
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				This->OnToolCallTimeLimitReached(Name, *ToolCallId, RunToken);
			},
			[WeakThis = SharedThis(this).ToWeakPtr(), Name, ToolCallId, ConversationId,
			 Scope = MoveTemp(ToolScope)](
				const TValueOrError<FString, FString>& ToolResult, bool bWasBackgrounded) mutable
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				This->OnToolCallSettled(
					MoveTemp(Scope), Name, *ToolCallId, ConversationId, ToolResult,
					bWasBackgrounded);
			});
	}

	void FWebApplication::OnToolCallBackgrounded(
		const FString& ToolName, const FString& ToolCallId, const FString& ConversationId,
		float BlockingWindowSeconds)
	{
		checkf(bEnableToolCallBackgrounding,
			TEXT("Tool call '%s' was backgrounded with backgrounding disabled"), *ToolName);

		// A stopped call was answered when the user asked, and the scheduler moved it out
		// of Running then. The conversation takes one response per call, so the window
		// expiring has no answer left to post.
		FDispatchedToolCall* DispatchedCall = DispatchedToolCalls.Find(ToolCallId);
		if (DispatchedCall && DispatchedCall->EarlyAnswer == EEarlyToolCallAnswer::Stop)
		{
			UE_LOGF(LogAIAssistant, Verbose,
				"Stopped tool call '%ls' (id %ls) outlasted its blocking window; it was "
				"already answered, so it is not answered as backgrounded",
				*ToolName, *ToolCallId);
			ProcessedToolCallIds.Add(ToolCallId);
			return;
		}

		UE_LOGF(LogAIAssistant, Verbose,
			"Tool call '%ls' exceeded the %.2fs blocking window; backgrounding it",
			*ToolName, BlockingWindowSeconds);
		// Answered, so it must not be dispatched again if the conversation is re-fetched
		// before the tool lands.
		ProcessedToolCallIds.Add(ToolCallId);
		// Recorded here as well as on the scheduler's record, because a page reset inside
		// the window drains that record before this runs and the dispatch continuation
		// would then read the window's answer as the tool's own.
		if (DispatchedCall)
		{
			DispatchedCall->EarlyAnswer = EEarlyToolCallAnswer::Window;
		}
		// Told before the answer is posted, so the record reads as Backgrounded rather than
		// as a call still inside its blocking window. It stays that way until its tool
		// lands: the slot is given up here, but the call remains something the agent can
		// ask after, and stop, by id. A user's stop deliberately passes it by - see
		// RequestStopGeneration.
		ToolCallScheduler.NotifyWindowExpired(FName(*ToolCallId));
		PostToolResponse(
			CreateBackgroundedToolResponseMessage(
				ToolName, ToolCallId, ConversationId, CanFetchToolCallResults()))
			.Next([ToolName, ToolCallId](
				const TValueOrError<FConversationId, FString>& Delivery)
			{
				if (Delivery.HasError())
				{
					UE_LOGF(LogAIAssistant, Warning,
						"Tool call '%ls' (id %ls) could not be answered as backgrounded: %ls",
						*ToolName, *ToolCallId, *Delivery.GetError());
				}
			});
	}

	void FWebApplication::OnToolCallTimeLimitReached(
		const FString& ToolName,
		const FString& ToolCallId,
		const UE::ToolsetRegistry::FToolCancellationToken& RunToken)
	{
		UE_LOGF(LogAIAssistant, Warning,
			"Tool call '%ls' (id %ls) was still running after its %gs time limit; asking it "
			"to stop and answering it with an error",
			*ToolName, *ToolCallId, ToolCallTimeLimitSeconds);

		// Added if absent so a call that was not dispatched through the scheduler is still
		// marked; OnToolCallSettled takes the record out straight after this.
		FDispatchedToolCall& DispatchedCall = DispatchedToolCalls.FindOrAdd(ToolCallId);
		DispatchedCall.bReachedTimeLimit = true;
		// Before the limit's error settles the call, so that error fails the round and skips
		// the writes queued behind it, even for a call whose earlier stop went unheeded.
		ToolCallScheduler.NotifyTimeLimitReached(FName(*ToolCallId));
		// The tool is asked rather than made to stop, and the call is answered without waiting
		// for it: a tool that ignores its token keeps running beside whatever is dispatched
		// next, which is the price of returning the turn to the agent at all.
		//
		// Only this run's own source. A reloaded page can dispatch the same call again while
		// this run's tool is still out; tripping that dispatch's source would stop a newer run
		// in place of this one, or reach no tool at all.
		if (!RunToken.IsValid())
		{
			return;
		}
		const TWeakPtr<UE::Tasks::FCancellationToken>* RunSource =
			RunCancellationSources.Find(RunToken.Get());
		const TSharedPtr<UE::Tasks::FCancellationToken> PinnedRunSource =
			RunSource ? RunSource->Pin() : nullptr;
		if (PinnedRunSource)
		{
			PinnedRunSource->Cancel();
		}
	}

	void FWebApplication::OnToolCallSettled(
		TUniquePtr<IToolCallScope> Scope,
		const FString& ToolName,
		const FString& ToolCallId,
		const FString& ConversationId,
		const TValueOrError<FString, FString>& ToolResult,
		bool bWasBackgrounded)
	{
		// Taken out first: the tool has landed, so nothing is left for the record to stand
		// in for, and the dispatch continuation that follows a settled tool must find it gone.
		FDispatchedToolCall DispatchedCall;
		DispatchedToolCalls.RemoveAndCopyValue(ToolCallId, DispatchedCall);
		const bool bWasAborted = DispatchedCall.EarlyAnswer == EEarlyToolCallAnswer::Stop;
		const bool bAgentStopped = DispatchedCall.bAgentStopped;
		// Read before the scheduler's record is retired below, which completes it. Three
		// answers to the same question, because a stop reaches this point by three different
		// routes: a user's stop of a call still inside its window went through Answer, which
		// recorded it; a stop the agent asked for is on the record taken out above; and the
		// scheduler's record itself says so while it lasts, which covers a stop that has not
		// been answered at all yet. Between them a stop means the same thing however it was
		// asked for and whatever has happened to the record since.
		const TOptional<EToolCallState> SchedulerState =
			ToolCallScheduler.GetState(FName(*ToolCallId));
		const bool bWasStopped = bWasAborted
			|| bAgentStopped
			|| (SchedulerState.IsSet() && *SchedulerState == EToolCallState::Canceling);

		FString RollbackNote;
		if (Scope)
		{
			// A cancelled call keeps what it already changed. Stopping the agent asks it to
			// stop working, not to undo its work; rejecting the pending changes is how that
			// is asked for, and it is the user's decision rather than this path's. A call
			// that reached its time limit is kept the same way, because its tool may still
			// be running.
			const bool bKeepChanges =
				!ToolResult.HasError() || bWasStopped || DispatchedCall.bReachedTimeLimit;
			if (!bKeepChanges)
			{
				RollbackNote = Scope->Abort();
			}
			else
			{
				if (!ToolResult.HasError() && HostServices.PrepareSuccessfulToolCompletion)
				{
					HostServices.PrepareSuccessfulToolCompletion();
				}
				Scope->Complete();
			}
		}

		ProcessedToolCallIds.Add(ToolCallId);

		// Reported in place of ToolResult from here on, so every answer the agent gets about
		// this call says which of its changes are no longer in effect.
		const TValueOrError<FString, FString> ReportedResult =
			AddRollbackNote(ToolResult, RollbackNote);

		// The toolset keeps results available after a page reconnect replaces this application.
		const bool bResultCanBeFetched = CanFetchToolCallResults();
		if ((bWasBackgrounded || bWasStopped) && bResultCanBeFetched)
		{
			ToolCallToolset->RecordOutcome(
				ConversationId, ToolCallId, ToolName, ReportedResult);
		}

		if (bWasBackgrounded)
		{
			// The window expired before this tool settled. Its dispatch continuation ran then,
			// found the call already answered - by the window, or by a stop that came first -
			// and told the scheduler nothing, so a record that is still holding its slot is let
			// go here and nowhere else.
			//
			// Guarded because the record may already be terminal or gone: a page reset
			// drains the scheduler, and a tool that settles before its window leaves the
			// continuation to do it.
			if (SchedulerState.IsSet() && !IsTerminalToolCallState(*SchedulerState))
			{
				// The real outcome: a backgrounded write that failed has to skip the writes held
				// behind it, which the scheduler only does for a call that settled with an error.
				ToolCallScheduler.NotifyToolSettled(
					FName(*ToolCallId),
					ReportedResult.HasError()
						? TValueOrError<FString, FString>(MakeError(ReportedResult.GetError()))
						: TValueOrError<FString, FString>(MakeValue(FString())));
			}
		}

		// Calls aborted during their blocking window already received a terminal response.
		// A call cancelled after backgrounding still reports completion because its earlier
		// response only described running work.
		if (bWasAborted)
		{
			UE_LOGF(LogAIAssistant, Verbose,
				"Stopped tool call '%ls' (id %ls) finished after it was answered; keeping "
				"its changes%ls",
				*ToolName, *ToolCallId,
				bResultCanBeFetched
					? TEXT(" and its result for the agent to ask after by id")
					: TEXT(", with no tool offered that could read its result back"));
			return;
		}

		if (!bWasBackgrounded)
		{
			PostToolResponse(
				CreateToolResponseMessage(ToolName, ToolCallId, ConversationId, ReportedResult));
			return;
		}

		checkf(bEnableToolCallBackgrounding,
			TEXT("Tool call '%s' settled as backgrounded with backgrounding disabled"),
			*ToolName);

		// Report completion immediately. The frontend batches outcomes until the active
		// stream and open tool calls finish. After a stop or failed turn, queued outcomes
		// wait for the next prompt. Otherwise an idle conversation can start a turn at once.
		FAddMessageToConversationOptions Outcome = CreateBackgroundedToolOutcomeMessage(
			ToolName, ToolCallId, ConversationId, ReportedResult, CanFetchToolCallResults());
		if (!ToolCallToolset)
		{
			SendBackgroundedOutcomes(ConversationId, MoveTemp(Outcome.Message.MessageContent));
			return;
		}
		UE_LOGF(LogAIAssistant, Verbose,
			"Backgrounded tool call '%ls' (id %ls) finished; reporting its outcome to "
			"conversation '%ls'",
			*ToolName, *ToolCallId, *ConversationId);
		ToolCallToolset->SendOutcome(ConversationId, MoveTemp(Outcome.Message.MessageContent));
	}

	TFuture<TValueOrError<FConversationId, FString>> FWebApplication::PostToolResponse(
		FAddMessageToConversationOptions&& Options)
	{
		++UndeliveredToolResponseCount;
		return AddUserMessageToConversation(MoveTemp(Options)).Next(
			[WeakThis = SharedThis(this).ToWeakPtr()](
				TValueOrError<FConversationId, FString> Delivery)
				-> TValueOrError<FConversationId, FString>
			{
				if (TSharedPtr<FWebApplication> This = WeakThis.Pin())
				{
					--This->UndeliveredToolResponseCount;
				}
				return Delivery;
			});
	}

	void FWebApplication::SendBackgroundedOutcomes(
		const FString& ConversationId, TArray<FMessageContent>&& Outcomes)
	{
		const int32 OutcomeCount = Outcomes.Num();
		FAddMessageToConversationOptions Options;
		Options.ConversationId.Emplace(MakeConversationId(ConversationId));
		Options.Message.MessageRole = EMessageRole::User;
		Options.Message.MessageContent = MoveTemp(Outcomes);
		{
			UE::TUniqueLock StateLock(StateMutex);
			++UndeliveredOutcomeCounts.FindOrAdd(ConversationId);
		}
		PostToolResponse(MoveTemp(Options))
			.Next([WeakThis = SharedThis(this).ToWeakPtr(), ConversationId, OutcomeCount](
				const TValueOrError<FConversationId, FString>& Delivery)
			{
				if (TSharedPtr<FWebApplication> This = WeakThis.Pin())
				{
					UE::TUniqueLock StateLock(This->StateMutex);
					if (--This->UndeliveredOutcomeCounts.FindChecked(ConversationId) == 0)
					{
						This->UndeliveredOutcomeCounts.Remove(ConversationId);
					}
				}
				if (Delivery.HasError())
				{
					UE_LOGF(LogAIAssistant, Warning,
						"%d backgrounded tool call outcome(s) could not be delivered to "
						"conversation '%ls': %ls",
						OutcomeCount, *ConversationId, *Delivery.GetError());
					return;
				}
				UE_LOGF(LogAIAssistant, Verbose,
					"%d backgrounded tool call outcome(s) delivered to conversation '%ls'",
					OutcomeCount, *ConversationId);
			});
	}

	FPendingFileDecisionResult FWebApplication::OnPendingFileDecision(
		const FOnPendingFileDecisionOptions& Options)
	{
		if (StagingBackend)
		{
			return StagingBackend->OnPendingFileDecision(Options);
		}
		return FPendingFileDecisionResult();
	}

	void FWebApplication::OnAssetOpen(const FString& AssetPath)
	{
		if (HostServices.RevealAsset)
		{
			HostServices.RevealAsset(AssetPath);
		}
	}

	void FWebApplication::OnHostSignInRequest()
	{
		UE::TUniqueLock StateLock(StateMutex);
		IHostSignIn* HostSignIn = GetHostSignIn();
		if (!HostSignIn)
		{
			UE_LOGF(
				LogAIAssistant, Warning,
				"Ignoring a sign-in request from the frontend: the host has no sign-in of its own");
			return;
		}

		if (!HostSignIn->CanSignIn())
		{
			// The frontend's copy of the state is stale. Send the state again.
			UE_LOGF(
				LogAIAssistant, Log,
				"Ignoring a sign-in request from the frontend: the host cannot start a sign-in now");
			UpdateHostSignIn();
			return;
		}

		UE_LOGF(LogAIAssistant, Display, "Starting the host's sign-in at the frontend's request");
		if (!HostSignIn->StartSignIn())
		{
			// A host that did not start reports no change, and the frontend must not wait for one.
			UpdateHostSignIn();
		}
	}

	void FWebApplication::OnFolderOpen(const FString& FolderPath)
	{
		if (HostServices.RevealFolder)
		{
			HostServices.RevealFolder(FolderPath);
		}
	}

	void FWebApplication::OnFileOpen(const FString& FilePath)
	{
		if (HostServices.OpenFile)
		{
			HostServices.OpenFile(FilePath);
		}
	}

	void FWebApplication::OnAssetInfoRequest(const TArray<FString>& AssetPaths)
	{
		if (!HostServices.GetAssetInfo)
		{
			return;
		}
		FAssetInfoPayload Payload;
		for (const FString& AssetPath : AssetPaths)
		{
			if (TOptional<FAssistantAssetInfo> Info = HostServices.GetAssetInfo(AssetPath))
			{
				Payload.Assets.Add(MoveTemp(*Info));
			}
		}
		if (Payload.Assets.IsEmpty())
		{
			return;
		}
		(void)WithWebApi(
			[&Payload](FWebApi& WebApi)
			{
				WebApi.SetAssetInfo(Payload);
			});
	}

	void FWebApplication::OnAgentSelect(const FString& AgentId)
	{
		UE_LOGF(LogAIAssistant, Display, "The assistant page selected agent \"%ls\"", *AgentId.Left(64));
		if (HostServices.SelectAgent)
		{
			HostServices.SelectAgent(AgentId);
		}
	}

	void FWebApplication::OnOpenSettings(const FOpenSettingsRequest& Request)
	{
		if (HostServices.OpenSettings)
		{
			HostServices.OpenSettings(Request);
		}
	}

	void FWebApplication::OnOpenInCodeEditor(const FOpenInCodeEditorRequest& Request)
	{
		if (HostServices.OpenInCodeEditor)
		{
			HostServices.OpenInCodeEditor(Request);
		}
	}

	void FWebApplication::OnShowNotification(const FShowNotificationRequest& Request)
	{
		if (!HostServices.ShowNotification)
		{
			return;
		}
		uint32 RequestPageStateGeneration = 0;
		{
			UE::TUniqueLock StateLock(StateMutex);
			RequestPageStateGeneration = PageStateGeneration;
		}
		HostServices.ShowNotification(
			Request,
			[WeakThis = SharedThis(this).ToWeakPtr(), RequestPageStateGeneration, Id = Request.Id]()
			{
				const TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				{
					UE::TUniqueLock StateLock(This->StateMutex);
					// A later page does not know the ID.
					if (This->PageStateGeneration != RequestPageStateGeneration)
					{
						return;
					}
				}
				This->WithWebApi(
					[&Id](FWebApi& WebApi)
					{
						WebApi.NotificationConfirmed(Id);
					});
			});
	}

	bool FWebApplication::SupportsAgentSelection() const
	{
		return OnAgentSelectHandle.IsSet();
	}

	bool FWebApplication::HasUndeliveredToolResults() const
	{
		check(IsInGameThread());
		return !DispatchedToolCalls.IsEmpty()
			|| UndeliveredToolResponseCount.load() > 0;
	}

	TOptional<FExternalAgentLaunch> FWebApplication::GetRunningAgent() const
	{
		if (!AgentProcessHost.IsValid() || !AgentProcessHost->GetConfig().Agent.IsSet())
		{
			return {};
		}
		const FAgentConfig& Agent = *AgentProcessHost->GetConfig().Agent;
		return FExternalAgentLaunch{Agent.Command, Agent.Arguments};
	}

	void FWebApplication::UpdateAvailableAgents()
	{
		// A page without a selector has no setAvailableAgents either.
		if (!HostServices.GetAvailableAgents || !OnAgentSelectHandle.IsSet())
		{
			return;
		}
		const FAvailableAgents Agents = HostServices.GetAvailableAgents(GetRunningAgent());
		// The host lists no agents for a page that may not see them.
		if (Agents.Agents.IsEmpty())
		{
			return;
		}
		WithWebApi(
			[&Agents](FWebApi& WebApi)
			{
				WebApi.SetAvailableAgents(Agents);
			});
	}

	void FWebApplication::UpdateAgentProcessBinding(bool bAllowAgentProcessBridge)
	{
		// The page object checks the browser's current page on each call, so it refuses this
		// page's calls. Agents started by an earlier page would still send their output to it,
		// because a redirect can replace the page without a navigation callback to close them.
		if (!bAllowAgentProcessBridge)
		{
			if (AgentProcessHost.IsValid())
			{
				UE_LOGF(LogAIAssistant, Warning, "The assistant panel loaded a page outside main_url, so agents are off until it returns to main_url");
				AgentProcessHost->CloseAllChannels();
			}
			return;
		}
		// Create the host only once a page has loaded, because the application can be constructed
		// during browser destruction. See UAIAssistantAgentProcessDelegate for the page calls made
		// before then.
		if (!AgentProcessHost.IsValid() && HostServices.CreateAgentProcessHost)
		{
			AgentProcessHost = HostServices.CreateAgentProcessHost();
		}
	}

	void FWebApplication::SwitchAgentProcessHost(
		TSharedPtr<const FConfig> BridgeConfig,
		TFunction<TUniquePtr<FAgentProcessHost>()> CreateAgentProcessHost,
		bool bBindCurrentPage)
	{
		check(IsInGameThread());
		// Later page loads create the host from the same factory.
		HostServices.CreateAgentProcessHost = BridgeConfig.IsValid()
			? MoveTemp(CreateAgentProcessHost)
			: TFunction<TUniquePtr<FAgentProcessHost>()>();
		if (!BridgeConfig.IsValid())
		{
			// The page object stays bound and answers nothing, so the page must learn its channels ended.
			if (AgentProcessHost.IsValid())
			{
				AgentProcessHost->EndAllChannels();
			}
			AgentProcessHost.Reset();
			return;
		}
		if (AgentProcessHost.IsValid())
		{
			// The page object stays bound, and the host runs the new agent behind it.
			AgentProcessHost->SetConfig(*BridgeConfig);
		}
		// Otherwise the next page load inside main_url creates the host.
		else if (HasPageLoaded() && bBindCurrentPage && HostServices.CreateAgentProcessHost)
		{
			AgentProcessHost = HostServices.CreateAgentProcessHost();
		}
	}

	void FWebApplication::OnStopGenerating(const FConversationId& ConversationId)
	{
		{
			UE::TUniqueLock StateLock(StateMutex);
			CancelledConversationIds.Add(ConversationId.Id);
		}
		UE_LOGF(
			LogAIAssistant, Display,
			"Stop generating requested for conversation: %ls",
			*ConversationId.Id);

		// Every call the generation is still waiting on, not just the ones that have yet to
		// start: a running tool is asked to stop through its own cancellation token. Calls
		// already backgrounded are left alone - the conversation is not waiting on those,
		// and they are the agent's to stop.
		ToolCallScheduler.RequestStopGeneration(FName(*ConversationId.Id));
	}

	TOptional<FString> FWebApplication::FindToolCallConversation(
		const FString& ToolCallId) const
	{
		// Looked up rather than interned. The id comes from the agent, and a name the table
		// has never seen cannot key a record, so making one would add an entry the global
		// name table never gives back - once per id the agent imagines.
		const TOptional<FName> ConversationId =
			ToolCallScheduler.GetConversationId(FName(*ToolCallId, FNAME_Find));
		return ConversationId.IsSet()
			? TOptional<FString>(ConversationId->ToString())
			: TOptional<FString>();
	}

	TArray<FToolCallScheduler::FActiveToolCall> FWebApplication::GetActiveToolCalls(
		const FString& ConversationId) const
	{
		return ToolCallScheduler.GetActiveCalls(FName(*ConversationId));
	}

	bool FWebApplication::CanFetchToolCallResults() const
	{
		// Registered is not the same as offered: a project's allow-list can leave the
		// toolset registered but every tool in it filtered out, and a message that sends
		// the agent to an id it has no tool to read is worse than one carrying the result.
		return ToolCallToolset
			&& ToolCallToolset->IsToolEnabled(TEXT("ToolCalls.GetResult"));
	}

	bool FWebApplication::HasRunningToolCall(
		const FString& ConversationId, const FString& ToolCallId) const
	{
		const FDispatchedToolCall* DispatchedCall = DispatchedToolCalls.Find(ToolCallId);
		return DispatchedCall && DispatchedCall->ConversationId == ConversationId;
	}

	bool FWebApplication::IsConversationNotFoundError(const FString& Error)
	{
		return Error.Contains(TEXT("ConversationId")) && Error.Contains(TEXT("} not found."));
	}

	bool FWebApplication::HasPendingBackgroundedCall(const FString& ConversationId) const
	{
		check(IsInGameThread());
		{
			UE::TUniqueLock StateLock(StateMutex);
			if (UndeliveredOutcomeCounts.Contains(ConversationId))
			{
				return true;
			}
		}
		for (const TPair<FString, FDispatchedToolCall>& DispatchedCall : DispatchedToolCalls)
		{
			const FDispatchedToolCall& Call = DispatchedCall.Value;
			if (Call.ConversationId == ConversationId
				&& Call.EarlyAnswer == EEarlyToolCallAnswer::Window)
			{
				return true;
			}
		}
		return false;
	}

	bool FWebApplication::HasToolCallWithoutSchedulerRecord() const
	{
		for (const TPair<FString, FDispatchedToolCall>& DispatchedCall : DispatchedToolCalls)
		{
			if (!FindToolCallConversation(DispatchedCall.Key).IsSet())
			{
				return true;
			}
		}
		return false;
	}

	void FWebApplication::RequestCancelToolCall(const FString& ToolCallId)
	{
		// Remembered here as well as asked of the scheduler, because the record is not
		// always still there to ask by the time the tool settles: a page reset drains it,
		// and what the tool had already changed would then be rolled back as an ordinary
		// failure's would be.
		//
		// Only for a call whose tool actually started. One stopped while still queued never
		// runs, so nothing ever settles for it and nothing would take its id back out
		// again; it also has no changes for the answer to protect.
		if (FDispatchedToolCall* DispatchedCall = DispatchedToolCalls.Find(ToolCallId))
		{
			DispatchedCall->bAgentStopped = true;
		}
		// Looked up, not interned; see FindToolCallConversation.
		ToolCallScheduler.RequestCancel(FName(*ToolCallId, FNAME_Find));
	}

	void FWebApplication::AddToolCallToolsetToHashMapping(UE::ToolsetRegistry::FToolHashMapping& Mapping)
	{
		const FToolCallToolset Toolset;
		Mapping.AddToolset(Toolset.GetToolsetName(), Toolset.GetJsonSchema().ListToolNames());
	}

	void FWebApplication::RegisterToolCallToolset()
	{
		if (ToolCallToolset)
		{
			return;
		}
		ToolCallToolset = FToolCallToolset::AttachShared(GetToolsetRegistry(), SharedThis(this));
		if (!ToolCallToolset)
		{
			// A toolset that fails to register is simply absent from the agent's schema,
			// which reads as the tools never having been written.
			UE_LOGF(LogAIAssistant, Warning,
				"Could not register the tool call toolset; the agent will not be able to "
				"see or stop its running tool calls");
		}
	}

	bool FWebApplication::IsConversationCancelled(const FString& ConversationId) const
	{
		UE::TUniqueLock StateLock(StateMutex);
		return CancelledConversationIds.Contains(ConversationId);
	}

	void FWebApplication::EnsureInitialized()
	{
		UE::TUniqueLock Lock(InitializationMutex);
		// It's not possible to use SharedThis() on construction as the shared pointer hasn't been
		// allocated at that point so we lazy initialize listeners here.

		// Subscribe to culture / language modifications.
		if (!CultureChangeDelegateHandle.IsValid())
		{
			auto& OnCultureChanged = FInternationalization::Get().OnCultureChanged();
			CultureChangeDelegateHandle = UE::ToolsetRegistry::FDelegateHandleRaii::Create(
				OnCultureChanged,
				OnCultureChanged.AddSP(SharedThis(this), &FWebApplication::OnCultureChanged));
		}

		if (!UefnModeSubscription)
		{
			UefnModeSubscription = MakeUnique<FUefnModeSubscription>(
				[WeakThis = SharedThis(this).ToWeakPtr()](bool bIsUefnMode) -> void
				{
					auto This = WeakThis.Pin();
					if (This) This->TryUpdateAgentEnvironment(bIsUefnMode);
				});
		}

		// Subscribe to the host opening a different project. The descriptor is rebuilt rather
		// than patched, and forced, because the UEFN mode it is keyed on has not changed.
		if (!ProjectIdSubscription)
		{
			ProjectIdSubscription = MakeUnique<FProjectIdSubscription>(
				[WeakThis = SharedThis(this).ToWeakPtr()]() -> void
				{
					TSharedPtr<FWebApplication> This = WeakThis.Pin();
					if (!This)
					{
						return;
					}

					UE::TUniqueLock StateLock(This->StateMutex);
					UE_LOGF(
						LogAIAssistant, Log,
						"Host project changed to '%ls', reloading environment",
						*GetHostProjectId());
					This->TryUpdateAgentEnvironment(
						This->bRequestedAgentEnvironmentIsUefn, true);
				});
		}

		// Subscribe to the host's own sign-in, in case it has one.
		if (!HostSignInChangedHandle.IsValid() && HostServices.HostSignIn)
		{
			FSimpleMulticastDelegate& OnHostSignInChanged = HostServices.HostSignIn->OnChanged();
			HostSignInChangedHandle = UE::ToolsetRegistry::FDelegateHandleRaii::Create(
				OnHostSignInChanged,
				OnHostSignInChanged.AddLambda([WeakThis = SharedThis(this).ToWeakPtr()]() -> void
				{
					TSharedPtr<FWebApplication> This = WeakThis.Pin();
					if (!This)
					{
						return;
					}

					UE::TUniqueLock StateLock(This->StateMutex);
					This->UpdateHostSignIn();
					// The host's sign-in can appear after the page loaded.
					if (This->HasHostAccessToken() != This->bAgentEnvironmentHasHostAccessToken)
					{
						This->ScheduleAgentEnvironmentUpdate(TEXT("Host access token capability changed"));
					}
				}));
		}

		// The rebuild waits for the next tick because a host can announce a change before the new
		// values are readable.
		if (!AnalyticsContextSubscriptions.IsSet()
			&& HostServices.SubscribeToAnalyticsContextChanges)
		{
			AnalyticsContextSubscriptions = HostServices.SubscribeToAnalyticsContextChanges(
				[WeakThis = SharedThis(this).ToWeakPtr()]() -> void
				{
					if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
					{
						This->ScheduleAgentEnvironmentUpdate(
							TEXT("Host analytics context changed"));
					}
				});
		}

		// Ask the host to create its staging backend from the dev options.
		if (!StagingBackend.IsValid() && HostServices.CreateStagingBackend)
		{
			StagingBackend = HostServices.CreateStagingBackend(DevOptionsRawJson);
			// The outermost backend receives the update sink; wrappers rewire
			// their inner backend's sink through their own merge.
			if (StagingBackend)
			{
				StagingBackend->SetOnUpdatePendingFileList(
					[WeakThis = SharedThis(this).ToWeakPtr()](FUpdatePendingFileListOptions Opts)
					{
						TSharedPtr<FWebApplication> This = WeakThis.Pin();
						if (This)
						{
							This->UpdatePendingFileList(MoveTemp(Opts));
						}
					});
			}
		}

		// Register for toolset changes.
		if (!OnToolsetRegisteredCallbackHandle.IsValid())
		{
			SubscribedToolsetRegistry = &GetToolsetRegistry();
			OnToolsetRegisteredCallbackHandle =
				SubscribedToolsetRegistry->OnToolsetRegistryChanged().AddLambda(
					[WeakThis = SharedThis(this).ToWeakPtr()](
						UE::ToolsetRegistry::EToolsetRegistryChange, TConstArrayView<FString>)
					{
						if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
						{
							This->ScheduleAgentEnvironmentUpdate(TEXT("New toolset detected"));
						}
					});
		}
	}

	template<typename RegisterType, typename RequestType>
	void FWebApplication::RegisterOptionalPageCallback(
		FWebApi& WebApi, RegisterType Register, void (FWebApplication::*OnRequest)(const RequestType&),
		TOptional<TTuple<FString, FString>> FWebApplication::*Handle, const TCHAR* UnavailableWarning)
	{
		uint32 RegisteredPageStateGeneration = 0;
		{
			UE::TUniqueLock StateLock(StateMutex);
			RegisteredPageStateGeneration = PageStateGeneration;
		}
		const TWeakPtr<FWebApplication, ESPMode::ThreadSafe> WeakThis = SharedThis(this).ToWeakPtr();
		(WebApi.*Register)(
			[WeakThis, OnRequest](RequestType Request)
			{
				if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
				{
					((*This).*OnRequest)(Request);
				}
			}).Next([WeakThis, Handle, RegisteredPageStateGeneration, Warning = FString(UnavailableWarning)](
				TValueOrError<FWebApi::FEventCallbackHandle, FString> HandleOrError)
			{
				const TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}
				{
					UE::TUniqueLock StateLock(This->StateMutex);
					if (This->PageStateGeneration != RegisteredPageStateGeneration)
					{
						return;
					}
				}
				if (IsCanceled(HandleOrError))
				{
					return;
				}
				// A frontend without this callback must keep the assistant usable.
				if (HandleOrError.HasError())
				{
					UE_LOGF(LogAIAssistant, Warning, "%ls: %ls", *Warning, *HandleOrError.GetError());
					return;
				}
				((*This).*Handle).Emplace(HandleOrError.GetValue());
			});
	}

	void FWebApplication::RegisterForConversationUpdates()
	{
		if (OnConversationUpdateHandle.IsSet() && OnNotificationCountsHandle.IsSet() && OnPendingFileDecisionHandle.IsSet() && (!HostServices.RevealAsset || OnAssetOpenHandle.IsSet())
			&& (!HostServices.RevealFolder || OnFolderOpenHandle.IsSet()) && (!HostServices.OpenFile || OnFileOpenHandle.IsSet())
			&& (!HostServices.GetAssetInfo || OnAssetInfoRequestHandle.IsSet())
			&& (!HostServices.SelectAgent || !HostServices.GetAvailableAgents
				|| OnAgentSelectHandle.IsSet())
			&& (!HostServices.OpenSettings || OnOpenSettingsHandle.IsSet())
			&& (!HostServices.OpenInCodeEditor || OnOpenInCodeEditorHandle.IsSet())
			&& (!HostServices.ShowNotification || OnShowNotificationHandle.IsSet()))
		{
			return;
		}

		(void)WithWebApi(
			[WeakThis = SharedThis(this).ToWeakPtr()](FWebApi& WebApi)
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}

				if (!This->OnConversationUpdateHandle.IsSet())
				{
					WebApi.RegisterOnConversationUpdate(
						[WeakThis](FConversationUpdateEvent Event) ->
							UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
						{
							auto This = WeakThis.Pin();
							if (!This)
							{
								return
									UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
							}

							This->OnConversationUpdated.Broadcast(*This, Event);

							switch (Event.UpdateType)
							{
							case EAIAssistantConversationUpdateType::Stopped:
							{
								This->OnStopGenerating(Event.ConversationId);
								break;
							}
							case EAIAssistantConversationUpdateType::MessagesUpdated:
							{
								This->OnConversationUpdate(Event.ConversationId).Next(
									[WeakThis, ConversationId = Event.ConversationId](
										const auto& Result) {
										auto This = WeakThis.Pin();
										if (!This) return;
										// A "canceled" result means the frontend aborted the
										// request (e.g., AbortController to discard a stale
										// fetch). This is benign -- a subsequent
										// "messagesUpdated" event will trigger a fresh fetch.
										if (Result.HasError() && Result.GetError() ==
											UAIAssistantWebJavaScriptResultDelegate::CanceledError)
										{
											return;
										}
										// A lookup can arrive after the page removed the
										// conversation, such as one the user deleted. Its
										// queued tool calls would otherwise still start.
										if (Result.HasError() &&
											IsConversationNotFoundError(Result.GetError()))
										{
											UE_LOGF(LogAIAssistant, Display,
												"Stopping a conversation the page no longer "
												"has: %ls",
												*Result.GetError());
											This->OnStopGenerating(ConversationId);
											FString CurrentId;
											{
												UE::TUniqueLock StateLock(This->StateMutex);
												CurrentId = This->CurrentConversationIdsByEarlierId
													.FindRef(ConversationId.Id);
											}
											if (!CurrentId.IsEmpty())
											{
												This->OnStopGenerating(
													MakeConversationId(CurrentId));
											}
											return;
										}
										(void)This->HandleErrorResult(
											TEXT("OnConversationUpdate"), Result);
									});
								break;
							}
							case EAIAssistantConversationUpdateType::Complete:
							case EAIAssistantConversationUpdateType::Started:
							{
								// These event types have no internal-side effects beyond the
								// OnConversationUpdated broadcast above.
								break;
							}
							case EAIAssistantConversationUpdateType::Unknown:
							{
								// Unknown types are expected when a newer frontend sends event
								// types this build doesn't know about. This is not an error.
								UE_LOGF(
									LogAIAssistant, Verbose,
									"Unknown conversation update type received");
								break;
							}
							}
							return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
						}).Next([WeakThis](auto HandleOrError) {
							auto This = WeakThis.Pin();
							if (!This) return;

							if (This->HandleErrorResult(
								TEXT("Error registering OnConversationUpdate"), HandleOrError))
							{
								return;
							}
							This->OnConversationUpdateHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (!This->OnNotificationCountsHandle.IsSet())
				{
					WebApi.RegisterOnNotificationCounts(
						[WeakThis](FOnNotificationCountsOptions Options)
						{
							TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								return;
							}

							This->OnNotificationCounts.Broadcast(
								*This, Options.UnreadConversationCount,
								Options.AttentionConversationCount);
						}).Next([WeakThis](auto HandleOrError) {
							TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								return;
							}
							if (IsCanceled(HandleOrError))
							{
								return;
							}

							// A frontend without this callback must keep the assistant usable.
							if (HandleOrError.HasError())
							{
								UE_LOGF(
									LogAIAssistant, Warning,
									"registerOnNotificationCounts unavailable; unread and waiting conversations are not tracked: %ls",
									*HandleOrError.GetError());
								return;
							}
							This->OnNotificationCountsHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostActive.IsSet())
				{
					WebApi.SetHostActive(This->HostActive.GetValue());
				}

				if (!This->OnPendingFileDecisionHandle.IsSet())
				{
					WebApi.RegisterOnPendingFileDecision(
						[WeakThis](FOnPendingFileDecisionOptions Options)
						{
							TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								FPendingFileDecisionResult Refused;
								Refused.bApplied = false;
								Refused.ReasonCode =
									PendingFileDecisionReasonCode::PanelShuttingDown;
								return Refused;
							}
							return This->OnPendingFileDecision(Options);
						}).Next([WeakThis](auto HandleOrError) {
							auto This = WeakThis.Pin();
							if (!This) return;

							if (This->HandleErrorResult(
								TEXT("Error registering OnPendingFileDecision"), HandleOrError))
							{
								return;
							}
							This->OnPendingFileDecisionHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostServices.RevealAsset && !This->OnAssetOpenHandle.IsSet())
				{
					WebApi.RegisterOnAssetOpen(
						[WeakThis](FString AssetPath)
						{
							auto This = WeakThis.Pin();
							if (!This) return;
							This->OnAssetOpen(AssetPath);
						}).Next([WeakThis](auto HandleOrError)
						{
							auto This = WeakThis.Pin();
							if (!This) return;
							if (IsCanceled(HandleOrError))
							{
								return;
							}
							// A frontend without this callback must keep the assistant usable.
							if (HandleOrError.HasError())
							{
								UE_LOGF(LogAIAssistant, Warning, "registerOnAssetOpen unavailable; opening assets from chat links is disabled: %ls", *HandleOrError.GetError());
								return;
							}
							This->OnAssetOpenHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostServices.RevealFolder && !This->OnFolderOpenHandle.IsSet())
				{
					WebApi.RegisterOnFolderOpen(
						[WeakThis](FString FolderPath)
						{
							if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
							{
								This->OnFolderOpen(FolderPath);
							}
						}).Next([WeakThis](TValueOrError<FWebApi::FEventCallbackHandle, FString> HandleOrError)
						{
							const TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								return;
							}
							if (IsCanceled(HandleOrError))
							{
								return;
							}
							// A frontend without this callback must keep the assistant usable.
							if (HandleOrError.HasError())
							{
								UE_LOGF(LogAIAssistant, Warning, "registerOnFolderOpen unavailable; opening folders from chat links is disabled: %ls", *HandleOrError.GetError());
								return;
							}
							This->OnFolderOpenHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostServices.OpenFile && !This->OnFileOpenHandle.IsSet())
				{
					WebApi.RegisterOnFileOpen(
						[WeakThis](FString FilePath)
						{
							if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
							{
								This->OnFileOpen(FilePath);
							}
						}).Next([WeakThis](TValueOrError<FWebApi::FEventCallbackHandle, FString> HandleOrError)
						{
							const TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								return;
							}
							if (IsCanceled(HandleOrError))
							{
								return;
							}
							// A frontend without this callback must keep the assistant usable.
							if (HandleOrError.HasError())
							{
								UE_LOGF(LogAIAssistant, Warning, "registerOnFileOpen unavailable; showing files from chat links is disabled: %ls", *HandleOrError.GetError());
								return;
							}
							This->OnFileOpenHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostServices.GetAssetInfo && !This->OnAssetInfoRequestHandle.IsSet())
				{
					WebApi.RegisterOnAssetInfoRequest(
						[WeakThis](TArray<FString> AssetPaths)
						{
							auto This = WeakThis.Pin();
							if (!This) return;
							This->OnAssetInfoRequest(AssetPaths);
						}).Next([WeakThis](auto HandleOrError)
						{
							auto This = WeakThis.Pin();
							if (!This) return;
							// Older frontends have no asset details, so their chips keep the plain icon.
							if (HandleOrError.HasError())
							{
								UE_LOGF(LogAIAssistant, Log, "registerOnAssetInfoRequest unavailable; asset chips show no thumbnails: %ls", *HandleOrError.GetError());
								return;
							}
							This->OnAssetInfoRequestHandle.Emplace(HandleOrError.GetValue());
						});
				}

				if (This->HostServices.SelectAgent && This->HostServices.GetAvailableAgents && !This->OnAgentSelectHandle.IsSet())
				{
					WebApi.RegisterOnAgentSelect(
						[WeakThis](FString AgentId)
						{
							if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
							{
								This->OnAgentSelect(AgentId);
							}
						}).Next([WeakThis](TValueOrError<FWebApi::FEventCallbackHandle, FString> HandleOrError)
						{
							const TSharedPtr<FWebApplication> This = WeakThis.Pin();
							if (!This)
							{
								return;
							}
							if (IsCanceled(HandleOrError))
							{
								return;
							}
							// A frontend without this callback must keep the assistant usable.
							if (HandleOrError.HasError())
							{
								UE_LOGF(LogAIAssistant, Warning, "registerOnAgentSelect unavailable; an agent change reloads the assistant panel: %ls", *HandleOrError.GetError());
								return;
							}
							This->OnAgentSelectHandle.Emplace(HandleOrError.GetValue());
							// The page learns its agent from this, so send it once the page can select one.
							This->UpdateAvailableAgents();
						});
				}

				if (This->HostServices.OpenSettings && !This->OnOpenSettingsHandle.IsSet())
				{
					This->RegisterOptionalPageCallback(
						WebApi, &FWebApi::RegisterOnOpenSettings, &FWebApplication::OnOpenSettings,
						&FWebApplication::OnOpenSettingsHandle,
						TEXT("registerOnOpenSettings unavailable; the page cannot open settings"));
				}

				if (This->HostServices.OpenInCodeEditor && !This->OnOpenInCodeEditorHandle.IsSet())
				{
					This->RegisterOptionalPageCallback(
						WebApi, &FWebApi::RegisterOnOpenInCodeEditor, &FWebApplication::OnOpenInCodeEditor,
						&FWebApplication::OnOpenInCodeEditorHandle,
						TEXT("registerOnOpenInCodeEditor unavailable; the page cannot open files in the code editor"));
				}

				if (This->HostServices.ShowNotification && !This->OnShowNotificationHandle.IsSet())
				{
					This->RegisterOptionalPageCallback(
						WebApi, &FWebApi::RegisterOnShowNotification, &FWebApplication::OnShowNotification,
						&FWebApplication::OnShowNotificationHandle,
						TEXT("registerOnShowNotification unavailable; the page cannot show editor pop-ups"));
				}
			});
	}

	void FWebApplication::SetHostActive(bool bActive)
	{
		HostActive = bActive;
		(void)WithWebApi(
			[bActive](FWebApi& WebApi)
			{
				WebApi.SetHostActive(bActive);
			});
	}

	IHostSignIn* FWebApplication::GetHostSignIn() const
	{
		IHostSignIn* HostSignIn = HostServices.HostSignIn.Get();
		return HostSignIn && HostSignIn->HasSignIn() ? HostSignIn : nullptr;
	}

	bool FWebApplication::HasHostAccessToken() const
	{
		// Every editor has a token provider, but only one whose host has a sign-in, as UEFN does, can make a token.
		return GetHostSignIn() && HostServices.HostAccessToken.IsValid();
	}

	void FWebApplication::UpdateHostSignIn()
	{
		const IHostSignIn* HostSignIn = GetHostSignIn();
		if (!HostSignIn)
		{
			return;
		}

		// A page that hears of a sign-in can ask the assistant service for the user at once, and
		// that request carries the host's access token, which the host may still be making.
		IHostAccessToken* HostAccessToken = HostServices.HostAccessToken.Get();
		if (HostSignIn->IsSignedIn() && HostAccessToken && HostAccessToken->GetToken().IsEmpty())
		{
			HostAccessToken->RequestToken(
				[WeakThis = SharedThis(this).ToWeakPtr()](const FString& /*AccessToken*/) -> void
				{
					// Sent without a token too: the host answers with none when it cannot make one.
					if (const TSharedPtr<FWebApplication> This = WeakThis.Pin())
					{
						UE::TUniqueLock StateLock(This->StateMutex);
						This->SendHostSignInState();
					}
				});
			return;
		}
		SendHostSignInState();
	}

	void FWebApplication::SendHostSignInState()
	{
		const IHostSignIn* HostSignIn = GetHostSignIn();
		if (!HostSignIn)
		{
			return;
		}

		FHostSignInState State;
		State.bIsSignedIn = HostSignIn->IsSignedIn();
		State.bCanSignIn = HostSignIn->CanSignIn();
		const bool bPageAvailable = WithWebApi(
			[&State](FWebApi& WebApi) -> void
			{
				UE_LOGF(
					LogAIAssistant, Log,
					"Update host sign-in state: signed in %ls, can sign in %ls",
					State.bIsSignedIn ? TEXT("true") : TEXT("false"),
					State.bCanSignIn ? TEXT("true") : TEXT("false"));
				WebApi.SetHostSignInState(State).Next(
					[](const TValueOrError<void, FString>& Result) -> void
					{
						// A frontend without host sign-in must keep the assistant usable, so this
						// is not an application error.
						if (Result.HasError() &&
							Result.GetError() != UAIAssistantWebJavaScriptResultDelegate::CanceledError)
						{
							UE_LOGF(LogAIAssistant, Warning, "setHostSignInState unavailable; the assistant cannot follow the host's sign-in: %ls", *Result.GetError());
						}
					});
			});

		if (bPageAvailable)
		{
			RegisterForHostSignInRequests();
		}
	}

	void FWebApplication::RegisterForHostSignInRequests()
	{
		if (OnHostSignInRequestHandle.IsSet() || bRegisteringForHostSignInRequests)
		{
			return;
		}

		(void)WithWebApi(
			[WeakThis = SharedThis(this).ToWeakPtr()](FWebApi& WebApi) -> void
			{
				TSharedPtr<FWebApplication> This = WeakThis.Pin();
				if (!This)
				{
					return;
				}

				This->bRegisteringForHostSignInRequests = true;
				const uint32 RegistrationId = ++This->HostSignInRequestRegistrationId;
				WebApi.RegisterOnHostSignInRequest(
					[WeakThis]() -> void
					{
						TSharedPtr<FWebApplication> This = WeakThis.Pin();
						if (This)
						{
							This->OnHostSignInRequest();
						}
					}).Next(
					[WeakThis, RegistrationId](const TValueOrError<FWebApi::FEventCallbackHandle, FString>& HandleOrError) -> void
					{
						TSharedPtr<FWebApplication> This = WeakThis.Pin();
						if (!This)
						{
							return;
						}

						UE::TUniqueLock StateLock(This->StateMutex);
						// A result that arrives after a page reset belongs to a page that is
						// gone, and the next page may already be registering. The old page's web
						// API cancels it when destroyed, which can be after the reset.
						if (RegistrationId != This->HostSignInRequestRegistrationId)
						{
							return;
						}
						This->bRegisteringForHostSignInRequests = false;
						if (HandleOrError.HasError())
						{
							// Anything but a cancellation means a frontend without host sign-in,
							// which must keep the assistant usable.
							if (HandleOrError.GetError() != UAIAssistantWebJavaScriptResultDelegate::CanceledError)
							{
								UE_LOGF(LogAIAssistant, Warning, "registerOnHostSignInRequest unavailable; signing in from the assistant is disabled: %ls", *HandleOrError.GetError());
							}
							return;
						}
						This->OnHostSignInRequestHandle.Emplace(HandleOrError.GetValue());
					});
			});
	}

	TSharedPtr<FWebApi> FWebApplication::EnsureWebApi()
	{
		UE::TUniqueLock StateLock(StateMutex);
		if (!MaybeWebApi) MaybeWebApi = CreateWebApi();
		return MaybeWebApi;
	}

	bool FWebApplication::WithWebApi(TFunction<void(FWebApi&)>&& UsingWebApi)
	{
		// Ensure the assistant application is loaded.
		if (!IsLoaded()) return false;

		UsingWebApi(*EnsureWebApi());
		return true;
	}

	void FWebApplication::WithWebApiWhenConversationReady(
		const TOptional<FConversationId>& ConversationId,
		TFunction<void(FWebApi&)>&& UsingWebApi)
	{
		ConversationReadyExecutor->ExecuteWhenReady(
			[WeakThis = SharedThis(this).ToWeakPtr(),
			UsingWebApi = MoveTemp(UsingWebApi)](EExecuteWhenReadyResult Result) mutable -> void
			{
				if (Result != EExecuteWhenReadyResult::Execute)
				{
					return;
				}
				auto This = WeakThis.Pin();
				if (This) (void)This->WithWebApi(MoveTemp(UsingWebApi));
			},
			ConversationTargetOf(ConversationId));
	}

	void FWebApplication::ResetConversationState()
	{
		if (MaybeWebApi.IsValid())
		{
			if (OnConversationUpdateHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnConversationUpdate(*OnConversationUpdateHandle);
			}
			if (OnNotificationCountsHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnNotificationCounts(*OnNotificationCountsHandle);
			}
			if (OnPendingFileDecisionHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnPendingFileDecision(*OnPendingFileDecisionHandle);
			}
			if (OnAssetOpenHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnAssetOpen(*OnAssetOpenHandle);
			}
			if (OnHostSignInRequestHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnHostSignInRequest(*OnHostSignInRequestHandle);
			}
			if (OnFolderOpenHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnFolderOpen(*OnFolderOpenHandle);
			}
			if (OnFileOpenHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnFileOpen(*OnFileOpenHandle);
			}
			if (OnAssetInfoRequestHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnAssetInfoRequest(*OnAssetInfoRequestHandle);
			}

			if (OnAgentSelectHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnAgentSelect(*OnAgentSelectHandle);
			}
			if (OnOpenSettingsHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnOpenSettings(*OnOpenSettingsHandle);
			}
			if (OnOpenInCodeEditorHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnOpenInCodeEditor(*OnOpenInCodeEditorHandle);
			}
			if (OnShowNotificationHandle.IsSet())
			{
				MaybeWebApi->UnregisterOnShowNotification(*OnShowNotificationHandle);
			}
		}
		OnConversationUpdateHandle.Reset();
		OnNotificationCountsHandle.Reset();
		OnPendingFileDecisionHandle.Reset();
		OnAssetOpenHandle.Reset();
		OnHostSignInRequestHandle.Reset();
		bRegisteringForHostSignInRequests = false;
		++HostSignInRequestRegistrationId;
		OnFolderOpenHandle.Reset();
		OnFileOpenHandle.Reset();
		OnAssetInfoRequestHandle.Reset();
		OnAgentSelectHandle.Reset();
		OnOpenSettingsHandle.Reset();
		OnOpenInCodeEditorHandle.Reset();
		OnShowNotificationHandle.Reset();
	}

	void FWebApplication::ResetPageState()
	{
		UE::TUniqueLock StateLock(StateMutex);
		// Before the web API goes, because releasing it cancels the checks of the page it served.
		++PageStateGeneration;
		// A call belongs to the page that asked for it, so none may outlive the reset
		// unanswered. Drained before anything else because answering runs back through this
		// object, which still needs its web API and processed-id sets.
		//
		// Only while a shared instance exists: a reset reached from a destructor cannot
		// answer, because that path takes SharedThis. The scheduler's own destructor logs
		// whatever is left in that case.
		if (DoesSharedInstanceExist())
		{
			const TGuardValue<bool> DrainGuard(bDrainingForPageReset, true);
			ToolCallScheduler.Drain();
		}
		ResetConversationState();
		++AgentEnvironmentUpdateGeneration;
		ProcessedMessageIds.Empty();
		ProcessedToolCallIds.Empty();
		// Kept results are not cleared here, and are not this object's to clear: they live
		// on the shared toolset, which outlives both this page and this application. A
		// backgrounded call's result is held there instead of in the conversation, so
		// dropping it on a reload would destroy the only copy while leaving the message
		// promising it sitting in a conversation that survives.
		CancelledConversationIds.Empty();
		CurrentConversationIdsByEarlierId.Empty();
		MaybeWebApi.Reset();
		StagingBackend.Reset();
		bAgentEnvironmentIsUefn.Reset();
		bAgentEnvironmentHasHostAccessToken = false;
		ConversationReadyExecutor->Reset();
		SetLoadState(ELoadState::NotLoaded);
	}

	void FWebApplication::ResetState(const TOptional<ELoadState>&& NewLoadState)
	{
		UE::TUniqueLock StateLock(StateMutex);
		ResetPageState();
		UnsubscribeFromToolsetRegistry(FindToolsetRegistry());
		FTSTicker::GetCoreTicker().RemoveTicker(AgentEnvironmentUpdateTickerHandle);
		AgentEnvironmentUpdateTickerHandle.Reset();
		if (NewLoadState.IsSet())
		{
			SetLoadState(NewLoadState.GetValue());
		}
	}

	bool FWebApplication::IsLoaded() const
	{
		if (IsEngineExitRequested())
		{
			return false;
		}

		const ELoadState State = GetLoadState();
		return State == ELoadState::Available || State == ELoadState::Complete;
	}

	bool FWebApplication::HasPageLoaded() const
	{
		const ELoadState State = GetLoadState();
		return State != ELoadState::NotLoaded && State != ELoadState::Error;
	}

	bool FWebApplication::IsLegalLoadTransition(ELoadState From, ELoadState To)
	{
		// A page reset or a failure interrupts any state, and a configured page is configured
		// again when its toolsets or mode change.
		if (To == ELoadState::NotLoaded || To == ELoadState::Error || From == To)
		{
			return true;
		}
		switch (To)
		{
		case ELoadState::PageLoaded:
			return From == ELoadState::NotLoaded;
		case ELoadState::AwaitingChallenge:
		case ELoadState::Available:
			return From == ELoadState::PageLoaded;
		case ELoadState::Complete:
			return From == ELoadState::Available;
		default:
			return false;
		}
	}

	bool FWebApplication::SetLoadState(ELoadState NewLoadState)
	{
		UE::TUniqueLock StateLock(StateMutex);
		if (!IsLegalLoadTransition(LoadState, NewLoadState))
		{
			UE_LOGF(
				LogAIAssistant, Warning, "Ignored a load state change from %ls to %ls",
				DescribeLoadState(LoadState), DescribeLoadState(NewLoadState));
			return false;
		}
		LoadState = NewLoadState;
		return true;
	}

	TFunction<TSharedPtr<FWebApi>()> FWebApplication::CreateWebApiFactory(
		IWebJavaScriptExecutor& JavaScriptExecutor,
		IWebJavaScriptDelegateBinder& JavaScriptDelegateBinder,
		FSimpleMulticastDelegate& UnbindDelegate)
	{
		return [&JavaScriptExecutor, &JavaScriptDelegateBinder, 
				&UnbindDelegate]() -> TSharedPtr<FWebApi>
			{
				return MakeShared<FWebApi>(
					JavaScriptExecutor, JavaScriptDelegateBinder, UnbindDelegate);
			};
	}

	TFunction<TUniquePtr<FAgentProcessHost>()> FWebApplication::CreateAgentProcessHostFactory(
		IWebJavaScriptExecutor& JavaScriptExecutor,
		FAgentProcessDelegateOwner& AgentProcessDelegateOwner,
		const FConfig& Config,
		FSimpleMulticastDelegate& UnbindDelegate,
		TFunction<TOptional<FString>()> FindEditorMcpServers)
	{
		return [&JavaScriptExecutor, &AgentProcessDelegateOwner, Config, &UnbindDelegate,
				FindEditorMcpServers = MoveTemp(FindEditorMcpServers)]() -> TUniquePtr<FAgentProcessHost>
			{
				return MakeUnique<FAgentProcessHost>(
					JavaScriptExecutor, AgentProcessDelegateOwner.Get(), Config,
					&LaunchAgentProcess, UnbindDelegate, FindEditorMcpServers);
			};
	}

	TUniquePtr<FAgentEnvironment> FWebApplication::GetAgentEnvironment(bool bUseUefnMode)
	{
		auto AgentEnvironment = MakeUnique<FAgentEnvironment>();
		auto& Descriptor = AgentEnvironment->Descriptor;
		Descriptor.EnvironmentName = HostServices.AgentEnvironmentName;
		if (Descriptor.EnvironmentName.IsEmpty())
		{
			Descriptor.EnvironmentName = bUseUefnMode ? TEXT("UEFN") : TEXT("UE");
		}
		Descriptor.EnvironmentVersion = FEngineVersion::Current().ToString();
		Descriptor.DevOptionsRawJson = DevOptionsRawJson.IsEmpty() ? TEXT("{}") : DevOptionsRawJson;
		const FWebHostAnalyticsContext AnalyticsContext = HostServices.GetAnalyticsContext
			? HostServices.GetAnalyticsContext()
			: FWebHostAnalyticsContext();
		// In UEFN the host's own project is Fortnite's, the same for every creator, so the island
		// the host published is the only id that names the creator's project.
		Descriptor.ProjectId = bUseUefnMode ? GetHostProjectId() : AnalyticsContext.ProjectId;
		Descriptor.AppId = AnalyticsContext.AppId;
		Descriptor.SessionId = AnalyticsContext.SessionId;
		Descriptor.Capabilities.bHostAccessToken = HasHostAccessToken();
		Descriptor.Capabilities.bPropertyLinks = HostServices.bOpensPropertyLinks && static_cast<bool>(HostServices.RevealAsset);
		Descriptor.UserPreferences.ToolAccessMode = HostServices.GetDefaultToolAccessPreference ? HostServices.GetDefaultToolAccessPreference() : EAIAssistantToolAccessPreference::None;
		// Logged because without it, "a tool ran without asking" leaves nothing in the log
		// to say what mode the assistant was handed to begin with.
		UE_LOGF(
			LogAIAssistant, Log, "Sending tool access mode from host settings: %ls",
			*LexToString(Descriptor.UserPreferences.ToolAccessMode));
		auto& Schema = AgentEnvironment->Schema.Emplace();
		Schema.ToolsetsRawJson = UE::ToolsetRegistry::ToJsonArrayString(
			GetToolsetRegistry().GetToolsetJsonSchemas());
		return AgentEnvironment;
	}

	bool FWebApplication::DispatchAssetsDropped(TArrayView<const FAssistantAssetRef> Assets)
	{
		FDragAndDropPayload Payload;
		Payload.Assets.Append(Assets);
		return WithWebApi([Payload = MoveTemp(Payload)](FWebApi& WebApi) { WebApi.ConsumeDragAndDropPayload(Payload); });
	}

	bool FWebApplication::DispatchFilesDropped(TArrayView<const FString> FilePaths)
	{
		FDragAndDropPayload Payload;
		Payload.Files.Reserve(FilePaths.Num());
		for (const FString& FilePath : FilePaths)
		{
			Payload.Files.AddDefaulted_GetRef().FullPath = FilePath;
		}
		return WithWebApi([Payload = MoveTemp(Payload)](FWebApi& WebApi) { WebApi.ConsumeDragAndDropPayload(Payload); });
	}

} // namespace UE::AIAssistant
