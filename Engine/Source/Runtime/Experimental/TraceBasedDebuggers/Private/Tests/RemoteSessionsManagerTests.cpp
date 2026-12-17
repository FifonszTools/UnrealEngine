// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR

#include "Async/TaskGraphInterfaces.h"
#include "Containers/Ticker.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformTime.h"
#include "IMessageBus.h"
#include "IMessageContext.h"
#include "IMessagingModule.h"
#include "MessageEndpoint.h"
#include "MessageEndpointBuilder.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"
#include "RemoteSessionsManager.h"
#include "SessionInfo.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include <atomic>

namespace UE::TraceBasedDebuggers::Tests
{
	struct FNoOpRemoteSessionsHandler final : IRemoteSessionsHandler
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

	bool PumpGameThreadUntil(TFunctionRef<bool()> Condition, const double TimeoutSeconds = 5.0)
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

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FRemoteSessionsManagerPreExitDrainTest, "System.TraceBasedDebugger.RemoteSessionsManager.PreExitDrain",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FRemoteSessionsManagerPreExitDrainTest::RunTest(const FString& Parameters)
{
	using namespace UE::TraceBasedDebuggers;
	using namespace UE::TraceBasedDebuggers::Tests;

	const TSharedPtr<IMessageBus> Bus = IMessagingModule::Get().CreateBus(TEXT("RemoteSessionsManagerPreExitDrainTest"));
	if (!TestTrue(TEXT("Isolated message bus was created"), Bus.IsValid()))
	{
		return false;
	}

	std::atomic<int32> SentinelPongsReceived{0};
	std::atomic<int32> RouterSentinelPongsReceived{0};
	TSharedPtr<FMessageEndpoint> Sender;
	TSharedPtr<FMessageEndpoint> Sentinel;
	TSharedPtr<FMessageEndpoint> RouterSentinel;
	TSharedPtr<FMessageEndpoint> PinnedOldEndpoint;
	ON_SCOPE_EXIT
	{
		PinnedOldEndpoint.Reset();
		FMessageEndpoint::SafeRelease(Sender);
		FMessageEndpoint::SafeRelease(Sentinel);
		FMessageEndpoint::SafeRelease(RouterSentinel);
		Bus->Shutdown();
	};

	Sentinel = FMessageEndpoint::Builder("RemoteSessionsManagerPreExitDrainTest.Sentinel", Bus.ToSharedRef())
		.Handling<FSessionPong>([&SentinelPongsReceived](const FSessionPong&, const TSharedRef<IMessageContext>&)
		{
			++SentinelPongsReceived;
		});
	if (!TestTrue(TEXT("Sentinel endpoint was created"), Sentinel.IsValid()))
	{
		return false;
	}
	Sentinel->Subscribe<FSessionPong>();

	RouterSentinel = FMessageEndpoint::Builder("RemoteSessionsManagerPreExitDrainTest.RouterSentinel", Bus.ToSharedRef())
		.ReceivingOnAnyThread()
		.Handling<FSessionPong>([&RouterSentinelPongsReceived](const FSessionPong&, const TSharedRef<IMessageContext>&)
		{
			++RouterSentinelPongsReceived;
		});
	if (!TestTrue(TEXT("Router sentinel endpoint was created"), RouterSentinel.IsValid()))
	{
		return false;
	}
	RouterSentinel->Subscribe<FSessionPong>();

	Sender = FMessageEndpoint::Builder("RemoteSessionsManagerPreExitDrainTest.Sender", Bus.ToSharedRef());
	if (!TestTrue(TEXT("Sender endpoint was created"), Sender.IsValid()))
	{
		return false;
	}

	const TSharedRef<FRemoteSessionsManager> Manager = MakeShared<FRemoteSessionsManager>();
	const TSharedRef<FNoOpRemoteSessionsHandler> Handler = MakeShared<FNoOpRemoteSessionsHandler>();
	Manager->RegisterExternalHandler(Handler);
	Manager->ReInitializeMessagingSystem(Bus);

	const FGuid DebuggerGuid = FGuid::NewGuid();
	Manager->StartSessionDiscovery(DebuggerGuid);

	const FGuid TargetInstanceId = FGuid::NewGuid();
	auto PublishSessionPong = [&Sender, &SentinelPongsReceived, TargetInstanceId]() -> bool
	{
		const int32 ExpectedCount = SentinelPongsReceived.load() + 1;
		FSessionPong* Pong = FMessageEndpoint::MakeMessage<FSessionPong>();
		Pong->InstanceId = TargetInstanceId;
		Pong->SessionId = FGuid::NewGuid();
		Pong->SessionName = TEXT("PreExitDrainTestTarget");
		Pong->BuildTargetType = static_cast<uint8>(EBuildTargetType::Client);
		Sender->Publish(Pong, EMessageScope::Process);
		const bool bDelivered = PumpGameThreadUntil([&SentinelPongsReceived, ExpectedCount]()
		{
			return SentinelPongsReceived.load() >= ExpectedCount;
		});
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		return bDelivered;
	};

	TestTrue(TEXT("Initial FSessionPong reaches the test bus"), PublishSessionPong());
	TestTrue(TEXT("Manager discovers the session before pre-exit"), PumpGameThreadUntil([&Manager, TargetInstanceId]()
	{
		return Manager->GetSessionInfo(TargetInstanceId).Pin().IsValid();
	}));

	const TWeakPtr<FSessionInfo> WeakSession = Manager->GetSessionInfo(TargetInstanceId);
	if (!TestTrue(TEXT("Discovered session is alive before pre-exit"), WeakSession.IsValid()))
	{
		return false;
	}

	// Do not pump GameThread between waiting on RouterSentinel and calling OnEnginePreExit so any queued dispatch waits until after SafeRelease().
	// Pinning the old endpoint keeps it alive across that GameThread pump so a queued ReceiveMessage() exercises the cleared-handlers path.
	PinnedOldEndpoint = Manager->GetMessageBusEndPoint().Pin();
	TestTrue(TEXT("Manager endpoint is alive before pre-exit"), PinnedOldEndpoint.IsValid());

	const FGuid QueuedInstanceId = FGuid::NewGuid();
	const int32 ExpectedRouterCount = RouterSentinelPongsReceived.load() + 1;
	const int32 ExpectedQueuedCount = SentinelPongsReceived.load() + 1;
	FSessionPong* QueuedPong = FMessageEndpoint::MakeMessage<FSessionPong>();
	QueuedPong->InstanceId = QueuedInstanceId;
	QueuedPong->SessionId = FGuid::NewGuid();
	QueuedPong->SessionName = TEXT("PreExitQueuedTarget");
	QueuedPong->BuildTargetType = static_cast<uint8>(EBuildTargetType::Client);
	Sender->Publish(QueuedPong, EMessageScope::Process);

	const double RouterDeadline = FPlatformTime::Seconds() + 5.0;
	while (RouterSentinelPongsReceived.load() < ExpectedRouterCount && FPlatformTime::Seconds() < RouterDeadline)
	{
		FPlatformProcess::SleepNoStats(0.005f);
	}
	TestTrue(TEXT("Router thread dispatched queued FSessionPong before pre-exit"), RouterSentinelPongsReceived.load() >= ExpectedRouterCount);

	Manager->OnEnginePreExit();

	TestTrue(TEXT("Pre-exit queued FSessionPong reaches the sentinel"), PumpGameThreadUntil([&SentinelPongsReceived, ExpectedQueuedCount]()
	{
		return SentinelPongsReceived.load() >= ExpectedQueuedCount;
	}));
	FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
	TestFalse(TEXT("Already-queued FSessionPong does not repopulate ActiveSessionsById after pre-exit"), Manager->GetSessionInfo(QueuedInstanceId).Pin().IsValid());
	PinnedOldEndpoint.Reset();

	TestFalse(TEXT("OnEnginePreExit destroys tracked FSessionInfo"), WeakSession.IsValid());
	TestFalse(TEXT("OnEnginePreExit releases the message endpoint"), Manager->GetMessageBusEndPoint().IsValid());
	TestFalse(TEXT("OnEnginePreExit clears the message bus reference"), Manager->GetMessageBusInstance().IsValid());

	TestTrue(TEXT("Post-drain FSessionPong reaches the sentinel"), PublishSessionPong());
	TestFalse(TEXT("Post-drain FSessionPong does not repopulate ActiveSessionsById"), Manager->GetSessionInfo(TargetInstanceId).Pin().IsValid());

	Manager->UnregisterExternalHandler(Handler);
	TestFalse(TEXT("UnregisterExternalHandler after pre-exit does not recreate the message endpoint"), Manager->GetMessageBusEndPoint().IsValid());
	TestFalse(TEXT("UnregisterExternalHandler after pre-exit keeps the message bus reference cleared"), Manager->GetMessageBusInstance().IsValid());

	TestTrue(TEXT("Post-unregister FSessionPong reaches the sentinel"), PublishSessionPong());
	TestFalse(TEXT("Post-unregister FSessionPong does not repopulate ActiveSessionsById"), Manager->GetSessionInfo(TargetInstanceId).Pin().IsValid());

	FTSTicker::GetCoreTicker().Tick(2.0f);
	Manager->StopSessionDiscovery(DebuggerGuid);
	Manager->PublishMessage(FRecordingStatusMessage{});
	Manager->SendCommand(FMessageAddress{}, FStopRecordingCommandMessage{});
	Manager->StartSessionDiscovery(DebuggerGuid);
	TestFalse(TEXT("StartSessionDiscovery after pre-exit does not register a discovery ticker"), Manager->TickHandle.IsValid());
	FTSTicker::GetCoreTicker().Tick(2.0f);
	Manager->ReInitializeMessagingSystem(Bus);
	TestFalse(TEXT("ReInitializeMessagingSystem after pre-exit does not recreate the message endpoint"), Manager->GetMessageBusEndPoint().IsValid());

	return !HasAnyErrors();
}

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_EDITOR
