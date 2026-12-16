// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.


#include "VerbTestSuite.h"
#include "Components/SceneComponent.h"
#include "Engine/World.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerState.h"
#include "Misc/AutomationTest.h"
#include "Tests/NetTestHelpers.h"
#include "VerbListenerHandle.h"
#include "VerbSubsystem.h"

bool FTestVerbFilter::Evaluate(const TConstStructView<FVerbMessageBase>& MessageData) const
{
	return !bShouldFailEvaluation;
}

UObject* ATestPawn::GetVerbParticipant() const
{
	// Redirect to the GameState: an object PlayerState standardization never produces
	return GetWorld()->GetGameState();
}

#if WITH_EDITOR
#if WITH_AUTOMATION_WORKER

BEGIN_DEFINE_SPEC(FVerbFrameworkTests, "VerbFramework.Native", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

struct FTestPlayer
{
	APlayerController* PlayerController = nullptr;
	ATestPawn* PlayerPawn = nullptr;
};

uint32 ClientId = 0;
TSharedPtr<UE::Net::FTestWorlds> TestWorld;

FTestPlayer ServerTestPlayer;

UE::Net::FTestWorldInstance::FContext ServerContext;
UE::Net::FTestWorldInstance::FContext ClientContext;

END_DEFINE_SPEC(FVerbFrameworkTests)

void FVerbFrameworkTests::Define()
{
	// Before each test, set up a fresh world
	BeforeEach([this]()
		{
			// Host projects may log these while a test world starts; they are unrelated to this plugin.
			AddExpectedErrorPlain(TEXT("ClientSetViewTarget"), EAutomationExpectedErrorFlags::Contains, -1);
			AddExpectedErrorPlain(TEXT("GameplayCueNotify"), EAutomationExpectedErrorFlags::Contains, -1);

			// Engine-only fixture: the default test world brings up a GameMode and GameState, which ATestPawn needs
			TestWorld = MakeShared<UE::Net::FTestWorlds>(EReplicationSystem::Iris);
			TestWorld->CreateAndConnectClient();

			ServerContext = TestWorld->Server.GetTestContext();
			ClientContext = TestWorld->Clients[ClientId].GetTestContext();

			ServerTestPlayer.PlayerPawn = ServerContext.World->SpawnActor<ATestPawn>(ATestPawn::StaticClass());
			ServerTestPlayer.PlayerController = TestWorld->GetServerPlayerControllerOfClient(ClientId);
			ServerTestPlayer.PlayerController->Possess(ServerTestPlayer.PlayerPawn);

			TestWorld->TickUntil([&]()
			{
				return TestWorld->DoesReplicatedObjectExistOnClient(ServerTestPlayer.PlayerController, ClientId);
			});

			TestWorld->TickAll(1);
		});

	// After each test, clean up the world
	AfterEach([this]()
		{
			TestWorld = nullptr;
		});

	// Native Expectations
	Describe("Native", [this]()
	{
		Describe("VerbFilter", [this]()
			{
				// Static Filter Tests
				Describe("Static", [this]()
					{
						It("Register and Unregister Verb Filter", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = 
									[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
										{
													
										};
								
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", HandleA);	
								UTEST_TRUE(TEXT("Register Verb Filter"), HandleA->IsRegistered());
								
								VerbSubsystem->UnregisterVerbFilter(HandleA);
								UTEST_TRUE(TEXT("Unregister Verb Filter"), !HandleA->IsRegistered());
										
								return true;
							});
						
						It("Register And Unregister Participant", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = 
									[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
										{
													
										};
								
								UVerbListenerHandle* Handle = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);	
								UTEST_TRUE(TEXT("Register Verb Filter"), Handle->IsRegistered());
												
								Handle->AddParticipant(ServerTestPlayer.PlayerController);
								bool bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Register Participant Controller", bRegistered);
												
								Handle->RemoveParticipant(ServerTestPlayer.PlayerController);
								bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Unregister Participant Controller", !bRegistered);
								
								// Register IVerbParticipant (in this case the pawn)
								Handle->AddParticipant(ServerTestPlayer.PlayerPawn);
								bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerPawn->GetVerbParticipant());
								UTEST_TRUE("Register Participant IVerbParticipant", bRegistered);
								
								// Now Unregister
								Handle->RemoveParticipant(ServerTestPlayer.PlayerPawn);
								bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerPawn->GetVerbParticipant());
								UTEST_TRUE("Unregister Participant IVerbParticipant", !bRegistered);
								
								VerbSubsystem->UnregisterVerbFilter(Handle);
												
								UTEST_TRUE("Unregister Verb Filter", !Handle->IsRegistered())
								return true;
							});
						
						It("Broadcast Message (Participant)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								bool bCallbackAReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&bCallbackAReceived, this](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										if (Author.Get() == ServerTestPlayer.PlayerController)
										{
											bCallbackAReceived = true;
										}
									};
								
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived, this](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										AGameStateBase* GameStateBase = Author->GetWorld()->GetGameState();
										if (Author.Get() == GameStateBase)
										{
											bCallbackBReceived = true;
										}
									};
								
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								
								UTEST_NOT_NULL("Valid Verb Handle A", HandleA);
								UTEST_NOT_NULL("Valid Verb Handle B", HandleB);
								
								UTEST_TRUE(TEXT("Register Verb Filter A"), HandleA->IsRegistered());
								UTEST_TRUE(TEXT("Register Verb Filter B"), HandleB->IsRegistered());
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerPawn, NewMessage);
								
								UTEST_TRUE("Failed Broadcast Message A", !bCallbackAReceived);
								UTEST_TRUE("Failed Broadcast Message B", !bCallbackBReceived);
								
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerPawn);
								
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerPawn, NewMessage);
								
								UTEST_TRUE("Successfully Broadcast Message A", bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcast Message B", bCallbackBReceived);
								
								VerbSubsystem->UnregisterVerbFilter(HandleA);
								VerbSubsystem->UnregisterVerbFilter(HandleB);
								return true;
							});
						
						It("Broadcast Message (Evaluation)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								bool bCallbackAReceived = false;
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&bCallbackAReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackAReceived = true;
									};
								
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackBReceived = true;
									};
								
								// Register filter as failing
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter_Failing>(MyFuncA);
								
								// Register filter as passing
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								
								
								UTEST_NOT_NULL("Valid Verb HandleA", HandleA);
								UTEST_NOT_NULL("Valid Verb HandleB", HandleB);
								UTEST_TRUE(TEXT("Register Verb Filter A"), HandleA->IsRegistered());
								UTEST_TRUE(TEXT("Register Verb Filter B"), HandleB->IsRegistered());
								
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerController);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								UTEST_TRUE("Failed Broadcast Message", !bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcasted Message", bCallbackBReceived);
								
								HandleA->Unregister();
								HandleB->Unregister();
								
								UTEST_TRUE(TEXT("UnRegister Handle A"), !HandleA->IsRegistered());
								UTEST_TRUE(TEXT("UnRegister Handle B"), !HandleB->IsRegistered());
								
								return true;
							});
						
						It("Broadcast Message (Self Unregistering Listener)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
								
								// The participant's only listener, so unregistering it from its own callback empties the array the broadcast is iterating.
								UVerbListenerHandle* Handle = nullptr;
								bool bCallbackReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = [&Handle, &bCallbackReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackReceived = true;
										Handle->Unregister();
									};
								
								Handle = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);
								UTEST_TRUE(TEXT("Register Verb Filter"), Handle->IsRegistered());
								
								Handle->AddParticipant(ServerTestPlayer.PlayerController);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								UTEST_TRUE("Successfully Broadcast Message", bCallbackReceived);
								UTEST_TRUE("Unregister Verb Filter", !Handle->IsRegistered());
								
								// Nothing is registered against the participant any more, so a second broadcast reaches no callback.
								bCallbackReceived = false;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								UTEST_TRUE("No Listeners Remain", !bCallbackReceived);
								
								return true;
							});
						
						It("Broadcast Message (Unregister With Sibling Listener)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
								
								UVerbListenerHandle* HandleA = nullptr;
								bool bCallbackAReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&HandleA, &bCallbackAReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackAReceived = true;
										HandleA->Unregister();
									};
								
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackBReceived = true;
									};
								
								HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								UTEST_NOT_NULL("Valid Verb Handle A", HandleA);
								UTEST_NOT_NULL("Valid Verb Handle B", HandleB);
								
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerController);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								// B still gets the message from the copy the array buffered when A removed itself.
								UTEST_TRUE("Successfully Broadcast Message A", bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcast Message B", bCallbackBReceived);
								UTEST_TRUE("Unregister Verb Filter A", !HandleA->IsRegistered());
								UTEST_TRUE("Register Verb Filter B", HandleB->IsRegistered());
								
								HandleB->Unregister();
								
								return true;
							});
						
						It("Broadcast Message (Listener Registers New Participant Mid-Dispatch)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
								
								// Enrolling new participants from A's callback grows the participant map and moves its entries mid-dispatch.
								// The arrays are held by shared pointer, so the loop's array and the author's entry must survive the move.
								constexpr int32 NumNewParticipants = 64;
								TArray<TObjectPtr<UObject>> NewParticipants;
								
								bool bCallbackCReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncC = [&bCallbackCReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackCReceived = true;
									};
								
								UVerbListenerHandle* HandleC = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncC);
								UTEST_NOT_NULL("Valid Verb Handle C", HandleC);
								
								bool bCallbackAReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&bCallbackAReceived, &NewParticipants, HandleC](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackAReceived = true;
										if (!NewParticipants.IsEmpty())
										{
											return;
										}
										
										// Brand new keys, so every one of these is an insertion into the map rather than a lookup of an existing entry.
										for (int32 Index = 0; Index < NumNewParticipants; ++Index)
										{
											UObject* NewParticipant = NewObject<UVerbTestParticipant>();
											NewParticipants.Add(NewParticipant);
											HandleC->AddParticipant(NewParticipant);
										}
									};
								
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackBReceived = true;
									};
								
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								UTEST_NOT_NULL("Valid Verb Handle A", HandleA);
								UTEST_NOT_NULL("Valid Verb Handle B", HandleB);
								
								// B is registered second, so its dispatch is the iteration that runs after A has grown the map.
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerController);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								UTEST_TRUE("Successfully Broadcast Message A", bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcast Message B", bCallbackBReceived);
								UTEST_EQUAL("Registered New Participants", HandleC->GetParticipants().Num(), NumNewParticipants);
								
								// The author's own array is still mapped and still holds both listeners after the map moved underneath it.
								bCallbackAReceived = false;
								bCallbackBReceived = false;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								UTEST_TRUE("Successfully Re-Broadcast Message A", bCallbackAReceived);
								UTEST_TRUE("Successfully Re-Broadcast Message B", bCallbackBReceived);
								
								// A participant enrolled mid-dispatch resolves to its own listener array.
								UTEST_FALSE("Enrolled New Participants", NewParticipants.IsEmpty());
								VerbSubsystem->BroadcastVerbMessage(NewParticipants.Last().Get(), NewMessage);
								UTEST_TRUE("Successfully Broadcast Message C", bCallbackCReceived);
								
								HandleA->Unregister();
								HandleB->Unregister();
								HandleC->Unregister();
								
								return true;
							});
						
						It("Broadcast Message (Author Destroyed Mid-Dispatch)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
								
								// Each callback destroys the author, so whichever listener runs first must be the only one that receives it.
								UObject* Participant = NewObject<UVerbTestParticipant>();
								UTEST_NOT_NULL("Valid Participant", Participant);
								
								int32 NumCallbacks = 0;
								// Registration takes the callback by move, so each listener gets its own copy.
								auto Callback = [&NumCallbacks](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										NumCallbacks++;
										Author.Get()->MarkAsGarbage();
									};
								
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = Callback;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = Callback;
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								UTEST_NOT_NULL("Valid Verb Handle A", HandleA);
								UTEST_NOT_NULL("Valid Verb Handle B", HandleB);
								
								HandleA->AddParticipant(Participant);
								HandleB->AddParticipant(Participant);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(Participant, NewMessage);
								
								UTEST_EQUAL("Only The First Listener Received The Author", NumCallbacks, 1);
								UTEST_FALSE("Author Destroyed", IsValid(Participant));
								
								HandleA->Unregister();
								HandleB->Unregister();
								UTEST_TRUE("Unregister Verb Filter A", !HandleA->IsRegistered());
								UTEST_TRUE("Unregister Verb Filter B", !HandleB->IsRegistered());
								
								return true;
							});
						
						It("Broadcast Message (Author Kept Mid-Dispatch)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
								
								// Control for the test above: the same two listeners both receive an author that stays valid.
								UObject* Participant = NewObject<UVerbTestParticipant>();
								UTEST_NOT_NULL("Valid Participant", Participant);
								
								int32 NumCallbacks = 0;
								// Registration takes the callback by move, so each listener gets its own copy.
								auto Callback = [&NumCallbacks](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										NumCallbacks++;
									};
								
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = Callback;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = Callback;
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterVerbFilter<FTestVerbFilter>(MyFuncB);
								UTEST_NOT_NULL("Valid Verb Handle A", HandleA);
								UTEST_NOT_NULL("Valid Verb Handle B", HandleB);
								
								HandleA->AddParticipant(Participant);
								HandleB->AddParticipant(Participant);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(Participant, NewMessage);
								
								UTEST_EQUAL("Both Listeners Received The Author", NumCallbacks, 2);
								
								HandleA->Unregister();
								HandleB->Unregister();
								UTEST_TRUE("Unregister Verb Filter A", !HandleA->IsRegistered());
								UTEST_TRUE("Unregister Verb Filter B", !HandleB->IsRegistered());
								
								return true;
							});
					});
				
				// Shared filter tests
				Describe("Shared", [this]()
					{
						It("Register and Unregister Verb Filter", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
					
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = 
									[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
										{
								
										};

								const TSharedStruct<FTestVerbFilter> VerbFilterInstance = TSharedStruct<FTestVerbFilter>::Make();
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterSharedVerbFilter(VerbFilterInstance, MyFuncA);
								
								// Confirm first registration
								UTEST_NOT_NULL("Valid Verb Handle", HandleA);
								UTEST_TRUE(TEXT("Register Verb Filter"), HandleA->IsRegistered());
								
								
								VerbSubsystem->UnregisterVerbFilter(HandleA);
								UTEST_TRUE(TEXT("Unregister Verb Filter"), !HandleA->IsRegistered());
					
								return true;
							});
				
						It("Register and Unregister Verb Participant", [this]()
						{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
					
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = [](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
							
									};
					
								TSharedStruct<FTestVerbFilter> VerbFilterInstance;
								VerbFilterInstance.Initialize();
								UVerbListenerHandle* Handle = VerbSubsystem->RegisterSharedVerbFilter(VerbFilterInstance, MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);
								UTEST_TRUE("Register Verb Filter", Handle->IsRegistered());
					
								Handle->AddParticipant(ServerTestPlayer.PlayerController);
								bool bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Register Participant", bRegistered);
					
								Handle->RemoveParticipant(ServerTestPlayer.PlayerController);
								bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Unregister Participant", !bRegistered);
					
								VerbSubsystem->UnregisterVerbFilter(Handle);
					
								UTEST_TRUE("Unregister Verb Filter", !Handle->IsRegistered())
								return true;
							});
				
						It("Broadcast Message (Participant)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
					
								bool bCallbackReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = [&bCallbackReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackReceived = true;
									};
						
								TSharedStruct<FTestVerbFilter> VerbFilterInstance;
								VerbFilterInstance.Initialize();
					
								UVerbListenerHandle* Handle = VerbSubsystem->RegisterSharedVerbFilter(VerbFilterInstance, MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);
								UTEST_TRUE("Register Verb Filter", Handle->IsRegistered());
					
								FTestVerbMessage NewMessage = FTestVerbMessage();
						
								// Broadcast - No Participant
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								UTEST_EQUAL("Failed Broadcast Message", bCallbackReceived, false)
					
								Handle->Unregister();
						
								return true;
							});		
				
						It("Broadcast Message (Evaluation)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								bool bCallbackAReceived = false;
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&bCallbackAReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackAReceived = true;
									};
								
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackBReceived = true;
									};
								
								TSharedStruct<FTestVerbFilter> TestFilterInstance = TSharedStruct<FTestVerbFilter>::Make();
								TestFilterInstance.Get().bShouldFailEvaluation = true;
								
								// Register filter
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterSharedVerbFilter(TestFilterInstance, MyFuncA);
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterSharedVerbFilter(TestFilterInstance, MyFuncB);
								UTEST_NOT_NULL("Valid Verb HandleA", HandleA);
								UTEST_NOT_NULL("Valid Verb HandleB", HandleB);
								UTEST_TRUE(TEXT("Register Verb Filter A"), HandleA->IsRegistered());
								UTEST_TRUE(TEXT("Register Verb Filter B"), HandleB->IsRegistered());
								
								// Add Participant
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerController);
								
								// Broadcast Message (This should fail on both because the shared filter is set to fail)
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								UTEST_TRUE("Failed Broadcast Message", !bCallbackAReceived);
								UTEST_TRUE("Failed Broadcast Message", !bCallbackBReceived);
								
								// Broadcast Message (this should pass on both because we mutate the filter to pass)
								TestFilterInstance.Get().bShouldFailEvaluation = false;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								UTEST_TRUE("Successfully Broadcasted Message", bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcasted Message", bCallbackBReceived);
								
								HandleA->Unregister();
								HandleB->Unregister();
								
								UTEST_TRUE(TEXT("UnRegister Handle A"), !HandleA->IsRegistered());
								UTEST_TRUE(TEXT("UnRegister Handle B"), !HandleB->IsRegistered());
								
								return true;
							});
					});
				
				// Instanced Filter Tests
				Describe("Instanced", [this]()
					{
						It("Register And Unregister Verb Filter", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = 
									[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
										{
													
										};
								
								TInstancedStruct<FVerbFilter> TestFilter = TInstancedStruct<FTestVerbFilter>::Make();
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterInstancedVerbFilter(TestFilter, MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", HandleA);	
								UTEST_TRUE(TEXT("Register Verb Filter"), HandleA->IsRegistered());
								
								VerbSubsystem->UnregisterVerbFilter(HandleA);
								UTEST_TRUE(TEXT("Unregister Verb Filter"), !HandleA->IsRegistered());
										
								return true;
							});
						
						It("Register And Unregister Participant", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = 
									[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
										{
													
										};
								
								TInstancedStruct<FVerbFilter> TestFilter = TInstancedStruct<FTestVerbFilter>::Make();
								UVerbListenerHandle* Handle = VerbSubsystem->RegisterInstancedVerbFilter(TestFilter, MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);	
								UTEST_TRUE(TEXT("Register Verb Filter"), Handle->IsRegistered());
												
								Handle->AddParticipant(ServerTestPlayer.PlayerController);
								bool bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Register Participant", bRegistered);
												
								Handle->RemoveParticipant(ServerTestPlayer.PlayerController);
								bRegistered = Handle->GetParticipants().Contains(ServerTestPlayer.PlayerController);
								UTEST_TRUE("Unregister Participant", !bRegistered);
												
								VerbSubsystem->UnregisterVerbFilter(Handle);
												
								UTEST_TRUE("Unregister Verb Filter", !Handle->IsRegistered())
								return true;
							});
						
						It("Broadcast Message (Participant)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								bool bCallbackReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFunc = [&bCallbackReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackReceived = true;
									};
								
								TInstancedStruct<FVerbFilter> TestFilter = TInstancedStruct<FTestVerbFilter>::Make();
								UVerbListenerHandle* Handle = VerbSubsystem->RegisterInstancedVerbFilter(TestFilter, MyFunc);
								UTEST_NOT_NULL("Valid Verb Handle", Handle);	
								UTEST_TRUE(TEXT("Register Verb Filter"), Handle->IsRegistered());
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								UTEST_TRUE("Failed Broadcast Message", !bCallbackReceived);
								
								VerbSubsystem->UnregisterVerbFilter(Handle);
								return true;
							});
						
						It("Broadcast Message (Evaluation)", [this]()
							{
								UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
								UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
										
								bool bCallbackAReceived = false;
								bool bCallbackBReceived = false;
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncA = [&bCallbackAReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackAReceived = true;
									};
								
								TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&, double)> MyFuncB = [&bCallbackBReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData, double Delta)
									{
										bCallbackBReceived = true;
									};
								
								TInstancedStruct<FTestVerbFilter> TestFilterInstance = TInstancedStruct<FTestVerbFilter>::Make();
								FTestVerbFilter& TestFilter = TestFilterInstance.GetMutable();
								TestFilter.bShouldFailEvaluation = true;
								
								// Register filter as failing
								UVerbListenerHandle* HandleA = VerbSubsystem->RegisterInstancedVerbFilter(TestFilterInstance, MyFuncA);
								
								// Register filter as passing
								TestFilter.bShouldFailEvaluation = false;
								UVerbListenerHandle* HandleB = VerbSubsystem->RegisterInstancedVerbFilter(TestFilterInstance, MyFuncB);
								
								
								UTEST_NOT_NULL("Valid Verb HandleA", HandleA);
								UTEST_NOT_NULL("Valid Verb HandleB", HandleB);
								UTEST_TRUE(TEXT("Register Verb Filter A"), HandleA->IsRegistered());
								UTEST_TRUE(TEXT("Register Verb Filter B"), HandleB->IsRegistered());
								
								HandleA->AddParticipant(ServerTestPlayer.PlayerController);
								HandleB->AddParticipant(ServerTestPlayer.PlayerController);
								
								FTestVerbMessage NewMessage;
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, NewMessage);
								
								UTEST_TRUE("Failed Broadcast Message", !bCallbackAReceived);
								UTEST_TRUE("Successfully Broadcasted Message", bCallbackBReceived);
								
								HandleA->Unregister();
								HandleB->Unregister();
								UTEST_TRUE(TEXT("UnRegister Handle A"), !HandleA->IsRegistered());
								UTEST_TRUE(TEXT("UnRegister Handle B"), !HandleB->IsRegistered());
								
								return true;
							});
					});
			});
			
		Describe("MessageType", [this]()
			{
				It("Register and Unregister Message Type", [this]()
					{
						UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
						UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
														
						TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> MyFunc = 
							[](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData)
								{
																	
								};
												
						UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbMessage<FTestVerbMessage>(MyFunc);
						UTEST_NOT_NULL("Valid Verb Handle", HandleA);	
						UTEST_TRUE(TEXT("Register Verb Filter"), HandleA->IsRegistered());
												
						VerbSubsystem->UnregisterVerbFilter(HandleA);
						UTEST_TRUE(TEXT("Unregister Verb Filter"), !HandleA->IsRegistered());
														
						return true;
					});
				
				It("Broadcast Message (Simple)", [this]()
					{
						UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
						UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);
												
						bool bCallbackReceived = false;
						TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> MyFunc = 
							[&bCallbackReceived](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase> MessageData)
								{
									bCallbackReceived = true;										
								};
																
						UVerbListenerHandle* HandleA = VerbSubsystem->RegisterVerbMessage<FTestVerbMessage>(MyFunc);
						UTEST_NOT_NULL("Valid Verb Handle", HandleA);	
						UTEST_TRUE(TEXT("Register Verb Filter"), HandleA->IsRegistered());
						
						HandleA->AddParticipant(ServerTestPlayer.PlayerController);
						
						FTestVerbMessage TestVerbMessage;
						VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, TestVerbMessage);
						UTEST_TRUE("Successfully Broadcasted Message", bCallbackReceived);
						
						VerbSubsystem->UnregisterVerbFilter(HandleA);
						return true;
					});
			});

		// Core matching rules, independent of any bridge module
		Describe("Core", [this]()
			{
				It("Native listener matches the exact author only", [this]()
					{
						UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
						UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);

						APlayerState* PlayerState = ServerTestPlayer.PlayerController->PlayerState;
						UTEST_NOT_NULL("Player State", PlayerState);

						int32 CallCount = 0;
						UObject* ReceivedAuthor = nullptr;
						TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> MyFunc =
							[&CallCount, &ReceivedAuthor](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData)
								{
									++CallCount;
									ReceivedAuthor = Author.Get();
								};

						UVerbListenerHandle* Handle = VerbSubsystem->RegisterVerbMessage<FTestVerbMessage>(MyFunc);
						UTEST_NOT_NULL("Valid Verb Handle", Handle);
						Handle->AddParticipant(PlayerState);

						// The controller keys to the PlayerState's bucket but is not itself a participant
						FTestVerbMessage Message;
						VerbSubsystem->BroadcastVerbMessage(ServerTestPlayer.PlayerController, Message);
						UTEST_EQUAL("Controller author reaches no listener", CallCount, 0);

						VerbSubsystem->BroadcastVerbMessage(PlayerState, Message);
						UTEST_EQUAL("PlayerState author reaches the listener once", CallCount, 1);
						UTEST_TRUE("Received author is the PlayerState", ReceivedAuthor == PlayerState);

						Handle->Unregister();
						return true;
					});

				It("Component participant without PlayerState keys to itself", [this]()
					{
						AActor* OwnerActor = ServerContext.World->SpawnActor<AActor>();
						UTEST_NOT_NULL("Owner Actor", OwnerActor);
						// UActorComponent itself is abstract; any concrete component outered to the actor is equivalent here
						UActorComponent* Component = NewObject<USceneComponent>(OwnerActor);

						// Standardization finds no PlayerState in the outer chain, so the key keeps the component itself
						const FVerbParticipantKey ParticipantKey(Component);
						UTEST_TRUE("Component keys to itself", ParticipantKey.ResolveParticipant() == Component);

						OwnerActor->Destroy();
						return true;
					});

				It("Resolver returning invalid struct dispatches to no native listener", [this]()
					{
						UVerbSubsystem* VerbSubsystem = UVerbSubsystem::Get(ServerContext.World);
						UTEST_NOT_NULL("Verb Subsystem", VerbSubsystem);

						APlayerState* PlayerState = ServerTestPlayer.PlayerController->PlayerState;
						UTEST_NOT_NULL("Player State", PlayerState);

						int32 InvalidResolverCallCount = 0;
						TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> InvalidResolverFunc =
							[&InvalidResolverCallCount](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData)
								{
									++InvalidResolverCallCount;
								};

						UVerbListenerHandle* InvalidResolverHandle = VerbSubsystem->RegisterVerbMessage<FTestVerbMessage_InvalidResolver>(InvalidResolverFunc);
						UTEST_NOT_NULL("Valid Invalid Resolver Handle", InvalidResolverHandle);
						InvalidResolverHandle->AddParticipant(PlayerState);

						// Control: message type listeners match child types, so this one would also hear the invalid resolver message if it dispatched
						int32 BaseTypeCallCount = 0;
						TFunction<void(TNonNullPtr<UObject>, const TConstStructView<FVerbMessageBase>&)> BaseTypeFunc =
							[&BaseTypeCallCount](TNonNullPtr<UObject> Author, const TConstStructView<FVerbMessageBase>& MessageData)
								{
									++BaseTypeCallCount;
								};

						UVerbListenerHandle* BaseTypeHandle = VerbSubsystem->RegisterVerbMessage<FTestVerbMessage>(BaseTypeFunc);
						UTEST_NOT_NULL("Valid Base Type Handle", BaseTypeHandle);
						BaseTypeHandle->AddParticipant(PlayerState);

						FTestVerbMessage_InvalidResolver InvalidResolverMessage;
						VerbSubsystem->BroadcastVerbMessage(PlayerState, InvalidResolverMessage);
						UTEST_EQUAL("Invalid resolver message reaches no listener of its type", InvalidResolverCallCount, 0);
						UTEST_EQUAL("Invalid resolver message reaches no base type listener", BaseTypeCallCount, 0);

						FTestVerbMessage ResolvedMessage;
						VerbSubsystem->BroadcastVerbMessage(PlayerState, ResolvedMessage);
						UTEST_EQUAL("Control message reaches the base type listener", BaseTypeCallCount, 1);

						InvalidResolverHandle->Unregister();
						BaseTypeHandle->Unregister();
						return true;
					});
			});
	});
}

#endif // WITH_AUTOMATION_WORKER
#endif // WITH_EDITOR
