// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Null-only OSSv1 Purchase cases for the billing-choice calls, FinalizePurchase and OnUnexpectedPurchaseReceipt.
// [.NULL]: excluded on other services in the services list, hidden where the list has no Null entry; the SKIP at the
// start of each case covers that. Receipts on Null live per user for the life of the subsystem, so every purchase is
// done on a fresh made-up id created in the same case (Null Purchase needs no login); the cases do not depend on the
// order cases run in.

// Desktop only until the cases are run on the console OSSTests lanes that also use the Null subsystem.
#include "HAL/Platform.h"
#if PLATFORM_DESKTOP

#include "TestDriver.h"
#include "TestUtilities.h"
#include "OnlineSubsystemCatchHelper.h"

#include "Interfaces/OnlineIdentityInterface.h"
#include "Interfaces/OnlinePurchaseInterface.h"
#include "Misc/Guid.h"
#include "Misc/ScopeExit.h"

#include "Helpers/Purchase/PurchaseRealAssertionsNullHelper.h"

#define PURCHASE_NULL_BILLING_SUITE_TAG "[suite_purchase]"
#define PURCHASE_NULL_BILLING_TAG "[purchase_null_billing][.NULL]"

#define PURCHASE_NULL_BILLING_TEST_CASE(x, ...) ONLINESUBSYSTEM_TEST_CASE(x, PURCHASE_NULL_BILLING_SUITE_TAG __VA_ARGS__)

#define PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM() \
	if (GetSubsystem() != TEXT("NULL")) \
	{ \
		SKIP("Null-only case"); \
	}

namespace PurchaseNullBillingTestHelpers
{
	/** Creates an id no case has purchased with, unique to this call. */
	inline FUniqueNetIdPtr CreateFreshBillingUserId(IOnlineSubsystem* OnlineSubsystem)
	{
		IOnlineIdentityPtr Identity = OnlineSubsystem->GetIdentityInterface();
		REQUIRE(Identity != nullptr);
		FUniqueNetIdPtr FreshId = Identity->CreateUniquePlayerId(FString::Printf(TEXT("PurchaseNullBillingFreshUser-%s"), *FGuid::NewGuid().ToString()));
		REQUIRE(FreshId.IsValid());
		return FreshId;
	}

	inline TArray<FPurchaseReceipt> GetBillingReceiptsFor(IOnlineSubsystem* OnlineSubsystem, const FUniqueNetIdPtr& UserId)
	{
		IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
		REQUIRE(Purchase != nullptr);
		REQUIRE(UserId.IsValid());
		TArray<FPurchaseReceipt> Receipts;
		Purchase->GetReceipts(*UserId, Receipts);
		return Receipts;
	}

	/** Creates a fresh id into *OutUserId and checks it starts with no receipts. */
	inline auto MakeFreshBillingUserStep(FUniqueNetIdPtr* OutUserId)
	{
		return [OutUserId](IOnlineSubsystem* OnlineSubsystem)
		{
			*OutUserId = CreateFreshBillingUserId(OnlineSubsystem);
			REQUIRE(GetBillingReceiptsFor(OnlineSubsystem, *OutUserId).IsEmpty());
		};
	}
}

/**
 * Calls IOnlinePurchase::RedeemCode for *UserId, keeps stepping until the delegate fires, then checks it fired exactly
 * once and hands the result and a copy of the receipt to OnComplete. The delegate only captures a shared call state,
 * so it is safe if it fires after the step is gone.
 */
struct FPurchaseNullBillingRedeemCodeStep : public FTestPipeline::FStep
{
	using FOnComplete = TFunction<void(const FOnlineError&, const FPurchaseReceipt&)>;

	FPurchaseNullBillingRedeemCodeStep(FUniqueNetIdPtr* InUserId, const FString& InCode, FOnComplete&& InOnComplete)
		: UserId(InUserId)
		, Code(InCode)
		, OnComplete(MoveTemp(InOnComplete))
	{}

	virtual ~FPurchaseNullBillingRedeemCodeStep() = default;

	virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
	{
		switch (State)
		{
		case EState::Call:
		{
			IOnlinePurchasePtr OnlinePurchasePtr = OnlineSubsystem->GetPurchaseInterface();
			REQUIRE(OnlinePurchasePtr != nullptr);
			REQUIRE(UserId != nullptr);
			REQUIRE(UserId->IsValid());

			FRedeemCodeRequest Request;
			Request.Code = Code;

			TSharedRef<FCallState> LocalCallState = CallState;
			OnlinePurchasePtr->RedeemCode(*UserId->Get(), Request, FOnPurchaseRedeemCodeComplete::CreateLambda(
				[LocalCallState](const FOnlineError& Result, const TSharedRef<FPurchaseReceipt>& Receipt)
				{
					++LocalCallState->NumCalls;
					LocalCallState->Result.Emplace(Result);
					LocalCallState->Receipt.Emplace(*Receipt);
				}));

			State = EState::Waiting;
			break;
		}
		case EState::Waiting:
		{
			if (CallState->NumCalls > 0)
			{
				// Give a duplicate call one more tick to show up before counting.
				State = EState::Settle;
			}
			break;
		}
		case EState::Settle:
		{
			CHECK(CallState->NumCalls == 1);
			REQUIRE(CallState->Result.IsSet());
			REQUIRE(CallState->Receipt.IsSet());
			OnComplete(CallState->Result.GetValue(), CallState->Receipt.GetValue());
			return EContinuance::Done;
		}
		}

		return EContinuance::ContinueStepping;
	}

protected:
	struct FCallState
	{
		int32 NumCalls = 0;
		TOptional<FOnlineError> Result;
		TOptional<FPurchaseReceipt> Receipt;
	};

	enum class EState { Call, Waiting, Settle } State = EState::Call;

	FUniqueNetIdPtr* UserId = nullptr;
	FString Code;
	FOnComplete OnComplete;
	TSharedRef<FCallState> CallState = MakeShared<FCallState>();
};

using namespace PurchaseNullTestHelpers;
using namespace PurchaseNullBillingTestHelpers;

// Pins the IOnlinePurchase defaults, which FOnlinePurchaseNull does not override; open question for the subsystem owner.
PURCHASE_NULL_BILLING_TEST_CASE("Null billing: IsBillingChoiceScreenRequired is false and RequestBillingChoiceInfo reports failure once before returning", PURCHASE_NULL_BILLING_TAG)
{
	PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);

				CHECK(!Purchase->IsBillingChoiceScreenRequired());

				struct FCallState
				{
					int32 NumCalls = 0;
					bool bWasSuccessful = true;
					FString IconStripUrl = TEXT("NotSetByCall");
					FString LoyaltyInfo = TEXT("NotSetByCall");
				};
				TSharedRef<FCallState> CallState = MakeShared<FCallState>();

				Purchase->RequestBillingChoiceInfo(FOnRequestBillingChoiceInfoComplete::CreateLambda(
					[CallState](bool bWasSuccessful, FString IconStripUrl, FString LoyaltyInfo)
					{
						++CallState->NumCalls;
						CallState->bWasSuccessful = bWasSuccessful;
						CallState->IconStripUrl = MoveTemp(IconStripUrl);
						CallState->LoyaltyInfo = MoveTemp(LoyaltyInfo);
					}));

				REQUIRE(CallState->NumCalls == 1);
				CHECK(!CallState->bWasSuccessful);
				CHECK(CallState->IconStripUrl.IsEmpty());
				CHECK(CallState->LoyaltyInfo.IsEmpty());
			});

	RunToCompletion();
}

// Pins the IOnlinePurchase defaults, which FOnlinePurchaseNull does not override; open question for the subsystem owner.
PURCHASE_NULL_BILLING_TEST_CASE("Null billing: RequestExternalPurchaseToken reports failure with an empty token once before returning", PURCHASE_NULL_BILLING_TAG)
{
	PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);

				struct FCallState
				{
					int32 NumCalls = 0;
					bool bWasSuccessful = true;
					FString Output = TEXT("NotSetByCall");
				};
				TSharedRef<FCallState> CallState = MakeShared<FCallState>();

				Purchase->RequestExternalPurchaseToken(FOnRequestExternalPurchaseTokenComplete::CreateLambda(
					[CallState](bool bWasSuccessful, FString Output)
					{
						++CallState->NumCalls;
						CallState->bWasSuccessful = bWasSuccessful;
						CallState->Output = MoveTemp(Output);
					}));

				REQUIRE(CallState->NumCalls == 1);
				CHECK(!CallState->bWasSuccessful);
				CHECK(CallState->Output.IsEmpty());
			});

	RunToCompletion();
}

// Pins the IOnlinePurchase defaults, which FOnlinePurchaseNull does not override; open question for the subsystem owner.
PURCHASE_NULL_BILLING_TEST_CASE("Null billing: both ShowAlternativeBillingInformationDialog overloads report success once before returning", PURCHASE_NULL_BILLING_TAG)
{
	PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM();

	GetPipeline()
		.EmplaceLambda([](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);

				struct FCallState
				{
					int32 NumCalls = 0;
					TOptional<FOnlineError> Result;
				};

				auto MakeDelegate = [](const TSharedRef<FCallState>& CallState)
				{
					return FOnShowAlternativeBillingInformationDialogComplete::CreateLambda([CallState](const FOnlineError& Result)
						{
							++CallState->NumCalls;
							CallState->Result.Emplace(Result);
						});
				};

				TSharedRef<FCallState> NoArgCallState = MakeShared<FCallState>();
				Purchase->ShowAlternativeBillingInformationDialog(MakeDelegate(NoArgCallState));
				REQUIRE(NoArgCallState->NumCalls == 1);
				REQUIRE(NoArgCallState->Result.IsSet());
				INFO(NoArgCallState->Result->ToLogString());
				CHECK(NoArgCallState->Result->bSucceeded);

				TSharedRef<FCallState> WithArgCallState = MakeShared<FCallState>();
				Purchase->ShowAlternativeBillingInformationDialog(FString::Printf(TEXT("PurchaseNullBillingToken-%s"), *FGuid::NewGuid().ToString()), MakeDelegate(WithArgCallState));
				REQUIRE(WithArgCallState->NumCalls == 1);
				REQUIRE(WithArgCallState->Result.IsSet());
				INFO(WithArgCallState->Result->ToLogString());
				CHECK(WithArgCallState->Result->bSucceeded);
			});

	RunToCompletion();
}

PURCHASE_NULL_BILLING_TEST_CASE("Null billing: FinalizePurchase with a known or unknown id leaves receipts unchanged", PURCHASE_NULL_BILLING_TAG)
{
	PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	FUniqueNetIdPtr NoReceiptsUserId = nullptr;
	TArray<FPurchaseReceipt> ReceiptsAfterCheckout;
	FString ReceiptOfferId;
	const FString OfferId = KnownOfferId();
	const FString UnknownId = FString::Printf(TEXT("PurchaseNullBillingUnknownReceipt-%s"), *FGuid::NewGuid().ToString());
	bool bCheckoutSucceeded = false;

	GetPipeline()
		.EmplaceLambda(MakeFreshBillingUserStep(&BuyerId))
		.EmplaceLambda(MakeFreshBillingUserStep(&NoReceiptsUserId))
		.EmplaceLambda([&BuyerId, &NoReceiptsUserId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(!(*NoReceiptsUserId == *BuyerId));
			})
		// Positive control that receipts exist: Checkout of a known offer adds a receipt.
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(OfferId), [&bCheckoutSucceeded, &ReceiptOfferId, OfferId](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				CheckReceiptMatches(Receipt, OfferId, 1, KnownOfferTitle());
				ReceiptOfferId = Receipt.ReceiptOffers[0].OfferId;
				bCheckoutSucceeded = Result.bSucceeded;
			})
		.EmplaceLambda([&BuyerId, &ReceiptsAfterCheckout, &bCheckoutSucceeded, OfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bCheckoutSucceeded);
				ReceiptsAfterCheckout = GetBillingReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(ReceiptsAfterCheckout.Num() == 1);
				CheckReceiptMatches(ReceiptsAfterCheckout[0], OfferId, 1, KnownOfferTitle());
			})
		// FOnlinePurchaseNull::FinalizePurchase does not change the receipts for a known or an unknown id.
		.EmplaceLambda([&BuyerId, &ReceiptsAfterCheckout, &ReceiptOfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				REQUIRE(!ReceiptOfferId.IsEmpty());
				Purchase->FinalizePurchase(*BuyerId, ReceiptOfferId);
				CheckSameReceipts(GetBillingReceiptsFor(OnlineSubsystem, BuyerId), ReceiptsAfterCheckout);
			})
		// The (UserId, ReceiptId, ReceiptInfo) overload forwards to the two-argument one.
		.EmplaceLambda([&BuyerId, &ReceiptsAfterCheckout, &ReceiptOfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				REQUIRE(!ReceiptOfferId.IsEmpty());
				Purchase->FinalizePurchase(*BuyerId, ReceiptOfferId, TEXT("PurchaseNullBillingReceiptInfo"));
				CheckSameReceipts(GetBillingReceiptsFor(OnlineSubsystem, BuyerId), ReceiptsAfterCheckout);
			})
		.EmplaceLambda([&BuyerId, &ReceiptsAfterCheckout, UnknownId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				Purchase->FinalizePurchase(*BuyerId, UnknownId);
				CheckSameReceipts(GetBillingReceiptsFor(OnlineSubsystem, BuyerId), ReceiptsAfterCheckout);
			})
		.EmplaceLambda([&BuyerId, &NoReceiptsUserId, &ReceiptsAfterCheckout, &ReceiptOfferId](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				Purchase->FinalizePurchase(*NoReceiptsUserId, ReceiptOfferId);
				CHECK(GetBillingReceiptsFor(OnlineSubsystem, NoReceiptsUserId).IsEmpty());
				CheckSameReceipts(GetBillingReceiptsFor(OnlineSubsystem, BuyerId), ReceiptsAfterCheckout);
			});

	RunToCompletion();
}

PURCHASE_NULL_BILLING_TEST_CASE("Null billing: Checkout, RedeemCode and FinalizePurchase do not trigger OnUnexpectedPurchaseReceipt", PURCHASE_NULL_BILLING_TAG)
{
	PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM();

	FUniqueNetIdPtr BuyerId = nullptr;
	const FString OfferId = KnownOfferId();
	const FString Code = FString::Printf(TEXT("PurchaseNullBillingCode-%s"), *FGuid::NewGuid().ToString());
	TSharedRef<int32> NumUnexpectedReceipts = MakeShared<int32>(0);
	TWeakPtr<IOnlinePurchase, ESPMode::ThreadSafe> WeakPurchase;
	FDelegateHandle UnexpectedReceiptHandle;
	bool bCheckoutSucceeded = false;
	bool bRedeemSucceeded = false;

	// Clears the handle if a REQUIRE ends the case before the last step does.
	ON_SCOPE_EXIT
	{
		if (UnexpectedReceiptHandle.IsValid())
		{
			if (TSharedPtr<IOnlinePurchase, ESPMode::ThreadSafe> Purchase = WeakPurchase.Pin())
			{
				Purchase->ClearOnUnexpectedPurchaseReceiptDelegate_Handle(UnexpectedReceiptHandle);
			}
		}
	};

	GetPipeline()
		.EmplaceLambda(MakeFreshBillingUserStep(&BuyerId))
		.EmplaceLambda([&WeakPurchase, &UnexpectedReceiptHandle, NumUnexpectedReceipts](IOnlineSubsystem* OnlineSubsystem)
			{
				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				WeakPurchase = Purchase;
				UnexpectedReceiptHandle = Purchase->AddOnUnexpectedPurchaseReceiptDelegate_Handle(FOnUnexpectedPurchaseReceiptDelegate::CreateLambda(
					[NumUnexpectedReceipts](const FUniqueNetId& UserId)
					{
						++(*NumUnexpectedReceipts);
					}));
				REQUIRE(UnexpectedReceiptHandle.IsValid());
			})
		// Positive controls: each call completes once and adds its receipt.
		.EmplaceStep<FPurchaseNullCheckoutStep>(&BuyerId, MakeCheckoutRequest(OfferId), [&bCheckoutSucceeded, OfferId](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				CheckReceiptMatches(Receipt, OfferId, 1, KnownOfferTitle());
				bCheckoutSucceeded = Result.bSucceeded;
			})
		.EmplaceStep<FPurchaseNullBillingRedeemCodeStep>(&BuyerId, Code, [&bRedeemSucceeded, Code](const FOnlineError& Result, const FPurchaseReceipt& Receipt)
			{
				INFO(Result.ToLogString());
				CHECK(Result.bSucceeded);
				CheckReceiptMatches(Receipt, Code, 1, Code);
				bRedeemSucceeded = Result.bSucceeded;
			})
		.EmplaceLambda([&BuyerId, &bCheckoutSucceeded, &bRedeemSucceeded, OfferId, Code](IOnlineSubsystem* OnlineSubsystem)
			{
				REQUIRE(bCheckoutSucceeded);
				REQUIRE(bRedeemSucceeded);
				const TArray<FPurchaseReceipt> Receipts = GetBillingReceiptsFor(OnlineSubsystem, BuyerId);
				REQUIRE(Receipts.Num() == 2);
				CheckReceiptMatches(Receipts[0], OfferId, 1, KnownOfferTitle());
				CheckReceiptMatches(Receipts[1], Code, 1, Code);

				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);
				Purchase->FinalizePurchase(*BuyerId, OfferId);
				CheckSameReceipts(GetBillingReceiptsFor(OnlineSubsystem, BuyerId), Receipts);
			})
		.EmplaceLambda([&BuyerId, &WeakPurchase, &UnexpectedReceiptHandle, NumUnexpectedReceipts](IOnlineSubsystem* OnlineSubsystem)
			{
				// Pins current FOnlinePurchaseNull behaviour: FOnlinePurchaseNull never triggers OnUnexpectedPurchaseReceipt; open question for the subsystem owner.
				CHECK(*NumUnexpectedReceipts == 0);

				IOnlinePurchasePtr Purchase = OnlineSubsystem->GetPurchaseInterface();
				REQUIRE(Purchase != nullptr);

				// Positive control: the listener is live, so a fired event would have been counted.
				Purchase->TriggerOnUnexpectedPurchaseReceiptDelegates(*BuyerId);
				CHECK(*NumUnexpectedReceipts == 1);

				// The listener is really removed: triggering again does not reach it.
				Purchase->ClearOnUnexpectedPurchaseReceiptDelegate_Handle(UnexpectedReceiptHandle);
				CHECK(!UnexpectedReceiptHandle.IsValid());
				Purchase->TriggerOnUnexpectedPurchaseReceiptDelegates(*BuyerId);
				CHECK(*NumUnexpectedReceipts == 1);
				WeakPurchase.Reset();
			});

	RunToCompletion();
}

#undef PURCHASE_NULL_BILLING_REQUIRE_NULL_SUBSYSTEM
#undef PURCHASE_NULL_BILLING_TEST_CASE
#undef PURCHASE_NULL_BILLING_TAG
#undef PURCHASE_NULL_BILLING_SUITE_TAG

#endif // PLATFORM_DESKTOP
