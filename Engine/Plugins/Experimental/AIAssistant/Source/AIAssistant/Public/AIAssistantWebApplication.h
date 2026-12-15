// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <atomic>

#include "Async/Future.h"
#include "Async/Mutex.h"
#include "Async/RecursiveMutex.h"
#include "Containers/Array.h"
#include "Containers/Set.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "Delegates/Delegate.h"
#include "IWebBrowserWindow.h"
#include "Misc/Optional.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/Tuple.h"
#include "Templates/UniquePtr.h"
#include "Templates/ValueOrError.h"

#include "AIAssistantAssetTypes.h"
#include "AIAssistantConversationTypes.h"
#include "AIAssistantToolCallScheduler.h"
#include "AIAssistantWebHostServices.h"
#include "ToolsetRegistry/DelegateHandle.h"
#include "ToolsetRegistry/ToolCallContext.h"
#include "ToolsetRegistry/ToolsetRegistry.h"

class SAIAssistantWebBrowser;

namespace UE::ToolsetRegistry
{
	class FToolHashMapping;
}

namespace UE::AIAssistant
{
	class FAgentProcessDelegateOwner;
	class FAgentProcessHost;
	struct FConfig;
	class FConversationReadyExecutor;
	class FSpyWebApplication;
	class FToolCallToolset;
	struct FAgentEnvironment;
	class FWebApi;
	class FProjectIdSubscription;
	class FUefnModeSubscription;
	class IHostSignIn;
	class IWebJavaScriptDelegateBinder;
	class IWebJavaScriptExecutor;
	// Assistant web application.
	class FWebApplication :
		public TSharedFromThis<FWebApplication, ESPMode::ThreadSafe>,
		public IToolCallSink
	{
	public:
		static constexpr float DefaultToolCallBlockingWindowSeconds = 5.0f;
		// The editor clamps finite FToolCallContent::BlockingWindowMs values to this range.
		static constexpr double MinPerCallBlockingWindowMs = 250.0;
		static constexpr double MaxPerCallBlockingWindowMs = 30000.0;
		// Whether a tool call may be backgrounded when the EnableToolCallBackgrounding dev
		// option is absent or unusable.
		static constexpr bool DefaultEnableToolCallBackgrounding = true;
		// How long a tool call may run when the ToolCallTimeLimitSeconds dev option is absent
		// or unusable. Well past the measured p99 tool round trip and the two-minute client
		// timeout that long MCP calls outlast, while still ending a call whose tool never returns.
		static constexpr float DefaultToolCallTimeLimitSeconds = 1800.0f;

		// Load state of the AI Assistant URL. SetLoadState is the only writer and refuses a move
		// the lifecycle does not allow. A failed application answers nothing until a main-frame
		// navigation resets it or the browser replaces it, so a frame that finishes loading inside
		// the failed page leaves it failed.
		enum class ELoadState
		{
			// No page has finished loading since construction or the last page reset.
			NotLoaded,
			// The page finished loading, and the assistant's availability on it is being checked.
			PageLoaded,
			// The page is a bot check, which loads the URL again once it passes, by itself or with
			// the user's help.
			AwaitingChallenge,
			// The assistant is available on the page, and its agent environment is being
			// configured.
			Available,
			// The agent environment is configured. Reconfiguring it, on a toolset or mode change,
			// keeps this state.
			Complete,
			// A load or a web API call failed.
			Error,
		};

		/**
		 * The conversation a call belongs to, or unset once the scheduler has dropped its
		 * record. A finished call still answers until its whole round is evicted, so this
		 * says who made a call, not whether it is still running - ask GetActiveToolCalls
		 * for that.
		 */
		AIASSISTANT_API TOptional<FString> FindToolCallConversation(
			const FString& ToolCallId) const;

		/** This conversation's calls that have not finished, in dispatch order. */
		AIASSISTANT_API TArray<FToolCallScheduler::FActiveToolCall> GetActiveToolCalls(
			const FString& ConversationId) const;

		/** Ask one call's tool to stop. Cooperative: a tool that never polls runs on. */
		AIASSISTANT_API void RequestCancelToolCall(const FString& ToolCallId);

		/**
		 * Send backgrounded tool call outcomes to a conversation as one message.
		 *
		 * @param ConversationId The conversation to report to.
		 * @param Outcomes The outcome messages' content, in the order the calls landed.
		 */
		void SendBackgroundedOutcomes(
			const FString& ConversationId, TArray<FMessageContent>&& Outcomes);

		/**
		 * Whether this conversation made this call and its tool is still running.
		 *
		 * Answers for a call the scheduler no longer has a record of, which is what a page
		 * reset leaves behind: the record goes, the tool does not. Without this such a call
		 * reads as one that never existed, and the agent is told to stop waiting for an
		 * outcome that is still coming.
		 *
		 * @param ConversationId The conversation asking. A call another one made reads as
		 *        absent, so one conversation cannot see another's work.
		 * @param ToolCallId The call to look up.
		 * @return True only when both match a tool that has not settled.
		 */
		AIASSISTANT_API bool HasRunningToolCall(
			const FString& ConversationId, const FString& ToolCallId) const;

		/**
		 * Whether a backgrounded tool call can still report an outcome to this conversation
		 * that the page has not received.
		 *
		 * True while a backgrounded call of the conversation runs, including a call that the
		 * agent cancelled and whose tool has not stopped yet. Also true while an outcome of
		 * the conversation is on its way to the page, because OnToolCallSettled removes the
		 * record of a call before it posts the outcome.
		 *
		 * @param ConversationId The conversation whose backgrounded calls to look up.
		 */
		virtual AIASSISTANT_API bool HasPendingBackgroundedCall(
			const FString& ConversationId) const;

		/**
		 * Whether a GetConversation error reports that the page has no conversation with the
		 * requested ID, as `Model {"id":...,"type":"ConversationId"} not found.` does.
		 *
		 * @param Error The error text of a failed GetConversation call.
		 */
		static AIASSISTANT_API bool IsConversationNotFoundError(const FString& Error);

		/**
		 * Whether a kept tool call result can actually be read back by id, which needs the
		 * tool that reads it to be offered to the agent rather than filtered out of its
		 * schema. False means a result has to travel in the message instead.
		 *
		 * Holding the toolset is taken as proof that it is the one the registry answers
		 * "ToolCalls" with, which rests on two things together: nothing ever withdraws this
		 * toolset, so its entry stays once registered, and the registry refuses to register
		 * another over a valid one at the same name. An application of its own is what keeps
		 * it valid, so for as long as this one holds it the entry is both present and
		 * unreplaceable. Withdrawing it anywhere would break that and leave this answering
		 * for a toolset the agent cannot reach. What holding it does not settle is whether
		 * its tools are offered to the agent, so that is what gets asked.
		 */
		bool CanFetchToolCallResults() const;

		/**
		 * Attach to the toolset that lets the agent manage its own running calls, which is
		 * shared with every other application on the same registry and registered with it
		 * on behalf of the first.
		 *
		 * Separate from construction because the toolset holds a weak pointer back here,
		 * which does not exist until this is owned by a shared reference. Does nothing when
		 * already attached.
		 */
		AIASSISTANT_API void RegisterToolCallToolset();
		static AIASSISTANT_API void AddToolCallToolsetToHashMapping(UE::ToolsetRegistry::FToolHashMapping& Mapping);

	public:
		// This *must* be constructed using MakeShared.
		virtual AIASSISTANT_API ~FWebApplication();

		// Fires once when this WebApplication is being destroyed.
		FSimpleMulticastDelegate OnShutdown;

		// Disable move and delete.
		FWebApplication(const FWebApplication&) = delete;
		FWebApplication& operator=(const FWebApplication&) = delete;
		FWebApplication(FWebApplication&&) = delete;
		FWebApplication& operator=(FWebApplication&&) = delete;

		using FOnConversationUpdated =
			TMulticastDelegate<void(FWebApplication&, const FConversationUpdateEvent&)>;

		// Fires on the game thread for each conversation update event received from the
		// frontend (e.g. Started, MessagesUpdated, Complete, Stopped). Mirrors the JavaScript
		// onConversationUpdate callback. Bind and unbind on the game thread.
		FOnConversationUpdated OnConversationUpdated;

		using FOnNotificationCounts =
			TMulticastDelegate<void(FWebApplication&, int32 /*UnreadCount*/, int32 /*AttentionCount*/)>;

		// Fires on the game thread when the frontend reports how many conversations have a
		// response the user has not seen and how many are waiting on the user. Mirrors the
		// JavaScript onNotificationCounts callback. Bind and unbind on the game thread.
		FOnNotificationCounts OnNotificationCounts;

		/**
		 * Tell the frontend whether the host application is the active one. The frontend counts
		 * a response that finishes while it is not as unseen. Remembered and sent again once the
		 * page has loaded, so it can be called before then. Call on the game thread.
		 *
		 * @param bActive Whether the host application is the active one.
		 */
		AIASSISTANT_API void SetHostActive(bool bActive);

		// Create a new conversation with no creation options.
		AIASSISTANT_API TFuture<TValueOrError<void, FString>> CreateConversation();

		// Create a new conversation. SystemPrompt / DevOptionsJson, when non-empty,
		// are applied to the new conversation. The returned future resolves when the
		// frontend's createConversation call completes; it does not carry the new
		// conversation's id, which can be learned from OnConversationUpdated.
		virtual AIASSISTANT_API TFuture<TValueOrError<void, FString>> CreateConversation(
			const FString& SystemPrompt,
			const FString& DevOptionsJson);

		// Select an existing conversation after the frontend is ready.
		AIASSISTANT_API TFuture<TValueOrError<void, FString>> SelectConversation(
			const FConversationId& ConversationId);

		// Retrieve the conversation with the given ID as a parsed FConversation.
		// If ConversationId is unset, the active conversation is used.
		// Options select a part of the conversation. The default returns every message.
		virtual AIASSISTANT_API TFuture<TValueOrError<FConversation, FString>> GetConversation(
			const TOptional<FConversationId>& ConversationId = TOptional<FConversationId>(),
			const FGetConversationOptions& Options = FGetConversationOptions());

		// Add a user message to the existing conversation.
		// Returned future resolves with the canonical conversation ID the message was added to.
		virtual AIASSISTANT_API TFuture<TValueOrError<FConversationId, FString>> AddUserMessageToConversation(
			FAddMessageToConversationOptions&& Options);

		// Add pending files modified by tool calls to the conversation.
		AIASSISTANT_API void UpdatePendingFileList(FUpdatePendingFileListOptions&& Options);

		// Send dropped assets to the frontend. Returns false without dispatching if the application is not loaded.
		AIASSISTANT_API bool DispatchAssetsDropped(TArrayView<const FAssistantAssetRef> Assets);

		/**
		 * Sends the paths of dropped files to the frontend, which adds a reference to each file to the prompt.
		 *
		 * @param FilePaths Absolute paths of the dropped files.
		 * @return False, without sending, if the application is not loaded.
		 */
		AIASSISTANT_API bool DispatchFilesDropped(TArrayView<const FString> FilePaths);

		// Should be called before navigation to a new webpage occurs.
		AIASSISTANT_API void OnBeforeNavigation(const FString& Url, const FWebNavigationRequest& Request);

		// Handles a completed page load. bIsAssistantPage permits web API setup for a page under main_url.
		// bAllowAgentProcessBridge controls agent host creation. Each bridge call also checks the current page.
		AIASSISTANT_API void OnPageLoadComplete(bool bAllowAgentProcessBridge = true, bool bIsAssistantPage = true);

		// Notify the application that a page load error occurred.
		AIASSISTANT_API void OnPageLoadError();

		// Get the load state of the application.
		// If the application enters ELoadState::Error a new instance of this object must be
		// created to use the application.
		AIASSISTANT_API ELoadState GetLoadState() const;

		// Whether the loaded page has an agent selector, so it can switch between the assistant
		// service and agents without a reload. Call on the game thread.
		AIASSISTANT_API bool SupportsAgentSelection() const;

		/**
		 * Whether this application still owes the page a tool result: a dispatched tool is still
		 * running, including a stopped or backgrounded one, or a tool response posted to the page
		 * has not been delivered or failed yet. Releasing the application loses those results.
		 * Call on the game thread.
		 *
		 * @return True while any tool result is outstanding.
		 */
		AIASSISTANT_API bool HasUndeliveredToolResults() const;

		// Send the page the agents it can switch between, with the one this application runs
		// selected. Does nothing unless the page has an agent selector. Call on the game thread.
		AIASSISTANT_API void UpdateAvailableAgents();

		/**
		 * Switch the loaded page between the assistant service and an agent without reloading it.
		 * Call on the game thread, before UpdateAvailableAgents tells the page.
		 *
		 * @param BridgeConfig The configuration whose agent the page runs, or null for the service.
		 * @param CreateAgentProcessHost Creates a host for BridgeConfig. Used when no host exists.
		 *        An existing host closes its channels and runs BridgeConfig's agent instead.
		 *        Without a configuration, the host is destroyed, which closes its channels and
		 *        leaves the page object answering nothing.
		 * @param bBindCurrentPage Whether the loaded page may use agents, which only pages inside
		 *        main_url may. When false, no host is created until such a page loads.
		 */
		AIASSISTANT_API void SwitchAgentProcessHost(
			TSharedPtr<const FConfig> BridgeConfig,
			TFunction<TUniquePtr<FAgentProcessHost>()> CreateAgentProcessHost,
			bool bBindCurrentPage = true);

		friend class FAIAssistantWebApplicationAccessor;

	private:
		FWebApplication(TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory, const FString& DevOptionsRawJson = FString());
		FWebApplication(TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory, const FString& DevOptionsRawJson, FWebHostServices HostServices);
		static TSharedPtr<FWebApplication> Create(TFunction<TSharedPtr<FWebApi>()>&& WebApiFactory, const FString& DevOptionsRawJson, FWebHostServices HostServices);
		TUniquePtr<FAgentEnvironment> GetAgentEnvironment(bool bUseUefnMode);
		void ScheduleAgentEnvironmentUpdate(const TCHAR* Reason);
		static TFunction<TSharedPtr<FWebApi>()> CreateWebApiFactory(IWebJavaScriptExecutor& JavaScriptExecutor, IWebJavaScriptDelegateBinder& JavaScriptDelegateBinder, FSimpleMulticastDelegate& UnbindDelegate);
		// Create a factory for agent process hosts, starting real child processes. Every host attaches to the browser
		// window's one page object, which AgentProcessDelegateOwner binds when the first host is made.
		static TFunction<TUniquePtr<FAgentProcessHost>()> CreateAgentProcessHostFactory(IWebJavaScriptExecutor& JavaScriptExecutor, FAgentProcessDelegateOwner& AgentProcessDelegateOwner, const FConfig& Config, FSimpleMulticastDelegate& UnbindDelegate, TFunction<TOptional<FString>()> FindEditorMcpServers);
		friend class ::SAIAssistantWebBrowser;
		friend class FSpyWebApplication;

		// Handle language / culture changed notification.
		void OnCultureChanged();

		// Update the agent environment exposed to the assistant.
		void TryUpdateAgentEnvironment(bool bUseUefnMode, bool bForce = false);

		// Check a result for an error, logging the error if one is present, setting the load state
		// to error and returning true. Returns false if the result does not have an error.
		template<typename ValueType>
		bool HandleErrorResult(const FString& HandlerContext, const TValueOrError<ValueType, FString>& Result);

		// Ensure state that needs to lazily initialized is initialized.
		void EnsureInitialized();

		// Register for conversation updates. Called when IsLoaded() becomes true.
		void RegisterForConversationUpdates();

		// The host's sign-in, or null while the host has no sign-in of its own.
		IHostSignIn* GetHostSignIn() const;

		// Whether the host can attach an access token to the page's requests: it has a sign-in of
		// its own and a token provider.
		bool HasHostAccessToken() const;

		// Send the host's sign-in state to the frontend and make sure the frontend can ask the
		// host to sign in. Does nothing when the host does not own the user's sign-in.
		// While the host is signed in and holds no access token, the state is sent once the host
		// has answered a request for one.
		void UpdateHostSignIn();

		// Send the host's sign-in state as it is now. See UpdateHostSignIn().
		void SendHostSignInState();

		// Register for sign-in requests from the frontend, unless registered or registering.
		void RegisterForHostSignInRequests();

		// Handle a sign-in request from the frontend.
		void OnHostSignInRequest();

		// Register OnRequest for an optional page callback through Register, an FWebApi member, and keep its handle in
		// Handle. An answer that arrives after the page was replaced is ignored, so it cannot take the handle the new
		// page's registration needs. A page without the callback only logs UnavailableWarning.
		template<typename RegisterType, typename RequestType>
		void RegisterOptionalPageCallback(
			FWebApi& WebApi, RegisterType Register, void (FWebApplication::*OnRequest)(const RequestType&),
			TOptional<TTuple<FString, FString>> FWebApplication::*Handle, const TCHAR* UnavailableWarning);

		// The agent the host runs, or unset while the page runs the assistant service.
		TOptional<FExternalAgentLaunch> GetRunningAgent() const;

		// Create the agent host when a page that may use agents has loaded, the application has a
		// factory and no host exists yet.
		void UpdateAgentProcessBinding(bool bAllowAgentProcessBridge);

		// Get / create the web API.
		TSharedPtr<FWebApi> EnsureWebApi();

		// Ensure the web API is initialized and get a reference to it if possible.
		// Returns true if the function was executed, false if the web API was not available.
		//
		// NOTE: The provided reference to the web API is only valid within the current stack
		// frame. If the web API needs to be accessed later (e.g in a future continuation) it
		// should be requested again using this method.
		bool WithWebApi(TFunction<void(FWebApi&)>&& UsingWebApi);

		/**
		 * Invoke UsingWebApi with the WebApi when available; otherwise resolve Promise with a
		 * shutdown error. This wraps the common pattern of returning a TFuture-backed result
		 * that must fail cleanly when the application is not loaded.
		 * @param Promise Promise to fail with a shutdown error if the WebApi is unavailable.
		 * @param UsingWebApi Callable invoked with the WebApi reference if available.
		 */
		template<typename T>
		void WithWebApiOrFailPromise(
			const TSharedRef<TPromise<TValueOrError<T, FString>>>& Promise,
			TFunction<void(FWebApi&)>&& UsingWebApi);

		// Error message used when an operation fails because the web API is unavailable.
		static const FString WebApplicationShutDownMessage;

		// Error message used when a queued operation on the selected conversation did not run
		// because a new conversation replaced it (distinct from having been shut down).
		static const FString WebApplicationSupersededMessage;

		// Error message used when an operation fails because the application has not
		// finished loading (distinct from having been shut down).
		static const FString WebApplicationNotLoadedMessage;

		// Use the web API when the conversation is ready.
		// IMPORTANT: See caveats in WithWebApi() documentation.
		// NOTE: It's possible that UsingWebApi is never called if ConversationReadyExecutor's
		// queue is flushed.
		// ConversationId names the conversation the call acts on; unset means the selected
		// conversation, and the call is then dropped when a new conversation starts first.
		void WithWebApiWhenConversationReady(
			const TOptional<FConversationId>& ConversationId,
			TFunction<void(FWebApi&)>&& UsingWebApi);

		// Reset the conversation state.
		void ResetConversationState();

		// Resets load/conversation state without tearing down the WebApi.
		void ResetPageState();

		/**
		 * Stop listening for toolset registry changes. The subscription is removed only when
		 * CurrentRegistry is the registry it was added to: at editor exit the module owning the
		 * registry can shut down, destroying it, before this application is destroyed.
		 *
		 * @param CurrentRegistry The registry a lookup returns now, or null if there is none.
		 */
		void UnsubscribeFromToolsetRegistry(UE::ToolsetRegistry::FToolsetRegistry* CurrentRegistry);

		// Whether the assistant application has been loaded.
		bool IsLoaded() const;

		// Whether a page has finished loading and not failed since: every state but NotLoaded and
		// Error.
		bool HasPageLoaded() const;

		// Moves the load state to NewLoadState when the lifecycle allows the move, and returns
		// whether it did. A refused move is logged and leaves the state as it was.
		bool SetLoadState(ELoadState NewLoadState);
		static bool IsLegalLoadTransition(ELoadState From, ELoadState To);

	protected:
		AIASSISTANT_API FWebApplication();

		// Reset the application state.
		AIASSISTANT_API void ResetState(const TOptional<ELoadState>&& NewLoadState = TOptional<ELoadState>());

		/**
		 * Find the toolset registry. This is virtual to allow overriding in tests; the
		 * destructor calls this base version.
		 *
		 * @return The host-supplied registry if there is one, else the ToolsetRegistry module's;
		 *         null when there is no host registry and that module is not loaded or has shut
		 *         down.
		 */
		virtual AIASSISTANT_API UE::ToolsetRegistry::FToolsetRegistry* FindToolsetRegistry();

		/**
		 * Get the toolset registry, which must exist.
		 *
		 * @return The registry returned by FindToolsetRegistry().
		 */
		AIASSISTANT_API UE::ToolsetRegistry::FToolsetRegistry& GetToolsetRegistry();

		// Handle updates to the conversation.
		AIASSISTANT_API TFuture<TValueOrError<void, FString>> OnConversationUpdate(const FConversationId& ConversationId);

		/**
		 * Handle pending file decision (accept/reject) from the user.
		 *
		 * @param Options Conversation decided and whether the user accepted its changes.
		 * @return What the staging backend did with the decision; applied, with nothing to
		 *         report, when there is no staging backend.
		 */
		AIASSISTANT_API FPendingFileDecisionResult OnPendingFileDecision(
			const FOnPendingFileDecisionOptions& Options);

		// Handle an asset-open request from the frontend.
		AIASSISTANT_API void OnAssetOpen(const FString& AssetPath);

		// Handle a folder-open request from the frontend.
		AIASSISTANT_API void OnFolderOpen(const FString& FolderPath);

		// Handle an asset-locate request from the frontend.
		AIASSISTANT_API void OnAssetLocate(const FString& AssetPath);

		// Handle a file-open request from the frontend.
		AIASSISTANT_API void OnFileOpen(const FString& FilePath);

		// Handle a request from the frontend for the details of assets it shows as chips.
		AIASSISTANT_API void OnAssetInfoRequest(const TArray<FString>& AssetPaths);

		// Handle the user picking an agent in the frontend's selector.
		AIASSISTANT_API void OnAgentSelect(const FString& AgentId);

		// Handle the frontend asking for a settings section.
		AIASSISTANT_API void OnOpenSettings(const FOpenSettingsRequest& Request);

		// Handle the frontend asking to open a file in the user's code editor.
		AIASSISTANT_API void OnOpenInCodeEditor(const FOpenInCodeEditorRequest& Request);

		// Handle the frontend asking for a pop-up. Its confirm button reaches only the page that asked.
		AIASSISTANT_API void OnShowNotification(const FShowNotificationRequest& Request);

		// Handle stop generating notification from the frontend.
		AIASSISTANT_API void OnStopGenerating(const FConversationId& ConversationId);

		// Check whether a conversation has been cancelled by the user.
		AIASSISTANT_API bool IsConversationCancelled(const FString& ConversationId) const;

		// Process a message from the conversation.
		virtual AIASSISTANT_API bool ProcessMessage(const FMessage& Message, const FString& ConversationId);

		// Extract all tool call IDs from their responses in a set of messages and store
		// them in ProcessedToolCallIds.
		AIASSISTANT_API void TrackToolResponses(const TArray<FMessage>& Messages);

		// Whether a tool is still running with no scheduler record for its call, which is the
		// state a page reset leaves the call in.
		bool HasToolCallWithoutSchedulerRecord() const;

		/**
		 * Execute one tool call and post its response to the conversation.
		 *
		 * @param ToolCall The call to run. One with no id is rejected, because a call that
		 *        cannot be named cannot be answered.
		 * @param ConversationId The conversation the response is posted to.
		 * @param CancellationToken Polled by the tool to stop early. A null token - the
		 *        default - runs the call uncancellable, which is what a caller with no
		 *        scheduler record to signal should pass.
		 * @return Settles when the call is answered, which for a backgrounded call is
		 *         before its tool finishes.
		 */
		virtual AIASSISTANT_API TFuture<TValueOrError<void, FString>> ProcessToolCallContent(
			const FToolCallContent& ToolCall,
			const FString& ConversationId,
			UE::ToolsetRegistry::FToolCancellationToken CancellationToken = {});

		// Answer a tool call that outlasted its blocking window of BlockingWindowSeconds. The
		// tool keeps running.
		void OnToolCallBackgrounded(
			const FString& ToolName, const FString& ToolCallId, const FString& ConversationId,
			float BlockingWindowSeconds);

		// Ask a tool call that outlasted its time limit to stop, and mark it so the report that
		// follows keeps its changes. Runs just before OnToolCallSettled reports the limit.
		// RunToken identifies the run that reached the limit, so a later dispatch of the same
		// call is not the one stopped.
		void OnToolCallTimeLimitReached(
			const FString& ToolName,
			const FString& ToolCallId,
			const UE::ToolsetRegistry::FToolCancellationToken& RunToken);

		// Report a finished tool call: its staging attribution, and either the answer or,
		// when the call was already answered as backgrounded, the outcome as context.
		void OnToolCallSettled(
			TUniquePtr<IToolCallScope> Scope,
			const FString& ToolName,
			const FString& ToolCallId,
			const FString& ConversationId,
			const TValueOrError<FString, FString>& ToolResult,
			bool bWasBackgrounded);

		// Post a tool's response to its conversation, counted in HasUndeliveredToolResults until
		// the delivery settles.
		TFuture<TValueOrError<FConversationId, FString>> PostToolResponse(
			FAddMessageToConversationOptions&& Options);

		// IToolCallSink.
		virtual AIASSISTANT_API void Dispatch(FToolCallRecord Record) override;
		virtual AIASSISTANT_API void Answer(FToolCallRecord Record) override;
		virtual AIASSISTANT_API void ReportOutcome(FToolCallRecord Record) override;
		virtual AIASSISTANT_API EToolAccessMode GetToolAccessMode(
			const FString& ToolName) override;

	private:
		// Handles deferring adding messages until a conversation is ready.
		TUniquePtr<FConversationReadyExecutor> ConversationReadyExecutor;
		// Used to construct the web API.
		const TFunction<TSharedPtr<FWebApi>()> CreateWebApi;
		// Raw JSON string for dev options passed to the agent environment.
		FString DevOptionsRawJson;
		// Read from the EnableToolCallBackgrounding dev option at construction. When on, a
		// tool call still in flight when its blocking window expires is answered as still
		// running and the message's remaining calls proceed.
		bool bEnableToolCallBackgrounding = DefaultEnableToolCallBackgrounding;
		// Read from the ToolCallBlockingWindowSeconds dev option at construction. Unused
		// while bEnableToolCallBackgrounding is false, and for a tool call that sets a finite
		// FToolCallContent::BlockingWindowMs.
		float ToolCallBlockingWindowSeconds = DefaultToolCallBlockingWindowSeconds;
		// Read from the ToolCallTimeLimitSeconds dev option at construction. Applies whether
		// or not backgrounding is on; zero means no limit.
		float ToolCallTimeLimitSeconds = DefaultToolCallTimeLimitSeconds;
		FWebHostServices HostServices;
		UE::FMutex InitializationMutex;
		// Subscription to a cvar that controls the mode of the assistant.
		TUniquePtr<FUefnModeSubscription> UefnModeSubscription;
		// Subscription to a cvar that carries the id of the host's open project.
		TUniquePtr<FProjectIdSubscription> ProjectIdSubscription;
		// Reference to the host's sign-in change notification delegate.
		UE::ToolsetRegistry::FDelegateHandleRaii HostSignInChangedHandle;
		// Registrations that rebuild the environment when the host's analytics context
		// changes. Unset until EnsureInitialized subscribes.
		TOptional<TArray<UE::ToolsetRegistry::FDelegateHandleRaii>> AnalyticsContextSubscriptions;
		// Reference to a culture change notification delegate.
		UE::ToolsetRegistry::FDelegateHandleRaii CultureChangeDelegateHandle;

		// Handle for conversation update registration.
		TOptional<TTuple<FString, FString>> OnConversationUpdateHandle;
		// Handle for notification counts registration.
		TOptional<TTuple<FString, FString>> OnNotificationCountsHandle;
		// Whether the host last said it is the active application. Unset until it says.
		TOptional<bool> HostActive;
		// Handle for pending file decision registration.
		TOptional<TTuple<FString, FString>> OnPendingFileDecisionHandle;
		// Handle for asset-open callback registration.
		TOptional<TTuple<FString, FString>> OnAssetOpenHandle;
		// Handle for host sign-in request callback registration.
		TOptional<TTuple<FString, FString>> OnHostSignInRequestHandle;
		// Whether a host sign-in request registration is in flight. Unlike the registrations
		// above, this one is attempted on every host sign-in change, not once per page.
		bool bRegisteringForHostSignInRequests = false;
		// Identifies the latest host sign-in request registration. A page reset changes it, so a
		// result that arrives from an earlier page, while the next page registers, is dropped.
		uint32 HostSignInRequestRegistrationId = 0;
		// Handle for folder-open callback registration.
		TOptional<TTuple<FString, FString>> OnFolderOpenHandle;
		// Handle for asset-locate callback registration.
		TOptional<TTuple<FString, FString>> OnAssetLocateHandle;
		// Handle for file-open callback registration.
		TOptional<TTuple<FString, FString>> OnFileOpenHandle;
		// Handle for asset-details callback registration.
		TOptional<TTuple<FString, FString>> OnAssetInfoRequestHandle;
		// Registrations that send asset details again when the host's answer may have changed. Held while the page
		// asks for asset details.
		TArray<UE::ToolsetRegistry::FDelegateHandleRaii> AssetInfoChangeSubscriptions;

		// Handle for agent-select callback registration. Set only while the page has an agent
		// selector, which is what lets an agent change switch the page in place.
		TOptional<TTuple<FString, FString>> OnAgentSelectHandle;
		// Handle for open-settings callback registration.
		TOptional<TTuple<FString, FString>> OnOpenSettingsHandle;
		// Handle for open-in-code-editor callback registration.
		TOptional<TTuple<FString, FString>> OnOpenInCodeEditorHandle;
		// Handle for show-notification callback registration.
		TOptional<TTuple<FString, FString>> OnShowNotificationHandle;
		// The set of message IDs that have been processed previously.
		TSet<FMessageId> ProcessedMessageIds;
		// Set of tool call IDs that have been processed.
		TSet<FString> ProcessedToolCallIds;
		// How a dispatched call was answered before its tool settled, if it was. The conversation
		// takes one response per call, so the tool's own result is not posted after either.
		enum class EEarlyToolCallAnswer : uint8
		{
			None,
			// Its blocking window expired, so it was answered as backgrounded and its tool reports
			// for itself.
			Window,
			// A stop answered it as aborted while its tool kept running. The tool's result is kept
			// for GetResult, and lost only when nothing is offered that could read it back.
			Stop,
		};
		// What this application remembers of a dispatched call, beyond the scheduler's record. A
		// tool outlives the page that started it, so this deliberately survives a page reset,
		// which drains that record: after one, this is the only thing left that knows whose call
		// an id was, whether it was answered already and whether a stop asked for it. The
		// ToolCalls tools answer only for their caller's conversation, so an id they cannot place
		// is one they must refuse. An entry is added when its call is dispatched and removed when
		// its tool settles or its dispatch finishes with no early answer, so one answered early
		// whose tool never settles stays.
		struct FDispatchedToolCall
		{
			FString ConversationId;
			EEarlyToolCallAnswer EarlyAnswer = EEarlyToolCallAnswer::None;
			// Whether the agent asked to stop it through ToolCalls.Cancel or CancelAll. A stopped
			// call keeps the tool's partial changes, however long the tool takes to notice.
			bool bAgentStopped = false;
			// Whether it outlasted its time limit. Kept like a stop: the tool may still be
			// running and editing, so rolling its changes back here would race it.
			bool bReachedTimeLimit = false;
		};
		TMap<FString, FDispatchedToolCall> DispatchedToolCalls;
		// The source behind each token Dispatch handed a run, keyed by that token, so the time
		// limit can ask the very run it timed to stop. Kept apart from DispatchedToolCalls, whose
		// record for a call is shared by every run of it and taken out when any of them settles,
		// which after a page reload can be a newer run than the one still out. Weak, so an entry
		// lasts while its run or the scheduler still holds the source; Dispatch prunes the rest.
		TMap<const UE::Tasks::FCancellationToken*, TWeakPtr<UE::Tasks::FCancellationToken>>
			RunCancellationSources;
		// Tool responses posted through PostToolResponse whose delivery has not settled. Atomic
		// because nothing guarantees which thread a delivery settles on.
		std::atomic<int32> UndeliveredToolResponseCount = 0;
		// For each conversation, the number of SendBackgroundedOutcomes posts whose delivery
		// has not settled. This count is separate from UndeliveredToolResponseCount, because
		// the page acknowledges an ordinary tool response only when the next round starts, and
		// after a stop no round starts. Guarded by StateMutex.
		TMap<FString, int32> UndeliveredOutcomeCounts;
		// The toolset answering for this application's calls, shared with every other
		// application on the same registry. Held so this one can detach from it; once the
		// last application has, the toolset reads as invalid and the registry stops offering
		// it. It stays registered through all of that - CanFetchToolCallResults above and
		// the handover of kept results in AttachShared both depend on nothing withdrawing it.
		TSharedPtr<FToolCallToolset> ToolCallToolset;
		// True only while ResetPageState drains the scheduler. Drain forces every unfinished
		// call to Canceled, the state a user's stop also produces, so this is what keeps a
		// navigation from being reported to the agent as a stop.
		bool bDrainingForPageReset = false;
		// Owns every in-flight tool call. Game thread only, so it is not guarded.
		FToolCallScheduler ToolCallScheduler{this};
		// Set of conversation IDs that the user has cancelled via "Stop Generating".
		// Guarded by StateMutex.
		TSet<FString> CancelledConversationIds;
		// The current ID of each conversation a lookup by an earlier ID returned, keyed by
		// that earlier ID, so a stop by the earlier ID also reaches the current one.
		// Guarded by StateMutex.
		TMap<FString, FString> CurrentConversationIdsByEarlierId;

		// Guards:
		// * MaybeWebApi
		// * bAgentEnvironmentIsUefn
		// * bRequestedAgentEnvironmentIsUefn
		// * bAgentEnvironmentHasHostAccessToken
		// * bLoadedPageIsAssistantPage
		// * LoadState
		// * PageStateGeneration
		// * CancelledConversationIds
		// * CurrentConversationIdsByEarlierId
		// * UndeliveredOutcomeCounts
		mutable UE::FRecursiveMutex StateMutex;

		// Interface for the assistant web application.
		TSharedPtr<FWebApi> MaybeWebApi;

		// Current agent environment mode if set.
		TOptional<bool> bAgentEnvironmentIsUefn;
		// Requested agent environment mode.
		bool bRequestedAgentEnvironmentIsUefn = false;
		// The host access token capability in the last agent environment sent to the page.
		bool bAgentEnvironmentHasHostAccessToken = false;

		// Whether the loaded page is under main_url. Valid while HasPageLoaded() is true.
		bool bLoadedPageIsAssistantPage = false;
		// State of the application. Written only by SetLoadState, which checks the transition.
		ELoadState LoadState = ELoadState::NotLoaded;
		// Advances with each page state reset, so a check that started before it is not taken for the current page.
		uint32 PageStateGeneration = 0;

		// Subscription to toolset registry changes.
		FDelegateHandle OnToolsetRegisteredCallbackHandle;
		// The registry the subscription was added to. It may have been destroyed since: the
		// pointer is only compared, and is dereferenced only after the current lookup returns
		// the same pointer.
		UE::ToolsetRegistry::FToolsetRegistry* SubscribedToolsetRegistry = nullptr;
		FTSTicker::FDelegateHandle AgentEnvironmentUpdateTickerHandle;

		// Registration and sending an environment each advance the generation.
		// Only the matching generation's completion can release waiting messages.
		std::atomic<uint32> AgentEnvironmentUpdateGeneration = 0;

		// Owns all staging orchestration: per-conversation change tracking, tool-call
		// entry, and accept/revert handling. The concrete backend (sandbox or source
		// control) is chosen in EnsureInitialized() from the dev options.
		TSharedPtr<IAgentStagingBackend> StagingBackend;

		// Retain the host across page loads. OnBeforeNavigation() closes the previous page's
		// channels. Null while the page runs the assistant service. The browser calls
		// OnPageLoadComplete(), OnBeforeNavigation() and SwitchAgentProcessHost() on the game
		// thread, where the host runs, so neither mutex guards this member.
		TUniquePtr<FAgentProcessHost> AgentProcessHost;
	};
}
