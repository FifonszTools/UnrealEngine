// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/LambdaStep.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Online/Lobbies.h"
#include "Online/OnlineServicesLog.h"
#include "OnlineCatchHelper.h"

// Pins what FLobbiesNull::JoinLobby does today for a known id, a local-name clash, an unknown id and a presence lobby.
// Every case is Null-only: its first statement SKIPs on any other service and off desktop. The [suite_lobbies]
// interface gate runs before that SKIP, so the NotForLicensees test configs disable [lobbynull] for every other service
// and for platforms where the Null cases are not yet proven. Not tagged [Lobby], which the Null test config disables.
// Null CreateLobby hosts the OnlineBase LAN beacon (UDP, default port 14001, LAN only); these cases never search, so a
// create failing with Unknown points at the beacon socket.
#define LOBBY_NULL_JOIN_TAG "[suite_lobbies][lobbynull][lobbynulljoin]"
#define LOBBY_NULL_JOIN_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, LOBBY_NULL_JOIN_TAG __VA_ARGS__)

namespace LobbyNullJoinTests
{
	using namespace UE::Online;

	// Creates a lobby under LocalName and stores its id in OutLobbyId; the step fails if CreateLobby fails.
	void AddCreateLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, FName LocalName, bool bPresenceEnabled, FLobbyId& OutLobbyId)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, LocalName, bPresenceEnabled, &OutLobbyId](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FCreateLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LocalName = LocalName;
				Params.SchemaId = TEXT("test");
				Params.MaxMembers = 2;
				Params.JoinPolicy = ELobbyJoinPolicy::PublicAdvertised;
				Params.bPresenceEnabled = bPresenceEnabled;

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
	void AddJoinLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, const FLobbyId& LobbyId, FName LocalName, bool bPresenceEnabled, TOptional<TOnlineResult<FJoinLobby>>& OutResult)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, &LobbyId, LocalName, bPresenceEnabled, &OutResult](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FJoinLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LocalName = LocalName;
				Params.LobbyId = LobbyId;
				Params.bPresenceEnabled = bPresenceEnabled;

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

LOBBY_NULL_JOIN_TEST_CASE("Null JoinLobby with a new LocalName joins the lobby the user created and lists it once per local name")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: joins a lobby by id from the lobbies the Null services instance holds itself");
	}

	using namespace LobbyNullJoinTests;

	const FName NameA("LobbyNullJoin_Success_A");
	const FName NameB("LobbyNullJoin_Success_B");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinResult;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, false, LobbyId);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, false, JoinResult);
	LoginPipeline.EmplaceLambda([&AccountId, &LobbyId, &JoinResult, NameB](const IOnlineServicesPtr& OnlineSubsystem)
		{
			REQUIRE(JoinResult.IsSet());
			REQUIRE_OP(JoinResult.GetValue());
			const TSharedPtr<const FLobby>& Lobby = JoinResult->GetOkValue().Lobby;
			REQUIRE(Lobby.IsValid());
			CHECK(Lobby->LobbyId == LobbyId);
			CHECK(Lobby->OwnerAccountId == AccountId);
			// Pins current FLobbiesNull::JoinLobby behaviour: AddNamedLobby sets the shared lobby's LocalName to the join name.
			CHECK(Lobby->LocalName == NameB);
			// Pins current FLobbiesNull::GetJoinedLobbies behaviour: one entry per NamedLobbies key, so A and B both list the lobby.
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 2);
		});
	// Cleanup: Null removes only the last LocalName (see hidden case below); the other entry goes away with the per-case services instance.
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);

	RunToCompletion();
}

LOBBY_NULL_JOIN_TEST_CASE("Null JoinLobby with a LocalName already in use fails with RequestFailure")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the Null JoinLobby error for a local name that already holds a lobby");
	}

	using namespace LobbyNullJoinTests;

	// FLobbiesNull::JoinLobby logs an expected Warning ("Lobby with name ... already exists").
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	const FName NameA("LobbyNullJoin_NameInUse_A");
	const FName NameB("LobbyNullJoin_NameInUse_B");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinNewNameResult;
	TOptional<TOnlineResult<FJoinLobby>> JoinUsedNameResult;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, false, LobbyId);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, false, JoinNewNameResult);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameA, false, JoinUsedNameResult);
	LoginPipeline.EmplaceLambda([&AccountId, &LobbyId, &JoinNewNameResult, &JoinUsedNameResult](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the same lobby joins under the unused name B.
			REQUIRE(JoinNewNameResult.IsSet());
			CHECK_OP(JoinNewNameResult.GetValue());

			REQUIRE(JoinUsedNameResult.IsSet());
			REQUIRE(JoinUsedNameResult->IsError());
			CHECK(JoinUsedNameResult->GetErrorValue() == UE::Online::Errors::RequestFailure());
			// The failed join adds no entry: still one per name (A, B).
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 2);
		});
	// Cleanup: Null removes only the last LocalName (see hidden case below); the other entry goes away with the per-case services instance.
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);

	RunToCompletion();
}

LOBBY_NULL_JOIN_TEST_CASE("Null JoinLobby with a LobbyId that was never created fails with RequestFailure")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the Null JoinLobby error for a lobby id the Null services instance does not hold");
	}

	using namespace LobbyNullJoinTests;

	// FLobbiesNull::JoinLobby logs an expected Warning ("Failed to find a lobby with ID ...").
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	const FName NameA("LobbyNullJoin_UnknownId_A");
	const FName NameB("LobbyNullJoin_UnknownId_B");
	const FName NameC("LobbyNullJoin_UnknownId_C");
	FAccountId AccountId;
	FLobbyId LobbyId;
	// Default-constructed: an id the lobby id registry never issued, so FLobbiesNull's lobby map cannot hold it.
	const FLobbyId UnknownLobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinKnownResult;
	TOptional<TOnlineResult<FJoinLobby>> JoinUnknownResult;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, false, LobbyId);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, false, JoinKnownResult);
	AddJoinLobbyStep(LoginPipeline, AccountId, UnknownLobbyId, NameC, false, JoinUnknownResult);
	LoginPipeline.EmplaceLambda([&JoinKnownResult, &JoinUnknownResult](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: a created lobby id joins under a new name.
			REQUIRE(JoinKnownResult.IsSet());
			CHECK_OP(JoinKnownResult.GetValue());

			REQUIRE(JoinUnknownResult.IsSet());
			REQUIRE(JoinUnknownResult->IsError());
			CHECK(JoinUnknownResult->GetErrorValue() == UE::Online::Errors::RequestFailure());
		});
	// Cleanup: Null removes only the last LocalName (see hidden case below); the other entry goes away with the per-case services instance.
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);

	RunToCompletion();
}

LOBBY_NULL_JOIN_TEST_CASE("Null JoinLobby with bPresenceEnabled fails with InvalidState while the user has a presence lobby")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the Null JoinLobby error when the user already has a presence lobby");
	}

	using namespace LobbyNullJoinTests;

	// FLobbiesNull::JoinLobby logs an expected Warning ("bPresenceEnabled was set to true, but there is already a presence Lobby").
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogTemp, ELogVerbosity::Error);

	const FName NameA("LobbyNullJoin_Presence_A");
	const FName NameB("LobbyNullJoin_Presence_B");
	const FName NameC("LobbyNullJoin_Presence_C");
	FAccountId AccountId;
	FLobbyId LobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinPresenceResult;
	TOptional<TOnlineResult<FJoinLobby>> JoinNoPresenceResult;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, true, LobbyId);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, true, JoinPresenceResult);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameC, false, JoinNoPresenceResult);
	LoginPipeline.EmplaceLambda([&JoinPresenceResult, &JoinNoPresenceResult](const IOnlineServicesPtr& OnlineSubsystem)
		{
			REQUIRE(JoinPresenceResult.IsSet());
			REQUIRE(JoinPresenceResult->IsError());
			CHECK(JoinPresenceResult->GetErrorValue() == UE::Online::Errors::InvalidState());

			// Positive control: the same join without bPresenceEnabled succeeds.
			REQUIRE(JoinNoPresenceResult.IsSet());
			CHECK_OP(JoinNoPresenceResult.GetValue());
		});
	// Cleanup: Null removes only the last LocalName (see hidden case below); the other entry goes away with the per-case services instance.
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);

	RunToCompletion();
}

// [.] Null bug FORT-1215123: FLobbiesNull::RemoveLobbyFromId removes only the lobby's last LocalName, so a lobby joined
// under 2 local names stays in GetJoinedLobbies after LeaveLobby. Un-hide when fixed.
LOBBY_NULL_JOIN_TEST_CASE("Null LeaveLobby for every local name removes the lobby from GetJoinedLobbies", "[.]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: a user joins a lobby they created under a second local name only on Null");
	}

	using namespace LobbyNullJoinTests;

	const FName NameSingle("LobbyNullJoin_Leave_Single");
	const FName NameA("LobbyNullJoin_Leave_A");
	const FName NameB("LobbyNullJoin_Leave_B");
	FAccountId AccountId;
	FLobbyId SingleLobbyId;
	FLobbyId LobbyId;
	TOptional<TOnlineResult<FJoinLobby>> JoinResult;

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	// Positive control: a lobby held under one local name is gone after one LeaveLobby.
	AddCreateLobbyStep(LoginPipeline, AccountId, NameSingle, false, SingleLobbyId);
	AddLeaveLobbyStep(LoginPipeline, AccountId, SingleLobbyId);
	LoginPipeline.EmplaceLambda([&AccountId, &SingleLobbyId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, SingleLobbyId) == 0);
		});

	AddCreateLobbyStep(LoginPipeline, AccountId, NameA, false, LobbyId);
	AddJoinLobbyStep(LoginPipeline, AccountId, LobbyId, NameB, false, JoinResult);
	LoginPipeline.EmplaceLambda([&AccountId, &LobbyId, &JoinResult](const IOnlineServicesPtr& OnlineSubsystem)
		{
			REQUIRE(JoinResult.IsSet());
			REQUIRE_OP(JoinResult.GetValue());
			REQUIRE(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 2);
		});
	// One LeaveLobby per local name (A and B).
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);
	AddLeaveLobbyStep(LoginPipeline, AccountId, LobbyId);
	LoginPipeline.EmplaceLambda([&AccountId, &LobbyId](const IOnlineServicesPtr& OnlineSubsystem)
		{
			CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, LobbyId) == 0);
		});

	RunToCompletion();
}
