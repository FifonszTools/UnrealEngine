// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"

#include "HAL/PlatformTime.h"
#include "Helpers/LambdaStep.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/Guid.h"
#include "Online/Lobbies.h"
#include "Online/OnlineAsyncOpHandle.h"
#include "Online/OnlineServicesLog.h"

#define LOBBY_NULL_FIND_TAG "[suite_lobbies][lobbynull][lobbynullfind]"
#define LOBBY_NULL_FIND_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, LOBBY_NULL_FIND_TAG __VA_ARGS__)

// Pins what FLobbiesNull::FindLobbies returns today. Null searches with the OnlineBase LAN beacon (UDP, default port 14001,
// LAN only) and completes only when the beacon search times out (LAN_QUERY_TIMEOUT, 5 s), inside the 60 s pipeline timeout.
// Every case is Null-only: its first statement SKIPs on any other service and off desktop. The [suite_lobbies]
// interface gate runs before that SKIP, so the NotForLicensees test configs disable [lobbynull] for every other service
// and for platforms where the Null cases are not yet proven. Not tagged [Lobby], which the Null test config disables.
// Every case uses unique lobby local names and a unique attribute value, checks only its own lobbies (another process on
// the subnet may host a Null lobby and answer the search) and leaves every lobby it created (no REQUIRE between a create
// and its leave).

namespace LobbyNullFindTestsPrivate
{
	using namespace UE::Online;

	// [OnlineServices.Lobbies] in the OnlineTests config: schema "Test" has the Int64 lobby attribute LobbyCreateTime.
	static const FSchemaId TestSchemaId("Test");
	static const FSchemaAttributeId LobbyCreateTimeAttributeId("LobbyCreateTime");

	// The beacon search completes only on its LAN_QUERY_TIMEOUT (5 s; keep MinSearchSeconds below it, OnlineBase LANBeacon.h);
	// an earlier completion means the beacon search did not run; a search that fails to start crashes today
	// (FLobbiesNull::FindLobbies dereferences the handle FindLANSession cleared).
	static constexpr double MinSearchSeconds = 4.0;

	static FName MakeUniqueLobbyName(const TCHAR* CaseName)
	{
		return FName(*FString::Printf(TEXT("LobbyNullFind_%s_%s"), CaseName, *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	}

	// A unique positive int32 per case (fits the int32 the Null LAN packet carries): Int64 attributes go out as int32
	// (NboSerializerCommonSvc.cpp:25), so a larger value could never match after a search round trip and the attribute
	// checks would pass vacuously. Drawn from a GUID so it differs per process and per case.
	static int64 MakeUniqueCreateTime()
	{
		return static_cast<int64>(FGuid::NewGuid().A & static_cast<uint32>(MAX_int32)) | 1;
	}

	// Filled by a FindLobbies completion callback; shared so the callback never touches freed test state.
	struct FFindOutcome
	{
		TOptional<TOnlineResult<FFindLobbies>> Result;
		double ElapsedSeconds = 0.0;
		int32 NumCompletions = 0;
	};

	// Creates a lobby under LocalName with LobbyCreateTime = CreateTime and stores it in OutLobby; the step fails if CreateLobby fails.
	static void AddCreateLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, FName LocalName, int64 CreateTime, TSharedPtr<const FLobby>& OutLobby)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, LocalName, CreateTime, &OutLobby](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FCreateLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LocalName = LocalName;
				Params.SchemaId = TestSchemaId;
				Params.MaxMembers = 2;
				Params.JoinPolicy = ELobbyJoinPolicy::PublicAdvertised;
				Params.Attributes.Add(LobbyCreateTimeAttributeId, FSchemaVariant(CreateTime));

				OnlineSubsystem->GetLobbiesInterface()->CreateLobby(MoveTemp(Params))
					.OnComplete([&OutLobby, Promise = MoveTemp(Promise)](const TOnlineResult<FCreateLobby>& Result)
						{
							// CHECK, not REQUIRE: this runs inside the op's completion callback.
							CHECK_OP(Result);
							const bool bCreated = Result.IsOk() && Result.GetOkValue().Lobby.IsValid();
							if (bCreated)
							{
								OutLobby = Result.GetOkValue().Lobby;
							}
							Promise->SetValue(bCreated);
						});
			});
	}

	// Calls FindLobbies once and waits for it to complete; Outcome holds the result and how long the op took.
	static void AddFindLobbiesStep(FTestPipeline& Pipeline, const FAccountId& AccountId, const TSharedRef<FFindOutcome>& Outcome)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, Outcome](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				FFindLobbies::Params Params;
				Params.LocalAccountId = AccountId;

				const double StartSeconds = FPlatformTime::Seconds();
				OnlineSubsystem->GetLobbiesInterface()->FindLobbies(MoveTemp(Params))
					.OnComplete([Outcome, StartSeconds, Promise = MoveTemp(Promise)](const TOnlineResult<FFindLobbies>& Result)
						{
							Outcome->Result.Emplace(Result);
							Outcome->ElapsedSeconds = FPlatformTime::Seconds() - StartSeconds;
							if (++Outcome->NumCompletions == 1)
							{
								Promise->SetValue(true);
							}
						});
			});
	}

	// Leaves Lobby (read when the step runs, skipped if the create failed); the step fails if LeaveLobby fails.
	static void AddLeaveLobbyStep(FTestPipeline& Pipeline, const FAccountId& AccountId, const TSharedPtr<const FLobby>& Lobby)
	{
		Pipeline.EmplaceAsyncLambda([&AccountId, &Lobby](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
			{
				if (!Lobby.IsValid())
				{
					Promise->SetValue(true);
					return;
				}

				FLeaveLobby::Params Params;
				Params.LocalAccountId = AccountId;
				Params.LobbyId = Lobby->LobbyId;

				OnlineSubsystem->GetLobbiesInterface()->LeaveLobby(MoveTemp(Params))
					.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveLobby>& Result)
						{
							CHECK_OP(Result);
							Promise->SetValue(Result.IsOk());
						});
			});
	}

	// Number of GetJoinedLobbies entries with LobbyId (only this case's own lobby is counted).
	static int32 CountJoinedEntries(const IOnlineServicesPtr& OnlineSubsystem, const FAccountId& AccountId, const FLobbyId& LobbyId)
	{
		TOnlineResult<FGetJoinedLobbies> Result = OnlineSubsystem->GetLobbiesInterface()->GetJoinedLobbies({ AccountId });
		CHECK_OP(Result);
		int32 Count = 0;
		if (Result.IsOk())
		{
			for (const TSharedRef<const FLobby>& Lobby : Result.GetOkValue().Lobbies)
			{
				if (Lobby->LobbyId == LobbyId)
				{
					++Count;
				}
			}
		}
		return Count;
	}

	// Whether a successful search listed a lobby carrying this case's unique LobbyCreateTime value.
	static bool FoundLobbyWithCreateTime(const TOnlineResult<FFindLobbies>& Result, int64 CreateTime)
	{
		if (Result.IsOk())
		{
			for (const TSharedRef<const FLobby>& Lobby : Result.GetOkValue().Lobbies)
			{
				const FSchemaVariant* Value = Lobby->Attributes.Find(LobbyCreateTimeAttributeId);
				if (Value && *Value == FSchemaVariant(CreateTime))
				{
					return true;
				}
			}
		}
		return false;
	}

	// Checks one search outcome against what FLobbiesNull::OnLANSearchTimeout produces: Ok only with at least one lobby
	// (answered by another process on the subnet), else Unknown; and it ran the full beacon search.
	static void CheckSearchCompletedOnTimeout(const FFindOutcome& Outcome)
	{
		CHECK(Outcome.NumCompletions == 1);
		CHECK(Outcome.ElapsedSeconds >= MinSearchSeconds);
		if (Outcome.Result.IsSet())
		{
			const TOnlineResult<FFindLobbies>& Result = Outcome.Result.GetValue();
			CHECK((Result.IsOk() ? !Result.GetOkValue().Lobbies.IsEmpty() : Result.GetErrorValue() == Errors::Unknown()));
		}
	}
}

LOBBY_NULL_FIND_TEST_CASE("Null FindLobbies run by the process hosting a lobby completes on the beacon timeout without listing that lobby")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the Null LAN beacon search while the same services instance hosts a lobby");
	}

	using namespace LobbyNullFindTestsPrivate;

	// FLobbiesNull::OnLANSearchTimeout logs expected Warnings.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	const FName LocalName = MakeUniqueLobbyName(TEXT("Host"));
	const int64 CreateTime = MakeUniqueCreateTime();
	INFO("LobbyCreateTime " << CreateTime);
	FAccountId AccountId;
	TSharedPtr<const FLobby> Lobby;
	TSharedRef<FFindOutcome> Find = MakeShared<FFindOutcome>();

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	AddCreateLobbyStep(LoginPipeline, AccountId, LocalName, CreateTime, Lobby);
	AddFindLobbiesStep(LoginPipeline, AccountId, Find);
	LoginPipeline.EmplaceLambda([&AccountId, &Lobby, Find, CreateTime](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the lobby was created and is still joined after the search.
			CHECK(Lobby.IsValid());
			if (Lobby.IsValid())
			{
				CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, Lobby->LobbyId) == 1);
			}

			CHECK(Find->Result.IsSet());
			CheckSearchCompletedOnTimeout(*Find);
			if (Find->Result.IsSet())
			{
				// Pins current FLobbiesNull::FindLobbies behaviour: FLANSession::Search stops the hosting beacon (LANBeacon.cpp:338-341),
				// so this services instance does not answer its own query and never lists its own lobby; open question for the plugin owner.
				CHECK(!FoundLobbyWithCreateTime(Find->Result.GetValue(), CreateTime));
			}
		});
	AddLeaveLobbyStep(LoginPipeline, AccountId, Lobby);

	RunToCompletion();
}

LOBBY_NULL_FIND_TEST_CASE("Null FindLobbies with no hosted lobby completes on the beacon timeout with Unknown unless another host answers")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the Null LAN beacon search result when the services instance hosts no lobby");
	}

	using namespace LobbyNullFindTestsPrivate;

	// FLobbiesNull::OnLANSearchTimeout logs expected Warnings.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	const FName LocalName = MakeUniqueLobbyName(TEXT("NoHost"));
	const int64 CreateTime = MakeUniqueCreateTime();
	INFO("LobbyCreateTime " << CreateTime);
	FAccountId AccountId;
	TSharedPtr<const FLobby> Lobby;
	TSharedRef<FFindOutcome> Find = MakeShared<FFindOutcome>();

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	// Create and leave a lobby first so the search runs after this case's own lobby is gone.
	AddCreateLobbyStep(LoginPipeline, AccountId, LocalName, CreateTime, Lobby);
	AddLeaveLobbyStep(LoginPipeline, AccountId, Lobby);
	LoginPipeline.EmplaceLambda([&AccountId, &Lobby](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Positive control: the create succeeded, and the leave removed it.
			CHECK(Lobby.IsValid());
			if (Lobby.IsValid())
			{
				CHECK(CountJoinedEntries(OnlineSubsystem, AccountId, Lobby->LobbyId) == 0);
			}
		});
	AddFindLobbiesStep(LoginPipeline, AccountId, Find);
	LoginPipeline.EmplaceLambda([Find, CreateTime](const IOnlineServicesPtr& OnlineSubsystem)
		{
			REQUIRE(Find->Result.IsSet());
			// Pins current FLobbiesNull::OnLANSearchTimeout behaviour: with no response the op completes with Unknown, not an
			// empty result (LobbiesNull.cpp:432), after the full beacon search; open question for the plugin owner.
			CheckSearchCompletedOnTimeout(*Find);
			CHECK(!FoundLobbyWithCreateTime(Find->Result.GetValue(), CreateTime));
		});

	RunToCompletion();
}

LOBBY_NULL_FIND_TEST_CASE("Null FindLobbies called twice before the first completes shares the in-flight search")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins how the Null LAN beacon search handles a second FindLobbies call while one is in flight");
	}

	using namespace LobbyNullFindTestsPrivate;

	// FLobbiesNull::OnLANSearchTimeout logs expected Warnings.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogOnlineServices, ELogVerbosity::Error);

	FAccountId AccountId;
	TSharedRef<FFindOutcome> FirstFind = MakeShared<FFindOutcome>();
	TSharedRef<FFindOutcome> SecondFind = MakeShared<FFindOutcome>();
	TSharedRef<FFindOutcome> LaterFind = MakeShared<FFindOutcome>();
	TSharedRef<TArray<EAsyncOpState>> StatesAfterCalls = MakeShared<TArray<EAsyncOpState>>();

	FTestPipeline& LoginPipeline = GetLoginPipeline({ AccountId });

	LoginPipeline.EmplaceAsyncLambda([&AccountId, FirstFind, SecondFind, StatesAfterCalls](FAsyncLambdaResult Promise, const IOnlineServicesPtr& OnlineSubsystem)
		{
			const double StartSeconds = FPlatformTime::Seconds();
			// Completes the step once both ops have completed (each callback counts its own completions).
			auto MakeOnComplete = [FirstFind, SecondFind, StartSeconds, Promise](const TSharedRef<FFindOutcome>& Outcome)
			{
				return [FirstFind, SecondFind, Outcome, StartSeconds, Promise](const TOnlineResult<FFindLobbies>& Result)
				{
					Outcome->Result.Emplace(Result);
					Outcome->ElapsedSeconds = FPlatformTime::Seconds() - StartSeconds;
					++Outcome->NumCompletions;
					if (FirstFind->NumCompletions == 1 && SecondFind->NumCompletions == 1 && Outcome->NumCompletions == 1)
					{
						Promise->SetValue(true);
					}
				};
			};

			ILobbiesPtr Lobbies = OnlineSubsystem->GetLobbiesInterface();
			TOnlineAsyncOpHandle<FFindLobbies> FirstHandle = Lobbies->FindLobbies({ AccountId });
			TOnlineAsyncOpHandle<FFindLobbies> SecondHandle = Lobbies->FindLobbies({ AccountId });
			StatesAfterCalls->Add(FirstHandle.GetState());
			StatesAfterCalls->Add(SecondHandle.GetState());
			FirstHandle.OnComplete(MakeOnComplete(FirstFind));
			SecondHandle.OnComplete(MakeOnComplete(SecondFind));
		});
	// Positive control: once the shared search has completed, a new call starts a search of its own.
	AddFindLobbiesStep(LoginPipeline, AccountId, LaterFind);
	LoginPipeline.EmplaceLambda([FirstFind, SecondFind, LaterFind, StatesAfterCalls](const IOnlineServicesPtr& OnlineSubsystem)
		{
			// Pins current FLobbiesNull::FindLobbies behaviour: while a search is in flight a second call returns a handle to the
			// same op (LobbiesNull.cpp:124, "todo: errors"), so neither call has completed when both return and both complete
			// together; open question for the plugin owner. The interface does not expose op identity, so the shared result is checked.
			REQUIRE(StatesAfterCalls->Num() == 2);
			CHECK((*StatesAfterCalls)[0] != EAsyncOpState::Complete);
			CHECK((*StatesAfterCalls)[1] != EAsyncOpState::Complete);

			REQUIRE(FirstFind->Result.IsSet());
			REQUIRE(SecondFind->Result.IsSet());
			CheckSearchCompletedOnTimeout(*FirstFind);
			CheckSearchCompletedOnTimeout(*SecondFind);

			const TOnlineResult<FFindLobbies>& FirstResult = FirstFind->Result.GetValue();
			const TOnlineResult<FFindLobbies>& SecondResult = SecondFind->Result.GetValue();
			REQUIRE(FirstResult.IsOk() == SecondResult.IsOk());
			if (FirstResult.IsOk())
			{
				const TArray<TSharedRef<const FLobby>>& FirstLobbies = FirstResult.GetOkValue().Lobbies;
				const TArray<TSharedRef<const FLobby>>& SecondLobbies = SecondResult.GetOkValue().Lobbies;
				REQUIRE(FirstLobbies.Num() == SecondLobbies.Num());
				for (int32 Index = 0; Index < FirstLobbies.Num(); ++Index)
				{
					// Same op, same result: the very same lobby objects.
					CHECK(FirstLobbies[Index] == SecondLobbies[Index]);
				}
			}
			else
			{
				CHECK(FirstResult.GetErrorValue() == SecondResult.GetErrorValue());
			}

			REQUIRE(LaterFind->Result.IsSet());
			CheckSearchCompletedOnTimeout(*LaterFind);
		});

	RunToCompletion();
}
