// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/LambdaStep.h"
#include "Online/Lobbies.h"
#include "OnlineCatchHelper.h"

// Pins which ILobbies events FLobbiesNull emits during CreateLobby, JoinLobby and LeaveLobby (OnUILobbyJoinRequested is not observed).
// Every case is Null-only: its first statement SKIPs on any other service and off desktop. The [suite_lobbies]
// interface gate runs before that SKIP, so the NotForLicensees test configs disable [lobbynull] for every other service
// and for platforms where the Null cases are not yet proven. Not tagged [Lobby], which the Null test config disables.
// Each case subscribes before its first lobby op; the delegates capture a shared event log by value, and the handles are
// released at the end of the case (or by their destructors if the case ends early).
// Pins current Null behaviour: FLobbiesNull emits no lobby events. This differs from the ILobbies docs; see the hidden [.]
// case below. When Null is fixed, update these pins and un-hide that case.
#define LOBBY_NULL_EVENTS_TAG "[suite_lobbies][lobbynull][lobbynullevents]"
#define LOBBY_NULL_EVENTS_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, LOBBY_NULL_EVENTS_TAG __VA_ARGS__)

namespace LobbyNullEventsTests
{
	using namespace UE::Online;

	enum class ELobbyEvent : uint8
	{
		Joined,
		Left,
		MemberJoined,
		MemberLeft,
		LeaderChanged,
		SchemaChanged,
		AttributesChanged,
		MemberAttributesChanged,
		InvitationAdded,
		InvitationRemoved,
		Num
	};

	const char* const LobbyEventNames[] =
	{
		"OnLobbyJoined",
		"OnLobbyLeft",
		"OnLobbyMemberJoined",
		"OnLobbyMemberLeft",
		"OnLobbyLeaderChanged",
		"OnLobbySchemaChanged",
		"OnLobbyAttributesChanged",
		"OnLobbyMemberAttributesChanged",
		"OnLobbyInvitationAdded",
		"OnLobbyInvitationRemoved",
	};
	static_assert(UE_ARRAY_COUNT(LobbyEventNames) == (int32)ELobbyEvent::Num, "One name per observed lobby event");

	// Payload of one received event: the lobby id and the account the event names (member, leader or local invitee; unset otherwise).
	struct FLobbyEventRecord
	{
		FLobbyId LobbyId;
		FAccountId AccountId;
	};

	// Shared between the test steps and the event delegates (captured by value, so a late broadcast cannot touch a dead case).
	struct FLobbyEventLog
	{
		TArray<FLobbyEventRecord> Records[(int32)ELobbyEvent::Num];

		void Add(ELobbyEvent Event, const FLobbyId& LobbyId, const FAccountId& AccountId)
		{
			Records[(int32)Event].Add(FLobbyEventRecord{ LobbyId, AccountId });
		}

		const TArray<FLobbyEventRecord>& Get(ELobbyEvent Event) const
		{
			return Records[(int32)Event];
		}
	};

	// Subscribes to the 10 lobby events (not OnUILobbyJoinRequested); every delegate appends to Log.
	void SubscribeAllLobbyEvents(const IOnlineServicesPtr& OnlineSubsystem, const TSharedRef<FLobbyEventLog>& Log, TArray<FOnlineEventDelegateHandle>& OutHandles)
	{
		ILobbiesPtr Lobbies = OnlineSubsystem->GetLobbiesInterface();
		REQUIRE(Lobbies);

		OutHandles.Emplace(Lobbies->OnLobbyJoined().Add([Log](const FLobbyJoined& Event)
			{
				Log->Add(ELobbyEvent::Joined, Event.Lobby->LobbyId, FAccountId());
			}));
		OutHandles.Emplace(Lobbies->OnLobbyLeft().Add([Log](const FLobbyLeft& Event)
			{
				Log->Add(ELobbyEvent::Left, Event.Lobby->LobbyId, FAccountId());
			}));
		OutHandles.Emplace(Lobbies->OnLobbyMemberJoined().Add([Log](const FLobbyMemberJoined& Event)
			{
				Log->Add(ELobbyEvent::MemberJoined, Event.Lobby->LobbyId, Event.Member->AccountId);
			}));
		OutHandles.Emplace(Lobbies->OnLobbyMemberLeft().Add([Log](const FLobbyMemberLeft& Event)
			{
				Log->Add(ELobbyEvent::MemberLeft, Event.Lobby->LobbyId, Event.Member->AccountId);
			}));
		OutHandles.Emplace(Lobbies->OnLobbyLeaderChanged().Add([Log](const FLobbyLeaderChanged& Event)
			{
				Log->Add(ELobbyEvent::LeaderChanged, Event.Lobby->LobbyId, Event.Leader->AccountId);
			}));
		OutHandles.Emplace(Lobbies->OnLobbySchemaChanged().Add([Log](const FLobbySchemaChanged& Event)
			{
				Log->Add(ELobbyEvent::SchemaChanged, Event.Lobby->LobbyId, FAccountId());
			}));
		OutHandles.Emplace(Lobbies->OnLobbyAttributesChanged().Add([Log](const FLobbyAttributesChanged& Event)
			{
				Log->Add(ELobbyEvent::AttributesChanged, Event.Lobby->LobbyId, FAccountId());
			}));
		OutHandles.Emplace(Lobbies->OnLobbyMemberAttributesChanged().Add([Log](const FLobbyMemberAttributesChanged& Event)
			{
				Log->Add(ELobbyEvent::MemberAttributesChanged, Event.Lobby->LobbyId, Event.Member->AccountId);
			}));
		OutHandles.Emplace(Lobbies->OnLobbyInvitationAdded().Add([Log](const FLobbyInvitationAdded& Event)
			{
				Log->Add(ELobbyEvent::InvitationAdded, Event.Lobby->LobbyId, Event.LocalAccountId);
			}));
		OutHandles.Emplace(Lobbies->OnLobbyInvitationRemoved().Add([Log](const FLobbyInvitationRemoved& Event)
			{
				Log->Add(ELobbyEvent::InvitationRemoved, Event.Lobby->LobbyId, Event.LocalAccountId);
			}));
	}

	// CHECKs that none of the 10 observed lobby events has fired so far; AfterStep names the last op in the failure message.
	void CheckNoLobbyEvents(const FLobbyEventLog& Log, const char* AfterStep)
	{
		for (int32 Index = 0; Index < (int32)ELobbyEvent::Num; ++Index)
		{
			INFO("After " << AfterStep << ": " << LobbyEventNames[Index]);
			CHECK(Log.Records[Index].Num() == 0);
		}
	}

	// Creates a lobby under LocalName and stores its id in OutLobbyId; the step fails if CreateLobby fails.
	void AddCreateLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, FName LocalName, FLobbyId& OutLobbyId)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, LocalName, &OutLobbyId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FCreateLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LocalName = LocalName;
				Params.SchemaId = TEXT("test");
				Params.MaxMembers = 2;
				Params.JoinPolicy = ELobbyJoinPolicy::PublicAdvertised;
				Params.bPresenceEnabled = false;

				OnlineSubsystem->GetLobbiesInterface()->CreateLobby(MoveTemp(Params))
					.OnComplete([&OutLobbyId, Promise = MoveTemp(Promise)](const TOnlineResult<FCreateLobby>& Result)
						{
							// CHECK, not REQUIRE: this runs inside the op's completion callback.
							CHECK_OP(Result);
							const bool bCreated = Result.IsOk() && Result.GetOkValue().Lobby.IsValid();
							if (bCreated)
							{
								OutLobbyId = Result.GetOkValue().Lobby->LobbyId;
							}
							Promise->SetValue(bCreated);
						});
			});
	}

	// Joins LobbyId (read when the step runs) under LocalName and stores the result once the op completes; a later step checks it.
	void AddJoinLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, const FLobbyId& LobbyId, FName LocalName, TOptional<TOnlineResult<FJoinLobby>>& OutResult)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, &LobbyId, LocalName, &OutResult](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FJoinLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LocalName = LocalName;
				Params.LobbyId = LobbyId;
				Params.bPresenceEnabled = false;

				OnlineSubsystem->GetLobbiesInterface()->JoinLobby(MoveTemp(Params))
					.OnComplete([&OutResult, Promise = MoveTemp(Promise)](const TOnlineResult<FJoinLobby>& Result)
						{
							OutResult.Emplace(Result);
							Promise->SetValue(true);
						});
			});
	}

	// Leaves LobbyId (read when the step runs); the step fails if LeaveLobby fails.
	void AddLeaveLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, const FLobbyId& LobbyId)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, &LobbyId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FLeaveLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LobbyId = LobbyId;

				OnlineSubsystem->GetLobbiesInterface()->LeaveLobby(MoveTemp(Params))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveLobby>& Result)
						{
							CHECK_OP(Result);
							Promise->SetValue(Result.IsOk());
						});
			});
	}

	// Number of GetJoinedLobbies entries with LobbyId (only this case's own lobby is counted).
	int32 CountJoinedEntries(const IOnlineServicesPtr& OnlineSubsystem, const FAccountId& AccountId, const FLobbyId& LobbyId)
	{
		TOnlineResult<FGetJoinedLobbies> Result = OnlineSubsystem->GetLobbiesInterface()->GetJoinedLobbies({ AccountId });
		REQUIRE_OP(Result);
		int32 Count = 0;
		for (const TSharedRef<const FLobby>& Lobby : Result.GetOkValue().Lobbies)
		{
			if (Lobby->LobbyId == LobbyId)
			{
				++Count;
			}
		}
		return Count;
	}
}

LOBBY_NULL_EVENTS_TEST_CASE("Null CreateLobby then LeaveLobby fires none of the lobby events")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins which lobby events the Null lobbies implementation emits");
	}

	using namespace LobbyNullEventsTests;

	const FName NameA("LobbyNullEvents_CreateLeave_A");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TSharedRef<FLobbyEventLog> EventLog = MakeShared<FLobbyEventLog>();
	TArray<FOnlineEventDelegateHandle> EventHandles;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	LoginPipeline.EmplaceLambda([EventLog, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			SubscribeAllLobbyEvents(OnlineSubsystem, EventLog, EventHandles);
		});
	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the created lobby is listed once.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 1);
			// Pins current Null behaviour: FLobbiesNull emits no lobby events (differs from the ILobbies docs; see file header).
			CheckNoLobbyEvents(*EventLog, "CreateLobby");
		});
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the lobby is gone after LeaveLobby.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 0);
			// Pins current Null behaviour: FLobbiesNull emits no lobby events (differs from the ILobbies docs; see file header).
			CheckNoLobbyEvents(*EventLog, "LeaveLobby");
			EventHandles.Reset();
		});

	RunToCompletion();
}

LOBBY_NULL_EVENTS_TEST_CASE("Null CreateLobby, JoinLobby with a new LocalName, then LeaveLobby fires none of the lobby events")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins which lobby events the Null lobbies implementation emits");
	}

	using namespace LobbyNullEventsTests;

	const FName NameA("LobbyNullEvents_Join_A");
	const FName NameB("LobbyNullEvents_Join_B");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinResult;
	TSharedRef<FLobbyEventLog> EventLog = MakeShared<FLobbyEventLog>();
	TArray<FOnlineEventDelegateHandle> EventHandles;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	LoginPipeline.EmplaceLambda([EventLog, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			SubscribeAllLobbyEvents(OnlineSubsystem, EventLog, EventHandles);
		});
	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the created lobby is listed once.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 1);
			// Pins current Null behaviour: FLobbiesNull emits no lobby events (differs from the ILobbies docs; see file header).
			CheckNoLobbyEvents(*EventLog, "CreateLobby");
		});
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, JoinResult);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId, &JoinResult](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the join succeeds for the created lobby and Null lists it once per local name (A, B).
			REQUIRE(JoinResult.IsSet());
			CHECK_OP(JoinResult.GetValue());
			if (JoinResult->IsOk() && JoinResult->GetOkValue().Lobby.IsValid())
			{
				CHECK(JoinResult->GetOkValue().Lobby->LobbyId == LobbyId);
			}
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 2);
			// Pins current Null behaviour: FLobbiesNull emits no lobby events (differs from the ILobbies docs; see file header).
			CheckNoLobbyEvents(*EventLog, "JoinLobby");
		});
	// Cleanup: Null removes only the last LocalName (hidden case in LobbyNullJoinTests.cpp); the other entry goes away with the per-case services instance.
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Pins current Null behaviour: FLobbiesNull emits no lobby events (differs from the ILobbies docs; see file header).
			CheckNoLobbyEvents(*EventLog, "LeaveLobby");
			EventHandles.Reset();
		});

	RunToCompletion();
}

// [.] Null bug (JIRA to be filed by a person): FLobbiesNull::CreateLobby / LeaveLobby broadcast no OnLobbyJoined / OnLobbyMemberJoined / OnLobbyLeft, which the ILobbies event docs promise. JoinLobby has the same gap and is not covered here. Un-hide when fixed.
LOBBY_NULL_EVENTS_TEST_CASE("Null CreateLobby fires OnLobbyJoined and OnLobbyMemberJoined, and LeaveLobby fires OnLobbyLeft, as ILobbies documents", "[.]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: checks the lobby events the Null lobbies implementation emits against the ILobbies docs");
	}

	using namespace LobbyNullEventsTests;

	const FName NameA("LobbyNullEvents_Documented_A");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TSharedRef<FLobbyEventLog> EventLog = MakeShared<FLobbyEventLog>();
	TArray<FOnlineEventDelegateHandle> EventHandles;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	LoginPipeline.EmplaceLambda([EventLog, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			SubscribeAllLobbyEvents(OnlineSubsystem, EventLog, EventHandles);
		});
	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the created lobby is listed once.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 1);

			const TArray<FLobbyEventRecord>& Joined = EventLog->Get(ELobbyEvent::Joined);
			CHECK(Joined.Num() == 1);
			if (Joined.Num() == 1)
			{
				CHECK(Joined[0].LobbyId == LobbyId);
			}
			const TArray<FLobbyEventRecord>& MemberJoined = EventLog->Get(ELobbyEvent::MemberJoined);
			CHECK(MemberJoined.Num() == 1);
			if (MemberJoined.Num() == 1)
			{
				CHECK(MemberJoined[0].LobbyId == LobbyId);
				CHECK(MemberJoined[0].AccountId == AccountId);
			}
		});
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);
	LoginPipeline.EmplaceLambda([EventLog, &AccountId, &LobbyId, &EventHandles](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the lobby is gone after LeaveLobby.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 0);

			const TArray<FLobbyEventRecord>& Left = EventLog->Get(ELobbyEvent::Left);
			CHECK(Left.Num() == 1);
			if (Left.Num() == 1)
			{
				CHECK(Left[0].LobbyId == LobbyId);
			}
			EventHandles.Reset();
		});

	RunToCompletion();
}
