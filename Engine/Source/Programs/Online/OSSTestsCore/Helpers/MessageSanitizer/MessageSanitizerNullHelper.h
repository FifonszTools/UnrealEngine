// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once
#include "CoreMinimal.h"
#include "TestDriver.h"
#include "TestHarness.h"

#include "Interfaces/IMessageSanitizerInterface.h"
#include "OnlineSubsystem.h"

// Null-only MessageSanitizer steps used by Tests/MessageSanitizer/MessageSanitizerNullTests.cpp.
// Completion delegates capture only a shared state object (never the step), so a delegate that fires
// after the step is gone is harmless. Each async step keeps returning ContinueStepping until its
// delegate has fired, waits one further tick, then checks the delegate fired exactly once and hands
// the result to the test's callback.

/** Gets the message sanitizer for LocalUserNum, REQUIREs it is valid and passes it to the callback. */
struct FMessageSanitizerNullGetStep : public FTestPipeline::FStep
{
	FMessageSanitizerNullGetStep(int32 InLocalUserNum, TFunction<void(IMessageSanitizerPtr)>&& InStateSaver)
		: LocalUserNum(InLocalUserNum)
		, StateSaver(MoveTemp(InStateSaver))
	{}

	virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
	{
		FString AuthTypeToExclude;
		IMessageSanitizerPtr MessageSanitizer = OnlineSubsystem->GetMessageSanitizer(LocalUserNum, AuthTypeToExclude);
		REQUIRE(MessageSanitizer.IsValid());
		StateSaver(MessageSanitizer);
		return EContinuance::Done;
	}

protected:
	int32 LocalUserNum = 0;
	TFunction<void(IMessageSanitizerPtr)> StateSaver;
};

/** Shared base for the async steps: fetch the sanitizer, issue the call once, wait for the delegate, check it fired once. */
struct FMessageSanitizerNullAsyncStepBase : public FTestPipeline::FStep
{
	virtual EContinuance Tick(IOnlineSubsystem* OnlineSubsystem) override
	{
		switch (State)
		{
		case EState::Init:
		{
			FString AuthTypeToExclude;
			MessageSanitizer = OnlineSubsystem->GetMessageSanitizer(LocalUserNum, AuthTypeToExclude);
			REQUIRE(MessageSanitizer.IsValid());
			State = EState::Called;
			IssueCall();
			break;
		}
		case EState::Called:
		{
			if (GetFireCount() > 0)
			{
				// Give the delegate one more tick to (wrongly) fire again before counting.
				State = EState::Fired;
			}
			break;
		}
		case EState::Fired:
		{
			CHECK(GetFireCount() == 1);
			ReportResult();
			State = EState::Done;
			break;
		}
		case EState::Done:
		{
			return EContinuance::Done;
		}
		}

		return EContinuance::ContinueStepping;
	}

protected:
	explicit FMessageSanitizerNullAsyncStepBase(int32 InLocalUserNum)
		: LocalUserNum(InLocalUserNum)
	{}

	virtual void IssueCall() = 0;
	virtual int32 GetFireCount() const = 0;
	virtual void ReportResult() = 0;

	enum class EState { Init, Called, Fired, Done } State = EState::Init;
	int32 LocalUserNum = 0;
	IMessageSanitizerPtr MessageSanitizer;
};

/** Calls SanitizeDisplayName(DisplayName) and passes (bSuccess, SanitizedMessage) to the callback. */
struct FMessageSanitizerNullSanitizeDisplayNameStep : public FMessageSanitizerNullAsyncStepBase
{
	FMessageSanitizerNullSanitizeDisplayNameStep(int32 InLocalUserNum, const FString& InDisplayName, TFunction<void(bool, const FString&)>&& InStateSaver)
		: FMessageSanitizerNullAsyncStepBase(InLocalUserNum)
		, DisplayName(InDisplayName)
		, StateSaver(MoveTemp(InStateSaver))
	{}

protected:
	struct FResult
	{
		int32 FireCount = 0;
		bool bSuccess = false;
		FString SanitizedMessage;
	};

	virtual void IssueCall() override
	{
		MessageSanitizer->SanitizeDisplayName(DisplayName, FOnMessageProcessed::CreateLambda([Result = Result](bool bSuccess, const FString& SanitizedMessage)
			{
				++Result->FireCount;
				Result->bSuccess = bSuccess;
				Result->SanitizedMessage = SanitizedMessage;
			}));
	}

	virtual int32 GetFireCount() const override { return Result->FireCount; }

	virtual void ReportResult() override { StateSaver(Result->bSuccess, Result->SanitizedMessage); }

	FString DisplayName;
	TFunction<void(bool, const FString&)> StateSaver;
	TSharedRef<FResult> Result = MakeShared<FResult>();
};

/** Calls SanitizeDisplayNames(DisplayNames) and passes (bSuccess, SanitizedMessages) to the callback. */
struct FMessageSanitizerNullSanitizeDisplayNamesStep : public FMessageSanitizerNullAsyncStepBase
{
	FMessageSanitizerNullSanitizeDisplayNamesStep(int32 InLocalUserNum, const TArray<FString>& InDisplayNames, TFunction<void(bool, const TArray<FString>&)>&& InStateSaver)
		: FMessageSanitizerNullAsyncStepBase(InLocalUserNum)
		, DisplayNames(InDisplayNames)
		, StateSaver(MoveTemp(InStateSaver))
	{}

protected:
	struct FResult
	{
		int32 FireCount = 0;
		bool bSuccess = false;
		TArray<FString> SanitizedMessages;
	};

	virtual void IssueCall() override
	{
		MessageSanitizer->SanitizeDisplayNames(DisplayNames, FOnMessageArrayProcessed::CreateLambda([Result = Result](bool bSuccess, const TArray<FString>& SanitizedMessages)
			{
				++Result->FireCount;
				Result->bSuccess = bSuccess;
				Result->SanitizedMessages = SanitizedMessages;
			}));
	}

	virtual int32 GetFireCount() const override { return Result->FireCount; }

	virtual void ReportResult() override { StateSaver(Result->bSuccess, Result->SanitizedMessages); }

	TArray<FString> DisplayNames;
	TFunction<void(bool, const TArray<FString>&)> StateSaver;
	TSharedRef<FResult> Result = MakeShared<FResult>();
};

/** Calls QueryBlockedUser(LocalUserNum, FromUserId, FromPlatform) and passes the query result to the callback. */
struct FMessageSanitizerNullQueryBlockedUserStep : public FMessageSanitizerNullAsyncStepBase
{
	FMessageSanitizerNullQueryBlockedUserStep(int32 InLocalUserNum, const FString& InFromUserId, const FString& InFromPlatform, TFunction<void(const FBlockedQueryResult&)>&& InStateSaver)
		: FMessageSanitizerNullAsyncStepBase(InLocalUserNum)
		, FromUserId(InFromUserId)
		, FromPlatform(InFromPlatform)
		, StateSaver(MoveTemp(InStateSaver))
	{}

protected:
	struct FResult
	{
		int32 FireCount = 0;
		FBlockedQueryResult QueryResult;
	};

	virtual void IssueCall() override
	{
		MessageSanitizer->QueryBlockedUser(LocalUserNum, FromUserId, FromPlatform, FOnQueryUserBlockedResponse::CreateLambda([Result = Result](const FBlockedQueryResult& QueryResult)
			{
				++Result->FireCount;
				Result->QueryResult = QueryResult;
			}));
	}

	virtual int32 GetFireCount() const override { return Result->FireCount; }

	virtual void ReportResult() override { StateSaver(Result->QueryResult); }

	FString FromUserId;
	FString FromPlatform;
	TFunction<void(const FBlockedQueryResult&)> StateSaver;
	TSharedRef<FResult> Result = MakeShared<FResult>();
};
