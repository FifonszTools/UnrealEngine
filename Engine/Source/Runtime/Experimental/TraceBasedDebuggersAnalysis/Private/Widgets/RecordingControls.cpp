// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_EDITOR

#include "Widgets/RecordingControls.h"
#include "Editor.h"
#include "Framework/MultiBox/MultiBoxBuilder.h"
#include "Framework/SlateDelegates.h"
#include "RemoteSessionsManager.h"
#include "SEnumCombo.h"
#include "SessionInfo.h"
#include "SocketSubsystem.h"
#include "ToolMenuEntry.h"
#include "ToolMenus.h"
#include "ToolMenuSection.h"
#include "TraceSessionsManager.h"
#include "Styling/ToolBarStyle.h"
#include "Widgets/Images/SImage.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SComboButton.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Widgets/Text/STextBlock.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(RecordingControls)

#define LOCTEXT_NAMESPACE "RecordingControls"
namespace UE::TraceBasedDebuggers
{

namespace Private
{

void CompleteConnectionAttemptNotification(const TSharedPtr<SNotificationItem>& InNotification, const ELiveConnectionAttemptResult Result)
{
	if (!InNotification)
	{
		return;
	}

	switch (Result)
	{
	case ELiveConnectionAttemptResult::Success:
	{
		InNotification->SetText(LOCTEXT("SessionConnectionSuccess", "Connected!"));
		InNotification->SetSubText(FText::GetEmpty());
		InNotification->SetCompletionState(SNotificationItem::ECompletionState::CS_Success);
		break;
	}
	case ELiveConnectionAttemptResult::Canceled:
	{
		InNotification->SetText(LOCTEXT("SessionConnectionCanceledText", "Connection Attempt Canceled"));
		InNotification->SetCompletionState(SNotificationItem::ECompletionState::CS_None);
		break;
	}
	case ELiveConnectionAttemptResult::Failed:
	{
		InNotification->SetText(LOCTEXT("SessionConnectionFailedText", "Failed to connect"));
		InNotification->SetSubText(LOCTEXT("SessionConnectionFailedSubText", "See the logs for more details..."));
		InNotification->SetCompletionState(SNotificationItem::ECompletionState::CS_Fail);
		break;
	}
	default:
	{
		InNotification->SetText(LOCTEXT("SessionConnectionUnknownText", "Something went wrong..."));
		InNotification->SetSubText(LOCTEXT("SessionConnectionUnknownTextSubText", "See the logs for more details..."));
		InNotification->SetCompletionState(SNotificationItem::ECompletionState::CS_Fail);
		break;
	}
	}

	InNotification->ExpireAndFadeout();
}

} // namespace Private

const FName FRecordingControls::BaseRecordingOptionsMenuName = "TraceBasedDebuggers.RecordingOptions";

FRecordingControls::FRecordingControls(const FName InStatusBarId
	, const TSharedRef<FRemoteSessionsManager>& InRemoteSessionManager
	, const FGuid& InDebuggerId
	, const FLogCategoryBase& InLogCategory)
	: RemoteSessionManagerWeakPtr(InRemoteSessionManager)
	, LogCategory(InLogCategory)
	, DebuggerGuid(InDebuggerId)
	, StatusBarID(InStatusBarId)
{
	RecordingAnimation = FCurveSequence();
	RecordingAnimation.AddCurve(0.f, 1.5f, ECurveEaseFunction::Linear);

	CurrentSelectedSessionId = FRemoteSessionsManager::LocalEditorSessionID;
}

FRecordingControls::~FRecordingControls()
{
	// Derived overrides are destroyed here, so base teardown invokes NotifyAbandoned(nullptr) to reset ReadyState if an attempt is in flight.
	// Timers, notifications, and manager delegates are still cleaned up normally.
	DeinitializeInternal(/*bAllowVirtualCallbacks=*/false);
}

void FRecordingControls::Initialize()
{
	if (bInitialized)
	{
		return;
	}

	if (const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin())
	{
		RemoteSessionManager->OnSessionRecordingStarted().AddSP(this, &FRecordingControls::HandleRecordingStart);
		RemoteSessionManager->OnSessionRecordingStopped().AddSP(this, &FRecordingControls::HandleRecordingStop);
		RemoteSessionManager->OnSessionExpired().AddSP(this, &FRecordingControls::CancelInFlightConnectionAttempt);
		RemoteSessionManager->OnSessionsUpdated().AddSP(this, &FRecordingControls::HandleRemoteSessionsUpdated);
		RemoteSessionManager->OnPreShutdown().AddSP(this, &FRecordingControls::Deinitialize);
	}

	bInitialized = true;
}

void FRecordingControls::Deinitialize()
{
	DeinitializeInternal(/*bAllowVirtualCallbacks=*/true);
}

void FRecordingControls::DeinitializeInternal(const bool bAllowVirtualCallbacks)
{
	if (bInitialized)
	{
		if (const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin())
		{
			RemoteSessionManager->OnSessionRecordingStarted().RemoveAll(this);
			RemoteSessionManager->OnSessionRecordingStopped().RemoveAll(this);
			RemoteSessionManager->OnSessionExpired().RemoveAll(this);
			RemoteSessionManager->OnSessionsUpdated().RemoveAll(this);
			RemoteSessionManager->OnPreShutdown().RemoveAll(this);
		}

		bInitialized = false;
	}

	TMap<FGuid, TSharedPtr<FAsyncConnectionAttemptTask>> RequestsToCancel = MoveTemp(InFlightAsyncConnectionRequests);
	if (!bAllowVirtualCallbacks && !RequestsToCancel.IsEmpty())
	{
		UE_LOGF_REF(LogCategory, Warning,
			"[%s] Destroying FRecordingControls with %d in-flight connection attempt(s) without Deinitialize(); derived stop/close overrides cannot run from the base destructor.",
			__func__, RequestsToCancel.Num());
	}

	FRecordingControls* const LiveOwner = bAllowVirtualCallbacks ? this : nullptr;
	for (const TPair<FGuid, TSharedPtr<FAsyncConnectionAttemptTask>>& RequestPair : RequestsToCancel)
	{
		if (RequestPair.Value)
		{
			RequestPair.Value->CancelForDeinitialize(LiveOwner);
		}
	}
}

TSharedRef<SWidget> FRecordingControls::GenerateToggleRecordingStateButton(const FText& StartRecordingTooltip)
{
	TSharedRef<SImage> Animation = SNew(SImage)
		.Image_Raw(this, &FRecordingControls::GetRecordOrStopButton);

	Animation->SetColorAndOpacity(MakeAttributeSPLambda(Animation, [this, Animation]
		{
			if (IsRecording())
			{
				if (!RecordingAnimation.IsPlaying())
				{
					RecordingAnimation.Play(Animation, true);
				}

				const FLinearColor Color = bRecordingButtonHovered ? FLinearColor::Red : FLinearColor::White;
				return FSlateColor(bRecordingButtonHovered ? Color : Color.CopyWithNewOpacity(0.2f + 0.8f * RecordingAnimation.GetLerp()));
			}

			RecordingAnimation.Pause();
			return FSlateColor::UseSubduedForeground();
		}));

	// SBox constrains the icon to the toolbar style's IconSize so the overflow popup (HAlign_Fill menu row) cannot stretch it.
	const FToolBarStyle& SlimToolBarStyle = FAppStyle::Get().GetWidgetStyle<FToolBarStyle>("SlimToolBar");
	TSharedPtr<SWidget> ButtonContent = SNew(SBox)
		.WidthOverride(SlimToolBarStyle.IconSize.X)
		.HeightOverride(SlimToolBarStyle.IconSize.Y)
		.HAlign(HAlign_Center)
		.VAlign(VAlign_Center)
		[
			Animation
		];

	if (GetControlsConfig().bHasRecordingLabel)
	{
		ButtonContent = SNew(SHorizontalBox)
			
		+ SHorizontalBox::Slot()
		.Padding(FMargin(0, 0, 0, 0))
		.VAlign(VAlign_Center)
		.AutoWidth()
		[
			Animation
		]
			
		+ SHorizontalBox::Slot()
		.Padding(FMargin(4, 0, 0, 0))
		.VAlign(VAlign_Center)
		.AutoWidth()
		[
			SNew(STextBlock)
			.Visibility_Lambda([this]()
				{
					return IsRecording() ? EVisibility::Collapsed : EVisibility::Visible;
				})
			.TextStyle(FAppStyle::Get(), "SmallButtonText")
			.Text(LOCTEXT("StartRecordingButtonLabel", "Start Recording"))
		];
	}
	
	return SNew(SButton)
		.ButtonStyle(&FAppStyle::Get().GetWidgetStyle<FToolBarStyle>("SlimToolBar").ButtonStyle)
		.OnClicked(FOnClicked::CreateRaw(this, &FRecordingControls::ToggleRecordingState))
		.ForegroundColor(FSlateColor::UseForeground())
		.IsFocusable(false)
		.IsEnabled_Raw(this, &FRecordingControls::IsRecordingToggleButtonEnabled)
		.VAlign(VAlign_Center)
		.HAlign(HAlign_Center)
		.OnHovered_Lambda([this]() { bRecordingButtonHovered = true; })
		.OnUnhovered_Lambda([this]() { bRecordingButtonHovered = false; })
		.ToolTipText_Lambda([this, StartRecordingTooltip]()
			{
				return GetRecordButtonTooltipText(StartRecordingTooltip);
			})
		[
			ButtonContent.ToSharedRef()
		];
}

FText FRecordingControls::GetRecordButtonTooltipText(const FText& InStartRecordingTooltip) const
{
	if (IsRecording())
	{
		return LOCTEXT("StopRecordButtonInlineDesc", "Stop the current recording");
	}

	// Explain the greyed-out button when the selected target and this editor share no usable transport mode
	const TSharedPtr<FSessionInfo> CurrentSession = GetCurrentSessionInfo();
	if (CurrentSession.IsValid())
	{
		const TOptional<ETraceTransportCapabilities> UsableModes = GetUsableTransportModesForSession(CurrentSession.ToSharedRef());
		if (UsableModes.IsSet() && UsableModes.GetValue() == ETraceTransportCapabilities::None)
		{
			return LOCTEXT("RecordingNotSupportedByTargetTooltip", "The selected session's build does not support live recording with this debugger.");
		}
	}

	return InStartRecordingTooltip;
}

FText FRecordingControls::GetCurrentSelectedSessionName() const
{
	if (const TSharedPtr<FSessionInfo> CurrentSessionPtr = GetCurrentSessionInfo())
	{
		return FText::AsCultureInvariant(CurrentSessionPtr->SessionName);
	}

	static FText InvalidSessionName = LOCTEXT("InvalidSessionLabel", "Select a Session");

	return InvalidSessionName;
}

int32 FRecordingControls::GetVisibleSessionCount() const
{
	int32 Count = 0;
	if (const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin())
	{
		RemoteSessionManager->EnumerateActiveSessions([this, &Count](const TSharedRef<FSessionInfo>& InSessionInfoRef)
			{
				if (!EnumHasAnyFlags(InSessionInfoRef->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper)
					&& !ShouldFilterOutSessionInternal(InSessionInfoRef))
				{
					++Count;
				}
				return true;
			});
	}
	return Count;
}

TSharedRef<SWidget> FRecordingControls::GenerateTargetSessionSelector()
{
	// Returns content only - no SComboButton frame, no down arrow.
	// The host (InitComboButton in AddToMenu) wraps this widget in its own combo button frame with a single down arrow.
	return SNew(STextBlock)
		.Text_Raw(this, &FRecordingControls::GetCurrentSelectedSessionName)
		.TextStyle(&FAppStyle::Get().GetWidgetStyle<FTextBlockStyle>("NormalText"));
}

TSharedRef<SWidget> FRecordingControls::GenerateTargetSessionDropdown()
{
	using namespace UE::TraceBasedDebuggers;

	FMenuBuilder MenuBuilder(true, nullptr);

	MenuBuilder.BeginSection("RecordingWidgetTargets", LOCTEXT("RecordingTargetsMenu", "Available Targets"));
	{
		if (const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin())
		{
			// Every target entry is built here, so all of them show the selection state the same way
			auto AddSessionEntry = [this, &MenuBuilder, bIsRecording = IsRecording()](const TSharedRef<FSessionInfo>& InSessionInfoRef)
			{
				const FText SessionNameAsText = FText::AsCultureInvariant(InSessionInfoRef->SessionName);
				FUIAction Action(
					FExecuteAction::CreateSP(this, &FRecordingControls::SelectTargetSession, InSessionInfoRef->InstanceId),
					FCanExecuteAction(),
					FGetActionCheckState::CreateSPLambda(this, [this, InstanceId = InSessionInfoRef->InstanceId]()
					{
						return InstanceId == CurrentSelectedSessionId ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;
					}),
					EUIActionRepeatMode::RepeatDisabled
				);

				MenuBuilder.AddMenuEntry(
					SessionNameAsText,
					FText::Format(LOCTEXT("SingleTargetItemTooltip", "Select {0} session as current target"), SessionNameAsText),
					GetIconForSession(InSessionInfoRef->InstanceId),
					Action,
					NAME_None,
					bIsRecording ? EUserInterfaceActionType::Button : EUserInterfaceActionType::RadioButton
				);
			};

			// Always list the local editor session first if available, so it is easy to find and select
			const TSharedPtr<FSessionInfo> LocalEditorSession = RemoteSessionManager->GetSessionInfo(FRemoteSessionsManager::LocalEditorSessionID).Pin();
			if (LocalEditorSession
				&& !EnumHasAnyFlags(LocalEditorSession->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper)
				&& !ShouldFilterOutSessionInternal(LocalEditorSession.ToSharedRef()))
			{
				AddSessionEntry(LocalEditorSession.ToSharedRef());
			}

			RemoteSessionManager->EnumerateActiveSessions([this, &AddSessionEntry](const TSharedRef<FSessionInfo>& InSessionInfoRef)
				{
					if (EnumHasAnyFlags(InSessionInfoRef->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper))
					{
						return true;
					}

					// Skip the local editor session: it was already added first above
					if (InSessionInfoRef->InstanceId == FRemoteSessionsManager::LocalEditorSessionID)
					{
						return true;
					}

					// Allow derived classes to ignore some sessions
					if (ShouldFilterOutSessionInternal(InSessionInfoRef))
					{
						return true;
					}

					AddSessionEntry(InSessionInfoRef);
					return true;
				});
		}
	}

	MenuBuilder.EndSection();

	OnGenerateTargetSessionSelectorInternal(MenuBuilder);

	return MenuBuilder.MakeWidget();
}

TSharedRef<SWidget> FRecordingControls::GenerateRecordingTimeTextBlock()
{
	return SNew(SBox)
		.VAlign(VAlign_Center)
		.Visibility_Raw(this, &FRecordingControls::GetRecordingTimeTextBlockVisibility)
		.Padding(12.0f, 0.0f, 0.0f, 0.0f)
		[
			SNew(STextBlock)
			.TextStyle(FAppStyle::Get(), "SmallButtonText")
			.Text_Raw(this, &FRecordingControls::GetRecordingTimeText)
			.ColorAndOpacity(FColor::White)
		];
}

EVisibility FRecordingControls::GetRecordingTimeTextBlockVisibility() const
{
	using namespace UE::TraceBasedDebuggers;
	const TSharedPtr<FSessionInfo> SessionInfo = GetCurrentSessionInfo();
	const bool bIsVisible = SessionInfo && !EnumHasAnyFlags(SessionInfo->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper) && IsRecording();

	return bIsVisible ? EVisibility::Visible : EVisibility::Collapsed;
}

void FRecordingControls::SelectTargetSession(const FGuid SessionId)
{
	CurrentSelectedSessionId = SessionId;

	if (const TSharedPtr<FSessionInfo> SessionInfo = GetSessionInfo(SessionId))
	{
		OnSessionSelected.ExecuteIfBound(SessionInfo);
	}
}

FSlateIcon FRecordingControls::GetIconForSession(const FGuid SessionId) const
{
	if (const TSharedPtr<FSessionInfo> SessionInfo = GetSessionInfo(SessionId))
	{
		return SessionInfo->IsRecording(DebuggerGuid)
			? RecordingSessionIcon
			: FSlateIcon();
	}

	return FSlateIcon();
}

TSharedPtr<FSessionInfo> FRecordingControls::GetCurrentSessionInfo() const
{
	return GetSessionInfo(CurrentSelectedSessionId);
}

TSharedPtr<FSessionInfo> FRecordingControls::GetSessionInfo(const FGuid Id) const
{
	using namespace UE::TraceBasedDebuggers;
	const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin();
	TSharedPtr<FSessionInfo> SessionInfo = RemoteSessionManager ? RemoteSessionManager->GetSessionInfo(Id).Pin() : nullptr;

	return SessionInfo;
}

const FSlateBrush* FRecordingControls::GetRecordOrStopButton() const
{
	if (bRecordingButtonHovered && IsRecording())
	{
		return StopRecordingBrush;
	}

	return StartRecordingBrush;
}

void FRecordingControls::HandleRecordingStop(const TSharedPtr<FSessionInfo>& InSessionInfo)
{
	if (!InSessionInfo.IsValid()
		|| DebuggerGuid != InSessionInfo->LastKnownRecordingState.DebuggerId)
	{
		// Recording was stopped by another debugger, ignore it
		return;
	}

	if (UStatusBarSubsystem* StatusBarSubsystem = GEditor ? GEditor->GetEditorSubsystem<UStatusBarSubsystem>() : nullptr)
	{
		StatusBarSubsystem->PopStatusBarMessage(StatusBarID, RecordingMessageHandle);

		const FText LiveSessionEnded = LOCTEXT("RecordingSessionEndedMessage", "Recording session has ended");
		LiveSessionEndedMessageHandle = StatusBarSubsystem->PushStatusBarMessage(StatusBarID, LiveSessionEnded);
	}

	OnRecordingStopped.ExecuteIfBound(InSessionInfo);
}

void FRecordingControls::HandleRecordingStart(const TSharedPtr<FSessionInfo>& InSessionInfo)
{
	if (!InSessionInfo.IsValid()
		|| DebuggerGuid != InSessionInfo->LastKnownRecordingState.DebuggerId)
	{
		// Recording was started by another debugger, ignore it
		return;
	}

	UStatusBarSubsystem* StatusBarSubsystem = GEditor ? GEditor->GetEditorSubsystem<UStatusBarSubsystem>() : nullptr;
	if (!StatusBarSubsystem)
	{
		return;
	}

	if (RecordingPathMessageHandle.IsValid())
	{
		StatusBarSubsystem->PopStatusBarMessage(StatusBarID, RecordingPathMessageHandle);
		RecordingPathMessageHandle = FStatusBarMessageHandle();
	}

	if (LiveSessionEndedMessageHandle.IsValid())
	{
		StatusBarSubsystem->PopStatusBarMessage(StatusBarID, LiveSessionEndedMessageHandle);
		LiveSessionEndedMessageHandle = FStatusBarMessageHandle();
	}
	
	// Show user that we are recording (and for how long)
	{
		const TAttribute<FText> RecordingText = TAttribute<FText>::CreateLambda([WeakSessionInfo = InSessionInfo.ToWeakPtr()]()
		{
			const TSharedPtr<FSessionInfo> SessionInfo = WeakSessionInfo.Pin();
			if (!SessionInfo)
			{
				return FText::GetEmpty();
			}

			static const FNumberFormattingOptions SecondsFormat = FNumberFormattingOptions()
				.SetMinimumIntegralDigits(2)
				.SetMinimumFractionalDigits(1)
				.SetMaximumFractionalDigits(1)
				.SetUseGrouping(false);

			const float ElapsedTime = SessionInfo->LastKnownRecordingState.ElapsedTime;
			const int32 Minutes = FMath::FloorToInt(ElapsedTime) / 60;
			const float RemainingSecs = ElapsedTime - static_cast<float>(Minutes) * 60.f;
			return FText::Format(LOCTEXT("RecordingMessageWithDuration", "Recording {0}:{1}"), FText::AsNumber(Minutes), FText::AsNumber(RemainingSecs, &SecondsFormat));
		});

		const FSlateBrush* IconBrush = StatusBarRecordingBrush != nullptr ? StatusBarRecordingBrush : StartRecordingBrush;
		if (IconBrush != nullptr)
		{
			RecordingMessageHandle = StatusBarSubsystem->PushStatusBarMessage(
				StatusBarID, 
				RecordingText, 
				TAttribute<FText>(),
				TAttribute<const FSlateBrush*>(IconBrush),
				FSlateColor(FLinearColor(1.f, 0.f, 0.f, 1.f))
			);
		}
		else
		{
			RecordingMessageHandle = StatusBarSubsystem->PushStatusBarMessage(StatusBarID, RecordingText);
		}
	}
	
	OnRecordingStarted.ExecuteIfBound(InSessionInfo);
}

void FRecordingControls::ExecuteAsyncConnectionAttemptTaskWithRetry(
	FGuid SessionID
	, const int32 RemainingRetries
	, const TFunction<bool()>& InRecordingStartAttemptCallback
	, const FConnectionAttemptOwnerCallback& InRecordingFailedCallback
	, const FConnectionAttemptOwnerCallback& InRecordingAbandonedCallback)
{
	const TSharedPtr<FAsyncConnectionAttemptTask> ConnectionAttemptRequest = MakeShared<FAsyncConnectionAttemptTask>(
		SessionID
		, LogCategory
		, InRecordingStartAttemptCallback
		, InRecordingFailedCallback
		, InRecordingAbandonedCallback
		, StaticCastWeakPtr<FRecordingControls>(AsWeak()));

	ConnectionAttemptRequest->Start(RemainingRetries, IntervalBetweenAutoplayConnectionAttemptsSeconds);
}

void FRecordingControls::FAsyncConnectionAttemptTask::HandleSuccess()
{
	if (!CanExecute())
	{
		return;
	}

	const TSharedRef<FAsyncConnectionAttemptTask> Self = AsShared();
	State = EState::Success;

	if (const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin())
	{
		OwnerPtr->InFlightAsyncConnectionRequests.Remove(SessionID);
	}

	Private::CompleteConnectionAttemptNotification(ProgressNotification, ELiveConnectionAttemptResult::Success);
	ProgressNotification.Reset();
}

void FRecordingControls::FAsyncConnectionAttemptTask::HandleFailure()
{
	if (!CanExecute())
	{
		return;
	}

	const TSharedRef<FAsyncConnectionAttemptTask> Self = AsShared();
	State = EState::Failed;

	const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin();
	if (OwnerPtr)
	{
		OwnerPtr->InFlightAsyncConnectionRequests.Remove(SessionID);
	}

	NotifyAbandoned(OwnerPtr.Get());

	Private::CompleteConnectionAttemptNotification(ProgressNotification, ELiveConnectionAttemptResult::Failed);
	ProgressNotification.Reset();
}

bool FRecordingControls::FAsyncConnectionAttemptTask::CanExecute() const
{
	// The only two states where Execute() can be run are Not Started and InProgress
	// In Progress is allowed because we might need to execute again as part of the retry process
	return State == EState::NotStarted || State == EState::InProgress;
}

void FRecordingControls::CancelInFlightConnectionAttempt(const TSharedPtr<FSessionInfo>& SessionInfo)
{
	const FGuid SessionID = SessionInfo ? SessionInfo->InstanceId : FGuid{};
	if (const TSharedPtr<FAsyncConnectionAttemptTask>* ExistingRequestInFlightPtrPtr = InFlightAsyncConnectionRequests.Find(SessionID))
	{
		if (const TSharedPtr<FAsyncConnectionAttemptTask> ExistingRequestInFlightPtr = *ExistingRequestInFlightPtrPtr)
		{
			ExistingRequestInFlightPtr->Cancel();
		}
		else
		{
			UE_LOGF_REF(LogCategory, Verbose, "[%s] Attempted to cancel a connection of a Session that is no linger valid | Session ID [%ls].", __func__, *SessionID.ToString());
		}

		return;
	}

	UE_LOGF_REF(LogCategory, Verbose, "[%s] Session ID [%ls] not found.", __func__, *SessionID.ToString());
}

void FRecordingControls::HandleRemoteSessionsUpdated()
{
	using namespace UE::TraceBasedDebuggers;
	const TSharedPtr<FSessionInfo> CurrentSessionPtr = GetCurrentSessionInfo();
	if (!CurrentSessionPtr)
	{
		bool bValidSessionSelected = false;

		// if the session that is currently selected is not valid, try to find a valid session and select that as default target session
		if (const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin())
		{
			// Prefer the local editor session as the default target so it does not get displaced by remote instances
			const TSharedPtr<FSessionInfo> LocalEditorSession = RemoteSessionManager->GetSessionInfo(FRemoteSessionsManager::LocalEditorSessionID).Pin();
			if (LocalEditorSession
				&& !EnumHasAnyFlags(LocalEditorSession->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper)
				&& !ShouldFilterOutSessionInternal(LocalEditorSession.ToSharedRef()))
			{
				UE_LOGF_REF(LogCategory, Verbose, "[%s] Selecting local editor session as default target.", __func__);
				SelectTargetSession(FRemoteSessionsManager::LocalEditorSessionID);
				bValidSessionSelected = true;
			}

			if (!bValidSessionSelected)
			{
				// Fall back to the first valid session if the local editor is not available
				RemoteSessionManager->EnumerateActiveSessions([this, &bValidSessionSelected](const TSharedRef<FSessionInfo>& InSessionInfoRef)
					{
						if (EnumHasAnyFlags(InSessionInfoRef->GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper))
						{
							return true;
						}

						// Allow derived classes to ignore some sessions
						if (ShouldFilterOutSessionInternal(InSessionInfoRef))
						{
							return true;
						}

						UE_LOGF_REF(LogCategory, Verbose, "[%s] Selecting first valid session [%ls: %ls].", __func__, *InSessionInfoRef->SessionName, LexToString(InSessionInfoRef->BuildTargetType));
						SelectTargetSession(InSessionInfoRef->InstanceId);
						bValidSessionSelected = true;

						// Stop the iteration
						return false;
					});
			}
		}

		if (!bValidSessionSelected)
		{
			SelectTargetSession(FRemoteSessionsManager::InvalidSessionGUID);
		}
	}
}

FRecordingControls::FAsyncConnectionAttemptTask::~FAsyncConnectionAttemptTask()
{
	if (RetryDelegateHandle.IsValid())
	{
		FTSTicker::RemoveTicker(RetryDelegateHandle);
		RetryDelegateHandle = FTSTicker::FDelegateHandle();
	}
}

void FRecordingControls::FAsyncConnectionAttemptTask::Cancel()
{
	constexpr bool bNotifyAbandoned = true;
	const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin();
	CancelInternal(bNotifyAbandoned, OwnerPtr.Get());
}

void FRecordingControls::FAsyncConnectionAttemptTask::CancelForDeinitialize(FRecordingControls* const InLiveOwner)
{
	constexpr bool bNotifyAbandoned = true;
	CancelInternal(bNotifyAbandoned, InLiveOwner);
}

void FRecordingControls::FAsyncConnectionAttemptTask::Supersede()
{
	// A newer attempt for the same session owns the target and the editor-side session, so neither callback runs.
	constexpr bool bNotifyAbandoned = false;
	const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin();
	CancelInternal(bNotifyAbandoned, OwnerPtr.Get());
}

void FRecordingControls::FAsyncConnectionAttemptTask::CancelInternal(const bool bNotifyAbandoned, FRecordingControls* const InLiveOwner)
{
	if (!CanExecute())
	{
		return;
	}

	const TSharedRef<FAsyncConnectionAttemptTask> Self = AsShared();
	State = EState::Canceled;

	if (RetryDelegateHandle.IsValid())
	{
		FTSTicker::RemoveTicker(RetryDelegateHandle);
		RetryDelegateHandle.Reset();
	}

	if (InLiveOwner)
	{
		InLiveOwner->InFlightAsyncConnectionRequests.Remove(SessionID);
	}

	if (bNotifyAbandoned)
	{
		NotifyAbandoned(InLiveOwner);
	}

	Private::CompleteConnectionAttemptNotification(ProgressNotification, ELiveConnectionAttemptResult::Canceled);
	ProgressNotification.Reset();
}

void FRecordingControls::FAsyncConnectionAttemptTask::NotifyAbandoned(FRecordingControls* const InLiveOwner)
{
	// The target was told to start, so it must be told to stop before the editor side forgets the session
	if (RecordingAbandonedCallback)
	{
		RecordingAbandonedCallback(InLiveOwner);
	}

	if (RecordingFailedCallback)
	{
		RecordingFailedCallback(InLiveOwner);
	}
}

void FRecordingControls::FAsyncConnectionAttemptTask::ScheduleRetry()
{
	if (!CanExecute())
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] This connection attempt is in an invalid state | Current State Value [%u]", __func__, EnumToUnderlyingType(State));
		return;
	}

	if (RetryDelegateHandle.IsValid())
	{
		UE_LOGF_REF(LogCategory, Warning, "[%s] Attempted to schedule a retry when there is one already scheduled", __func__);
		return;
	}

	if (RemainingRetries <= 0)
	{
		UE_LOGF_REF(LogCategory, Warning, "[%s] Failed to connect to live session | attempts exhausted...", __func__);
		HandleFailure();
		return;
	}

	RemainingRetries--;

	RetryDelegateHandle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateSPLambda(AsShared(), [this](float DeltaTime)
		{
			Execute();
			return false;
		}), IntervalBetweenAttemptsSeconds);
}

void FRecordingControls::FAsyncConnectionAttemptTask::Start(const int32 InMaxRetriesAttempts, const float InIntervalBetweenAttemptsSeconds)
{
	if (State != EState::NotStarted)
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] This connection attempt is already started or in an invalid state | Current State Value [%u]", __func__, EnumToUnderlyingType(State));
		return;
	}

	const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin();
	if (!OwnerPtr)
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] This connection attempt is does not have a valid owner | Cannot start attempt... ", __func__);
		return;
	}

	if (const TSharedPtr<FAsyncConnectionAttemptTask>* ExistingRequestInFlight = OwnerPtr->InFlightAsyncConnectionRequests.Find(SessionID))
	{
		UE_LOGF_REF(LogCategory, Warning, "[%s] There is a connection attempt in flight for this session. Superseding it | Session ID [%ls]", __func__, *SessionID.ToString());
		// Superseding removes the task from the map, which may hold its last reference
		const TSharedPtr<FAsyncConnectionAttemptTask> ExistingRequest = *ExistingRequestInFlight;
		ExistingRequest->Supersede();
	}

	OwnerPtr->InFlightAsyncConnectionRequests.Add(SessionID, AsShared());

	State = EState::InProgress;

	RemainingRetries = InMaxRetriesAttempts;
	IntervalBetweenAttemptsSeconds = InIntervalBetweenAttemptsSeconds;

	if (!ProgressNotification)
	{
		FNotificationInfo Info(LOCTEXT("ConnectingToSessionMessage", "Connecting Session ..."));
		Info.bFireAndForget = false;
		Info.FadeOutDuration = 3.0f;
		Info.ExpireDuration = 0.0f;
		Info.ButtonDetails.Add(FNotificationButtonInfo(LOCTEXT("CancelConnectionAttemptButton", "Cancel"), LOCTEXT("CancelConnectionAttemptButtonTip", "Cancels the active connection attempt."),
			FSimpleDelegate::CreateSP(AsShared(), &FAsyncConnectionAttemptTask::Cancel)));

		ProgressNotification = OwnerPtr->PushConnectionAttemptNotification(Info);
	}

	// We need to wait at least one tick before attempting to connect to give it time to the trace to be initialized, write to disk, and for the
	// session manager to hear back from a remote instance
	ScheduleRetry();
}

void FRecordingControls::FAsyncConnectionAttemptTask::Execute()
{
	if (RetryDelegateHandle.IsValid())
	{
		FTSTicker::RemoveTicker(RetryDelegateHandle);
		RetryDelegateHandle.Reset();
	}

	if (!CanExecute())
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] This connection attempt is in an invalid state | Current State Value [%u]", __func__, EnumToUnderlyingType(State));
		return;
	}

	if (!RecordingStartAttemptCallback)
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] Failed to connect to session | Invalid callback provided...", __func__);
		HandleFailure();
		return;
	}

	if (const TSharedPtr<FRecordingControls> OwnerPtr = Owner.Pin())
	{
		OwnerPtr->UpdateConnectionAttemptNotification(ProgressNotification, RemainingRetries);
	}

	// Debugger needs the trace session name to be able to load a live session. Although the session exist, the session name might not be written right away
	// Trace files don't really have metadata, it is all part of the same stream, so we need to wait until it is written which might take a few ticks.
	// Therefore, if it is not ready, try again a few times.
	if (!RecordingStartAttemptCallback())
	{
		UE_LOGF_REF(LogCategory, Verbose, "[%s] Failed to connect to live session | Attempting again in [%f]...", __func__, IntervalBetweenAttemptsSeconds);
		ScheduleRetry();
	}
	else
	{
		HandleSuccess();
	}
}

bool FRecordingControls::ToggleSingleSessionRecordingState(const TSharedRef<FSessionInfo>& InSessionInfo)
{
	return SetSessionRecordingState(!InSessionInfo->IsRecording(DebuggerGuid), InSessionInfo);
}

bool FRecordingControls::SetSessionRecordingState(const bool bIsRecording, const TSharedRef<FSessionInfo>& SessionInfoRef)
{
#if WITH_TRACE_BASED_DEBUGGERS
	using namespace UE::TraceBasedDebuggers;
	const TSharedPtr<FRemoteSessionsManager> RemoteSessionManager = RemoteSessionManagerWeakPtr.Pin();
	if (!RemoteSessionManager)
	{
		UE_LOGF_REF(LogCategory, Error, "[%s] Session Manager is not available", __func__);
		return false;
	}

	if (bIsRecording)
	{
		// The target rejects a start while it records for us, and the running attempt already owns the editor-side session
		if (HasConnectionAttemptInFlight(*SessionInfoRef))
		{
			UE_LOGF_REF(LogCategory, Log, "[%s] A connection attempt is already in flight for session [%ls] | ignoring the start request"
				, __func__, *SessionInfoRef->SessionName);
			return false;
		}

		const int32 RemainingRetries = GetMaxConnectionRetriesInternal();

		const ETraceTransportMode TransportMode = ResolveTransportModeForSession(SessionInfoRef);
		if (TransportMode == ETraceTransportMode::Invalid)
		{
			UE_LOGF_REF(LogCategory, Error, "[%s] Session [%ls] does not support any usable trace transport mode | no recording command issued"
				, __func__, *SessionInfoRef->SessionName);

			// Every other start failure surfaces a notification; without one the record button appears to do nothing
			FNotificationInfo Info(FText::FormatOrdered(LOCTEXT("NoUsableTransportModeText", "Failed to start recording {0}")
				, FText::AsCultureInvariant(SessionInfoRef->SessionName)));
			Info.SubText = LOCTEXT("NoUsableTransportModeSubText", "No live trace transport mode is supported by both this editor and the target. See the logs for details...");
			Info.ExpireDuration = 5.0f;
			if (const TSharedPtr<SNotificationItem> Notification = FSlateNotificationManager::Get().AddNotification(Info))
			{
				Notification->SetCompletionState(SNotificationItem::CS_Fail);
			}

			return false;
		}

		// Set the session in a busy state so the auto-expire policy for it is relaxed. Starting a recording might cause the remote instance to stall for a few seconds
		// if the map loaded is too complex
		SessionInfoRef->ReadyState = ERemoteSessionReadyState::Busy;

		const TWeakPtr<FSessionInfo> WeakSessionInfo = SessionInfoRef;

		auto RecordingAttemptFailedCallback =
			[SessionGUID = SessionInfoRef->InstanceId, WeakSessionInfo](FRecordingControls* const Controls)
			{
				if (const TSharedPtr<FSessionInfo> SessionInfoPtr = WeakSessionInfo.Pin())
				{
					SessionInfoPtr->ReadyState = ERemoteSessionReadyState::Ready;
				}

				if (Controls)
				{
					Controls->CloseSessionByRemoteSessionIDInternal(SessionGUID);
				}
			};

		// Once the start command is out, giving up on the attempt must also stop the target.
		auto StopTargetCallback =
			[TargetAddress = SessionInfoRef->Address](FRecordingControls* const Controls)
			{
				if (Controls)
				{
					Controls->SendStopRecordingCommandInternal(TargetAddress);
				}
			};

		TNotNull<TUniquePtr<FStartRecordingCommandMessage>> RecordingParams = BuildStartRecordingParamsInternal();
		RecordingParams->InstanceId = FApp::GetInstanceId();
		RecordingParams->RecordingMode = ERecordingMode::Live;
		RecordingParams->TransportMode = TransportMode;

		check(GLog);
		bool bOutCanBindAll = false;
		//TODO: Add a way to specify a local address in case we have multiple adapters?
		const TSharedRef<FInternetAddr> LocalIP = ISocketSubsystem::Get(PLATFORM_SOCKETSUBSYSTEM)->GetLocalHostAddr(*GLog, bOutCanBindAll);

		constexpr bool bAppendPort = false;
		RecordingParams->Target = LocalIP->ToString(bAppendPort);

		if (RecordingParams->TransportMode == ETraceTransportMode::Direct)
		{
			// Direct Tracing mode requires opening a trace session in the editor side first before starting the recording
			// so targets have something to connect to (Usually targets connect to a running trace server)
			if (!ConnectToLiveSession_DirectInternal(SessionInfoRef->InstanceId))
			{
				UE_LOGF_REF(LogCategory, Error, "[%s] Failed to connect to live session using direct trace mode", __func__);
				RecordingAttemptFailedCallback(this);
				return false;
			}

			// If we get here it means we have at least one valid session
			const FTraceSessionDescriptor& SessionDesc = GetCurrentSessionDescriptorInternal();
			RecordingParams->Target.Appendf(TEXT(":%u"), SessionDesc.SessionPort);

			SendStartRecordingCommandInternal(SessionInfoRef->Address, MoveTemp(RecordingParams));

			ExecuteAsyncConnectionAttemptTaskWithRetry(SessionInfoRef->InstanceId, RemainingRetries, [WeakSessionInfo]()
				{
					const TSharedPtr<FSessionInfo> SessionInfoPtr = WeakSessionInfo.Pin();
					if (!SessionInfoPtr)
					{
						return false;
					}

					// In Direct trace mode we if we get connection details from the remote instance, we can assume the connection succeeded.
					return SessionInfoPtr->GetTraceConnectionDetails().IsValid();

				}, RecordingAttemptFailedCallback, StopTargetCallback);

			return true;
		}
		else if (RecordingParams->TransportMode == ETraceTransportMode::Relay)
		{
			// Relay Tracing mode requires opening a trace session in the editor side first before starting the recording
			// so targets have something to connect to (Usually targets connect to a running trace server)
			if (!ConnectToLiveSession_RelayInternal(SessionInfoRef->InstanceId))
			{
				UE_LOGF_REF(LogCategory, Error, "[%s] Failed to connect to live session using relay trace mode", __func__);
				RecordingAttemptFailedCallback(this);
				return false;
			}

			SendStartRecordingCommandInternal(SessionInfoRef->Address, MoveTemp(RecordingParams));

			// Once the start recording command is issued, we can try to connect to the created session (if everything went well).
			// If it didn't go well, this will take care of update the UI to notify the user
			ExecuteAsyncConnectionAttemptTaskWithRetry(SessionInfoRef->InstanceId, RemainingRetries,
			[WeakSessionInfo, SessionInstanceId = SessionInfoRef->InstanceId, RelayTraceDataTransportInstance = TraceRelayTransportInstanceWeakPtr.Pin()]
				{
					const TSharedPtr<FSessionInfo> SessionInfoPtr = WeakSessionInfo.Pin();
					if (!SessionInfoPtr)
					{
						return false;
					}

					const FTraceConnectionDetails& RecordingSessionDetails = SessionInfoPtr->GetTraceConnectionDetails();

					// We didn't receive the connection details yet. Trying again later...
					if (!RecordingSessionDetails.IsValid())
					{
						return false;
					}

					// Check if there is a connection attempt in progress and its results
					const EConnectionAttemptResult ConnectionAttemptStatus = RelayTraceDataTransportInstance.IsValid()
						? RelayTraceDataTransportInstance->GetConnectionAttemptResult(SessionInstanceId)
						: EConnectionAttemptResult::Failed;

					switch (ConnectionAttemptStatus)
					{
					case EConnectionAttemptResult::InProgress:
					{
						// A connection attempt started, but we don't have the results yet. Trying again later...
						return false;
					}
					case EConnectionAttemptResult::NotStarted:
					{
						FRelayConnectionInfo ConnectionInfo;
						ConnectionInfo.Port = RecordingSessionDetails.Port;
						ConnectionInfo.Address = RecordingSessionDetails.TraceTarget;
						ConnectionInfo.CertificateAuthority = RecordingSessionDetails.CertAuth;
						EConnectionAttemptResult Result = RelayTraceDataTransportInstance.IsValid()
							? RelayTraceDataTransportInstance->ConnectToRelay(SessionInstanceId, ConnectionInfo)
							: EConnectionAttemptResult::Failed;

						return Result == EConnectionAttemptResult::Success;
					}
					case EConnectionAttemptResult::Success:
						// The current connection attempt succeeded, we can stop the async retry loop
						return true;
					case EConnectionAttemptResult::Failed:
					default:
						// There was a connection attempt, but it failed. Abandoning the retry attempt as they will not succeed
						return false;
					}
				}, RecordingAttemptFailedCallback, StopTargetCallback);

			return true;
		}

		UE_LOGF_REF(LogCategory, Error, "[%s] Unsupported transport mode, no recording command issued", __func__);
		RecordingAttemptFailedCallback(this);
		return false;
	}
	else
	{
		// A cancelled attempt stops the target through its abandoned callback, so only an established recording needs the explicit stop
		const bool bAttemptInFlight = HasConnectionAttemptInFlight(*SessionInfoRef);
		CancelInFlightConnectionAttempt(SessionInfoRef.ToSharedPtr());
		if (!bAttemptInFlight)
		{
			SendStopRecordingCommandInternal(SessionInfoRef->Address);
		}

		return true;
	}
#else
	return false;
#endif // WITH_TRACE_BASED_DEBUGGERS
}

bool FRecordingControls::HasConnectionAttemptInFlight(const FSessionInfo& InSessionInfo) const
{
	using namespace UE::TraceBasedDebuggers;
	if (!EnumHasAnyFlags(InSessionInfo.GetSessionTypeAttributes(), ERemoteSessionAttributes::IsMultiSessionWrapper))
	{
		return InFlightAsyncConnectionRequests.Contains(InSessionInfo.InstanceId);
	}

	bool bAnyAttemptInFlight = false;
	static_cast<const FMultiSessionInfo&>(InSessionInfo).EnumerateInnerSessions([this, &bAnyAttemptInFlight](const TSharedRef<FSessionInfo>& InInnerSessionRef)
		{
			bAnyAttemptInFlight = InFlightAsyncConnectionRequests.Contains(InInnerSessionRef->InstanceId);
			return !bAnyAttemptInFlight;
		});

	return bAnyAttemptInFlight;
}

bool FRecordingControls::ToggleRecordingState(const TSharedPtr<FSessionInfo>& InSessionInfo)
{
	using namespace UE::TraceBasedDebuggers;
	if (!InSessionInfo)
	{
		return false;
	}

	return OnToggleRecordingStateInternal(InSessionInfo.ToSharedRef());
}

bool FRecordingControls::IsRecordingPossibleForSession(const TSharedPtr<FSessionInfo>& InSessionInfo) const
{
	using namespace UE::TraceBasedDebuggers;
	if (CurrentSelectedSessionId == FRemoteSessionsManager::InvalidSessionGUID)
	{
		return false;
	}

	if (!InSessionInfo)
	{
		return false;
	}

	// The running attempt owns the session until it reports back
	if (HasConnectionAttemptInFlight(*InSessionInfo))
	{
		return false;
	}

	const FRecordingStatusMessage& LastState = InSessionInfo->LastKnownRecordingState;
	const bool bWasRecording = LastState.DebuggerId.IsValid() && LastState.RequesterId.IsValid();

	// Do not allow start/stop recording if a trace-based debuggers is already recording in the current session
	// AND it is not associated to the current debugger type (i.e., DebuggerId)
	// OR it was not requested by the current application instance (e.g., multiple editors trying to debug the same remote process)
	if (bWasRecording && (LastState.DebuggerId != DebuggerGuid || LastState.RequesterId != FApp::GetInstanceId()))
	{
		return false;
	}

	// A target with no usable transport mode can never start a new recording; grey the button rather than fail on click.
	// Do not apply this check while this debugger's own recording is already in progress:
	// advertised capabilities can change mid-recording, and stopping does not depend on them.
	if (!bWasRecording)
	{
		const TOptional<ETraceTransportCapabilities> UsableModes = GetUsableTransportModesForSession(InSessionInfo.ToSharedRef());
		if (UsableModes.IsSet() && UsableModes.GetValue() == ETraceTransportCapabilities::None)
		{
			return false;
		}
	}

	// Allow derived classes to deny
	if (!IsRecordingAvailableForSessionInternal(InSessionInfo.ToSharedRef()))
	{
		return false;
	}

	return true;
}

EVisibility FRecordingControls::IsRecordingToggleButtonVisible()
{
	return EVisibility::Visible;
}

void FRecordingControls::AddToMenu(const FName ExistingMenu)
{
	UToolMenu* ToolBar = UToolMenus::Get()->ExtendMenu(ExistingMenu);
	if (!ensure(ToolBar))
	{
		return;
	}

	// Register the shared parent options menu that plugins can extend to hook into all debuggers
	if (!UToolMenus::Get()->IsMenuRegistered(BaseRecordingOptionsMenuName))
	{
		UToolMenus::Get()->RegisterMenu(BaseRecordingOptionsMenuName);
	}

	const FRecordingControlsConfig Config = GetControlsConfig();
	const FText RecordTooltipFormat = LOCTEXT("RecordButtonDesc", "Starts a recording and analysis for the current session, saving it directly to '{0}'");
	FToolMenuSection& Section = ToolBar->FindOrAddSection("RecordingControls", FText::GetEmpty(), Config.SectionInsertPosition);

	if (!Config.OptionsMenuName.IsNone())
	{
		Section.AddDynamicEntry("RecordButton", FNewToolMenuSectionDelegate::CreateSPLambda(this, [RecordingControls = this, RecordTooltipFormat](FToolMenuSection& InSection)
			{
				const FText StartTooltip = FText::Format(RecordTooltipFormat, FText::FromString(RecordingControls->GetSaveDirPath()));

				FToolMenuEntry RecordEntry = FToolMenuEntry::InitToolBarButton(
					"StartRecording",
					FUIAction(
						FExecuteAction::CreateSPLambda(RecordingControls, [RecordingControls]()
						{
							RecordingControls->ToggleRecordingState(RecordingControls->GetCurrentSessionInfo());
						}),
						FCanExecuteAction::CreateSPLambda(RecordingControls, [RecordingControls]()
						{
							return RecordingControls->IsRecordingToggleButtonEnabled();
						})
					),
					// Label flips between action verbs ("Start Recording" / "Stop Recording") so the collapsed wrap-popup entry matches the recording state.
					// In the inline toolbar the label is hidden under SlimToolBar (no labels), but search/accessibility text uses this value.
					TAttribute<FText>::CreateSPLambda(RecordingControls, [RecordingControls]()
					{
						return RecordingControls->IsRecording()
							? LOCTEXT("StopRecordingLabel", "Stop Recording")
							: LOCTEXT("StartRecordingLabel", "Start Recording");
					}),
					TAttribute<FText>::CreateSPLambda(RecordingControls, [RecordingControls, StartTooltip]()
					{
						return RecordingControls->GetRecordButtonTooltipText(StartTooltip);
					}),
					TAttribute<FSlateIcon>::CreateSPLambda(RecordingControls, [RecordingControls]()
					{
						return RecordingControls->RecordingSessionIcon;
					})
				);

				// Custom ButtonContent so we still get the "stop" icon on hover.
				RecordEntry.MakeCustomWidget = FNewToolMenuCustomWidget::CreateSPLambda(RecordingControls, [RecordingControls](const FToolMenuContext& MenuContext, const FToolMenuCustomWidgetContext& WidgetContext) -> TSharedRef<SWidget>
					{
						TSharedRef<SImage> Animation = SNew(SImage);
						Animation->SetVisibility(EVisibility::Visible);

						// Switch to stop-brush on hover while recording.
						Animation->SetImage(MakeAttributeSPLambda(RecordingControls, [RecordingControls, Animation]() -> const FSlateBrush*
							{
								if (Animation->IsHovered() && RecordingControls->IsRecording())
								{
									return RecordingControls->StopRecordingBrush;
								}

								return RecordingControls->StartRecordingBrush;
							})
						);

						Animation->SetColorAndOpacity(MakeAttributeSPLambda(RecordingControls, [RecordingControls, Animation]
							{
								// Pulse record button (and adjust style when showing stop icon on hover)
								if (RecordingControls->IsRecording())
								{
									if (!RecordingControls->RecordingAnimation.IsPlaying())
									{
										RecordingControls->RecordingAnimation.Play(Animation, true);
									}

									const bool bHovered = Animation->IsHovered();
									const FLinearColor Color = bHovered ? FLinearColor::Red : FLinearColor::White;

									return FSlateColor(bHovered ? Color : Color.CopyWithNewOpacity(0.2f + 0.8f * RecordingControls->RecordingAnimation.GetLerp()));
								}

								// Stop playing pulsing when not recording.
								RecordingControls->RecordingAnimation.Pause();

								return FSlateColor::UseSubduedForeground();
							})
						);

						return Animation;
					});

				InSection.AddEntry(RecordEntry);
			})
		);
		
		Section.AddDynamicEntry("RecordingOptionsEntry", FNewToolMenuSectionDelegate::CreateSPLambda(this, [RecordingControls = this, Config](FToolMenuSection& InSection)
			{
				FToolMenuEntry OptionsEntry = FToolMenuEntry::InitComboButton(
					"RecordingOptions",
					FUIAction(),
					FOnGetContent::CreateLambda([Config]() -> TSharedRef<SWidget>
					{
						FToolMenuContext Context;
						return UToolMenus::Get()->GenerateWidget(Config.OptionsMenuName, Context);
					}),
					LOCTEXT("RecordingOptionsLabel", "Recording Options"),
					LOCTEXT("RecordingOptionsTooltip", "Recording options"),
					FSlateIcon(),
					true
				);
				
				InSection.AddEntry(OptionsEntry);
			})
		);
	}
	else
	{
		Section.AddDynamicEntry("RecordButton", FNewToolMenuSectionDelegate::CreateSPLambda(this, [RecordingControls = this, RecordTooltipFormat](FToolMenuSection& InSection)
			{
				// HeightOverride defeats SClippingHorizontalBox's Y=0 geometry override when the wrap button is active: matching the toolbar row height keeps the inner button centered.
				// Derived from the toolbar style so a style change automatically propagates.
				const FToolBarStyle& SlimToolBarStyle = FAppStyle::Get().GetWidgetStyle<FToolBarStyle>("SlimToolBar");
				const float ToolbarItemHeight = SlimToolBarStyle.IconSize.Y + SlimToolBarStyle.ButtonStyle.NormalPadding.Top + SlimToolBarStyle.ButtonStyle.NormalPadding.Bottom;
				const TSharedRef<SWidget> StartRecordingButton = SNew(SBox).Padding(SlimToolBarStyle.ButtonPadding).HeightOverride(ToolbarItemHeight).VAlign(VAlign_Center)
					[
						RecordingControls->GenerateToggleRecordingStateButton(
							FText::Format(RecordTooltipFormat, FText::FromString(RecordingControls->GetSaveDirPath()))
						)
					];

				// Label kept static here: this code path is taken when Config.OptionsMenuName is None (no options menu wired up - typically the simple ChaosVD/embedded path).
				// The button itself shows the record/stop icon animation, so the popup label only needs the action verb.
				InSection.AddEntry(FToolMenuEntry::InitWidget("StartRecording", StartRecordingButton, LOCTEXT("StartRecordingLabel", "Start Recording"), true, false));
			})
		);
	}

	// Session selector + remaining controls (always the same regardless of path)
	Section.AddDynamicEntry("Controls", FNewToolMenuSectionDelegate::CreateSPLambda(this, [RecordingControls = this, Config](FToolMenuSection& InSection)
		{
			FToolMenuEntry SessionsEntry = FToolMenuEntry::InitComboButton(
				"AvailableSessions",
				FUIAction(),
				FOnGetContent::CreateSPLambda(RecordingControls, [RecordingControls]() -> TSharedRef<SWidget>
				{
					return RecordingControls->GenerateTargetSessionDropdown();
				}),
				// Label becomes "Sessions ({Count})" when remote / standalone / device sessions are discovered.
				// {Count} is the total visible count including the Local Editor; surfaces in the wrap-popup menu entry and on hover via search/accessibility text.
				// Count == 0 is briefly reachable at startup before FRemoteSessionsManager receives the first FFullSessionInfoResponseMessage from its own process (the Local Editor session is registered asynchronously).
				// The always-plural "Sessions" label is intentionally generic so the brief race window does not show a misleading state.
				TAttribute<FText>::CreateSPLambda(RecordingControls, [RecordingControls]() -> FText
				{
					const int32 VisibleCount = RecordingControls->GetVisibleSessionCount();
					if (VisibleCount > 1)
					{
						return FText::Format(LOCTEXT("AvailableSessionsLabelWithCount", "Sessions ({0})"), FText::AsNumber(VisibleCount));
					}
					return LOCTEXT("AvailableSessionsLabel", "Sessions");
				}),
				// Tooltip gains an "{Count} additional sessions available" line when extras are discovered.
				TAttribute<FText>::CreateSPLambda(RecordingControls, [RecordingControls]() -> FText
				{
					const int32 AdditionalCount = FMath::Max(0, RecordingControls->GetVisibleSessionCount() - 1);
					FText TargetLine;
					if (const TSharedPtr<TraceBasedDebuggers::FSessionInfo> SessionInfo = RecordingControls->GetCurrentSessionInfo())
					{
						TargetLine = FText::Format(LOCTEXT("SessionSelectorCurrentTarget", "Target: {0}"), FText::AsCultureInvariant(SessionInfo->SessionName));
					}
					else
					{
						TargetLine = LOCTEXT("SessionSelectorNoTarget", "No target session selected\nOpen to select a session");
					}
					if (AdditionalCount > 0)
					{
						const FText AdditionalLine = FText::Format(
							LOCTEXT("SessionSelectorAdditionalAvailable", "{0} additional {0}|plural(one=session, other=sessions) available - click to select"),
							AdditionalCount);
						return FText::Format(LOCTEXT("SessionSelectorTooltipWithExtras", "{0}\n{1}"), TargetLine, AdditionalLine);
					}
					return TargetLine;
				}),
				Config.TargetSessionIcon,
				/*bInSimpleComboBox*/ false
			);

			// Preserve prior behavior: the legacy SComboButton-based selector explicitly set MenuPlacement_AboveAnchor so the dropdown opens above the toolbar.
			// Slate auto-clamps when there isn't room above (top-anchored toolbars), so this default is correct for both ChaosVD's bottom-docked status bar and RewindDebugger's top header.
			SessionsEntry.ToolBarData.PlacementOverride = MenuPlacement_AboveAnchor;

			// MakeCustomWidget overrides the inline toolbar rendering only; preserves each consumer's custom widget (ChaosVD's session-name text combo, RewindDebugger's tinted icon).
			// The wrap-popup path (FToolBarComboButtonBlock::CreateMenuEntry) does not use the custom widget; it uses Label + Icon above for the menu entry.
			SessionsEntry.MakeCustomWidget = FNewToolMenuCustomWidget::CreateSPLambda(RecordingControls, [RecordingControls](const FToolMenuContext&, const FToolMenuCustomWidgetContext&) -> TSharedRef<SWidget>
				{
					return RecordingControls->GenerateTargetSessionSelector();
				});

			InSection.AddEntry(SessionsEntry);
			RecordingControls->AddToMenuInternal(InSection);
		}));
}

int32 FRecordingControls::GetMaxConnectionRetriesInternal() const
{
	return DefaultNumberOfConnectionRetries;
}

ETraceTransportMode FRecordingControls::GetTransportMode(const EBuildTargetType InBuildTarget) const
{
	const ETraceTransportMode Override = GetTransportModeOverrideForTargetTypeInternal(InBuildTarget);
	return Override != ETraceTransportMode::Invalid ? Override : ETraceTransportMode::Direct;
}

ETraceTransportMode FRecordingControls::GetTransportModeOverrideForTargetTypeInternal(EBuildTargetType InBuildTarget) const
{
	return ETraceTransportMode::Invalid;
}

TOptional<ETraceTransportCapabilities> FRecordingControls::GetUsableTransportModesForSession(const TSharedRef<FSessionInfo>& InSessionInfo) const
{
	const TOptional<ETraceTransportCapabilities> AdvertisedModes = InSessionInfo->GetSupportedTransportModes(DebuggerGuid);
	if (!AdvertisedModes.IsSet())
	{
		return AdvertisedModes;
	}

	ETraceTransportCapabilities UsableModes = AdvertisedModes.GetValue();

	// Relay also requires a transport implementation on the controller side
#if WITH_TRACE_BASED_DEBUGGERS
	const bool bHasRelayTransport = TraceRelayTransportInstanceWeakPtr.IsValid();
#else
	const bool bHasRelayTransport = false;
#endif
	if (!bHasRelayTransport)
	{
		EnumRemoveFlags(UsableModes, ETraceTransportCapabilities::Relay);
	}

	return UsableModes;
}

ETraceTransportMode FRecordingControls::ResolveTransportModeForSession(const TSharedRef<FSessionInfo>& InSessionInfo) const
{
	const ETraceTransportMode PreferredMode = GetTransportMode(InSessionInfo->BuildTargetType);

	const TOptional<ETraceTransportCapabilities> AdvertisedModes = GetUsableTransportModesForSession(InSessionInfo);
	if (!AdvertisedModes.IsSet())
	{
		return PreferredMode;
	}

	const ETraceTransportCapabilities UsableModes = AdvertisedModes.GetValue();

	if (EnumHasAnyFlags(UsableModes, ToTransportCapabilityFlag(PreferredMode)))
	{
		return PreferredMode;
	}

	// Relay is the NAT-safe choice, so it wins whenever both fallbacks remain
	ETraceTransportMode FallbackMode = ETraceTransportMode::Invalid;
	if (EnumHasAnyFlags(UsableModes, ETraceTransportCapabilities::Relay))
	{
		FallbackMode = ETraceTransportMode::Relay;
	}
	else if (EnumHasAnyFlags(UsableModes, ETraceTransportCapabilities::Direct))
	{
		FallbackMode = ETraceTransportMode::Direct;
	}

	if (FallbackMode != ETraceTransportMode::Invalid)
	{
		// Either side can be the constraint: the target may not advertise the configured mode, or this editor may lack a relay transport
		UE_LOGF_REF(LogCategory, Log, "[%s] The configured [%ls] transport mode is not usable with session [%ls] | using [%ls] instead"
			, __func__, *UEnum::GetValueAsString(PreferredMode), *InSessionInfo->SessionName, *UEnum::GetValueAsString(FallbackMode));
	}

	return FallbackMode;
}

bool FRecordingControls::IsRecordingAvailableForSessionInternal(const TSharedRef<FSessionInfo>& InSessionInfo) const
{
	return true;
}

bool FRecordingControls::ShouldFilterOutSessionInternal(const TSharedRef<FSessionInfo>& InSessionInfo) const
{
	return false;
}

bool FRecordingControls::IsRecording() const
{
	using namespace UE::TraceBasedDebuggers;
	const TSharedPtr<FSessionInfo> SessionInfo = GetCurrentSessionInfo();
	return SessionInfo ? SessionInfo->IsRecording(DebuggerGuid) : false;
}

FText FRecordingControls::GetRecordingTimeText() const
{
	using namespace UE::TraceBasedDebuggers;
	if (const TSharedPtr<FSessionInfo> SessionInfo = GetCurrentSessionInfo())
	{
		FNumberFormattingOptions FormatOptions;
		FormatOptions.MinimumFractionalDigits = 2;
		FormatOptions.MaximumFractionalDigits = 2;

		const FText SecondsText = FText::AsNumber(SessionInfo->LastKnownRecordingState.ElapsedTime, &FormatOptions);
		return FText::Format(LOCTEXT("RecordingTimer", "{0} s"), SecondsText);
	}

	return LOCTEXT("RecordingTimerError", "Failed to get time information");
}

TSharedPtr<SNotificationItem> FRecordingControls::PushConnectionAttemptNotification(const FNotificationInfo& InNotificationInfo)
{
	TSharedPtr<SNotificationItem> ConnectionAttemptNotification = FSlateNotificationManager::Get().AddNotification(InNotificationInfo);

	if (ConnectionAttemptNotification.IsValid())
	{
		ConnectionAttemptNotification->SetCompletionState(SNotificationItem::CS_Pending);
		return ConnectionAttemptNotification;
	}

	return nullptr;
}

void FRecordingControls::UpdateConnectionAttemptNotification(const TSharedPtr<SNotificationItem>& InNotification, int32 AttemptsRemaining)
{
	if (InNotification)
	{
		InNotification->SetSubText(FText::FormatOrdered(LOCTEXT("SessionConnectionAttemptSubText", "Attempts Remaining {0}"), AttemptsRemaining));
	}
}

} // UE::TraceBasedDebuggers
#undef LOCTEXT_NAMESPACE

#endif // WITH_EDITOR