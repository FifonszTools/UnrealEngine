// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Widgets/RecordingControls.h"

namespace UE::TraceBasedDebuggers
{
	struct FRecordingStatusMessage;
}

namespace UE::RewindDebugger
{

struct FDebuggerRecordingControls : TraceBasedDebuggers::FRecordingControls
{
	FDebuggerRecordingControls(const FName& InStatusBarId
		, const TSharedRef<TraceBasedDebuggers::FRemoteSessionsManager>& InRemoteSessionManager
		, const FGuid& InDebuggerId
		, const FLogCategoryBase& InLogCategory);

	virtual ~FDebuggerRecordingControls() override;

	using FRecordingControls::IsRecording;
	bool IsRecordingLocalSession() const;

	/** @return Whether this debugger is currently recording the session identified by InSessionId (local or remote) */
	virtual bool IsRecordingSession(const FGuid& InSessionId) const;

	/**
	 * Whether a recording of the local session can start now, with the same checks as the toolbar button.
	 * False while a start request is still connecting, since the controls ignore a second start until it reports back,
	 * and while another debugger or editor instance records the session, since a start would replace that recording.
	 */
	bool CanStartRecordingLocalSession() const;

	/** Returns the transport refusal for an otherwise available local recording start. */
	FText GetUnsupportedRecordingTransportReason() const;

	/** @return Whether a start request for the local session is still connecting, before its recording state arrives. */
	bool IsStartingRecordingLocalSession() const;

	/** @return Whether a remote session has a start request that is still connecting. */
	virtual bool IsStartingRecordingRemoteSession() const;

	void HandleLocalRecordingStartFailed(const FText& FailureReason);
	void HandleLocalRecordingStopped();

	/**
	 * @return Whether a session's last recording state names a recording that another debugger, or another editor instance, requested.
	 * @param LastState The session's last known recording state.
	 * @param InDebuggerId The debugger that asks.
	 * @param InInstanceId The editor instance that asks.
	 */
	static bool IsRecordedByOther(const TraceBasedDebuggers::FRecordingStatusMessage& LastState, const FGuid& InDebuggerId, const FGuid& InInstanceId);

	/**
	 * Starts recording in the local session and makes it the selected session.
	 * @return Whether the start command was issued.
	 * A true result does not guarantee the recording started; asynchronous connection attempts can still fail after the command is sent.
	 */
	bool StartRecordingLocalSession();

	void StopRecordingLocalSession();

protected:
	virtual TSharedPtr<TraceBasedDebuggers::FSessionInfo> GetLocalSessionInfo() const;

	void TrackLocalDirectStart(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& Session);

	virtual TraceBasedDebuggers::FRecordingControlsConfig GetControlsConfig() const override;
	virtual TSharedRef<SWidget> GenerateTargetSessionSelector() override;
	virtual void AddToMenuInternal(FToolMenuSection& InSection) override;
	virtual FString GetSaveDirPath() const override;

	virtual UE::TraceBasedDebuggers::ETraceTransportMode GetTransportModeOverrideForTargetTypeInternal(EBuildTargetType InBuildTarget) const override;
	virtual bool ConnectToLiveSession_RelayInternal(const FGuid& InSessionId) override;
	virtual bool ConnectToLiveSession_DirectInternal(const FGuid& InSessionId) override;
	virtual bool IsRecordingAvailableForSessionInternal(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& InSessionInfo) const override;
	virtual bool ShouldFilterOutSessionInternal(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& InSessionInfo) const override;

	virtual TNotNull<TUniquePtr<TraceBasedDebuggers::FStartRecordingCommandMessage>> BuildStartRecordingParamsInternal() override;
	virtual void SendStartRecordingCommandInternal(const FMessageAddress& InAddress, TUniquePtr<TraceBasedDebuggers::FStartRecordingCommandMessage> InStartRecordingCommand) override;
	virtual void SendStopRecordingCommandInternal(const FMessageAddress& InAddress) override;

	virtual bool OnToggleRecordingStateInternal(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& InSessionInfo) override;
	virtual void CloseSessionByRemoteSessionIDInternal(const FGuid& InSessionId) override;
	virtual const TraceBasedDebuggers::FTraceSessionDescriptor& GetCurrentSessionDescriptorInternal() override;
	
	static const FName RecordingOptionsMenuName;

private:
	bool CanAttemptRecordingLocalSession(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& Session) const;
	bool HasUsableRecordingTransport(const TSharedRef<TraceBasedDebuggers::FSessionInfo>& Session) const;

	mutable TWeakPtr<TraceBasedDebuggers::FSessionInfo> PendingLocalDirectSession;
	// The shared Direct retry can finish on details from the previous connection.
	FGuid PreviousLocalDirectTraceGuid;
};

}
