// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_EDITOR

#include "Containers/Ticker.h"
#include "StatusBarSubsystem.h"
#include "Textures/SlateIcon.h"
#include "ToolMenuSection.h"
#include "TraceDataRelayTransport.h"
#include "TraceSessionsManager.h"
#include "RecordingControls.generated.h"

#define UE_API TRACEBASEDDEBUGGERSANALYSIS_API

struct FMessageAddress;

namespace UE::TraceBasedDebuggers
{
struct FStartRecordingCommandMessage;
struct FRemoteSessionsManager;
struct FSessionInfo;

DECLARE_DELEGATE_OneParam(FOnSessionEvent, const TSharedPtr<FSessionInfo>&)

UENUM()
enum class ELiveConnectionAttemptResult
{
	Success,
	Failed,
	Canceled
};

/** Toolbar integration options for FRecordingControls. */
struct FRecordingControlsConfig
{
	/** Options menu shown by the combo button. NAME_None hides the button. */
	FName OptionsMenuName = NAME_None;

	/** Show a "Start Recording" text label next to the record icon. */
	bool bHasRecordingLabel = true;

	/** Insert position of the "RecordingControls" section within the host toolbar. */
	FToolMenuInsert SectionInsertPosition = FToolMenuInsert();

	/** Icon used by the target-session combo button. TAttribute so consumers can return a different brush based on state (e.g. swap to a "multi-session available" variant). Default leaves the entry icon-less. */
	TAttribute<FSlateIcon> TargetSessionIcon;
};

struct FRecordingControls : TSharedFromThis<FRecordingControls>
{
	/** Parent menu plugins can extend to add entries to all debugger options menus. */
	UE_API static const FName BaseRecordingOptionsMenuName;

	UE_API FRecordingControls(const FName InStatusBarId
		, const TSharedRef<FRemoteSessionsManager>& InRemoteSessionManager
		, const FGuid& InDebuggerId
		, const FLogCategoryBase& InLogCategory);

	UE_API virtual ~FRecordingControls();

	UE_API void Initialize();

	/**
	 * Unbinds manager delegates and cancels in-flight connection attempts (stopping targets and closing editor-side sessions).
	 * Also runs from FRemoteSessionsManager::OnPreShutdown() during FCoreDelegates::OnEnginePreExit while the owner is still alive.
	 * Call from the owner or derived destructor so virtual stop/close overrides run before base destruction.
	 */
	UE_API void Deinitialize();
	UE_API void AddToMenu(FName ExistingMenu);

	/** Return the details about the currently selected session */
	UE_API TSharedPtr<FSessionInfo> GetCurrentSessionInfo() const;

	/** Delegate executed when recording got started in a given session */
	FOnSessionEvent OnRecordingStarted;

	/** Delegate executed when recording got stopped in a given session */
	FOnSessionEvent OnRecordingStopped;

	/** Delegate executed when a given session got selected */
	FOnSessionEvent OnSessionSelected;

protected:

	virtual void AddToMenuInternal(FToolMenuSection& InSection)
	{
	}

	virtual void OnGenerateTargetSessionSelectorInternal(FMenuBuilder& InMenuBuilder)
	{
	}

	/** Override to opt in to the options combo button and toolbar-style entries. Defaults keep the widget path. */
	virtual FRecordingControlsConfig GetControlsConfig() const
	{
		return {};
	}

	UE_API virtual TSharedRef<SWidget> GenerateTargetSessionSelector();
	UE_API TSharedRef<SWidget> GenerateTargetSessionDropdown();

	/** Number of sessions that would appear in the dropdown (post-filter). One when only the Local Editor is present; more when remote / standalone / device sessions have been discovered. */
	UE_API int32 GetVisibleSessionCount() const;

	virtual FString GetSaveDirPath() const = 0;

	UE_API virtual int32 GetMaxConnectionRetriesInternal() const;
	UE_API ETraceTransportMode GetTransportMode(EBuildTargetType InBuildTarget) const;
	UE_API virtual ETraceTransportMode GetTransportModeOverrideForTargetTypeInternal(EBuildTargetType InBuildTarget) const;

	/**
	 * Resolves the transport mode to use for a live recording in the provided session.
	 * Starts from the configured per-target-type mode and reconciles it against the transport capabilities the target advertised,
	 * falling back to any mode both sides can honor.
	 * Targets that never advertised capabilities keep the configured mode.
	 * @return The transport mode to use, or Invalid when the target cannot record for this debugger
	 */
	UE_API ETraceTransportMode ResolveTransportModeForSession(const TSharedRef<FSessionInfo>& InSessionInfo) const;

	/**
	 * Computes the transport modes usable for a live recording in the provided session: the modes the target advertised
	 * intersected with the modes this editor can actually drive.
	 * Unlike ResolveTransportModeForSession this performs no logging,
	 * so it is safe to call every frame (e.g., to drive the record button enabled state).
	 * @return The usable capability set, or an unset optional when the target never advertised capabilities (legacy behavior)
	 */
	UE_API TOptional<ETraceTransportCapabilities> GetUsableTransportModesForSession(const TSharedRef<FSessionInfo>& InSessionInfo) const;

	virtual bool ConnectToLiveSession_RelayInternal(const FGuid& InSessionId) = 0;
	virtual bool ConnectToLiveSession_DirectInternal(const FGuid& InSessionId) = 0;

	/**
	 * Derived classes must override this method to provide the specific message type required to start recording
	 * That type must inherit from FStartRecordingCommandMessage.
	 * Once message is ready to be sent the RecordingControls base class will call SendStartRecordingCommandInternal
	 * so the type can be de-referenced to call the templated function SendCommand of the sessions manager.
	 * e.g.,
	 *    TNotNull<TUniquePtr<FStartRecordingCommandMessage>> FMyRecordingControls::BuildStartRecordingParamsInternal()
	 *    {
	 *        return MakeUnique<FMyStartRecordingCommandMessage>();
	 *    }
	 *    
	 *    void FMyRecordingControls::SendStartRecordingCommandInternal(const FMessageAddress& InAddress, TUniquePtr<FStartRecordingCommandMessage> InStartRecordingCommand)
	 *    {
	 *        if (const TSharedPtr<FRemoteSessionsManager> SessionsManager = RemoteSessionManagerWeakPtr.Pin())
	 *        {
	 *            const FMyStartRecordingCommandMessage* StartRecordingCommand = static_cast<FMyStartRecordingCommandMessage*>(InStartRecordingCommand.Get());
	 *            SessionsManager->SendCommand(InAddress, *StartRecordingCommand);
	 *        }
	 *    }
	 * @see SendStartRecordingCommandInternal
	 */
	[[nodiscard]] virtual TNotNull<TUniquePtr<FStartRecordingCommandMessage>> BuildStartRecordingParamsInternal() = 0;

	virtual void SendStartRecordingCommandInternal(const FMessageAddress& InAddress, TUniquePtr<FStartRecordingCommandMessage> InStartRecordingCommand) = 0;

	virtual void SendStopRecordingCommandInternal(const FMessageAddress& InAddress) = 0;

	UE_API virtual bool IsRecordingAvailableForSessionInternal(const TSharedRef<FSessionInfo>& InSessionInfo) const;

	/**
	 * @return Whether a given session info should be excluded from the list exposed to the user
	 */
	UE_API virtual bool ShouldFilterOutSessionInternal(const TSharedRef<FSessionInfo>& InSessionInfo) const;

	/**
	 * @return Whether the state change command was issued (see SetSessionRecordingState)
	 */
	virtual bool OnToggleRecordingStateInternal(const TSharedRef<FSessionInfo>& InSessionInfo) = 0;
	virtual void CloseSessionByRemoteSessionIDInternal(const FGuid& InSessionId) = 0;

	virtual const FTraceSessionDescriptor& GetCurrentSessionDescriptorInternal() = 0;

	UE_API void SelectTargetSession(FGuid SessionId);

	/**
	 * Toggles the recording state of the provided session.
	 * @return Whether the state change command was issued (see SetSessionRecordingState)
	 */
	UE_API bool ToggleRecordingState(const TSharedPtr<FSessionInfo>& InSessionInfo);
	FReply ToggleRecordingState()
	{
		ToggleRecordingState(GetCurrentSessionInfo());
		return FReply::Handled();
	}

	/**
	 * @return Whether the state change command was issued (see SetSessionRecordingState)
	 */
	UE_API bool ToggleSingleSessionRecordingState(const TSharedRef<FSessionInfo>& InSessionInfo);

	/**
	 * Requests a recording state change for the provided session.
	 * @return Whether the state change command was issued to the session.
	 * A true result does not guarantee the recording started; asynchronous connection attempts can still fail after the command is sent.
	 */
	UE_API bool SetSessionRecordingState(bool bIsRecording, const TSharedRef<FSessionInfo>& SessionInfoRef);
	UE_API bool IsRecording() const;
	UE_API bool IsRecordingPossibleForSession(const TSharedPtr<FSessionInfo>& InSessionInfo) const;

	/** @return Whether a live connection attempt is still running for the session, or for any inner session of a multi-session wrapper */
	UE_API bool HasConnectionAttemptInFlight(const FSessionInfo& InSessionInfo) const;
	bool IsRecordingToggleButtonEnabled() const
	{
		return IsRecordingPossibleForSession(GetCurrentSessionInfo());
	}

	UE_API FSlateIcon GetIconForSession(FGuid SessionId) const;

	const TWeakPtr<FRemoteSessionsManager> RemoteSessionManagerWeakPtr;
#if WITH_TRACE_BASED_DEBUGGERS
	TWeakPtr<IDataRelayTransport> TraceRelayTransportInstanceWeakPtr;
#endif
	const FSlateBrush* StartRecordingBrush = nullptr;
	const FSlateBrush* StopRecordingBrush = nullptr;
	const FSlateBrush* StatusBarRecordingBrush = nullptr;
	FSlateIcon RecordingSessionIcon;

	const FLogCategoryBase& LogCategory;
	FGuid DebuggerGuid;

private:

	/**
	 * Callback invoked when an in-flight connection attempt is abandoned or fails.
	 * The FRecordingControls* parameter may be nullptr when invoked after Owner expires or during base-only destructor teardown.
	 */
	using FConnectionAttemptOwnerCallback = TFunction<void(FRecordingControls*)>;

	struct FAsyncConnectionAttemptTask : public TSharedFromThis<FAsyncConnectionAttemptTask>
	{
		explicit FAsyncConnectionAttemptTask(const FGuid InSessionID
			, const FLogCategoryBase& LogCategory
			, const TFunction<bool()>& InRecordingStartAttemptCallback
			, const FConnectionAttemptOwnerCallback& InRecordingFailedCallback
			, const FConnectionAttemptOwnerCallback& InRecordingAbandonedCallback
			, const TWeakPtr<FRecordingControls>& RequestOwner
		)
			: RecordingStartAttemptCallback(InRecordingStartAttemptCallback),
			RecordingFailedCallback(InRecordingFailedCallback),
			RecordingAbandonedCallback(InRecordingAbandonedCallback),
			Owner(RequestOwner),
			SessionID(InSessionID),
			LogCategory(LogCategory)
		{
		}

		~FAsyncConnectionAttemptTask();

		enum class EState : uint8
		{
			NotStarted,
			InProgress,
			Success,
			Canceled,
			Failed
		};

		/** Drops the attempt: the abandoned callback stops the target, then the failure callback closes the editor-side session it opened */
		void Cancel();

		/** Synchronous teardown path used by Deinitialize(); passes InLiveOwner directly when AsWeak() has already expired in a derived destructor. */
		void CancelForDeinitialize(FRecordingControls* InLiveOwner);

		/**
		 * Drops the attempt without touching the target or the editor-side session, which a newer attempt for the same session now owns.
		 * Backstop only: the recording controls reject a start while an attempt is in flight, so a second attempt should never reach this.
		 */
		void Supersede();

		void Start(int32 InMaxRetriesAttempts, float InIntervalBetweenAttemptsSeconds);
		void ScheduleRetry();
		void HandleSuccess();
		void HandleFailure();

	private:

		bool CanExecute() const;

		void Execute();
		void CancelInternal(bool bNotifyAbandoned, FRecordingControls* InLiveOwner);
		void NotifyAbandoned(FRecordingControls* InLiveOwner);

		TFunction<bool()> RecordingStartAttemptCallback;
		TSharedPtr<SNotificationItem> ProgressNotification;
		const FConnectionAttemptOwnerCallback RecordingFailedCallback;
		const FConnectionAttemptOwnerCallback RecordingAbandonedCallback;
		FTSTicker::FDelegateHandle RetryDelegateHandle;
		TWeakPtr<FRecordingControls> Owner;
		FGuid SessionID;
		const FLogCategoryBase& LogCategory;
		int32 RemainingRetries = 10;
		float IntervalBetweenAttemptsSeconds = 1.0f;
		EState State = EState::NotStarted;
	};


	TSharedRef<SWidget> GenerateToggleRecordingStateButton(const FText& StartRecordingTooltip);
	FText GetRecordButtonTooltipText(const FText& InStartRecordingTooltip) const;
	TSharedRef<SWidget> GenerateRecordingTimeTextBlock();

	EVisibility GetRecordingTimeTextBlockVisibility() const;

	TSharedPtr<FSessionInfo> GetSessionInfo(FGuid Id) const;

	void HandleRemoteSessionsUpdated();

	const FSlateBrush* GetRecordOrStopButton() const;

	void HandleRecordingStop(const TSharedPtr<FSessionInfo>& InSessionInfo);
	void HandleRecordingStart(const TSharedPtr<FSessionInfo>& InSessionInfo);

	/**
	 * Polls InRecordingStartAttemptCallback until it succeeds or the retries run out.
	 * When the attempt is abandoned after the start command went out (retries exhausted or user cancel), InRecordingAbandonedCallback runs first,
	 * then InRecordingFailedCallback cleans up the editor side.
	 */
	void ExecuteAsyncConnectionAttemptTaskWithRetry(FGuid SessionID
		, int32 RemainingRetries
		, const TFunction<bool()>& InRecordingStartAttemptCallback
		, const FConnectionAttemptOwnerCallback& InRecordingFailedCallback
		, const FConnectionAttemptOwnerCallback& InRecordingAbandonedCallback);

	void DeinitializeInternal(bool bAllowVirtualCallbacks);

	static EVisibility IsRecordingToggleButtonVisible();

	FText GetRecordingTimeText() const;

	static TSharedPtr<SNotificationItem> PushConnectionAttemptNotification(const FNotificationInfo& InNotificationInfo);
	static void UpdateConnectionAttemptNotification(const TSharedPtr<SNotificationItem>& InNotification, int32 AttemptsRemaining);
	void CancelInFlightConnectionAttempt(const TSharedPtr<FSessionInfo>& SessionInfo);

	FText GetCurrentSelectedSessionName() const;

	FGuid CurrentSelectedSessionId = FGuid();

	FDelegateHandle RecordingStartedHandle;
	FDelegateHandle RecordingStoppedHandle;

	FCurveSequence RecordingAnimation;

	TMap<FGuid, TSharedPtr<FAsyncConnectionAttemptTask>> InFlightAsyncConnectionRequests;

	const FName StatusBarID;

	FStatusBarMessageHandle RecordingMessageHandle;
	FStatusBarMessageHandle RecordingPathMessageHandle;
	FStatusBarMessageHandle LiveSessionEndedMessageHandle;

	float IntervalBetweenAutoplayConnectionAttemptsSeconds = 1.0f;

	bool bInitialized = false;

	bool bRecordingButtonHovered = false;

	static constexpr int32 DefaultNumberOfConnectionRetries = 3;
};

} // UE::TraceBasedDebuggers

#undef UE_API

#endif // WITH_EDITOR