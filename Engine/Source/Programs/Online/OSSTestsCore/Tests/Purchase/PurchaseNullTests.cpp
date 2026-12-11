// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Null-only OSSv1 Purchase cases. They check the values FOnlinePurchaseNull and FOnlineStoreV2Null produce.
// [.NULL]: excluded on other services in the services list, hidden where the list has no Null entry; the SKIP at the
// start of each case covers that. Receipts on Null live per user for the life of the subsystem, so every Checkout, GetReceipts and QueryReceipts
// is done on a fresh made-up id created in the same case (Null Purchase needs no login); the cases never write receipts
// for the login user, start from an empty receipt list and do not depend on the order cases run in.

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#include "HAL/Platform.h"
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"
#include "OnlineSubsystemCatchHelper.h"

#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlineStoreInterfaceV2.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"

#include "Helpers/Identity/IdentityGetUniquePlayerIdHelper.h"
#include "Helpers/Purchase/PurchaseRealAssertionsNullHelper.h"

#define PURCHASE_TAG "[suite_purchase]"
#define PURCHASE_NULL_TAG "[purchase_null][.NULL]"

#define PURCHASE_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, PURCHASE_TAG __VA_ARGS__)

#define PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case"); \
	}

using namespace PurchaseNullTestHelpers;

namespace
{
	/** Creates an id no case has purchased with, unique to this call. */
	FUniqueNetIdPtr CreateFreshNullUserId(IOnlineSubsystem* OnlineSubsystem)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity != nullptr);
		FUniqueNetIdPtr FreshId = Identity->CreateUniquePlayerId(FString::Printf(TEXT("PurchaseNullFreshUser-%s"), *FGuid::NewGuid().ToString()));
		REQUIRE(FreshId.IsValid());
		return FreshId;
	}

	TArray<FPurchaseReceipt> GetReceiptsFor(IOnlineSubsystem* OnlineSubsystem, const FUniqueNetIdPtr& UserId)
	{
		IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
		REQUIRE(Purchase != nullptr);
		REQUIRE(UserId.IsValid());
		TArray<FPurchaseReceipt> Receipts;
		Purchase->GetReceipts(*UserId, Receipts);
		return Receipts;
	}

	/** Creates a fresh id into *OutUserId and checks it starts with no receipts. */
	auto MakeFreshUserStep(FUniqueNetIdPtr* OutUserId)
	{
		return [OutUserId](IOnlineSubsystem* OnlineSubsystem)
		{
			*OutUserId = CreateFreshNullUserId(OnlineSubsystem);
			REQUIRE(GetReceiptsFor(OnlineSubsystem, *OutUserId).IsEmpty());
		};
	}
}

PURCHASE_TEST_CASE("Null: IsAllowedToPurchase allows the logged-in user", PURCHASE_NULL_TAG)
{
	PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr LocalUserId = nullptr;

	GetLoginPipeline(1)
		.EmplaceStep<FIdentityGetUniquePlayerIdStep>(0, [&LocalUserId](FUniqueNetIdPtr InUserId) { LocalUserId = InUserId; })
		.EmplaceLambda([&LocalUserId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				REQUIRE(LocalUserId.IsValid());

				CHECK(Purchase->IsAllowedToPurchase(*LocalUserId));

				FOnlineError Error(TEXT("NotSetByCall"));
				CHECK(Purchase->IsAllowedToPurchase(*LocalUserId, Error));
				CHECK(Error.bSucceeded);
				CHECK(Error.GetErrorResult() == EOnlineErrorResult::Success);
			});

	RunToCompletion();
}

PURCHASE_TEST_CASE("Null: Checkout of a known offer completes once with a receipt matching the request", PURCHASE_NULL_TAG)
{
	PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	const FString OfferId = KnownOfferId();
	const FPurchaseCheckoutRequest Request = MakeCheckoutRequest(OfferId);
	bool bCheckoutChecked = false;

	GetPipeline()
		.EmplaceLambda(MakeFreshUserStep(&BuyerId))
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, Request, [&bCheckoutChecked, &Request, OfferId](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);

				REQUIRE(Request.PurchaseOffers.Num() == 1);
				CheckReceiptMatches(Receipt, Request.PurchaseOffers[0].OfferId, Request.PurchaseOffers[0].Quantity, KnownOfferTitle());
				CHECK(Receipt.ReceiptOffers[0].OfferId == OfferId);

				// Pins current FOnlinePurchaseNull::CheckoutSuccessfully behaviour: the receipt keeps the default
				// TransactionState (NotStarted, not Purchased) and an empty TransactionId; open question for the subsystem owner. Tracked: UE-421739.
				CHECK(Receipt.TransactionState == EPurchaseTransactionState::NotStarted);
				CHECK(Receipt.TransactionId.IsEmpty());
				bCheckoutChecked = true;
			})
		.EmplaceLambda([&BuyerId, &bCheckoutChecked, OfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bCheckoutChecked);
				const TArray<FPurchaseReceipt> ReceiptsAfter = GetReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(ReceiptsAfter.Num() == 1);
				CheckReceiptMatches(ReceiptsAfter[0], OfferId, 1, KnownOfferTitle());
				CHECK(ReceiptsAfter[0].TransactionState == EPurchaseTransactionState::NotStarted);
			});

	RunToCompletion();
}

PURCHASE_TEST_CASE("Null: GetReceipts lists a checkout receipt for the purchasing user only and nothing for a user with no purchases", PURCHASE_NULL_TAG)
{
	PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	FUniqueNetIdPtr NoPurchasesUserId = nullptr;
	const FString OfferId = KnownOfferId();
	bool bCheckoutSucceeded = false;

	GetPipeline()
		.EmplaceLambda(MakeFreshUserStep(&BuyerId))
		.EmplaceLambda(MakeFreshUserStep(&NoPurchasesUserId))
		.EmplaceLambda([&BuyerId, &NoPurchasesUserId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(!(*NoPurchasesUserId == *BuyerId));
			})
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(OfferId), [&bCheckoutSucceeded](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				bCheckoutSucceeded = Result.bSucceeded;
			})
		.EmplaceLambda([&BuyerId, &NoPurchasesUserId, &bCheckoutSucceeded, OfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				// Positive control: the purchasing user's receipts are exactly the new receipt.
				REQUIRE(bCheckoutSucceeded);
				const TArray<FPurchaseReceipt> PurchaserReceipts = GetReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(PurchaserReceipts.Num() == 1);
				CheckReceiptMatches(PurchaserReceipts[0], OfferId, 1, KnownOfferTitle());

				// Negative: a user with no purchases gets an empty list, and GetReceipts clears what the caller passed in.
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				TArray<FPurchaseReceipt> NoPurchasesReceipts;
				NoPurchasesReceipts.AddDefaulted();
				Purchase->GetReceipts(*NoPurchasesUserId, NoPurchasesReceipts);
				CHECK(NoPurchasesReceipts.IsEmpty());
			});

	RunToCompletion();
}

PURCHASE_TEST_CASE("Null: QueryReceipts completes once with success and the cached receipts still match", PURCHASE_NULL_TAG)
{
	PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	TArray<FPurchaseReceipt> ReceiptsBeforeQuery;
	const FString OfferId = KnownOfferId();
	bool bCheckoutSucceeded = false;
	int32 NumQueriesSucceeded = 0;

	auto CheckCacheUnchanged = [&BuyerId, &ReceiptsBeforeQuery, &NumQueriesSucceeded](int32 ExpectedQueries)
	{
		return [&BuyerId, &ReceiptsBeforeQuery, &NumQueriesSucceeded, ExpectedQueries](IOnlineSubsystem* OnlineSubsystem)
		{
			REQUIRE(NumQueriesSucceeded == ExpectedQueries);
			CheckSameReceipts(GetReceiptsFor(OnlineSubsystem, BuyerId), ReceiptsBeforeQuery);
		};
	};

	auto OnQueryComplete = [&NumQueriesSucceeded](const FOnlineError& Result)
	{
		INFO(Result.ToLogString());
		CHECK(Result.bSucceeded);
		if (Result.bSucceeded)
		{
			++NumQueriesSucceeded;
		}
	};

	GetPipeline()
		.EmplaceLambda(MakeFreshUserStep(&BuyerId))
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(OfferId), [&bCheckoutSucceeded](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				bCheckoutSucceeded = Result.bSucceeded;
			})
		.EmplaceLambda([&BuyerId, &ReceiptsBeforeQuery, &bCheckoutSucceeded, OfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bCheckoutSucceeded);
				ReceiptsBeforeQuery = GetReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(ReceiptsBeforeQuery.Num() == 1);
				CheckReceiptMatches(ReceiptsBeforeQuery[0], OfferId, 1, KnownOfferTitle());
			})
		.EmplaceStep<FPurchaseNullQueryReceiptsStep>(&BuyerId, false, FPurchaseNullQueryReceiptsStep::FOnComplete(OnQueryComplete))
		.EmplaceLambda(CheckCacheUnchanged(1))
		.EmplaceStep<FPurchaseNullQueryReceiptsStep>(&BuyerId, true, FPurchaseNullQueryReceiptsStep::FOnComplete(OnQueryComplete))
		.EmplaceLambda(CheckCacheUnchanged(2));

	RunToCompletion();
}

PURCHASE_TEST_CASE("Null: Checkout of an unknown offer fails once with a failed receipt and adds no receipt", PURCHASE_NULL_TAG)
{
	PURCHASE_NULL_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	TArray<FPurchaseReceipt> ReceiptsAfterControl;
	const FString KnownId = KnownOfferId();
	const FString UnknownId = FString::Printf(TEXT("PurchaseNullUnknownOffer-%s"), *FGuid::NewGuid().ToString());
	bool bControlSucceeded = false;
	bool bUnknownChecked = false;

	// Null logs the unknown-offer failure on LogOnline at Error level on the tick that completes the Checkout. The step
	// before the unknown-offer Checkout sets LogOnline to Fatal and the step after it restores the saved verbosity;
	// ON_SCOPE_EXIT restores it if a REQUIRE ends the case in between. With the log hidden, the callback checks the
	// error text to tell the unknown-offer failure from Null's other Checkout failures.
	const ELogVerbosity::Type SavedLogOnlineVerbosity = LogOnline.GetVerbosity();
	ON_SCOPE_EXIT{ LogOnline.SetVerbosity(SavedLogOnlineVerbosity); };

	GetPipeline()
		.EmplaceLambda(MakeFreshUserStep(&BuyerId))
		// Positive control: the same user and request shape succeed with an offer Null knows.
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(KnownId), [&bControlSucceeded, KnownId](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				bControlSucceeded = Result.bSucceeded;
				CheckReceiptMatches(Receipt, KnownId, 1, KnownOfferTitle());
			})
		.EmplaceLambda([&BuyerId, &ReceiptsAfterControl, &bControlSucceeded, KnownId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bControlSucceeded);
				ReceiptsAfterControl = GetReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(ReceiptsAfterControl.Num() == 1);
				CheckReceiptMatches(ReceiptsAfterControl[0], KnownId, 1, KnownOfferTitle());
			})
		.EmplaceLambda([UnknownId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlineStoreV2Ptr Store = OnlineSubsystem->GetStoreV2Interface();
				REQUIRE(Store != nullptr);
				REQUIRE(!Store->GetOffer(UnknownId).IsValid());
			})
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem) { LogOnline.SetVerbosity(ELogVerbosity::Fatal); })
		// Negative: the unknown offer id.
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(UnknownId), [&bUnknownChecked](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(!Result.bSucceeded);
				CHECK(Result.GetErrorRaw().Contains(TEXT("Could not find corresponding offer")));
				CHECK(Receipt.TransactionState == EPurchaseTransactionState::Failed);
				CHECK(Receipt.ReceiptOffers.IsEmpty());
				bUnknownChecked = true;
			})
		.EmplaceLambda([SavedLogOnlineVerbosity](IOnlineSubsystem* OnlineSubsystem) { LogOnline.SetVerbosity(SavedLogOnlineVerbosity); })
		.EmplaceLambda([&BuyerId, &ReceiptsAfterControl, &bUnknownChecked](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bUnknownChecked);
				const TArray<FPurchaseReceipt> ReceiptsAfterUnknown = GetReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(ReceiptsAfterUnknown.Num() == 1);
				CheckSameReceipts(ReceiptsAfterUnknown, ReceiptsAfterControl);
			});

	RunToCompletion();
}

#endif // PLATFORM_DESKTOP
