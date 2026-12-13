// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Helpers/Presence/BatchQueryPresenceHelper.h"
#include "Helpers/Presence/GetCachedPresenceHelper.h"
#include "Helpers/Presence/PartialUpdatePresenceHelper.h"
#include "Helpers/Presence/QueryPresenceHelper.h"
#include "Helpers/Presence/UpdatePresenceHelper.h"
#include "Helpers/Presence/CommonPresenceHelpers.h"

#define PRESENCE_TAGS "[Presence]"
#define PRESENCE_TEST_CASE(x, ...) ONLINE_TEST_CASE(x, PRESENCE_TAGS __VA_ARGS__)

PRESENCE_TEST_CASE("Ensure UpdatePresence works as expected and can then be queried with QueryPresence on self user")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> OutPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, OutPresence)
		.EmplaceStep<FComparePresencesHelper>(OutPresence, GetGenericPresenceA(AccountIdA));

	RunToCompletion();
}


PRESENCE_TEST_CASE("Ensure UpdatePresence works as expected and can then be queried with QueryPresence on non self user", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TSharedPtr<const FUserPresence> OutPresence;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		// <todo: ensure friendship helper>
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceA(AccountIdB))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdB, OutPresence)
		.EmplaceStep<FComparePresencesHelper>(OutPresence, GetGenericPresenceA(AccountIdB));

	RunToCompletion();
}

PRESENCE_TEST_CASE("Ensure UpdatePresence works on multiple users and can then be queried on all with QueryPresence (self and non-self)", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> OutPresences;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		.EmplaceLambda([&AccountIdA, &AccountIdB, &AccountIds](const IOnlineServicesPtr& Type)
		{
			AccountIds.Add(AccountIdA);
			AccountIds.Add(AccountIdB);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, OutPresences)
		.EmplaceLambda([&AccountIdA, &AccountIdB, &OutPresences](const IOnlineServicesPtr& Type)
		{
			REQUIRE(OutPresences.Num() == 2);
			CheckPresenceAreEqual(*OutPresences[0], *GetGenericPresenceA(AccountIdA));
			CheckPresenceAreEqual(*OutPresences[1], *GetGenericPresenceB(AccountIdB));
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Ensure PartialUpdatePresence works as expected and can then be queried with QueryPresence on non self user", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TSharedPtr<const FUserPresence> OutPresence;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		// <todo: ensure friendship helper>
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetGenericPresenceMutationAtoB(AccountIdB))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdB, OutPresence)
		.EmplaceStep<FComparePresencesHelper>(OutPresence, GetGenericPresenceB(AccountIdB));

	RunToCompletion();
}

PRESENCE_TEST_CASE("Ensure UpdatePresence works as expected and can then be queried with GetCachedPresence on self user")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> OutPresenceA, OutPresenceB;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, OutPresenceA)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, OutPresenceB)
		.EmplaceLambda([&](const IOnlineServicesPtr& Type)
		{
			CheckPresenceAreEqual(*OutPresenceA, *OutPresenceB);
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Ensure QueryPresence's bListenToChanges mod fires the event properly", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TSharedPtr<const FUserPresence> OutPresence;
	bool bReceivedPresence = false;

	auto Handle = GetServices()->GetPresenceInterface()->OnPresenceUpdated().Add([&](const FPresenceUpdated& Event) mutable
	{
		if (Event.UpdatedPresence->AccountId == AccountIdB)
		{
			bReceivedPresence = true;
			CheckPresencesNotEqual(*OutPresence, *Event.UpdatedPresence);
		}
	});

	GetLoginPipeline({ AccountIdA, AccountIdB })
		// <todo: ensure friendship helper>
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceA(AccountIdB))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdB, OutPresence, true)
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		// todo: possibly add a fixed delay here or a waited retry on the event
		.EmplaceLambda([&](const IOnlineServicesPtr& Type)
		{
			CHECK(bReceivedPresence);
		});

	RunToCompletion();
	// todo: events don't seem to have a remover for the handle?
}


PRESENCE_TEST_CASE("Ensure BatchQueryPresence's bListenToChanges mod fires the event properly", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> OutPresences;

	bool bReceivedPresence = false;

	auto Handle = GetServices()->GetPresenceInterface()->OnPresenceUpdated().Add([&](const FPresenceUpdated& Event)
	{
		if (Event.UpdatedPresence->AccountId == AccountIdB)
		{
			bReceivedPresence = true;
		}
	});

	GetLoginPipeline({ AccountIdA, AccountIdB })
		.EmplaceLambda([&](const IOnlineServicesPtr& Type)
		{
			AccountIds.Add(AccountIdA);
			AccountIds.Add(AccountIdB);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceA(AccountIdB))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, OutPresences, true)
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		// todo: possibly add a fixed delay here or a waited retry on the event
		.EmplaceLambda([&](const IOnlineServicesPtr& Type)
		{
			CHECK(bReceivedPresence);
		});


	RunToCompletion();
}

// Presence types
// Pure-function cases (Presence.h free functions and FUserPresence); no login, pipeline or services. They do not depend on
// the service, so they run on Null only to run once per run. Pins current LexToString / LexFromString / ToLocText
// behaviour; open question for the plugin owner. Update these cases if it changes.
// Never pass an unknown name to LexFromString or an out-of-range value to LexToString: both hit checkNoEntry() (Presence.cpp) and end the run.

// Update this case when FUserPresence gains a member.
PRESENCE_TEST_CASE("Verify a default-constructed FUserPresence has an invalid account id, Unknown enums and empty strings and properties", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure struct-default check, service independent; run once per run");
	}

	const FUserPresence Presence;

	// Positive control: a non-zero Null handle is a valid id, so the IsValid() check below can tell the two apart.
	CHECK(FAccountId(UE::Online::EOnlineServices::Null, 1).IsValid());
	CHECK_FALSE(Presence.AccountId.IsValid());
	CHECK(Presence.Status == EUserPresenceStatus::Unknown);
	CHECK(Presence.Joinability == EUserPresenceJoinability::Unknown);
	CHECK(Presence.GameStatus == EUserPresenceGameStatus::Unknown);
	CHECK(Presence.PlatformType == EOnlinePlatformType::Unknown);
	CHECK(Presence.StatusString.IsEmpty());
	CHECK(Presence.RichPresenceString.IsEmpty());
	CHECK(Presence.Properties.Num() == 0);
}

PRESENCE_TEST_CASE("Verify LexToString gives the exact EUserPresenceStatus names and LexFromString round-trips each value", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure LexToString / LexFromString check, service independent; run once per run");
	}

	struct FEntry { EUserPresenceStatus Value; const TCHAR* Name; };
	const FEntry Entries[] =
	{
		{ EUserPresenceStatus::Offline,      TEXT("Offline") },
		{ EUserPresenceStatus::Online,       TEXT("Online") },
		{ EUserPresenceStatus::Away,         TEXT("Away") },
		{ EUserPresenceStatus::ExtendedAway, TEXT("ExtendedAway") },
		{ EUserPresenceStatus::DoNotDisturb, TEXT("DoNotDisturb") },
		{ EUserPresenceStatus::Unknown,      TEXT("Unknown") },
	};
	static_assert(UE_ARRAY_COUNT(Entries) == static_cast<SIZE_T>(EUserPresenceStatus::Unknown) + 1, "Add new EUserPresenceStatus values to this table");

	for (const FEntry& Entry : Entries)
	{
		const FString Expected(Entry.Name);
		const FString Actual(LexToString(Entry.Value));
		CAPTURE(Expected, Actual);
		CHECK(Actual.Equals(Expected, ESearchCase::CaseSensitive));

		// Start from a different value so the round-trip check can fail.
		EUserPresenceStatus RoundTrip = Entry.Value == EUserPresenceStatus::Unknown ? EUserPresenceStatus::Offline : EUserPresenceStatus::Unknown;
		LexFromString(RoundTrip, LexToString(Entry.Value));
		CHECK(RoundTrip == Entry.Value);
	}
}

PRESENCE_TEST_CASE("Verify LexToString gives the exact EUserPresenceJoinability names and LexFromString round-trips each value", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure LexToString / LexFromString check, service independent; run once per run");
	}

	struct FEntry { EUserPresenceJoinability Value; const TCHAR* Name; };
	const FEntry Entries[] =
	{
		{ EUserPresenceJoinability::Public,      TEXT("Public") },
		{ EUserPresenceJoinability::FriendsOnly, TEXT("FriendsOnly") },
		{ EUserPresenceJoinability::InviteOnly,  TEXT("InviteOnly") },
		{ EUserPresenceJoinability::Private,     TEXT("Private") },
		{ EUserPresenceJoinability::Unknown,     TEXT("Unknown") },
	};
	static_assert(UE_ARRAY_COUNT(Entries) == static_cast<SIZE_T>(EUserPresenceJoinability::Unknown) + 1, "Add new EUserPresenceJoinability values to this table");

	for (const FEntry& Entry : Entries)
	{
		const FString Expected(Entry.Name);
		const FString Actual(LexToString(Entry.Value));
		CAPTURE(Expected, Actual);
		CHECK(Actual.Equals(Expected, ESearchCase::CaseSensitive));

		// Start from a different value so the round-trip check can fail.
		EUserPresenceJoinability RoundTrip = Entry.Value == EUserPresenceJoinability::Unknown ? EUserPresenceJoinability::Public : EUserPresenceJoinability::Unknown;
		LexFromString(RoundTrip, LexToString(Entry.Value));
		CHECK(RoundTrip == Entry.Value);
	}
}

PRESENCE_TEST_CASE("Verify LexToString gives the exact EUserPresenceGameStatus names and LexFromString round-trips each value", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure LexToString / LexFromString check, service independent; run once per run");
	}

	struct FEntry { EUserPresenceGameStatus Value; const TCHAR* Name; };
	const FEntry Entries[] =
	{
		{ EUserPresenceGameStatus::PlayingThisGame,  TEXT("PlayingThisGame") },
		{ EUserPresenceGameStatus::PlayingOtherGame, TEXT("PlayingOtherGame") },
		{ EUserPresenceGameStatus::Unknown,          TEXT("Unknown") },
	};
	static_assert(UE_ARRAY_COUNT(Entries) == static_cast<SIZE_T>(EUserPresenceGameStatus::Unknown) + 1, "Add new EUserPresenceGameStatus values to this table");

	for (const FEntry& Entry : Entries)
	{
		const FString Expected(Entry.Name);
		const FString Actual(LexToString(Entry.Value));
		CAPTURE(Expected, Actual);
		CHECK(Actual.Equals(Expected, ESearchCase::CaseSensitive));

		// Start from a different value so the round-trip check can fail.
		EUserPresenceGameStatus RoundTrip = Entry.Value == EUserPresenceGameStatus::Unknown ? EUserPresenceGameStatus::PlayingThisGame : EUserPresenceGameStatus::Unknown;
		LexFromString(RoundTrip, LexToString(Entry.Value));
		CHECK(RoundTrip == Entry.Value);
	}
}

// Pins current behaviour: LexFromString compares names with FCString::Stricmp (Presence.cpp). Update this case if it changes.
PRESENCE_TEST_CASE("Verify LexFromString matches presence enum names case-insensitively", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure LexFromString check, service independent; run once per run");
	}

	// Every parse starts from Unknown, which differs from the expected value, so each check can fail.
	for (const TCHAR* Name : { TEXT("DoNotDisturb"), TEXT("donotdisturb"), TEXT("DONOTDISTURB") })
	{
		CAPTURE(FString(Name));
		EUserPresenceStatus Status = EUserPresenceStatus::Unknown;
		LexFromString(Status, Name);
		CHECK(Status == EUserPresenceStatus::DoNotDisturb);
	}

	for (const TCHAR* Name : { TEXT("FriendsOnly"), TEXT("friendsonly"), TEXT("FRIENDSONLY") })
	{
		CAPTURE(FString(Name));
		EUserPresenceJoinability Joinability = EUserPresenceJoinability::Unknown;
		LexFromString(Joinability, Name);
		CHECK(Joinability == EUserPresenceJoinability::FriendsOnly);
	}

	for (const TCHAR* Name : { TEXT("PlayingOtherGame"), TEXT("playingothergame"), TEXT("PLAYINGOTHERGAME") })
	{
		CAPTURE(FString(Name));
		EUserPresenceGameStatus GameStatus = EUserPresenceGameStatus::Unknown;
		LexFromString(GameStatus, Name);
		CHECK(GameStatus == EUserPresenceGameStatus::PlayingOtherGame);
	}
}

// Pins current behaviour: ToLocText(ExtendedAway) returns the Away text (Presence.cpp, "falls through to return away text").
// Update this case if it changes.
PRESENCE_TEST_CASE("Verify ToLocText gives ExtendedAway the Away text and distinct non-empty texts for the other statuses", "[presencetypes]")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null only: pure ToLocText check, service independent; run once per run");
	}

	const FString AwayText = ToLocText(EUserPresenceStatus::Away).ToString();
	const FString ExtendedAwayText = ToLocText(EUserPresenceStatus::ExtendedAway).ToString();
	CAPTURE(AwayText, ExtendedAwayText);
	CHECK(ExtendedAwayText.Equals(AwayText, ESearchCase::CaseSensitive));

	// Positive control for the equality above: the five other statuses give five different non-empty texts.
	const FString Texts[] =
	{
		ToLocText(EUserPresenceStatus::Online).ToString(),
		ToLocText(EUserPresenceStatus::Offline).ToString(),
		AwayText,
		ToLocText(EUserPresenceStatus::DoNotDisturb).ToString(),
		ToLocText(EUserPresenceStatus::Unknown).ToString(),
	};
	static_assert(UE_ARRAY_COUNT(Texts) == static_cast<SIZE_T>(EUserPresenceStatus::Unknown), "Add new EUserPresenceStatus values to this table (it lists every status except ExtendedAway, which is pinned equal to Away above)");
	const int32 NumTexts = static_cast<int32>(UE_ARRAY_COUNT(Texts));
	for (int32 Index = 0; Index < NumTexts; ++Index)
	{
		CAPTURE(Index, Texts[Index]);
		CHECK_FALSE(Texts[Index].IsEmpty());
		for (int32 OtherIndex = Index + 1; OtherIndex < NumTexts; ++OtherIndex)
		{
			CAPTURE(OtherIndex, Texts[OtherIndex]);
			CHECK_FALSE(Texts[Index].Equals(Texts[OtherIndex], ESearchCase::CaseSensitive));
		}
	}
}

// Returns the presence for AccountId in a batch query result, or nullptr if it is not there.
static const FUserPresence* FindPresenceFor(const TArray<TSharedRef<const FUserPresence>>& Presences, const FAccountId& AccountId)
{
	for (const TSharedRef<const FUserPresence>& Presence : Presences)
	{
		if (Presence->AccountId == AccountId)
		{
			return &Presence.Get();
		}
	}
	return nullptr;
}

// Partial update params with only the account set and every mutation left empty.
static FPartialUpdatePresence::Params GetEmptyMutation(FAccountId AccountId)
{
	FPartialUpdatePresence::Params Params;
	Params.LocalAccountId = AccountId;
	return Params;
}

// A valid Null account id (non-zero handle) that the Null id registry never issued: no account, no presence.
// Pass distinct handles for distinct unknown users. Only meaningful on Null (callers SKIP elsewhere).
static FAccountId MakeUnknownNullAccountId(uint32 Handle)
{
	return FAccountId(UE::Online::EOnlineServices::Null, Handle);
}

// True if Result failed with one of the given errors.
template <typename OpType>
static bool FailedWithOneOf(const TOnlineResult<OpType>& Result, std::initializer_list<UE::Online::FOnlineError> AllowedErrors)
{
	if (Result.IsOk())
	{
		return false;
	}
	for (const UE::Online::FOnlineError& Error : AllowedErrors)
	{
		if (Result.GetErrorValue() == Error)
		{
			return true;
		}
	}
	return false;
}

// Known Null bugs: cases hidden with [.] plus a bug tag naming the bug, so they can be run by tag
// (e.g. '[Null][NullBug_GetCachedPresenceTarget]'). No JIRA filed yet; the comment on each case names file:line.
#define NULLBUG_GETCACHEDPRESENCE_TARGET_TAG "[NullBug_GetCachedPresenceTarget]"
#define NULLBUG_PRESENCE_NO_LOGIN_CHECK_TAG "[NullBug_PresenceNoLoginCheck]"

// QueryPresence / BatchQueryPresence / GetCachedPresence tests
// On Null the presence "cache" is the store UpdatePresence / PartialUpdatePresence write; Query only reads it.
// So the "caches" cases below check that the query result and GetCachedPresence agree with what was set; they do
// not show that the query is what wrote the cache. Record them as query-return coverage, not cache-write coverage.
// Cases that pin Null error codes or Null store semantics SKIP on other services (no API contract documents them).

// "Fail message" is console output; checked as the error QueryPresence returns.
PRESENCE_TEST_CASE("Verify QueryPresence returns NotFound when given a nonexistent user")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: NotFound is Null's map-miss error for an unknown user; no API contract");
	}

	FAccountId AccountIdA;
	const FAccountId NonexistentAccountId = MakeUnknownNullAccountId(0x00FFFFFE);

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->QueryPresence({ AccountIdA, NonexistentAccountId, false })
			.OnComplete([Promise](const TOnlineResult<FQueryPresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::NotFound());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify QueryPresence returns InvalidParams or NotFound when given an invalid account id")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: error for an invalid id is undocumented; Null returns NotFound, a validating Null may return InvalidParams");
	}

	FAccountId AccountIdA;
	const FAccountId InvalidAccountId; // default-constructed: handle 0, IsValid() is false

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->QueryPresence({ AccountIdA, InvalidAccountId, false })
			.OnComplete([Promise](const TOnlineResult<FQueryPresence> Result) mutable
			{
				CAPTURE(Result);
				CHECK(FailedWithOneOf(Result, { Errors::InvalidParams(), Errors::NotFound() }));
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// "UserId 0" is the console's first local user, i.e. AccountIdA here.
PRESENCE_TEST_CASE("Verify QueryPresence caches the presence of the local user when given the UserId 0")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence, CachedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, CachedPresence)
		.EmplaceStep<FComparePresencesHelper>(CachedPresence, GetGenericPresenceA(AccountIdA));

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify QueryPresence does not change an already cached presence if it has not been updated")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> FirstQueried, FirstCached, SecondQueried, SecondCached;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, FirstQueried)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, FirstCached)
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, SecondQueried)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, SecondCached)
		.EmplaceStep<FComparePresencesHelper>(SecondQueried, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FComparePresencesHelper>(SecondCached, GetGenericPresenceA(AccountIdA))
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(FirstCached.IsValid());
			REQUIRE(SecondCached.IsValid());
			CheckPresenceAreEqual(*FirstCached, *SecondCached);
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify QueryPresence updates an already cached presence if it has been updated")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> FirstQueried, FirstCached, SecondQueried, SecondCached;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		// Query before the first cache read so a per-local-user cache (non-Null) has an entry too.
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, FirstQueried)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, FirstCached)
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, SecondQueried)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, SecondCached)
		.EmplaceStep<FComparePresencesHelper>(SecondQueried, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FComparePresencesHelper>(SecondCached, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FComparePresencesHelper>(FirstCached, GetGenericPresenceA(AccountIdA))
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(FirstCached.IsValid());
			REQUIRE(SecondCached.IsValid());
			CheckPresencesNotEqual(*FirstCached, *SecondCached);
		});

	RunToCompletion();
}

// BatchQueryPresence tests
// "Success message" is console output; checked as the op succeeding (FBatchQueryPresenceHelper requires it) plus the returned presence.
PRESENCE_TEST_CASE("Verify BatchQueryPresence caches the presence of one existing user and displays a Success message")
{
	FAccountId AccountIdA;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> OutPresences;
	TSharedPtr<const FUserPresence> CachedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			AccountIds.Add(AccountIdA);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, OutPresences)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, CachedPresence)
		.EmplaceStep<FComparePresencesHelper>(CachedPresence, GetGenericPresenceA(AccountIdA))
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(OutPresences.Num() == 1);
			CheckPresenceAreEqual(*OutPresences[0], *GetGenericPresenceA(AccountIdA));
		});

	RunToCompletion();
}

// Returns-only: GetCachedPresence(A, B) is not read here because of the Null target bug (see the hidden
// NULLBUG_GETCACHEDPRESENCE_TARGET_TAG case), so this checks the batch result, not the cache.
PRESENCE_TEST_CASE("Verify BatchQueryPresence returns the presences of two existing users and displays a Success message", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> OutPresences;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			AccountIds.Add(AccountIdA);
			AccountIds.Add(AccountIdB);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, OutPresences)
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(OutPresences.Num() == 2);
			// Match by account: the common batch implementation does not promise result order.
			const FUserPresence* PresenceA = FindPresenceFor(OutPresences, AccountIdA);
			const FUserPresence* PresenceB = FindPresenceFor(OutPresences, AccountIdB);
			REQUIRE(PresenceA != nullptr);
			REQUIRE(PresenceB != nullptr);
			CheckPresenceAreEqual(*PresenceA, *GetGenericPresenceA(AccountIdA));
			CheckPresenceAreEqual(*PresenceB, *GetGenericPresenceB(AccountIdB));
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify BatchQueryPresence returns NotFound when given one nonexistent user")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: NotFound is Null's map-miss error for an unknown user; no API contract");
	}

	FAccountId AccountIdA;
	const FAccountId NonexistentAccountId = MakeUnknownNullAccountId(0x00FFFFFE);

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->BatchQueryPresence({ AccountIdA, TArray<FAccountId>{ NonexistentAccountId }, false })
			.OnComplete([Promise](const TOnlineResult<FBatchQueryPresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::NotFound());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify BatchQueryPresence returns NotFound when given two nonexistent users")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: NotFound is Null's map-miss error for an unknown user; no API contract");
	}

	FAccountId AccountIdA;
	// Two distinct unknown ids, so both lookups miss independently.
	const FAccountId NonexistentAccountId1 = MakeUnknownNullAccountId(0x00FFFFFE);
	const FAccountId NonexistentAccountId2 = MakeUnknownNullAccountId(0x00FFFFFD);

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->BatchQueryPresence({ AccountIdA, TArray<FAccountId>{ NonexistentAccountId1, NonexistentAccountId2 }, false })
			.OnComplete([Promise](const TOnlineResult<FBatchQueryPresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::NotFound());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// The whole batch fails (an error result carries no presences). "Does not cache" is not checkable on Null:
// its cache is the store UpdatePresence writes, so the existing user's own presence is always cached.
PRESENCE_TEST_CASE("Verify BatchQueryPresence returns NotFound when given one existing user and one nonexistent user")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: NotFound is Null's map-miss error for an unknown user; no API contract");
	}

	FAccountId AccountIdA;
	const FAccountId NonexistentAccountId = MakeUnknownNullAccountId(0x00FFFFFE);

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->BatchQueryPresence({ AccountIdA, TArray<FAccountId>{ AccountIdA, NonexistentAccountId }, false })
			.OnComplete([Promise](const TOnlineResult<FBatchQueryPresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::NotFound());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify BatchQueryPresence does not change an already cached presence that has not been updated")
{
	FAccountId AccountIdA;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> FirstPresences, SecondPresences;

	GetLoginPipeline({ AccountIdA })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			AccountIds.Add(AccountIdA);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, FirstPresences)
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, SecondPresences)
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(FirstPresences.Num() == 1);
			REQUIRE(SecondPresences.Num() == 1);
			CheckPresenceAreEqual(*FirstPresences[0], *SecondPresences[0]);
			CheckPresenceAreEqual(*SecondPresences[0], *GetGenericPresenceA(AccountIdA));
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify BatchQueryPresence updates an already cached presence if it has been updated")
{
	FAccountId AccountIdA;
	TArray<FAccountId> AccountIds;
	TArray<TSharedRef<const FUserPresence>> FirstPresences, SecondPresences;

	GetLoginPipeline({ AccountIdA })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			AccountIds.Add(AccountIdA);
		})
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, FirstPresences)
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FBatchQueryPresenceHelper>(AccountIdA, AccountIds, SecondPresences)
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(FirstPresences.Num() == 1);
			REQUIRE(SecondPresences.Num() == 1);
			CheckPresenceAreEqual(*FirstPresences[0], *GetGenericPresenceA(AccountIdA));
			CheckPresenceAreEqual(*SecondPresences[0], *GetGenericPresenceB(AccountIdA));
			CheckPresencesNotEqual(*FirstPresences[0], *SecondPresences[0]);
		});

	RunToCompletion();
}

// GetCachedPresence tests
// "To the log" is console output. Self-lookup (Local == Target): checks the local user's presence comes back while
// another user's is cached; it does not exercise target selection. The cross-user check is the hidden case below (Null bug).
PRESENCE_TEST_CASE("Verify GetCachedPresence returns the local user's presence when another user's presence is cached", "[MultiAccount]")
{
	FAccountId AccountIdA, AccountIdB;
	TSharedPtr<const FUserPresence> QueriedPresence, CachedPresence;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, CachedPresence)
		.EmplaceStep<FComparePresencesHelper>(CachedPresence, GetGenericPresenceA(AccountIdA));

	RunToCompletion();
}

// Hidden (Null bug, no JIRA yet): FPresenceNull::GetCachedPresence, PresenceNull.cpp:54 and :56, reads
// Presences[Params.LocalAccountId]; it should read Params.TargetAccountId (2-line fix). With the bug it returns A's
// presence for target B, so the final compare fails. Unhide (drop [.]) when those two lines are fixed.
PRESENCE_TEST_CASE("Verify GetCachedPresence returns the target user's presence, not the local user's", "[MultiAccount][.]" NULLBUG_GETCACHEDPRESENCE_TARGET_TAG)
{
	FAccountId AccountIdA, AccountIdB;
	TSharedPtr<const FUserPresence> QueriedPresence, CachedPresence;

	GetLoginPipeline({ AccountIdA, AccountIdB })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdB, GetGenericPresenceB(AccountIdB))
		// A queries B first, so a per-local-user cache (non-Null) holds B's presence for A.
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdB, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetGenericPresenceB(AccountIdB))
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdB, CachedPresence)
		.EmplaceStep<FComparePresencesHelper>(CachedPresence, GetGenericPresenceB(AccountIdB));

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify GetCachedPresence returns an error when the given user has no presence cached")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: Null holds no presence for a user right after login and returns NotFound; other services may hold one");
	}

	FAccountId AccountIdA;

	GetLoginPipeline({ AccountIdA })
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			TOnlineResult<FGetCachedPresence> Result = Services->GetPresenceInterface()->GetCachedPresence({ AccountIdA, AccountIdA });
			CHECK_OP_ERROR(Result, Errors::NotFound());
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify GetCachedPresence outputs the updated presence after it has been updated and recached")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> FirstQueried, QueriedPresence, FirstCached, SecondCached;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, FirstQueried)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, FirstCached)
		.EmplaceStep<FComparePresencesHelper>(FirstCached, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceB(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, SecondCached)
		.EmplaceStep<FComparePresencesHelper>(SecondCached, GetGenericPresenceB(AccountIdA));

	RunToCompletion();
}

// UpdatePresence tests
// Presence shortnames are a console-command concept; the API takes the presence struct itself.
PRESENCE_TEST_CASE("Verify UpdatePresence updates the given user with the specified presence by shortname")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence, CachedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetPresenceWithMultipleProperties(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetPresenceWithMultipleProperties(AccountIdA))
		.EmplaceStep<FGetCachedPresenceHelper>(AccountIdA, AccountIdA, CachedPresence)
		.EmplaceStep<FComparePresencesHelper>(CachedPresence, GetPresenceWithMultipleProperties(AccountIdA));

	RunToCompletion();
}

// Hidden (Null bug, no JIRA yet): FPresenceNull::UpdatePresence, PresenceNull.cpp:64-83, never checks login; it does
// Presences.Add(Params.LocalAccountId, ...) at :72 and succeeds for any id. It should first check
// Services.Get<FAuthNull>()->IsLoggedIn(LocalAccountId) and SetError(Errors::InvalidUser()), as AchievementsNull.cpp:26-28 does.
// InvalidUser by Null convention (AchievementsNull.cpp:28); no API contract. Unhide (drop [.]) when that check is added.
// Not-logged-in user = a valid Null id with no account (Null has no Logout). A real logged-out account belongs on a service with Logout.
PRESENCE_TEST_CASE("Verify UpdatePresence returns InvalidUser when the given user is not logged in", "[.]" NULLBUG_PRESENCE_NO_LOGIN_CHECK_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: InvalidUser for a not-logged-in user is Null's convention (AchievementsNull.cpp:28); no API contract");
	}

	FAccountId AccountIdA;
	const FAccountId NotLoggedInAccountId = MakeUnknownNullAccountId(0x00FFFFFC);

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			REQUIRE_FALSE(Services->GetAuthInterface()->IsLoggedIn(NotLoggedInAccountId));
			Services->GetPresenceInterface()->UpdatePresence({ NotLoggedInAccountId, GetGenericPresenceA(NotLoggedInAccountId) })
			.OnComplete([Promise](const TOnlineResult<FUpdatePresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::InvalidUser());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// Hidden: same Null bug as above (PresenceNull.cpp:72 stores a presence for any id). Invalid-id variant: a fixed Null
// may reject the invalid handle as InvalidParams before the login check, so either is accepted.
PRESENCE_TEST_CASE("Verify UpdatePresence returns InvalidUser or InvalidParams when given an invalid account id", "[.]" NULLBUG_PRESENCE_NO_LOGIN_CHECK_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: error for an invalid local id is undocumented; Null convention is InvalidUser");
	}

	FAccountId AccountIdA;
	const FAccountId InvalidAccountId; // default-constructed: handle 0, IsValid() is false

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->UpdatePresence({ InvalidAccountId, GetGenericPresenceA(InvalidAccountId) })
			.OnComplete([Promise](const TOnlineResult<FUpdatePresence> Result) mutable
			{
				CAPTURE(Result);
				CHECK(FailedWithOneOf(Result, { Errors::InvalidUser(), Errors::InvalidParams() }));
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// A nonexistent shortname has no API equivalent (shortnames are console-only). Nearest check: UpdatePresence replaces
// the whole presence, so properties absent from the new presence are gone.
PRESENCE_TEST_CASE("Verify UpdatePresence replaces the whole presence, dropping properties the new presence does not set")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: Null's UpdatePresence replaces the stored presence; other services may merge properties");
	}

	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetPresenceWithStatus(AccountIdA, EUserPresenceStatus::DoNotDisturb))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetPresenceWithStatus(AccountIdA, EUserPresenceStatus::DoNotDisturb))
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(QueriedPresence.IsValid());
			CHECK(QueriedPresence->Properties.Num() == 0);
		});

	RunToCompletion();
}

// PartialUpdatePresence
PRESENCE_TEST_CASE("Verify PartialUpdatePresence updates the given user with the specified presence by shortname")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetGenericPresenceMutationAtoB(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetGenericPresenceB(AccountIdA));

	RunToCompletion();
}

// Hidden (Null bug, no JIRA yet; same root cause as the UpdatePresence case): FPresenceNull::PartialUpdatePresence,
// PresenceNull.cpp:89-121, never checks login; it builds a presence and does Presences.Add(LocalAccountId, ...) at :109
// for any id and succeeds. It should check Services.Get<FAuthNull>()->IsLoggedIn(LocalAccountId) and
// SetError(Errors::InvalidUser()) first. InvalidUser by Null convention (AchievementsNull.cpp:28); no API contract.
// Not-logged-in user = a valid Null id with no account (Null has no Logout).
PRESENCE_TEST_CASE("Verify PartialUpdatePresence returns InvalidUser when the given user is not logged in", "[.]" NULLBUG_PRESENCE_NO_LOGIN_CHECK_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: InvalidUser for a not-logged-in user is Null's convention (AchievementsNull.cpp:28); no API contract");
	}

	FAccountId AccountIdA;
	const FAccountId NotLoggedInAccountId = MakeUnknownNullAccountId(0x00FFFFFC);

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			REQUIRE_FALSE(Services->GetAuthInterface()->IsLoggedIn(NotLoggedInAccountId));
			Services->GetPresenceInterface()->PartialUpdatePresence(GetStatusOnlyMutation(NotLoggedInAccountId, EUserPresenceStatus::Away))
			.OnComplete([Promise](const TOnlineResult<FPartialUpdatePresence> Result) mutable
			{
				CHECK_OP_ERROR(Result, Errors::InvalidUser());
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// Hidden: same Null bug (PresenceNull.cpp:109 stores a presence for any id). Invalid-id variant: a fixed Null may
// reject the invalid handle as InvalidParams before the login check, so either is accepted.
PRESENCE_TEST_CASE("Verify PartialUpdatePresence returns InvalidUser or InvalidParams when given an invalid account id", "[.]" NULLBUG_PRESENCE_NO_LOGIN_CHECK_TAG)
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: error for an invalid local id is undocumented; Null convention is InvalidUser");
	}

	FAccountId AccountIdA;
	const FAccountId InvalidAccountId; // default-constructed: handle 0, IsValid() is false

	GetLoginPipeline({ AccountIdA })
		.EmplaceAsyncLambda([&](FAsyncLambdaResult Promise, const IOnlineServicesPtr& Services)
		{
			Services->GetPresenceInterface()->PartialUpdatePresence(GetStatusOnlyMutation(InvalidAccountId, EUserPresenceStatus::Away))
			.OnComplete([Promise](const TOnlineResult<FPartialUpdatePresence> Result) mutable
			{
				CAPTURE(Result);
				CHECK(FailedWithOneOf(Result, { Errors::InvalidUser(), Errors::InvalidParams() }));
				Promise->SetValue(true);
			});
		});

	RunToCompletion();
}

// A nonexistent shortname has no API equivalent (shortnames are console-only). Nearest check: an empty mutation set
// succeeds and leaves the presence as it was.
PRESENCE_TEST_CASE("Verify PartialUpdatePresence with no mutations leaves the presence unchanged")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: Null accepts an empty mutation set as a no-op; other services may reject it");
	}

	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetEmptyMutation(AccountIdA))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetGenericPresenceA(AccountIdA));

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify PartialUpdatePresence does not update presence parameters that are given as null")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetGenericPresenceA(AccountIdA))
		// Only Status is set; every other mutation is unset and must keep its value from presence A.
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetStatusOnlyMutation(AccountIdA, EUserPresenceStatus::Away))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(QueriedPresence.IsValid());
			TSharedRef<FUserPresence> Expected = GetGenericPresenceA(AccountIdA);
			Expected->Status = EUserPresenceStatus::Away;
			CheckPresenceAreEqual(*QueriedPresence, *Expected);
		});

	RunToCompletion();
}

PRESENCE_TEST_CASE("Verify PartialUpdatePresence removes keys listed for removal")
{
	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetPresenceWithMultipleProperties(AccountIdA))
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetRemovePropertyMutation(AccountIdA, TEXT("[DEBUGKEY2]")))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceLambda([&](const IOnlineServicesPtr& Services)
		{
			REQUIRE(QueriedPresence.IsValid());
			CHECK(QueriedPresence->Properties.Num() == 2);
			CHECK(!QueriedPresence->Properties.Contains(TEXT("[DEBUGKEY2]")));
			CHECK(QueriedPresence->Properties.Contains(TEXT("[DEBUGKEY1]")));
			CHECK(QueriedPresence->Properties.Contains(TEXT("[DEBUGKEY3]")));
		});

	RunToCompletion();
}

// The presence API defines no error for removing an absent key (ApplyPresenceMutations ignores it), so the "Fail message"
// is console-only. Nearest check: the op succeeds and the existing properties are untouched.
PRESENCE_TEST_CASE("Verify PartialUpdatePresence ignores a nonexistent key listed for removal and keeps existing properties")
{
	if (GetServiceType() != UE::Online::EOnlineServices::Null)
	{
		SKIP("Null semantics: Null (ApplyPresenceMutations) ignores an absent removal key; other services may return an error");
	}

	FAccountId AccountIdA;
	TSharedPtr<const FUserPresence> QueriedPresence;

	GetLoginPipeline({ AccountIdA })
		.EmplaceStep<FUpdatePresenceHelper>(AccountIdA, GetPresenceWithMultipleProperties(AccountIdA))
		.EmplaceStep<FPartialUpdatePresenceHelper>(GetRemovePropertyMutation(AccountIdA, TEXT("[NONEXISTENTKEY]")))
		.EmplaceStep<FQueryPresenceHelper>(AccountIdA, AccountIdA, QueriedPresence)
		.EmplaceStep<FComparePresencesHelper>(QueriedPresence, GetPresenceWithMultipleProperties(AccountIdA));

	RunToCompletion();
}
