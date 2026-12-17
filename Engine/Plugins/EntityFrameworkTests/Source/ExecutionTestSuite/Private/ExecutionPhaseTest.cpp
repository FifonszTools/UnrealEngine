// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ExecutionPhase.h"
#include "CompositeExecutionPhase.h"
#include "ExecutionManagerTestUtils.h"
#include "EntityTestUtils.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "Misc/ScopedCVar.h"
#include "Templates/NonNullPointer.h"
#include "TickEvents.h"
#include "VerseContentScope.h"
#include "VerseExecutionTestSuite.h"
#include "VerseStm.h"
#include "Utils/ContentScopeRepository.h"

#define LOCTEXT_NAMESPACE "ExecutionManagerTest"


//----------------------------------------------------------------------//
// Core Entity tests
//----------------------------------------------------------------------//
namespace FExecutionPhaseTest
{
	BEGIN_DEFINE_SPEC(FExecutionPhaseTestFixture, "ExecutionPhase", EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)
		FExecutionManager* ExecutionManager;
		UExecTestObject* Obj;
		UExecTestObject* Obj2;
		FExecutionPhase* Engine;
		FExecutionPhase* EngineBegin;
		FExecutionPhase* EngineGameplay;
		FExecutionPhase* EngineAnim;
		FExecutionPhase* EngineBeforePhysic;
		FExecutionPhase* EnginePhysic;
		FExecutionPhase* EngineAfterPhysic;
		FExecutionPhase* EngineEnd;
		bool bOperationSucceeded ;
		uint32 ExecutionOrder ;
		TObjectPtr<UContentScopeRepository> ContentScopeRepository = nullptr;
		// Failure-path safety net: phases and connectors registered here are released by AfterEach before the
		// manager is deleted, even when an ENTITY_TEST early-return skips a test's tail
		TArray<IExecutionPhase*> ScratchPhases;
		TArray<TUniquePtr<FUpdateConnector>> ScratchConnectors;

		template<typename PhaseType>
		PhaseType* TrackPhase(PhaseType* Phase)
		{
			ScratchPhases.Add(Phase);
			return Phase;
		}

		// For connectors that must go before the scratch phases, such as graph links targeting or anchored into them
		FUpdateConnector& TrackConnector(FUpdateConnector&& Connector)
		{
			ScratchConnectors.Add(MakeUnique<FUpdateConnector>(MoveTemp(Connector)));
			return *ScratchConnectors.Last();
		}
	END_DEFINE_SPEC(FExecutionPhaseTestFixture)

	void FExecutionPhaseTestFixture::Define()
	{
		BeforeEach([this]()
			{
				ExecutionManager = new FExecutionManager();
				check(ExecutionManager);
				UExecutionSubsystem::Get()->Override(*ExecutionManager);

				ContentScopeRepository = NewObject<UContentScopeRepository>(UExecutionSubsystem::Get());
				ContentScopeRepository->Init();

				bOperationSucceeded = false;
				Obj = NewObject<UExecTestObject>();
				Obj2 = NewObject<UExecTestObject>();
				Engine = nullptr;
				EngineBegin = nullptr;
				EngineGameplay = nullptr;
				EngineAnim = nullptr;
				EngineBeforePhysic = nullptr;
				EnginePhysic = nullptr;
				EngineAfterPhysic = nullptr;
				EngineEnd = nullptr;
				bOperationSucceeded = false;
				ExecutionOrder = 1;
				ScratchPhases.Reset();
				ScratchConnectors.Reset();
				verse::test_phase_user::ResetCounter();
			});

		Describe("PhaseManagement", [this]()
			{
				It("CreationAndDestruction", [this]()
					{
						FExecutionPhaseDependencies Deps;
						Engine = FExecutionPhase::Create(FName("Engine"), Deps);

						ENTITY_TEST_NOT_NULL("PhaseMustBeCreated", Engine);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						EngineBegin = FExecutionPhase::Create(FName("EngineBegin"), Deps);

						ENTITY_TEST_NOT_NULL("PhaseMustBeCreated", EngineBegin);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						Deps.RunAfterPhases.Add(EngineBegin);
						EngineEnd = FExecutionPhase::Create(FName("EngineEnd"), Deps);

						ENTITY_TEST_NOT_NULL("PhaseMustBeCreated", EngineEnd);

						FExecutionPhase::Destroy(EngineEnd);
						FExecutionPhase::Destroy(EngineBegin);
						FExecutionPhase::Destroy(Engine);

						Engine = nullptr;
						EngineBegin = nullptr;
						EngineEnd = nullptr;
					});
			});

		Describe("PhaseExecution", [this]()
			{
				BeforeEach([this]()
					{
						FExecutionPhaseDependencies Deps;
						Engine = FExecutionPhase::Create(FName("Engine"), Deps);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						EngineBegin = FExecutionPhase::Create(FName("EngineBegin"), Deps);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						Deps.RunAfterPhases.Add(EngineBegin);
						EngineEnd = FExecutionPhase::Create(FName("EngineEnd"), Deps);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						Deps.RunBeforePhases.Add(EngineEnd);
						Deps.RunAfterPhases.Add(EngineBegin);
						EnginePhysic = FExecutionPhase::Create(FName("Physic"), Deps);

						Deps.Reset();
						Deps.OuterPhase = Engine;
						Deps.RunBeforePhases.Add(EnginePhysic);
						Deps.RunAfterPhases.Add(EngineBegin);
						EngineGameplay= FExecutionPhase::Create(FName("Gameplay"), Deps);

					});

				It("Simple", [this]()
					{
						bool bExecuted = false;

						FUpdateConnector Connector = Engine->RegisterFunction([&bExecuted](float DT)
						{
							bExecuted = true;
						});

						FExecutionManager::Get().Execute();
						FExecutionManager::Get().Unregister(Connector);

						ENTITY_TEST_TRUE("FunctionMustBeExecuted", bExecuted);
					});


				It("EmbeddedPhases", [this]()
					{
						uint32 BeginEngineOrder = 0;
						uint32 GameplayOrder = 0;

						FUpdateConnector Connector1  = EngineBegin->RegisterFunction([&](float DT)
							{
								BeginEngineOrder = ExecutionOrder++;
							});

						FUpdateConnector Connector2  = EngineGameplay->RegisterFunction([&](float DT)
							{
								GameplayOrder = ExecutionOrder++;
							});

						FExecutionManager::Get().Execute();

						ENTITY_TEST_EQUAL("ExpectedBeingEngine to run 1st", BeginEngineOrder, 1);
						ENTITY_TEST_EQUAL("GameplayOrder to run 2nd", GameplayOrder, 2);

						ExecutionManager->Unregister(Connector1);
						ExecutionManager->Unregister(Connector2);
					});

				It("VersePhase", [this]()
				{
					verse::test_phase_user* User = NewObject<verse::test_phase_user>();
					verse::execution_listenable* Phase = NewObject<verse::execution_listenable>();

					UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

					Phase->SetPhase(EngineGameplay);
					User->Init(verse::FExecutionContext::GetActiveContext(), Phase);

					ExecutionManager->Execute();

					ENTITY_TEST_EQUAL("Expect User->ExecuteCounter to be 1", User->ExecuteCounter.Get(), 1LL);
					ENTITY_TEST_EQUAL("Expect User->EventCounter to be 1", User->EventCounter.Get(), 1LL);
					ENTITY_TEST_NEARLYEQUAL("Expect User->ExecuteTime to be 0.0", User->ExecuteTime.Get(), 0.0);
					ENTITY_TEST_NEARLYEQUAL("Expect User->EventTime to be 0.0", User->EventTime.Get(), 0.0);

					ExecutionManager->Execute(1.0f);

					ENTITY_TEST_EQUAL("Expect User->ExecuteCounter to be 2", User->ExecuteCounter.Get(), 2LL);
					ENTITY_TEST_EQUAL("Expect User->EventCounter to be 2", User->EventCounter.Get(), 2LL);
					ENTITY_TEST_NEARLYEQUAL("Expect User->ExecuteTime to be 1.0", User->ExecuteTime.Get(), 1.0);
					ENTITY_TEST_NEARLYEQUAL("Expect User->EventTime to be 1.0", User->EventTime.Get(), 1.0);

					verse::test_phase_user* User2 = NewObject<verse::test_phase_user>();
					User2->Init(verse::FExecutionContext::GetActiveContext(), Phase);

					ExecutionManager->Execute(0.0f);
					ENTITY_TEST_EQUAL("Expect User->ExecuteCounter to be 3", User->ExecuteCounter.Get(), 3LL);
					ENTITY_TEST_EQUAL("Expect User->EventCounter to be 3", User->EventCounter.Get(), 3LL);
					ENTITY_TEST_EQUAL("Expect User2->ExecuteCounter to be 4", User2->ExecuteCounter.Get(), 4LL);
					ENTITY_TEST_EQUAL("Expect User2->EventCounter to be 4", User2->EventCounter.Get(), 4LL);

					User2->OrderBefore(verse::FExecutionContext::GetActiveContext(), User);

					ExecutionManager->Execute(0.0f);
					ENTITY_TEST_EQUAL("Expect User2->ExecuteCounter to be 5", User2->ExecuteCounter.Get(), 5LL);
					ENTITY_TEST_EQUAL("Expect User2->EventCounter to be 6", User2->EventCounter.Get(), 6LL); // Unable to order events
					ENTITY_TEST_EQUAL("Expect User->ExecuteCounter to be 6", User->ExecuteCounter.Get(), 6LL);
					ENTITY_TEST_EQUAL("Expect User->EventCounter to be 5", User->EventCounter.Get(), 5LL);  // Unable to order events

					//User2->OrderAfter(verse::FExecutionContext::GetActiveContext(), User);

					//ExecutionManager->Execute(0.0f);
					//ENTITY_TEST_EQUAL("Expect User->ExecuteCounter to be 7", User->ExecuteCounter.Get(), 7);
					//ENTITY_TEST_EQUAL("Expect User2->ExecuteCounter to be 8", User2->ExecuteCounter.Get(), 8);

					User->Cancel(verse::FExecutionContext::GetActiveContext());
					User2->Cancel(verse::FExecutionContext::GetActiveContext());
				});

				// A <predicts> subscriber is an execution node like any other, runs from it once per phase run,
				// and the listenable knows it as a <predicts> subscription, what Predicts registers for clients.
				// Cancelling removes it from both
				It("VersePhasePredictsSubscriberIsANode", [this]()
				{
					// No server world here for Predicts to register a <predicts> subscription against, so its runtime stays off
					FScopedCVar<int32> PredictsOff(TEXT("Verse.Predicts.Enabled"), 0);
					const IConsoleVariable* PredictsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"));
					ENTITY_TEST_TRUE("Verse.Predicts.Enabled reads 0 for the test", PredictsEnabled == nullptr || PredictsEnabled->GetInt() == 0);

					verse::test_phase_user* User = NewObject<verse::test_phase_user>();
					verse::test_phase_user* User2 = NewObject<verse::test_phase_user>();
					verse::execution_listenable* Phase = NewObject<verse::execution_listenable>();
					// Nothing may stay registered in this test's manager once it is gone, whatever fails below
					ON_SCOPE_EXIT{ Phase->ClearSubscriptions(); };

					auto CountPredictsSubscriptions = [Phase]()
					{
						int32 Count = 0;
						Phase->ForEachPredictsSubscription([&Count](const verse::execution_subscription&) { ++Count; });
						return Count;
					};

					UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

					Phase->SetPhase(EngineGameplay);
					const int32 NodesBefore = Phase->GetNumSubscriptions();
					User->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					User2->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					ENTITY_TEST_EQUAL("Each <predicts> subscriber is an execution node, as any subscriber", Phase->GetNumSubscriptions() - NodesBefore, 2);
					ENTITY_TEST_EQUAL("Both are the listenable's <predicts> subscriptions", CountPredictsSubscriptions(), 2);

					ExecutionManager->Execute();
					ENTITY_TEST_EQUAL("User ran once", User->PredictsExecuteCounter.Get(), 1LL);
					ENTITY_TEST_EQUAL("User2 ran once", User2->PredictsExecuteCounter.Get(), 1LL);

					ExecutionManager->Execute(1.0f);
					ENTITY_TEST_EQUAL("User ran once more", User->PredictsExecuteCounter.Get(), 2LL);
					ENTITY_TEST_EQUAL("User2 ran once more", User2->PredictsExecuteCounter.Get(), 2LL);

					User->CancelPredicts(verse::FExecutionContext::GetActiveContext());
					ENTITY_TEST_EQUAL("A cancelled subscriber is no <predicts> subscription any more", CountPredictsSubscriptions(), 1);
					ExecutionManager->Execute();
					ENTITY_TEST_EQUAL("A cancelled <predicts> subscriber stops running", User->PredictsExecuteCounter.Get(), 2LL);
					ENTITY_TEST_EQUAL("The other <predicts> subscriber keeps running", User2->PredictsExecuteCounter.Get(), 3LL);

					User2->CancelPredicts(verse::FExecutionContext::GetActiveContext());
					ENTITY_TEST_EQUAL("None is left once both are cancelled", CountPredictsSubscriptions(), 0);
				});

				// DeInit leaves nothing registered past the world: the five phases and EndFrame alike
				It("TickEventsDeInitClearsEveryPhase", [this]()
				{
					verse::test_phase_user* User = NewObject<verse::test_phase_user>();
					verse::test_phase_user* User2 = NewObject<verse::test_phase_user>();
					verse::tick_events* TickEvents = NewObject<verse::tick_events>();
					verse::execution_listenable* PrePhysics = TickEvents->GetPhaseListenable(TG_PrePhysics);
					verse::execution_listenable* EndFrame = TickEvents->GetPhaseListenable(TG_EndFrame);
					// Nothing may stay registered in this test's manager once it is gone, whatever fails below
					ON_SCOPE_EXIT
					{
						PrePhysics->ClearSubscriptions();
						EndFrame->ClearSubscriptions();
					};

					UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

					PrePhysics->SetPhase(EngineGameplay);
					EndFrame->SetPhase(EngineGameplay);
					User->Init(verse::FExecutionContext::GetActiveContext(), PrePhysics);
					User2->Init(verse::FExecutionContext::GetActiveContext(), EndFrame);
					ENTITY_TEST_TRUE("PrePhysics holds its subscription", PrePhysics->GetNumSubscriptions() > 0);
					ENTITY_TEST_TRUE("EndFrame holds its subscription", EndFrame->GetNumSubscriptions() > 0);

					TickEvents->DeInit();
					ENTITY_TEST_EQUAL("DeInit cleared PrePhysics", PrePhysics->GetNumSubscriptions(), 0);
					ENTITY_TEST_EQUAL("DeInit cleared EndFrame", EndFrame->GetNumSubscriptions(), 0);
				});

				// EndFrame is never predicted: a <predicts> handler there is a plain node, which still runs
				It("TickEventsEndFramePredictsStaysPlain", [this]()
				{
					// No server world here for Predicts to register a <predicts> subscription against, so its runtime stays off
					FScopedCVar<int32> PredictsOff(TEXT("Verse.Predicts.Enabled"), 0);
					const IConsoleVariable* PredictsEnabled = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Predicts.Enabled"));
					ENTITY_TEST_TRUE("Verse.Predicts.Enabled reads 0 for the test", PredictsEnabled == nullptr || PredictsEnabled->GetInt() == 0);

					verse::test_phase_user* User = NewObject<verse::test_phase_user>();
					verse::test_phase_user* User2 = NewObject<verse::test_phase_user>();
					verse::tick_events* TickEvents = NewObject<verse::tick_events>();
					verse::execution_listenable* PrePhysics = TickEvents->GetPhaseListenable(TG_PrePhysics);
					verse::execution_listenable* EndFrame = TickEvents->GetPhaseListenable(TG_EndFrame);
					// Nothing may stay registered in this test's manager once it is gone, whatever fails below
					ON_SCOPE_EXIT
					{
						PrePhysics->ClearSubscriptions();
						EndFrame->ClearSubscriptions();
					};
					auto CountPredictsSubscriptions = [](const verse::execution_listenable* Listenable)
					{
						int32 Count = 0;
						Listenable->ForEachPredictsSubscription([&Count](const verse::execution_subscription&) { ++Count; });
						return Count;
					};

					UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

					// Keyed as a world's tick events are, on this test's phase
					PrePhysics->SetTickEventsPhase(EngineGameplay, nullptr, TG_PrePhysics);
					EndFrame->SetTickEventsPhase(EngineGameplay, nullptr, TG_EndFrame);
					User->InitPredicts(verse::FExecutionContext::GetActiveContext(), PrePhysics);
					User2->InitPredicts(verse::FExecutionContext::GetActiveContext(), EndFrame);
					ENTITY_TEST_EQUAL("PrePhysics holds the <predicts> subscription", CountPredictsSubscriptions(PrePhysics), 1);
					ENTITY_TEST_EQUAL("EndFrame holds none: its handler is a plain node", CountPredictsSubscriptions(EndFrame), 0);

					ExecutionManager->Execute();
					ENTITY_TEST_EQUAL("the PrePhysics handler ran", User->PredictsExecuteCounter.Get(), 1LL);
					ENTITY_TEST_EQUAL("the EndFrame handler ran as a plain node", User2->PredictsExecuteCounter.Get(), 1LL);

					User->CancelPredicts(verse::FExecutionContext::GetActiveContext());
					User2->CancelPredicts(verse::FExecutionContext::GetActiveContext());
				});

				It("VersePhaseUninitializedSubscription", [this]()
				{
						TNonNullPtr<verse::test_phase_user> User = NewObject<verse::test_phase_user>();
						TNonNullPtr<verse::execution_listenable> Phase = NewObject<verse::execution_listenable>();

						UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

						Phase->SetPhase(EngineGameplay);
						User->Init(verse::FExecutionContext::GetActiveContext(), Phase);

						User->Cancel(verse::FExecutionContext::GetActiveContext());
				});

				It("ScopeCleanupDiscardsSubscriptionAndCancelRemovesOwnScopeDelegate", [this]()
				{
					// No server world here for Predicts to register a <predicts> subscription against, so its runtime stays off
					FScopedCVar<int32> PredictsOff(TEXT("Verse.Predicts.Enabled"), 0);

					verse::test_phase_user* User = NewObject<verse::test_phase_user>();
					verse::test_phase_user* OtherUser = NewObject<verse::test_phase_user>();
					verse::execution_listenable* Phase = NewObject<verse::execution_listenable>();
					ON_SCOPE_EXIT
					{
						Verse::Stm::StmRollbackAll();
						Phase->ClearSubscriptions();
					};

					Phase->SetPhase(EngineGameplay);

					TSharedRef<verse::FContentScope> ScopeA = verse::MakeContentScope(User);
					TSharedRef<verse::FContentScope> ScopeB = verse::MakeContentScope(OtherUser);
					{
						verse::FContentScopeGuard GuardA(ScopeA);
						User->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					}
					{
						verse::FContentScopeGuard GuardB(ScopeB);
						OtherUser->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					}
					ENTITY_TEST_EQUAL("Both subscriptions are registered", Phase->GetNumSubscriptions(), 2);

					// Cancelling ScopeA's subscription while ScopeB is active must remove ScopeA's cleanup delegate, not ScopeB's.
					{
						verse::FContentScopeGuard GuardB(ScopeB);
						User->CancelPredicts(verse::FExecutionContext::GetActiveContext());
					}
					ENTITY_TEST_EQUAL("ScopeA subscription cancelled", Phase->GetNumSubscriptions(), 1);
					ENTITY_TEST_TRUE("ScopeA has no remaining cleanup delegate", !ScopeA->OnContentScopeCleanup.IsBound());
					ENTITY_TEST_TRUE("ScopeB still retains its cleanup delegate", ScopeB->OnContentScopeCleanup.IsBound());

					// Terminating ScopeB after rolling back an open transaction discards ScopeB's subscription cleanly.
					{
						verse::FContentScopeGuard GuardB(ScopeB);
						++Verse::Stm::Detail::StmLevel;
						OtherUser->CancelPredicts(verse::FExecutionContext::GetActiveContext());
						Verse::Stm::StmRollbackAll();
						ENTITY_TEST_EQUAL("Rollback restored ScopeB subscription before scope termination", Phase->GetNumSubscriptions(), 1);
					}
					ScopeB->Terminate();
					ENTITY_TEST_EQUAL("Terminating ScopeB discarded its subscription", Phase->GetNumSubscriptions(), 0);

					// If ScopeA cancels ScopeC's subscription inside an open transaction and ScopeC terminates before ScopeA rolls back,
					// rolling back ScopeA's transaction must not re-register ScopeC's subscription.
					verse::test_phase_user* ThirdUser = NewObject<verse::test_phase_user>();
					TSharedRef<verse::FContentScope> ScopeC = verse::MakeContentScope(ThirdUser);
					{
						verse::FContentScopeGuard GuardC(ScopeC);
						ThirdUser->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					}
					ENTITY_TEST_EQUAL("ScopeC subscription registered", Phase->GetNumSubscriptions(), 1);
					{
						verse::FContentScopeGuard GuardA(ScopeA);
						++Verse::Stm::Detail::StmLevel;
						ThirdUser->CancelPredicts(verse::FExecutionContext::GetActiveContext());
						ScopeC->Terminate();
						Verse::Stm::StmRollbackAll();
					}
					ENTITY_TEST_EQUAL("Cross-scope rollback does not re-register terminated ScopeC subscription", Phase->GetNumSubscriptions(), 0);

					// Subscribing after the active scope has already terminated binds no cleanup delegate and registers nothing.
					TSharedRef<verse::FContentScope> ScopeD = verse::MakeContentScope(ThirdUser);
					{
						verse::FContentScopeGuard GuardD(ScopeD);
						ScopeD->Terminate();
						ThirdUser->InitPredicts(verse::FExecutionContext::GetActiveContext(), Phase);
					}
					ENTITY_TEST_EQUAL("Subscribing under terminated ScopeD registers nothing", Phase->GetNumSubscriptions(), 0);
					ENTITY_TEST_TRUE("Subscribing under terminated ScopeD leaves no cleanup delegate", !ScopeD->OnContentScopeCleanup.IsBound());

					ExecutionManager->Execute();
					ENTITY_TEST_EQUAL("Terminated ScopeB callback never ran", OtherUser->PredictsExecuteCounter.Get(), 0LL);
					ENTITY_TEST_EQUAL("Terminated ScopeC callback never ran", ThirdUser->PredictsExecuteCounter.Get(), 0LL);
				});

				// Can't really do this
				/*It("VerseDefaultSubscribables", [this]()
				{
					UExecutionSubsystem::Get()->Reset();
					TNonNullPtr<verse::test_phase_user> User = NewObject<verse::test_phase_user>();

					UContentScopeRepository::FScopeGuard ScopeGuard(ContentScopeRepository.Get(), User);

					User->Init2(verse::FExecutionContext::GetActiveContext());

					UExecutionSubsystem::Get()->GetManager().Execute();

					ENTITY_TEST_EQUAL("Expect User->Counter2 to be 1", User->Counter2.Get(), 1);
				});*/

			});


		Describe("ContinuablePhases", [this]()
			{
				It("SuspendAndContinue", [this]()
					{
						// The window of a continuable phase only runs when the phase is continued
						uint32 WindowOrder = 0;

						FExecutionPhaseDependencies Deps;
						FContinuableExecutionPhase* Phase = TrackPhase(FContinuableExecutionPhase::Create(FName("ContinuablePhase"), Deps));

						FUpdateConnector Window = Phase->RegisterFunction([&](float DT)
							{
								WindowOrder = ExecutionOrder++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Window content should not run before the phase is continued", WindowOrder, 0);
						ENTITY_TEST_TRUE("Expecting the suspended phase to be continuable", Phase->CanBeContinued());

						Phase->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the window content to run on continue", WindowOrder, 1);

						ExecutionManager->Unregister(Window);
					});

				It("ChainedContinuablePhases", [this]()
					{
						// A continuable phase chained after a regular phase suspends the shared graph at its entry
						uint32 FirstWindowOrder = 0;
						uint32 SecondWindowOrder = 0;

						FExecutionPhaseDependencies Deps;
						FExecutionPhase* FirstPhase = TrackPhase(FExecutionPhase::Create(FName("FirstPhase"), Deps));

						Deps.RunAfterPhases.Add(FirstPhase);
						FContinuableExecutionPhase* SecondPhase = TrackPhase(FContinuableExecutionPhase::Create(FName("SecondPhase"), Deps));

						FUpdateConnector FirstWindow = FirstPhase->RegisterFunction([&](float DT)
							{
								FirstWindowOrder = ExecutionOrder++;
							});

						FUpdateConnector SecondWindow = SecondPhase->RegisterFunction([&](float DT)
							{
								SecondWindowOrder = ExecutionOrder++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Expecting the first phase window to run 1st", FirstWindowOrder, 1);
						ENTITY_TEST_EQUAL("Second phase window should not run before the phase is continued", SecondWindowOrder, 0);

						SecondPhase->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the second phase window to run on continue", SecondWindowOrder, 2);

						ExecutionManager->Unregister(FirstWindow);
						ExecutionManager->Unregister(SecondWindow);
					});

				It("StandAlonePhase", [this]()
					{
						// A stand alone phase lives in its own graph and can be continued at any time
						uint32 WindowRuns = 0;

						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("StandAlonePhase")));

						FUpdateConnector Window = Phase->RegisterFunction([&](float DT)
							{
								WindowRuns++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Window content should not run before the phase is continued", WindowRuns, 0);

						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Expecting the window content to run on continue", WindowRuns, 1);

						ENTITY_TEST_TRUE("Expecting the stand alone phase to be continuable at any time", Phase->CanBeContinued());
						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Expecting the window content to run again on demand", WindowRuns, 2);

						ExecutionManager->Unregister(Window);
					});

				It("ReEnterCompletedChainFromHead", [this]()
					{
						// Worlds ticked outside of (or multiple times per) BeginFrame/EndFrame re-enter
						// the completed chain from its stand alone head, then continue the chain in order
						uint32 HeadWindowRuns = 0;
						uint32 SecondWindowRuns = 0;

						FStandAloneExecutionPhase* HeadPhase = TrackPhase(FStandAloneExecutionPhase::Create(FName("ChainHeadPhase")));

						FExecutionPhaseDependencies Deps;
						Deps.RunAfterPhases.Add(HeadPhase);
						FContinuableExecutionPhase* SecondPhase = TrackPhase(FContinuableExecutionPhase::Create(FName("ChainSecondPhase"), Deps));

						FUpdateConnector HeadWindow = HeadPhase->RegisterFunction([&](float DT)
							{
								HeadWindowRuns++;
							});

						FUpdateConnector SecondWindow = SecondPhase->RegisterFunction([&](float DT)
							{
								SecondWindowRuns++;
							});

						// 1st tick is the normal suspended flow
						ExecutionManager->Execute();
						HeadPhase->Continue(0.0f);
						SecondPhase->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the head window to have run once", HeadWindowRuns, 1);
						ENTITY_TEST_EQUAL("Expecting the second window to have run once", SecondWindowRuns, 1);

						// 2nd tick without an Execute in between: the chain has completed, the stand
						// alone head re-enters it from the top and the chain continues in order
						HeadPhase->Continue(0.0f);
						SecondPhase->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the head window to have run again", HeadWindowRuns, 2);
						ENTITY_TEST_EQUAL("Expecting the second window to have run again", SecondWindowRuns, 2);

						ExecutionManager->Unregister(HeadWindow);
						ExecutionManager->Unregister(SecondWindow);
					});

				It("LinkedStandAlonePhase", [this]()
					{
						// A graph link runs the stand alone phase inline when the hosting graph reaches it
						uint32 HostOrder = 0;
						uint32 WindowOrder = 0;

						FUpdateConnector Host = ExecutionManager->RegisterFunction([&](float DT)
							{
								HostOrder = ExecutionOrder++;
							}, FUpdateDependencies());

						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("LinkedPhase")));

						FUpdateConnector Window = Phase->RegisterFunction([&](float DT)
							{
								WindowOrder = ExecutionOrder++;
							});

						FUpdateDependencies LinkDeps;
						LinkDeps.RunAfter.Add(Host);
						FUpdateConnector& Link = TrackConnector(ExecutionManager->RegisterGraphLink(FName("LinkedPhaseLink"), Phase->GetBegin(), LinkDeps));

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Expecting the host function to run 1st", HostOrder, 1);
						ENTITY_TEST_EQUAL("Expecting the linked stand alone window to run 2nd", WindowOrder, 2);

						// The linked phase can still be continued on demand
						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Expecting the window to run again on demand", WindowOrder, 3);

						ExecutionManager->Unregister(Window);
						// The link goes before its anchor (Host) and before the phase it runs, which the safety net destroys
						ExecutionManager->Unregister(Link);
						ExecutionManager->Unregister(Host);
					});

				It("RunFromANonSignalableGraphSeesLastFrameDeferredSignals", [this]()
					{
						// A node registered and signaled in the same frame keeps its signal deferred until the next Execute,
						// which delivers it at its top, before any node runs.
						// A Run of a stand alone graph issued from a node running at step 2 (the way a physics query flushes
						// the transform graphs) therefore sees last frame's signal, while Run itself delivers nothing.
						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("RunPhase")));
						FUpdateConnector& Source = TrackConnector(ExecutionManager->RegisterSyncNode(FName("RunSource"), /*bSignalable*/true, FUpdateDependencies()));
						ExecutionManager->Execute();

						uint32 GatedRuns = 0;
						uint32 GatedRunsSeenByRunner = 0;
						FUpdateDependencies GatedDeps;
						GatedDeps.SignaledBy.Add(Source);
						TrackConnector(Phase->RegisterFunction([&GatedRuns](float DT)
							{
								GatedRuns++;
							}, GatedDeps));
						// A floating root node runs at step 2 of the next Execute.
						// It runs the stand alone graph on demand and records what it saw.
						FUpdateConnector& Runner = TrackConnector(ExecutionManager->RegisterFunction([Phase, &GatedRuns, &GatedRunsSeenByRunner](float DT)
							{
								Phase->Run(DT);
								GatedRunsSeenByRunner = GatedRuns;
							}, FUpdateDependencies()));
						// Signaled while the gated node is still pending: the signal is deferred to the next Execute
						ExecutionManager->Signal(Source);

						// Execute places both nodes at its top and delivers the deferred signal right after,
						// then runs the runner at step 2, whose Run consumes the signal.
						// The stand alone graph itself is not run by Execute.
						ExecutionManager->Execute();
						ENTITY_TEST_EQUAL("Run from a non signalable graph's node sees last frame's deferred signal", GatedRunsSeenByRunner, 1);
						ENTITY_TEST_EQUAL("The gated node ran once, through the on-demand Run", GatedRuns, 1);

						// The signal was consumed by the Run: an explicit Continue has nothing left to run
						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Continue after the on-demand Run does not run the gated node again", GatedRuns, 1);
					});

				It("RunLeavesASameFrameDeferredSignalForTheNextExecute", [this]()
					{
						// A node registered and signaled from a running node stays pending for the rest of the frame.
						// A Run issued right after from that node delivers nothing:
						// the gated node does not run and its serial holds.
						// The next Execute delivers the signal at step 1 and stamps the node again.
						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("SameFrameRunPhase")));
						FUpdateConnector& Source = TrackConnector(ExecutionManager->RegisterSyncNode(FName("SameFrameRunSource"), /*bSignalable*/true, FUpdateDependencies()));
						ExecutionManager->Execute();

						uint32 GatedRuns = 0;
						uint32 GatedRunsSeenByRunner = 0;
						uint64 SerialAfterSignal = 0;
						uint64 SerialAfterRun = 0;
						uint64 SerialSeenNextFrame = 0;
						FUpdateConnector* Gated = nullptr;
						// A floating root node runs at step 2 of every Execute.
						// Its first run registers and signals the gated node, then runs the stand alone graph.
						// Its second run reads the serial the step 1 delivery left, then runs the graph again.
						TrackConnector(ExecutionManager->RegisterFunction([this, Phase, &Source, &Gated, &GatedRuns, &GatedRunsSeenByRunner, &SerialAfterSignal, &SerialAfterRun, &SerialSeenNextFrame](float DT)
							{
								if (Gated == nullptr)
								{
									// Gated by Source, never signaled here, so it runs only when signaled directly
									FUpdateDependencies GatedDeps;
									GatedDeps.SignaledBy.Add(Source);
									Gated = &TrackConnector(Phase->RegisterFunction([&GatedRuns](float DT)
										{
											GatedRuns++;
										}, GatedDeps));
									// Signaled directly, as a transform set signals its node.
									// A mid-run registration wires its SignaledBy edge only at the next drain,
									// so a signal on Source would not reach it yet.
									ExecutionManager->Signal(*Gated);
									SerialAfterSignal = ExecutionManager->GetSignalSerial(*Gated);
									Phase->Run(DT);
									SerialAfterRun = ExecutionManager->GetSignalSerial(*Gated);
								}
								else
								{
									SerialSeenNextFrame = ExecutionManager->GetSignalSerial(*Gated);
									Phase->Run(DT);
								}
								GatedRunsSeenByRunner = GatedRuns;
							}, FUpdateDependencies()));

						ExecutionManager->Execute();
						ENTITY_TEST_NOT_EQUAL("The signal stamps the pending gated node", SerialAfterSignal, uint64(0));
						ENTITY_TEST_EQUAL("Run leaves the serial of the deferred signal untouched", SerialAfterRun, SerialAfterSignal);
						ENTITY_TEST_EQUAL("Run from the registering node does not run the still pending gated node", GatedRunsSeenByRunner, 0);
						ENTITY_TEST_EQUAL("The gated node does not run in the frame that registered it", GatedRuns, 0);

						// The next Execute places the gated node and delivers its signal at step 1, ahead of the runner
						ExecutionManager->Execute();
						ENTITY_TEST_NOT_EQUAL("The step 1 delivery stamps the placed gated node again", SerialSeenNextFrame, SerialAfterSignal);
						ENTITY_TEST_NOT_EQUAL("The runner sees the delivered signal before its Run", SerialSeenNextFrame, uint64(0));
						ENTITY_TEST_EQUAL("The Run of the runner consumes the delivered signal once", GatedRuns, 1);

						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Continue after the delivery does not run the gated node again", GatedRuns, 1);
					});

				It("RunFromANonSignalableGraphMissesLastFrameDeferredSignalsOnFallback", [this]()
					{
						// Fallback order: Execute delivers the deferred signals after the non signalable graphs ran,
						// so a Run issued from one of their nodes still sees the gated node unsignaled.
						FScopedCVar<int32> FallbackDeliveryCVar(TEXT("EntityFrameWork.Execution.DeliverDeferredSignalsBeforeGraphs"), 0);

						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("FallbackRunPhase")));
						FUpdateConnector& Source = TrackConnector(ExecutionManager->RegisterSyncNode(FName("FallbackRunSource"), /*bSignalable*/true, FUpdateDependencies()));
						ExecutionManager->Execute();

						uint32 GatedRuns = 0;
						uint32 GatedRunsSeenByRunner = 0;
						FUpdateDependencies GatedDeps;
						GatedDeps.SignaledBy.Add(Source);
						TrackConnector(Phase->RegisterFunction([&GatedRuns](float DT)
							{
								GatedRuns++;
							}, GatedDeps));
						FUpdateConnector& Runner = TrackConnector(ExecutionManager->RegisterFunction([Phase, &GatedRuns, &GatedRunsSeenByRunner](float DT)
							{
								Phase->Run(DT);
								GatedRunsSeenByRunner = GatedRuns;
							}, FUpdateDependencies()));
						ExecutionManager->Signal(Source);

						// Execute places both nodes, runs the runner at step 2 ahead of the delivery, then delivers
						ExecutionManager->Execute();
						ENTITY_TEST_EQUAL("Run from a non signalable graph's node misses last frame's deferred signal", GatedRunsSeenByRunner, 0);
						ENTITY_TEST_EQUAL("Execute does not run a stand alone graph on its own", GatedRuns, 0);

						// The signal was delivered after the graphs ran: an explicit Continue now runs the gated node once
						Phase->Continue(0.0f);
						ENTITY_TEST_EQUAL("Continue after the delivery runs the gated node once", GatedRuns, 1);
					});

				It("RunFromInsideItsOwnGraphIsSkipped", [this]()
					{
						FStandAloneExecutionPhase* Phase = TrackPhase(FStandAloneExecutionPhase::Create(FName("ReentrantRunPhase")));

						// The node asks its own phase to run while the phase graph is running it
						uint32 Runs = 0;
						bool bInnerRunResult = true;
						FUpdateConnector& Node = TrackConnector(Phase->RegisterFunction([Phase, &Runs, &bInnerRunResult](float DT)
						{
							Runs++;
							bInnerRunResult = Phase->Run(DT);
						}, FUpdateDependencies()));

						// Place the node, then run the graph from outside
						ExecutionManager->Execute();
						const bool bOuterRunResult = Phase->Run(0.0f);

						ENTITY_TEST_TRUE("Run from outside the graph runs it", bOuterRunResult);
						ENTITY_TEST_FALSE("Run from one of the graph's own nodes is skipped", bInnerRunResult);
						ENTITY_TEST_EQUAL("The node ran once", Runs, 1);
					});
			});

		Describe("CompositePhases", [this]()
			{
				It("SubPhasesRunInOrder", [this]()
					{
						// Pre, Main and Post run in order; registering through the composite lands in Main, a phase
						// nested into Main runs inside the Main sub phase, and a phase ordered before the whole composite
						// runs before its Pre sub phase
						uint32 BeforeOrder = 0;
						uint32 PreOrder = 0;
						uint32 MainOrder = 0;
						uint32 NestedOrder = 0;
						uint32 PostOrder = 0;

						FExecutionPhaseDependencies Deps;
						FCompositeExecutionPhase* Composite = TrackPhase(FCompositeExecutionPhase::Create(FName("Composite"), Deps));

						// The sub phases are reached through the head-agnostic interface
						ICompositeExecutionPhase* SubPhases = Composite;

						Deps.OuterPhase = &SubPhases->GetMainPhase();
						FExecutionPhase* Nested = TrackPhase(FExecutionPhase::Create(FName("NestedInMain"), Deps));

						Deps.Reset();
						Deps.RunBeforePhases.Add(Composite);
						FExecutionPhase* Before = TrackPhase(FExecutionPhase::Create(FName("BeforeComposite"), Deps));

						// Registered in reverse sub phase order: the sub phases decide, not the registration order
						FUpdateConnector PostContent = SubPhases->GetPostPhase().RegisterFunction([this, &PostOrder](float DT)
							{
								PostOrder = ExecutionOrder++;
							});
						FUpdateConnector NestedContent = Nested->RegisterFunction([this, &NestedOrder](float DT)
							{
								NestedOrder = ExecutionOrder++;
							});
						FUpdateConnector MainContent = Composite->RegisterFunction([this, &MainOrder](float DT)
							{
								MainOrder = ExecutionOrder++;
							});
						FUpdateConnector PreContent = SubPhases->GetPrePhase().RegisterFunction([this, &PreOrder](float DT)
							{
								PreOrder = ExecutionOrder++;
							});
						FUpdateConnector BeforeContent = Before->RegisterFunction([this, &BeforeOrder](float DT)
							{
								BeforeOrder = ExecutionOrder++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Expecting the phase ordered before the composite to run 1st", BeforeOrder, 1);
						ENTITY_TEST_EQUAL("Expecting the Pre content to run 2nd", PreOrder, 2);
						ENTITY_TEST_TRUE("Expecting the Main content to run after Pre and before Post", MainOrder > PreOrder && MainOrder < PostOrder);
						ENTITY_TEST_TRUE("Expecting the nested phase to run after Pre and before Post", NestedOrder > PreOrder && NestedOrder < PostOrder);
						ENTITY_TEST_EQUAL("Expecting the Post content to run last", PostOrder, 5);

						ExecutionManager->Unregister(BeforeContent);
						ExecutionManager->Unregister(PreContent);
						ExecutionManager->Unregister(MainContent);
						ExecutionManager->Unregister(NestedContent);
						ExecutionManager->Unregister(PostContent);
					});

				It("EntryLinks", [this]()
					{
						// Stand alone graphs registered into the Pre sub phase run at the window entry, ahead of the
						// Main content whether it registered before or after the links
						uint32 FirstLinkedOrder = 0;
						uint32 SecondLinkedOrder = 0;
						uint32 EarlyContentOrder = 0;
						uint32 LateContentOrder = 0;

						// The links are released at the end of the test, before anything they target or anchor to
						FExecutionPhaseDependencies Deps;
						FContinuableCompositeExecutionPhase* Host = TrackPhase(FContinuableCompositeExecutionPhase::Create(FName("EntryLinkHost"), Deps));

						FUpdateConnector EarlyContent = Host->RegisterFunction([this, &EarlyContentOrder](float DT)
							{
								EarlyContentOrder = ExecutionOrder++;
							});

						FStandAloneExecutionPhase* FirstLinked = TrackPhase(FStandAloneExecutionPhase::Create(FName("FirstLinkedPhase")));
						FStandAloneExecutionPhase* SecondLinked = TrackPhase(FStandAloneExecutionPhase::Create(FName("SecondLinkedPhase")));

						FUpdateConnector FirstLinkedWindow = FirstLinked->RegisterFunction([this, &FirstLinkedOrder](float DT)
							{
								FirstLinkedOrder = ExecutionOrder++;
							});
						FUpdateConnector SecondLinkedWindow = SecondLinked->RegisterFunction([this, &SecondLinkedOrder](float DT)
							{
								SecondLinkedOrder = ExecutionOrder++;
							});

						FUpdateConnector& FirstLink = TrackConnector(Host->GetPrePhase().RegisterGraphLink(FName("FirstEntryLink"), FirstLinked->GetBegin()));
						FUpdateConnector& SecondLink = TrackConnector(Host->GetPrePhase().RegisterGraphLink(FName("SecondEntryLink"), SecondLinked->GetBegin()));

						FUpdateConnector LateContent = Host->RegisterFunction([this, &LateContentOrder](float DT)
							{
								LateContentOrder = ExecutionOrder++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Nothing should run before the host phase is continued", ExecutionOrder, 1);

						Host->Continue(0.0f);

						ENTITY_TEST_TRUE("Expecting the 1st linked window to run before the Main content", FirstLinkedOrder > 0 && FirstLinkedOrder < EarlyContentOrder && FirstLinkedOrder < LateContentOrder);
						ENTITY_TEST_TRUE("Expecting the 2nd linked window to run before the Main content", SecondLinkedOrder > 0 && SecondLinkedOrder < EarlyContentOrder && SecondLinkedOrder < LateContentOrder);
						ENTITY_TEST_EQUAL("Expecting the four updates to have run", ExecutionOrder, 5);

						ExecutionManager->Unregister(EarlyContent);
						ExecutionManager->Unregister(LateContent);
						ExecutionManager->Unregister(FirstLinkedWindow);
						ExecutionManager->Unregister(SecondLinkedWindow);
						ExecutionManager->Unregister(FirstLink);
						ExecutionManager->Unregister(SecondLink);
					});

				It("ExitLink", [this]()
					{
						// A stand alone graph linked between Main and Post runs after the Main content and before the Post content
						uint32 MainOrder = 0;
						uint32 LinkedOrder = 0;
						uint32 PostOrder = 0;

						FExecutionPhaseDependencies Deps;
						FCompositeExecutionPhase* Host = TrackPhase(FCompositeExecutionPhase::Create(FName("ExitLinkHost"), Deps));
						FStandAloneExecutionPhase* Linked = TrackPhase(FStandAloneExecutionPhase::Create(FName("ExitLinkedPhase")));

						FUpdateConnector MainContent = Host->RegisterFunction([this, &MainOrder](float DT)
							{
								MainOrder = ExecutionOrder++;
							});
						FUpdateConnector PostContent = Host->GetPostPhase().RegisterFunction([this, &PostOrder](float DT)
							{
								PostOrder = ExecutionOrder++;
							});
						FUpdateConnector LinkedWindow = Linked->RegisterFunction([this, &LinkedOrder](float DT)
							{
								LinkedOrder = ExecutionOrder++;
							});

						// Between two sub phases there is no window to register into: the manager places the link by its dependencies
						FUpdateDependencies LinkDeps;
						LinkDeps.RunAfter.Add(Host->GetMainPhase().GetEnd());
						LinkDeps.RunBefore.Add(Host->GetPostPhase().GetBegin());
						FUpdateConnector& Link = TrackConnector(ExecutionManager->RegisterGraphLink(FName("ExitLink"), Linked->GetBegin(), LinkDeps));

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Expecting the Main content to run 1st", MainOrder, 1);
						ENTITY_TEST_EQUAL("Expecting the linked window to run 2nd", LinkedOrder, 2);
						ENTITY_TEST_EQUAL("Expecting the Post content to run 3rd", PostOrder, 3);

						ExecutionManager->Unregister(MainContent);
						ExecutionManager->Unregister(PostContent);
						ExecutionManager->Unregister(LinkedWindow);
						ExecutionManager->Unregister(Link);
					});

				It("StandAloneComposite", [this]()
					{
						// A stand alone composite is continued on demand, runs its three sub phases each time and
						// carries the phases chained after it
						uint32 PreRuns = 0;
						uint32 MainRuns = 0;
						uint32 PostRuns = 0;
						uint32 ChainedRuns = 0;

						FStandAloneCompositeExecutionPhase* Composite = TrackPhase(FStandAloneCompositeExecutionPhase::Create(FName("StandAloneComposite")));

						FExecutionPhaseDependencies Deps;
						Deps.RunAfterPhases.Add(Composite);
						FExecutionPhase* Chained = TrackPhase(FExecutionPhase::Create(FName("ChainedAfterComposite"), Deps));

						FUpdateConnector PreContent = Composite->GetPrePhase().RegisterFunction([&PreRuns](float DT)
							{
								PreRuns++;
							});
						FUpdateConnector MainContent = Composite->RegisterFunction([&MainRuns](float DT)
							{
								MainRuns++;
							});
						FUpdateConnector PostContent = Composite->GetPostPhase().RegisterFunction([&PostRuns](float DT)
							{
								PostRuns++;
							});
						FUpdateConnector ChainedContent = Chained->RegisterFunction([&ChainedRuns](float DT)
							{
								ChainedRuns++;
							});

						ExecutionManager->Execute();

						ENTITY_TEST_EQUAL("Nothing should run before the composite is continued", PreRuns + MainRuns + PostRuns + ChainedRuns, 0);

						// The head kind API is reached through the interface, leaf or composite alike
						IContinuableExecutionPhase* Continuable = Composite;
						ENTITY_TEST_TRUE("Expecting the stand alone composite to be continuable at any time", Continuable->CanBeContinued());
						Continuable->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the Pre sub phase to have run once", PreRuns, 1);
						ENTITY_TEST_EQUAL("Expecting the Main sub phase to have run once", MainRuns, 1);
						ENTITY_TEST_EQUAL("Expecting the Post sub phase to have run once", PostRuns, 1);
						ENTITY_TEST_EQUAL("Expecting the chained phase to have run once", ChainedRuns, 1);

						Continuable->Continue(0.0f);

						ENTITY_TEST_EQUAL("Expecting the Pre sub phase to have run again", PreRuns, 2);
						ENTITY_TEST_EQUAL("Expecting the Main sub phase to have run again", MainRuns, 2);
						ENTITY_TEST_EQUAL("Expecting the Post sub phase to have run again", PostRuns, 2);
						ENTITY_TEST_EQUAL("Expecting the chained phase to have run again", ChainedRuns, 2);

						ExecutionManager->Unregister(PreContent);
						ExecutionManager->Unregister(MainContent);
						ExecutionManager->Unregister(PostContent);
						ExecutionManager->Unregister(ChainedContent);
					});
			});

		Describe("Registrar", [this]()
			{
				It("RegistersIntoAPhaseThroughTheInterface", [this]()
					{
						FExecutionPhaseDependencies Deps;
						FExecutionPhase* Phase = TrackPhase(FExecutionPhase::Create(FName("RegistrarPhase"), Deps));

						IExecutionRegistrar& Registrar = *Phase;
						FUpdateConnector Connector = Registrar.RegisterObject(Obj, &UExecTestObject::Update, FUpdateDependencies());

						ExecutionManager->Execute();
						Registrar.Unregister(Connector);

						ENTITY_TEST_TRUE("Expecting the object to run with the phase window", Obj->bHasRun);
						ENTITY_TEST_TRUE("Expecting the registrar to release the connector", !Connector.IsConnected());
					});

				It("RegistersIntoTheGlobalManagerThroughTheInterface", [this]()
					{
						// The global-manager target the phase-or-global resolvers fall back to without a world
						IExecutionRegistrar& Registrar = *ExecutionManager;
						FUpdateConnector Connector = Registrar.RegisterObject(Obj, &UExecTestObject::Update, FUpdateDependencies());

						ExecutionManager->Execute();
						ExecutionManager->Unregister(Connector);

						ENTITY_TEST_TRUE("Expecting the object to run floating in the manager", Obj->bHasRun);
					});

				It("RegistersNamedFunctionsOnBothPaths", [this]()
					{
						FExecutionPhaseDependencies Deps;
						FExecutionPhase* Phase = TrackPhase(FExecutionPhase::Create(FName("RegistrarPhase"), Deps));

						uint32 RunCount = 0;
						const auto CountRun = [&RunCount](float DT) { ++RunCount; };

						IExecutionRegistrar& PhaseRegistrar = *Phase;
						FUpdateConnector PhaseConnector = PhaseRegistrar.RegisterFunction(FName("RegistrarPhaseFn"), CountRun);

						IExecutionRegistrar& GlobalRegistrar = *ExecutionManager;
						FUpdateConnector GlobalConnector = GlobalRegistrar.RegisterFunction(FName("RegistrarGlobalFn"), CountRun);

						ExecutionManager->Execute();
						ExecutionManager->Unregister(PhaseConnector);
						ExecutionManager->Unregister(GlobalConnector);

						ENTITY_TEST_EQUAL("Expecting both the phase and global functions to run once", RunCount, 2);
					});
			});

		AfterEach([this]()
			{
				// Connectors first (links target and anchor into the phases), then the phases in reverse creation
				// order so dependents go before their dependencies
				for (TUniquePtr<FUpdateConnector>& Connector : ScratchConnectors)
				{
					if (Connector->IsConnected())
					{
						ExecutionManager->Unregister(*Connector);
					}
				}
				ScratchConnectors.Reset();

				for (int32 i = ScratchPhases.Num() - 1; i >= 0; --i)
				{
					IExecutionPhase::Destroy(ScratchPhases[i]);
				}
				ScratchPhases.Reset();

				if (Engine)
				{
					FExecutionPhase::Destroy(Engine);
				}
				if (EngineBegin)
				{
					FExecutionPhase::Destroy(EngineBegin);
				}
				if (EngineGameplay)
				{
					FExecutionPhase::Destroy(EngineGameplay);
				}
				if (EngineAnim)
				{
					FExecutionPhase::Destroy(EngineAnim);
				}
				if (EngineBeforePhysic)
				{
					FExecutionPhase::Destroy(EngineBeforePhysic);
				}
				if (EnginePhysic)
				{
					FExecutionPhase::Destroy(EnginePhysic);
				}
				if (EngineAfterPhysic)
				{
					FExecutionPhase::Destroy(EngineAfterPhysic);
				}
				if (EngineEnd)
				{
					FExecutionPhase::Destroy(EngineEnd);
				}

				UExecutionSubsystem::Get()->Reset();
				delete ExecutionManager;
				Obj = nullptr;
				Obj2 = nullptr;

				ContentScopeRepository->Shutdown();
				ContentScopeRepository = nullptr;
			});

		// Tests to add:
		//	Invalid phase creation
		//  Invalid node setup?
		//  Post manual creation extern node linkup validation?
	}

} // FExecutionManagerTest

#undef LOCTEXT_NAMESPACE
