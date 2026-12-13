// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineCatchHelper.h"

#include "Logging/LogScopedVerbosityOverride.h"
#include "Misc/DateTime.h"
#include "Misc/Guid.h"
#include "Online/Lobbies.h"
#include "Online/OnlineAsyncOp.h"

#define LOBBY_NULL_CREATE_TAG "[suite_lobbies][lobbynull][lobbynullcreate]"
#define LOBBY_NULL_CREATE_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, LOBBY_NULL_CREATE_TAG __VA_ARGS__)

// Pins what FLobbiesNull::CreateLobby / GetJoinedLobbies / LeaveLobby and the FLobbiesCommon presence lobby helpers do today.
// Every case is Null-only: its first statement SKIPs on any other service and off desktop. The [suite_lobbies]
// interface gate runs before that SKIP, so the NotForLicensees test configs disable [lobbynull] for every other service
// and for platforms where the Null cases are not yet proven. Not tagged [Lobby], which the Null test config disables.
// Null CreateLobby hosts the OnlineBase LAN beacon (UDP, default port 14001, LAN only); these cases never search, so a
// create failing with Unknown points at the beacon socket.
// Every case creates lobbies with unique local names, checks only its own LobbyIds and leaves every lobby it created,
// also after a failed check (no REQUIRE between a create and its leave).

namespace LobbyNullCreateLeaveTestsPrivate
{
	// [OnlineServices.Lobbies] in the OnlineTests config: schema "Test" (parent "LobbyBase") has the Int64 lobby attribute
	// LobbyCreateTime; its LobbyMember category has no attributes, so no user attributes are passed.
	static const FSchemaId TestSchemaId("Test");
	static const FSchemaAttributeId LobbyCreateTimeAttributeId("LobbyCreateTime");

	static FName MakeUniqueLobbyName(const TCHAR* CaseName)
	{
		return FName(*FString::Printf(TEXT("LobbyNullCreate_%s_%s"), CaseName, *FGuid::NewGuid().ToString(EGuidFormats::Digits)));
	}

	static FCreateLobby::Params MakeCreateParams(const FAccountId& AccountId, FName LocalName, bool bPresenceEnabled, int64 CreateTime)
	{
		FCreateLobby::Params Params;
		Params.LocalAccountId = AccountId;
		Params.LocalName = LocalName;
		Params.SchemaId = TestSchemaId;
		Params.bPresenceEnabled = bPresenceEnabled;
		Params.MaxMembers = 2;
		Params.JoinPolicy = ELobbyJoinPolicy::InvitationOnly;
		Params.Attributes.Add(LobbyCreateTimeAttributeId, FSchemaVariant(CreateTime));
		return Params;
	}

	// Async step: CreateLobby, expects success and stores the returned lobby in OutLobby.
	static TUniqueFunction<void(FAsyncLambdaResult, IOnlineServicesPtr)> MakeCreateLobbyStep(const FAccountId& AccountId, FName LocalName, bool bPresenceEnabled, int64 CreateTime, TSharedPtr<const FLobby>& OutLobby)
	{
		return [&AccountId, LocalName, bPresenceEnabled, CreateTime, &OutLobby](FAsyncLambdaResult Promise, IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!Lobbies)
			{
				FAIL_CHECK("No lobbies interface");
				Promise->SetValue(true);
				return;
			}
			Lobbies->CreateLobby(MakeCreateParams(AccountId, LocalName, bPresenceEnabled, CreateTime))
				.OnComplete([Promise = MoveTemp(Promise), &OutLobby](const TOnlineResult<FCreateLobby>& Result) mutable
				{
					CHECK_OP(Result);
					if (Result.IsOk())
					{
						OutLobby = Result.GetOkValue().Lobby;
					}
					Promise->SetValue(true);
				});
		};
	}

	// Async step: LeaveLobby for Lobby, expects success. Does nothing if Lobby was never created (its create already failed).
	// Captures Lobby (and AccountId) by reference; they must outlive the pipeline.
	static TUniqueFunction<void(FAsyncLambdaResult, IOnlineServicesPtr)> MakeLeaveLobbyStep(const FAccountId& AccountId, const TSharedPtr<const FLobby>& Lobby)
	{
		return [&AccountId, &Lobby](FAsyncLambdaResult Promise, IOnlineServicesPtr Services)
		{
			if (!Lobby.IsValid())
			{
				Promise->SetValue(true);
				return;
			}
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!Lobbies)
			{
				FAIL_CHECK("No lobbies interface");
				Promise->SetValue(true);
				return;
			}
			Lobbies->LeaveLobby({ AccountId, Lobby->LobbyId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveLobby>& Result) mutable
				{
					CHECK_OP(Result);
					Promise->SetValue(true);
				});
		};
	}

	static bool ContainsLobbyId(const TArray<TSharedRef<const FLobby>>& Lobbies, const FLobbyId& LobbyId)
	{
		return Lobbies.ContainsByPredicate([&LobbyId](const TSharedRef<const FLobby>& Lobby) { return Lobby->LobbyId == LobbyId; });
	}

	static bool ContainsLocalName(const TArray<TSharedRef<const FLobby>>& Lobbies, FName LocalName)
	{
		return Lobbies.ContainsByPredicate([LocalName](const TSharedRef<const FLobby>& Lobby) { return Lobby->LocalName == LocalName; });
	}

	// GetJoinedLobbies for AccountId. FLobbiesNull::GetJoinedLobbies returns every lobby this FLobbiesNull instance holds
	// (NamedLobbies); AccountId is ignored. Non-fatal: CHECKs success and returns an empty array on error, so later leave steps still run.
	static TArray<TSharedRef<const FLobby>> GetJoinedLobbies(const IOnlineServicesPtr& Services, const FAccountId& AccountId)
	{
		ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
		if (!Lobbies)
		{
			FAIL_CHECK("No lobbies interface");
			return {};
		}
		TOnlineResult<FGetJoinedLobbies> Result = Lobbies->GetJoinedLobbies({ AccountId });
		CHECK_OP(Result);
		if (!Result.IsOk())
		{
			return {};
		}
		return Result.GetOkValue().Lobbies;
	}
}

LOBBY_NULL_CREATE_TEST_CASE("Null CreateLobby returns a lobby owned by the creator with the given name, members and attributes")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins the lobby fields FLobbiesNull::CreateNamedLobby fills in");
	}

	using namespace LobbyNullCreateLeaveTestsPrivate;

	FAccountId AccountId;
	const FName LocalName = MakeUniqueLobbyName(TEXT("Fields"));
	const int64 CreateTime = FDateTime::UtcNow().ToUnixTimestamp();
	TSharedPtr<const FLobby> Lobby;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, LocalName, false, CreateTime, Lobby))
		.EmplaceLambda([&AccountId, &Lobby, LocalName, CreateTime](IOnlineServicesPtr Services)
		{
			if (!Lobby.IsValid())
			{
				FAIL_CHECK("CreateLobby returned no lobby");
				return;
			}
			CHECK(Lobby->LobbyId.IsValid());
			CHECK(Lobby->OwnerAccountId == AccountId);
			CHECK(Lobby->LocalName == LocalName);

			CHECK(Lobby->Members.Num() == 1);
			const TSharedRef<const FLobbyMember>* Member = Lobby->Members.Find(AccountId);
			CHECK(Member != nullptr);
			if (Member != nullptr)
			{
				CHECK((*Member)->AccountId == AccountId);
				CHECK((*Member)->Attributes.IsEmpty());
			}

			CHECK(Lobby->Attributes.Num() == 1);
			const FSchemaVariant* CreateTimeValue = Lobby->Attributes.Find(LobbyCreateTimeAttributeId);
			CHECK(CreateTimeValue != nullptr);
			if (CreateTimeValue != nullptr)
			{
				CHECK(*CreateTimeValue == FSchemaVariant(CreateTime));
			}

			// Pins current FLobbiesNull::CreateNamedLobby behaviour (it ignores the requested InvitationOnly / 2 and sets
			// PublicAdvertised / 100, marked "temp").
			CHECK(Lobby->JoinPolicy == ELobbyJoinPolicy::PublicAdvertised);
			CHECK(Lobby->MaxMembers == 100);
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, Lobby));

	RunToCompletion();
}

LOBBY_NULL_CREATE_TEST_CASE("Null GetJoinedLobbies lists a created lobby until LeaveLobby")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FLobbiesNull::GetJoinedLobbies / LeaveLobby bookkeeping of local lobbies");
	}

	using namespace LobbyNullCreateLeaveTestsPrivate;

	FAccountId AccountId;
	const FName LocalName = MakeUniqueLobbyName(TEXT("Listed"));
	TSharedPtr<const FLobby> Lobby;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, LocalName, false, FDateTime::UtcNow().ToUnixTimestamp(), Lobby))
		.EmplaceLambda([&AccountId, &Lobby](IOnlineServicesPtr Services)
		{
			if (!Lobby.IsValid())
			{
				FAIL_CHECK("CreateLobby returned no lobby");
				return;
			}
			CHECK(ContainsLobbyId(GetJoinedLobbies(Services, AccountId), Lobby->LobbyId));
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, Lobby))
		.EmplaceLambda([&AccountId, &Lobby](IOnlineServicesPtr Services)
		{
			if (Lobby.IsValid())
			{
				CHECK_FALSE(ContainsLobbyId(GetJoinedLobbies(Services, AccountId), Lobby->LobbyId));
			}
		});

	RunToCompletion();
}

LOBBY_NULL_CREATE_TEST_CASE("Null CreateLobby with two local names gives two distinct listed lobbies")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FLobbiesNull lobby id allocation and GetJoinedLobbies listing");
	}

	using namespace LobbyNullCreateLeaveTestsPrivate;

	FAccountId AccountId;
	const FName FirstName = MakeUniqueLobbyName(TEXT("TwoFirst"));
	const FName SecondName = MakeUniqueLobbyName(TEXT("TwoSecond"));
	const int64 CreateTime = FDateTime::UtcNow().ToUnixTimestamp();
	TSharedPtr<const FLobby> FirstLobby;
	TSharedPtr<const FLobby> SecondLobby;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, FirstName, false, CreateTime, FirstLobby))
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, SecondName, false, CreateTime, SecondLobby))
		.EmplaceLambda([&AccountId, &FirstLobby, &SecondLobby](IOnlineServicesPtr Services)
		{
			if (!FirstLobby.IsValid() || !SecondLobby.IsValid())
			{
				FAIL_CHECK("CreateLobby returned no lobby");
				return;
			}
			CHECK(FirstLobby->LobbyId.IsValid());
			CHECK(SecondLobby->LobbyId.IsValid());
			CHECK(FirstLobby->LobbyId != SecondLobby->LobbyId);

			const TArray<TSharedRef<const FLobby>> Joined = GetJoinedLobbies(Services, AccountId);
			CHECK(ContainsLobbyId(Joined, FirstLobby->LobbyId));
			CHECK(ContainsLobbyId(Joined, SecondLobby->LobbyId));
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, FirstLobby))
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, SecondLobby))
		.EmplaceLambda([&AccountId, &FirstLobby, &SecondLobby](IOnlineServicesPtr Services)
		{
			const TArray<TSharedRef<const FLobby>> Joined = GetJoinedLobbies(Services, AccountId);
			if (FirstLobby.IsValid())
			{
				CHECK_FALSE(ContainsLobbyId(Joined, FirstLobby->LobbyId));
			}
			if (SecondLobby.IsValid())
			{
				CHECK_FALSE(ContainsLobbyId(Joined, SecondLobby->LobbyId));
			}
		});

	RunToCompletion();
}

LOBBY_NULL_CREATE_TEST_CASE("Null presence lobby: set by CreateLobby, a second one is refused, cleared by LeaveLobby")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FLobbiesNull::CreateLobby / LeaveLobby handling of the presence lobby");
	}

	using namespace LobbyNullCreateLeaveTestsPrivate;

	FAccountId AccountId;
	const FName PresenceName = MakeUniqueLobbyName(TEXT("Presence"));
	const FName OtherName = MakeUniqueLobbyName(TEXT("NotPresence"));
	const FName RefusedName = MakeUniqueLobbyName(TEXT("SecondPresence"));
	const int64 CreateTime = FDateTime::UtcNow().ToUnixTimestamp();
	TSharedPtr<const FLobby> PresenceLobby;
	TSharedPtr<const FLobby> OtherLobby;
	// Set only if the second presence create unexpectedly succeeds, so it can be left too.
	TSharedPtr<const FLobby> RefusedLobby;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, PresenceName, true, CreateTime, PresenceLobby))
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, OtherName, false, CreateTime, OtherLobby))
		.EmplaceLambda([&AccountId, &PresenceLobby, &OtherLobby](IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!PresenceLobby.IsValid() || !OtherLobby.IsValid() || !Lobbies)
			{
				FAIL_CHECK("CreateLobby returned no lobby or no lobbies interface");
				return;
			}

			TOnlineResult<FGetPresenceLobby> GetPresence = Lobbies->GetPresenceLobby({ AccountId });
			CHECK_OP(GetPresence);
			if (GetPresence.IsOk())
			{
				CHECK(GetPresence.GetOkValue().Lobby->LobbyId == PresenceLobby->LobbyId);
			}

			TOnlineResult<FIsPresenceLobby> IsPresence = Lobbies->IsPresenceLobby({ AccountId, PresenceLobby->LobbyId });
			CHECK_OP(IsPresence);
			if (IsPresence.IsOk())
			{
				CHECK(IsPresence.GetOkValue().bIsPresenceLobby);
			}

			TOnlineResult<FIsPresenceLobby> IsOtherPresence = Lobbies->IsPresenceLobby({ AccountId, OtherLobby->LobbyId });
			CHECK_OP(IsOtherPresence);
			if (IsOtherPresence.IsOk())
			{
				CHECK_FALSE(IsOtherPresence.GetOkValue().bIsPresenceLobby);
			}
		})
		.EmplaceAsyncLambda([&AccountId, &RefusedLobby, RefusedName, CreateTime](FAsyncLambdaResult Promise, IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!Lobbies)
			{
				FAIL_CHECK("No lobbies interface");
				Promise->SetValue(true);
				return;
			}
			// FLobbiesNull::CreateLobby logs a Warning when it refuses a second presence lobby.
			LOG_SCOPE_VERBOSITY_OVERRIDE(LogTemp, ELogVerbosity::Error);
			Lobbies->CreateLobby(MakeCreateParams(AccountId, RefusedName, true, CreateTime))
				.OnComplete([Promise = MoveTemp(Promise), &RefusedLobby](const TOnlineResult<FCreateLobby>& Result) mutable
				{
					CHECK_OP_ERROR(Result, Errors::InvalidState());
					if (Result.IsOk())
					{
						RefusedLobby = Result.GetOkValue().Lobby;
					}
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&AccountId, &PresenceLobby, RefusedName](IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!PresenceLobby.IsValid() || !Lobbies)
			{
				FAIL_CHECK("CreateLobby returned no presence lobby or no lobbies interface");
				return;
			}

			// The refused create added no lobby and left the first presence lobby in place.
			CHECK_FALSE(ContainsLocalName(GetJoinedLobbies(Services, AccountId), RefusedName));
			TOnlineResult<FGetPresenceLobby> GetPresence = Lobbies->GetPresenceLobby({ AccountId });
			CHECK_OP(GetPresence);
			if (GetPresence.IsOk())
			{
				CHECK(GetPresence.GetOkValue().Lobby->LobbyId == PresenceLobby->LobbyId);
			}
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, PresenceLobby))
		.EmplaceLambda([&AccountId, &PresenceLobby, &RefusedLobby](IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!PresenceLobby.IsValid() || RefusedLobby.IsValid() || !Lobbies)
			{
				// Nothing to pin: the presence create failed, or the second presence create unexpectedly succeeded (already reported).
				return;
			}

			// Pins current FLobbiesNull::LeaveLobby behaviour (it removes the user's presence mapping, so
			// FLobbiesCommon::GetPresenceLobby returns InvalidState, "no data found").
			TOnlineResult<FGetPresenceLobby> GetPresence = Lobbies->GetPresenceLobby({ AccountId });
			CHECK_OP_ERROR(GetPresence, Errors::InvalidState());
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, OtherLobby))
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, RefusedLobby));

	RunToCompletion();
}

LOBBY_NULL_CREATE_TEST_CASE("Null LeaveLobby for a lobby the user never joined succeeds and leaves joined lobbies alone")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null || !PLATFORM_DESKTOP)
	{
		SKIP("Null on desktop only: pins FLobbiesNull::LeaveLobby result for an unknown lobby id");
	}

	using namespace LobbyNullCreateLeaveTestsPrivate;

	FAccountId AccountId;
	const FName LocalName = MakeUniqueLobbyName(TEXT("LeaveUnknown"));
	TSharedPtr<const FLobby> Lobby;

	GetLoginPipeline({ AccountId })
		.EmplaceAsyncLambda(MakeCreateLobbyStep(AccountId, LocalName, false, FDateTime::UtcNow().ToUnixTimestamp(), Lobby))
		.EmplaceAsyncLambda([&AccountId, &Lobby](FAsyncLambdaResult Promise, IOnlineServicesPtr Services)
		{
			ILobbiesPtr Lobbies = Services->GetLobbiesInterface();
			if (!Lobby.IsValid() || !Lobbies)
			{
				FAIL_CHECK("CreateLobby returned no lobby or no lobbies interface");
				Promise->SetValue(true);
				return;
			}

			// Largest 24-bit handle (TOnlineId masks to 0x00FFFFFF); the Null lobby id registry allocates 1, 2, 3, ...,
			// so no lobby has it in a test run.
			const FLobbyId UnknownLobbyId(EOnlineServices::Null, 0x00FFFFFFu);

			// Pins current FLobbiesNull::LeaveLobby: removes by id with no membership or existence check and always succeeds.
			Lobbies->LeaveLobby({ AccountId, UnknownLobbyId })
				.OnComplete([Promise = MoveTemp(Promise)](const TOnlineResult<FLeaveLobby>& Result) mutable
				{
					CHECK_OP(Result);
					Promise->SetValue(true);
				});
		})
		.EmplaceLambda([&AccountId, &Lobby](IOnlineServicesPtr Services)
		{
			if (Lobby.IsValid())
			{
				// The unknown-id leave did not remove the lobby the user did join.
				CHECK(ContainsLobbyId(GetJoinedLobbies(Services, AccountId), Lobby->LobbyId));
			}
		})
		.EmplaceAsyncLambda(MakeLeaveLobbyStep(AccountId, Lobby))
		.EmplaceLambda([&AccountId, &Lobby](IOnlineServicesPtr Services)
		{
			if (Lobby.IsValid())
			{
				CHECK_FALSE(ContainsLobbyId(GetJoinedLobbies(Services, AccountId), Lobby->LobbyId));
			}
		});

	RunToCompletion();
}
