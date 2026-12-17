// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR && WITH_TRACE_BASED_DEBUGGERS

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Array.h"
#include "Containers/Ticker.h"
#include "Containers/UnrealString.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IMessageBus.h"
#include "IMessageContext.h"
#include "IMessagingModule.h"
#include "Logging/LogMacros.h"
#include "MessageEndpoint.h"
#include "MessageEndpointBuilder.h"
#include "Misc/Guid.h"
#include "Misc/NotNull.h"
#include "Misc/ScopeExit.h"
#include "RemoteSessionsManager.h"
#include "SessionInfo.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "Templates/UniquePtr.h"
#include "TraceDataRelayTransport.h"
#include "TraceSessionsManager.h"
#include "UObject/NameTypes.h"
#include "Widgets/RecordingControls.h"
#include <atomic>

DEFINE_LOG_CATEGORY_STATIC(LogRecordingControlsTests, Log, All);

namespace UE::TraceBasedDebuggers::Tests
{
	struct FNoOpRecordingControlsHandler final : IRemoteSessionsHandler
	{
		virtual void OnCreatingMessageEndpoint(const TSharedPtr<FRemoteSessionsManager>&, FMessageEndpointBuilder&) override
		{
		}

		virtual void OnSubscribingMessageTypes(const TSharedPtr<FRemoteSessionsManager>&, FMessageEndpoint&) override
		{
		}

		virtual void OnBuildingFullSessionInfoResponseMessage(FFullSessionInfoResponseMessage&) override
		{
		}

		virtual void OnHandlingFullSessionInfoResponseMessage(const FFullSessionInfoResponseMessage&, const TSharedPtr<FSessionInfo>&) override
		{
		}
	};

	struct FRecordingControlsTeardownRecord
	{
		int32 StopCommandCount = 0;
		TArray<FGuid> ClosedSessions;
	};

	struct FTestRecordingControls final : FRecordingControls
	{
		using FRecordingControls::FRecordingControls;
		using FRecordingControls::HasConnectionAttemptInFlight;
		using FRecordingControls::SetSessionRecordingState;

		virtual ~FTestRecordingControls() override
		{
			if (bDeinitializeInDestructor)
			{
				Deinitialize();
			}
		}

		TSharedRef<FRecordingControlsTeardownRecord> Record = MakeShared<FRecordingControlsTeardownRecord>();
		ETraceTransportMode TransportMode = ETraceTransportMode::Direct;
		bool bDeinitializeInDestructor = true;
		bool bForwardStopCommandToManager = false;
		FTraceSessionDescriptor SessionDescriptor;

		virtual FString GetSaveDirPath() const override
		{
			return FString();
		}

		virtual ETraceTransportMode GetTransportModeOverrideForTargetTypeInternal(const EBuildTargetType InBuildTarget) const override
		{
			return TransportMode;
		}

		virtual bool ConnectToLiveSession_DirectInternal(const FGuid& InSessionId) override
		{
			return true;
		}

		virtual bool ConnectToLiveSession_RelayInternal(const FGuid& InSessionId) override
		{
			return true;
		}

		virtual TNotNull<TUniquePtr<FStartRecordingCommandMessage>> BuildStartRecordingParamsInternal() override
		{
			return MakeUnique<FStartRecordingCommandMessage>();
		}

		virtual void SendStartRecordingCommandInternal(const FMessageAddress& InAddress, TUniquePtr<FStartRecordingCommandMessage> InStartRecordingCommand) override
		{
		}

		virtual void SendStopRecordingCommandInternal(const FMessageAddress& InAddress) override
		{
			++Record->StopCommandCount;
			if (bForwardStopCommandToManager)
			{
				if (const TSharedPtr<FRemoteSessionsManager> SessionsManager = RemoteSessionManagerWeakPtr.Pin())
				{
					SessionsManager->SendCommand(InAddress, FStopRecordingCommandMessage{});
				}
			}
		}

		virtual bool OnToggleRecordingStateInternal(const TSharedRef<FSessionInfo>& InSessionInfo) override
		{
			return false;
		}

		virtual void CloseSessionByRemoteSessionIDInternal(const FGuid& InSessionId) override
		{
			Record->ClosedSessions.Add(InSessionId);
		}

		virtual const FTraceSessionDescriptor& GetCurrentSessionDescriptorInternal() override
		{
			return SessionDescriptor;
		}
	};

	bool PumpRecordingControlsGameThreadUntil(TFunctionRef<bool()> Condition, const double TimeoutSeconds = 5.0)
	{
		const double Deadline = FPlatformTime::Seconds() + TimeoutSeconds;
		while (!Condition())
		{
			if (FPlatformTime::Seconds() >= Deadline)
			{
				return Condition();
			}

			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			FPlatformProcess::SleepNoStats(0.005f);
		}

		return true;
	}
} // namespace UE::TraceBasedDebuggers::Tests

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRecordingControlsInFlightRetryLifetimeTest, "System.TraceBasedDebugger.RecordingControls.InFlightRetryLifetime",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRecordingControlsInFlightRetryLifetimeTest::RunTest(const FString& Parameters)
{
	using namespace UE::TraceBasedDebuggers;
	using namespace UE::TraceBasedDebuggers::Tests;

	const TSharedPtr<IMessageBus> Bus = IMessagingModule::Get().CreateBus(TEXT("RecordingControlsInFlightRetryLifetimeTest"));
	if (!TestTrue(TEXT("Isolated message bus was created"), Bus.IsValid()))
	{
		return false;
	}

	TSharedPtr<FMessageEndpoint> Sender;
	ON_SCOPE_EXIT
	{
		FMessageEndpoint::SafeRelease(Sender);
		Bus->Shutdown();
	};

	Sender = FMessageEndpoint::Builder("RecordingControlsInFlightRetryLifetimeTest.Sender", Bus.ToSharedRef());
	if (!TestTrue(TEXT("Sender endpoint was created"), Sender.IsValid()))
	{
		return false;
	}

	const TSharedRef<FRemoteSessionsManager> Manager = MakeShared<FRemoteSessionsManager>();
	const TSharedRef<FNoOpRecordingControlsHandler> Handler = MakeShared<FNoOpRecordingControlsHandler>();
	Manager->ReInitializeMessagingSystem(Bus);

	auto DiscoverSession = [&Manager, &Sender](const FGuid& InstanceId, const TCHAR* Name) -> TSharedPtr<FSessionInfo>
	{
		FSessionPong* Pong = FMessageEndpoint::MakeMessage<FSessionPong>();
		Pong->InstanceId = InstanceId;
		Pong->SessionId = FGuid::NewGuid();
		Pong->SessionName = Name;
		Pong->BuildTargetType = static_cast<uint8>(EBuildTargetType::Client);
		Sender->Publish(Pong, EMessageScope::Process);
		PumpRecordingControlsGameThreadUntil([&Manager, InstanceId]()
		{
			return Manager->GetSessionInfo(InstanceId).Pin().IsValid();
		});
		return Manager->GetSessionInfo(InstanceId).Pin();
	};

	// Direct mode: verify retry/failure lambdas hold FSessionInfo weakly and Deinitialize cancels in-flight attempts.
	{
		Manager->RegisterExternalHandler(Handler);

		const FGuid DirectSessionId = FGuid::NewGuid();
		TSharedPtr<FSessionInfo> DirectSession = DiscoverSession(DirectSessionId, TEXT("DirectRetryLifetimeTarget"));
		if (!TestTrue(TEXT("Direct session was discovered"), DirectSession.IsValid()))
		{
			return false;
		}

		const TSharedRef<FTestRecordingControls> Controls = MakeShared<FTestRecordingControls>(NAME_None, Manager, FGuid::NewGuid(), LogRecordingControlsTests);
		Controls->TransportMode = ETraceTransportMode::Direct;
		Controls->SessionDescriptor.SessionPort = 1981;
		Controls->Initialize();

		TestTrue(TEXT("Direct start recording command is issued"), Controls->SetSessionRecordingState(true, DirectSession.ToSharedRef()));
		TestTrue(TEXT("Direct connection attempt is in flight"), Controls->HasConnectionAttemptInFlight(*DirectSession));

		const TWeakPtr<FSessionInfo> WeakDirectSession = DirectSession;
		DirectSession.Reset();

		// Removing the last handler while UObjectInitialized() is true runs ResetActiveSessions() without broadcasting OnSessionExpired.
		Manager->UnregisterExternalHandler(Handler);
		TestFalse(TEXT("Direct retry and failure callbacks do not keep FSessionInfo alive after drain"), WeakDirectSession.IsValid());

		Controls->Deinitialize();
		FSessionInfo DirectLookup;
		DirectLookup.InstanceId = DirectSessionId;
		TestFalse(TEXT("Deinitialize clears in-flight direct connection attempts"), Controls->HasConnectionAttemptInFlight(DirectLookup));
		TestEqual(TEXT("Deinitialize abandons the in-flight direct attempt by stopping the target once"), Controls->Record->StopCommandCount, 1);
		TestTrue(TEXT("Deinitialize closes the editor-side session even after FSessionInfo expired"), Controls->Record->ClosedSessions.Contains(DirectSessionId));

		FTSTicker::GetCoreTicker().Tick(2.0f);
		TestEqual(TEXT("Deinitialize cancellation sends no further stop commands on subsequent ticks"), Controls->Record->StopCommandCount, 1);
	}

	// Relay mode: verify retry/failure lambdas hold FSessionInfo weakly and destructor teardown stops and closes the session.
	{
		Manager->RegisterExternalHandler(Handler);

		const FGuid RelaySessionId = FGuid::NewGuid();
		TSharedPtr<FSessionInfo> RelaySession = DiscoverSession(RelaySessionId, TEXT("RelayRetryLifetimeTarget"));
		if (!TestTrue(TEXT("Relay session was discovered"), RelaySession.IsValid()))
		{
			return false;
		}

		TSharedPtr<FTestRecordingControls> RelayControls = MakeShared<FTestRecordingControls>(NAME_None, Manager, FGuid::NewGuid(), LogRecordingControlsTests);
		const TSharedRef<FRecordingControlsTeardownRecord> RelayRecord = RelayControls->Record;
		RelayControls->TransportMode = ETraceTransportMode::Relay;
		RelayControls->Initialize();

		TestTrue(TEXT("Relay start recording command is issued"), RelayControls->SetSessionRecordingState(true, RelaySession.ToSharedRef()));
		TestTrue(TEXT("Relay connection attempt is in flight"), RelayControls->HasConnectionAttemptInFlight(*RelaySession));

		const TWeakPtr<FSessionInfo> WeakRelaySession = RelaySession;
		RelaySession.Reset();

		Manager->UnregisterExternalHandler(Handler);
		TestFalse(TEXT("Relay retry and failure callbacks do not keep FSessionInfo alive after drain"), WeakRelaySession.IsValid());

		// Drop the last reference without calling Deinitialize() explicitly so AsWeak() is expired during teardown.
		RelayControls.Reset();
		TestEqual(TEXT("Destructor teardown stops the target once without explicit Deinitialize"), RelayRecord->StopCommandCount, 1);
		TestTrue(TEXT("Destructor teardown closes the editor-side session without explicit Deinitialize"), RelayRecord->ClosedSessions.Contains(RelaySessionId));

		FTSTicker::GetCoreTicker().Tick(2.0f);
		TestEqual(TEXT("Destructor cancellation sends no further stop commands on subsequent ticks"), RelayRecord->StopCommandCount, 1);
	}

	// Base-only teardown: a subclass that does not call Deinitialize() still cancels timers and resets ReadyState without invoking pure virtuals.
	{
		Manager->RegisterExternalHandler(Handler);

		const FGuid BaseOnlySessionId = FGuid::NewGuid();
		TSharedPtr<FSessionInfo> BaseOnlySession = DiscoverSession(BaseOnlySessionId, TEXT("BaseOnlyTeardownTarget"));
		if (!TestTrue(TEXT("Base-only teardown session was discovered"), BaseOnlySession.IsValid()))
		{
			return false;
		}

		TSharedPtr<FTestRecordingControls> BaseOnlyControls = MakeShared<FTestRecordingControls>(
			NAME_None, Manager, FGuid::NewGuid(), LogRecordingControlsTests);
		BaseOnlyControls->bDeinitializeInDestructor = false;
		BaseOnlyControls->SessionDescriptor.SessionPort = 1982;
		BaseOnlyControls->Initialize();

		TestTrue(TEXT("Base-only teardown start recording command is issued"), BaseOnlyControls->SetSessionRecordingState(true, BaseOnlySession.ToSharedRef()));
		TestEqual(TEXT("Session enters Busy state while attempt is in flight"), BaseOnlySession->ReadyState, ERemoteSessionReadyState::Busy);

		AddExpectedMessagePlain(TEXT("Destroying FRecordingControls with 1 in-flight connection attempt(s) without Deinitialize()"),
			ELogVerbosity::Warning, EAutomationExpectedMessageFlags::Contains, 1);
		BaseOnlyControls.Reset();
		TestEqual(TEXT("Base destructor resets live session ReadyState back to Ready"), BaseOnlySession->ReadyState, ERemoteSessionReadyState::Ready);

		FTSTicker::GetCoreTicker().Tick(2.0f);
		BaseOnlySession.Reset();
		Manager->UnregisterExternalHandler(Handler);
	}

	// Pre-exit teardown: OnEnginePreExit broadcasts OnPreShutdown before Shutdown() so stop commands reach targets while messaging is live.
	// Permanently shuts down the test-local manager, so this block must stay last.
	{
		Manager->RegisterExternalHandler(Handler);

		std::atomic<int32> TargetStopCommandsReceived{0};
		std::atomic<int32> TargetSentinelPingsReceived{0};
		TSharedPtr<FMessageEndpoint> TargetEndpoint;
		ON_SCOPE_EXIT
		{
			FMessageEndpoint::SafeRelease(TargetEndpoint);
		};

		TargetEndpoint = FMessageEndpoint::Builder("RecordingControlsInFlightRetryLifetimeTest.Target", Bus.ToSharedRef())
			.Handling<FStopRecordingCommandMessage>([&TargetStopCommandsReceived](const FStopRecordingCommandMessage&, const TSharedRef<IMessageContext>&)
			{
				TargetStopCommandsReceived.fetch_add(1);
			})
			.Handling<FSessionPing>([&TargetSentinelPingsReceived](const FSessionPing&, const TSharedRef<IMessageContext>&)
			{
				TargetSentinelPingsReceived.fetch_add(1);
			});
		if (!TestTrue(TEXT("Target endpoint was created"), TargetEndpoint.IsValid()))
		{
			return false;
		}

		auto FlushTargetEndpoint = [&Sender, &TargetEndpoint, &TargetSentinelPingsReceived]() -> bool
		{
			const int32 ExpectedPings = TargetSentinelPingsReceived.load() + 1;
			Sender->Send(FMessageEndpoint::MakeMessage<FSessionPing>(), TargetEndpoint->GetAddress());
			const bool bArrived = PumpRecordingControlsGameThreadUntil([&TargetSentinelPingsReceived, ExpectedPings]()
			{
				return TargetSentinelPingsReceived.load() >= ExpectedPings;
			});
			FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
			return bArrived;
		};

		const FGuid PreExitSessionId = FGuid::NewGuid();
		FSessionPong* TargetPong = FMessageEndpoint::MakeMessage<FSessionPong>();
		TargetPong->InstanceId = PreExitSessionId;
		TargetPong->SessionId = FGuid::NewGuid();
		TargetPong->SessionName = TEXT("PreExitStopDeliveryTarget");
		TargetPong->BuildTargetType = static_cast<uint8>(EBuildTargetType::Client);
		TargetEndpoint->Publish(TargetPong, EMessageScope::Process);
		PumpRecordingControlsGameThreadUntil([&Manager, PreExitSessionId]()
		{
			return Manager->GetSessionInfo(PreExitSessionId).Pin().IsValid();
		});

		TSharedPtr<FSessionInfo> PreExitSession = Manager->GetSessionInfo(PreExitSessionId).Pin();
		if (!TestTrue(TEXT("Pre-exit target session was discovered"), PreExitSession.IsValid()))
		{
			return false;
		}

		TSharedPtr<FTestRecordingControls> PreExitControls = MakeShared<FTestRecordingControls>(
			NAME_None, Manager, FGuid::NewGuid(), LogRecordingControlsTests);
		const TSharedRef<FRecordingControlsTeardownRecord> PreExitRecord = PreExitControls->Record;
		PreExitControls->TransportMode = ETraceTransportMode::Direct;
		PreExitControls->SessionDescriptor.SessionPort = 1983;
		PreExitControls->bForwardStopCommandToManager = true;
		PreExitControls->Initialize();

		TestTrue(TEXT("Pre-exit start recording command is issued"), PreExitControls->SetSessionRecordingState(true, PreExitSession.ToSharedRef()));
		TestTrue(TEXT("Pre-exit connection attempt is in flight"), PreExitControls->HasConnectionAttemptInFlight(*PreExitSession));

		const TWeakPtr<FSessionInfo> WeakPreExitSession = PreExitSession;
		PreExitSession.Reset();

		Manager->OnEnginePreExit();

		TestTrue(TEXT("Sentinel ping flushes pre-exit bus messages to the target"), FlushTargetEndpoint());
		TestEqual(TEXT("Pre-exit teardown stops the target exactly once"), PreExitRecord->StopCommandCount, 1);
		TestEqual(TEXT("Target receives exactly one stop command on pre-exit"), TargetStopCommandsReceived.load(), 1);
		TestTrue(TEXT("Pre-exit teardown closes the editor-side session"), PreExitRecord->ClosedSessions.Contains(PreExitSessionId));
		TestFalse(TEXT("OnEnginePreExit drains the tracked FSessionInfo after PreShutdown"), WeakPreExitSession.IsValid());
		TestFalse(TEXT("OnEnginePreExit releases the message endpoint after PreShutdown"), Manager->GetMessageBusEndPoint().IsValid());

		FSessionInfo PreExitLookup;
		PreExitLookup.InstanceId = PreExitSessionId;
		TestFalse(TEXT("Pre-exit teardown clears in-flight connection attempts"), PreExitControls->HasConnectionAttemptInFlight(PreExitLookup));

		// Subsequent SendCommand and destructor teardown after OnEnginePreExit must be silent no-ops.
		Manager->SendCommand(TargetEndpoint->GetAddress(), FStopRecordingCommandMessage{});
		PreExitControls.Reset();
		TestTrue(TEXT("Sentinel ping flushes post-pre-exit bus messages to the target"), FlushTargetEndpoint());
		TestEqual(TEXT("Post-pre-exit SendCommand and destructor teardown do not send extra stop commands"), TargetStopCommandsReceived.load(), 1);
		TestEqual(TEXT("Destructor teardown after OnPreShutdown is idempotent"), PreExitRecord->StopCommandCount, 1);

		Manager->UnregisterExternalHandler(Handler);
	}

	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR && WITH_TRACE_BASED_DEBUGGERS
