// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Async/Future.h"
#include "Containers/StaticArray.h"
#include "Containers/UnrealString.h"
#include "Delegates/DelegateCombinations.h"
#include "Misc/AutomationTest.h"
#include "Templates/Tuple.h"
#include "UObject/Object.h"
#include "UObject/StrongObjectPtr.h"

#include "AIAssistantTestFlags.h"
#include "AIAssistantFakeWebJavaScriptDelegateBinder.h"
#include "AIAssistantWebJavaScriptResultDelegate.h"
#include "AIAssistantWebJavaScriptResultDelegateAccessor.h"

#if WITH_DEV_AUTOMATION_TESTS

using namespace UE::AIAssistant;

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestGetName,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.GetName",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestGetName::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	FString Name = ResultDelegate->GetName();
	(void)TestEqual(
		TEXT("NameStartsWithBaseName"),
		Name.Left(UAIAssistantWebJavaScriptResultDelegate::BaseName.Len()),
		UAIAssistantWebJavaScriptResultDelegate::BaseName);
	(void)TestNotEqual(
		TEXT("NameHasUniqueTail"),
		Name.Right(
			Name.Len() -
			Name.Left(UAIAssistantWebJavaScriptResultDelegate::BaseName.Len()).Len()),
		TEXT(""));

	const FString& AnotherName = ResultDelegate->GetName();
	(void)TestEqual(TEXT("NameDoesNotChange"), Name, AnotherName);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestBindUnbind,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.BindUnbind",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestBindUnbind::RunTest(
	const FString& UnusedParameters)
{
	FFakeWebJavaScriptDelegateBinder Binder;
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	ResultDelegate->Bind(Binder);
	(void)TestEqual(TEXT("NumberOfBoundObjects"), 1, Binder.BoundObjects.Num());
	ResultDelegate->Unbind();
	(void)TestEqual(TEXT("NumberOfBoundObjects"), 0, Binder.BoundObjects.Num());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandler,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.RegisterResultHandler",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandler::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());

	FString HandlerId = ResultDelegate->RegisterResultHandler(
		[](UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext&&) ->
			UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
		});
	(void)TestNotEqual(TEXT("HandlerId"), TEXT(""), HandlerId);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestCallResultHandler,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.CallResultHandler",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestCallResultHandler::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());

	for (bool bExpectedJsonResultIsError : TStaticArray<bool, 2>{ true, false })
	{
		const FString ExpectedJsonResult = TEXT("{'answer': 42}");
		bool bCalledHandler = false;
		FString HandlerId = ResultDelegate->RegisterResultHandler(
			[this, &ExpectedJsonResult, bExpectedJsonResultIsError, &bCalledHandler](
				UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext&&
				ResultHandlerContext) -> UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
			{
				(void)TestEqual(
					TEXT("JsonResult"), ExpectedJsonResult,
					ResultHandlerContext.Json);
				(void)TestEqual(
					TEXT("bJsonResultIsError"), bExpectedJsonResultIsError,
					ResultHandlerContext.bJsonIsError);
				bCalledHandler = true;
				return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
			});

		FWebJavaScriptResultDelegateAccessor::CallHandleResult(
			*ResultDelegate, HandlerId, ExpectedJsonResult, bExpectedJsonResultIsError);
		(void)TestTrue(TEXT("CalledHandler"), bCalledHandler);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestCallResultHandlerOnce,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.CallResultHandlerOnce",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestCallResultHandlerOnce::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());

	bool bWasCalled = false;
	FString HandlerId = ResultDelegate->RegisterResultHandler(
		[&bWasCalled](UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext&&) ->
			UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			bWasCalled = true;
			return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
		});
	TestEqual(
		TEXT("NumberOfHandlers"), 1,
		FWebJavaScriptResultDelegateAccessor::GetNumberOfPendingCalls(*ResultDelegate));

	FWebJavaScriptResultDelegateAccessor::CallHandleResult(
		*ResultDelegate, HandlerId, TEXT(""), false);
	(void)TestTrue(TEXT("HandlerCalled"), bWasCalled);
	TestEqual(
		TEXT("NumberOfHandlers"), 0,
		FWebJavaScriptResultDelegateAccessor::GetNumberOfPendingCalls(*ResultDelegate));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestCallResultHandlerMultiple,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.CallResultHandlerMultiple",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestCallResultHandlerMultiple::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());

	int NumberOfCalls = 0;
	FString HandlerId = ResultDelegate->RegisterResultHandler(
		[&NumberOfCalls](
			UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext&&) mutable ->
			UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			NumberOfCalls++;
			return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
		});

	for (int i = 0; i < 2; ++i)
	{
		(void)TestEqual(TEXT("ExpectedNumberOfCallsBefore"), i, NumberOfCalls);
		FWebJavaScriptResultDelegateAccessor::CallHandleResult(
			*ResultDelegate, HandlerId, TEXT(""), false);

		(void)TestEqual(TEXT("ExpectedNumberOfCallsAfter"), i + 1, NumberOfCalls);
	}

	TestEqual(
		TEXT("NumberOfHandlers"), 1,
		FWebJavaScriptResultDelegateAccessor::GetNumberOfPendingCalls(*ResultDelegate));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestFormatJavaScriptHandler,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.FormatJavaScriptHandler",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestFormatJavaScriptHandler::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	FString HandlerId = TEXT("fake_handler_id");
	(void)TestEqual(
		TEXT("JavaScript"),
		ResultDelegate->FormatJavaScriptHandler(HandlerId),
		FString::Printf(
			TEXT(
				R"js(window.ue.%s.handleresult)js"
				R"js(("fake_handler_id", JSON.stringify({0}), {1});)js"),
			*ResultDelegate->GetName()));
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandlerForFuture,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.RegisterResultHandlerForFuture",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandlerForFuture::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	TPair<FString, TFuture<UAIAssistantWebJavaScriptResultDelegate::FResult>> ResultHandle =
		ResultDelegate->RegisterResultHandlerForFuture();
	(void)TestNotEqual(TEXT("HandlerId"), TEXT(""), ResultHandle.Key);
	(void)TestFalse(TEXT("FutureNotReady"), ResultHandle.Value.IsReady());
	
	const FString FakeResultJson(TEXT("result"));
	const bool bResultJsonIsError = false;
	FWebJavaScriptResultDelegateAccessor::CallHandleResult(
		*ResultDelegate, ResultHandle.Key, FakeResultJson, bResultJsonIsError);

	(void)TestTrue(TEXT("FutureIsReady"), ResultHandle.Value.IsReady());
	auto Result = ResultHandle.Value.Consume();
	(void)TestEqual(TEXT("ResultJson"), FakeResultJson, Result.Json);
	(void)TestEqual(TEXT("ResultJsonIsError"), bResultJsonIsError, Result.bJsonIsError);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandlerForCallback,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.RegisterResultHandlerForCallback",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestRegisterResultHandlerForCallback::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	int CallCount = 0;
	FString HandlerId = ResultDelegate->RegisterResultHandlerForCallback(
		[&CallCount](UAIAssistantWebJavaScriptResultDelegate::FResult) mutable ->
			UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			CallCount++;
			return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Continue;
		});
	const int ExpectedCalls = 3;
	for (int i = 0; i < ExpectedCalls; ++i)
	{
		FWebJavaScriptResultDelegateAccessor::CallHandleResult(
			*ResultDelegate, HandlerId, TEXT(""), false);
		(void)TestEqual(
			TEXT("ExpectedNumberOfCalls"), i + 1, CallCount);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestUnregisterResultHandler,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.UnregisterResultHandler",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestUnregisterResultHandler::RunTest(
	const FString& UnusedParameters)
{
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	bool bWasCalled = false;
	FString HandlerId = ResultDelegate->RegisterResultHandler(
		[&bWasCalled](UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext&&)
			-> UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus
		{
			bWasCalled = true;
			return UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus::Unregister;
		});
	ResultDelegate->UnregisterResultHandler(HandlerId);
	TestEqual(
		TEXT("NumberOfHandlers"), 0,
		FWebJavaScriptResultDelegateAccessor::GetNumberOfPendingCalls(*ResultDelegate));
	FWebJavaScriptResultDelegateAccessor::CallHandleResult(
		*ResultDelegate, HandlerId, TEXT(""), false);
	(void)TestFalse(TEXT("HandlerNotCalled"), bWasCalled);
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestCompleteAllPendingPromises,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.CompleteAllPendingPromises",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestCompleteAllPendingPromises::RunTest(
	const FString& UnusedParameters)
{
	FFakeWebJavaScriptDelegateBinder Binder;
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	ResultDelegate->Bind(Binder);
	TPair<FString, TFuture<UAIAssistantWebJavaScriptResultDelegate::FResult>> ResultHandle =
		ResultDelegate->RegisterResultHandlerForFuture();

	// Use Unbind() to force clean up of pending promises as we can't force destruction of the
	// UObject.
	ResultDelegate->Unbind();

	(void)TestTrue(TEXT("FutureIsReady"), ResultHandle.Value.IsReady());
	auto Result = ResultHandle.Value.Consume();
	(void)TestEqual(
		TEXT("FutureIsCanceled"),
		UAIAssistantWebJavaScriptResultDelegate::CanceledError,
		Result.Json);
	(void)TestTrue(TEXT("FutureHasError"), Result.bJsonIsError);
	return true;
}

DECLARE_MULTICAST_DELEGATE(FAIAssistantTestOnPreExit)

IMPLEMENT_SIMPLE_AUTOMATION_TEST(
	FAIAssistantWebJavaScriptResultDelegateTestCompleteAllPendingPromisesOnPreExit,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.CompleteAllPendingPromisesOnPreExit",
	AIAssistantTest::Flags);

bool FAIAssistantWebJavaScriptResultDelegateTestCompleteAllPendingPromisesOnPreExit::RunTest(
	const FString& UnusedParameters)
{
	FAIAssistantTestOnPreExit OnPreExit;
	FFakeWebJavaScriptDelegateBinder Binder;
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate(
		NewObject<UAIAssistantWebJavaScriptResultDelegate>());
	ResultDelegate->Bind(Binder, OnPreExit);
	TPair<FString, TFuture<UAIAssistantWebJavaScriptResultDelegate::FResult>> ResultHandle =
		ResultDelegate->RegisterResultHandlerForFuture();

	// Use OnPreExit() to force clean up of pending promises.
	OnPreExit.Broadcast();

	(void)TestTrue(TEXT("FutureIsReady"), ResultHandle.Value.IsReady());
	auto Result = ResultHandle.Value.Consume();
	(void)TestEqual(
		TEXT("FutureIsCanceled"),
		UAIAssistantWebJavaScriptResultDelegate::CanceledError,
		Result.Json);
	(void)TestTrue(TEXT("FutureHasError"), Result.bJsonIsError);
	return true;
}

BEGIN_DEFINE_SPEC(
	FAIAssistantWebJavaScriptResultDelegateUnbindSpec,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.Lifecycle",
	AIAssistantTest::Flags)

	using FResult = UAIAssistantWebJavaScriptResultDelegate::FResult;
	using FResultHandlerContext = UAIAssistantWebJavaScriptResultDelegate::FResultHandlerContext;
	using EHandlerStatus = UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus;

	FFakeWebJavaScriptDelegateBinder Binder;
	FSimpleMulticastDelegate RebindExit;
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate;

	int32 GetNumberOfPendingCalls() const
	{
		return FWebJavaScriptResultDelegateAccessor::GetNumberOfPendingCalls(*ResultDelegate);
	}

	static EHandlerStatus IgnoreResult(FResultHandlerContext&&)
	{
		return EHandlerStatus::Unregister;
	}

END_DEFINE_SPEC(FAIAssistantWebJavaScriptResultDelegateUnbindSpec)

void FAIAssistantWebJavaScriptResultDelegateUnbindSpec::Define()
{
	BeforeEach([this]
	{
		ResultDelegate.Reset(NewObject<UAIAssistantWebJavaScriptResultDelegate>());
		ResultDelegate->Bind(Binder);
	});

	AfterEach([this]
	{
		ResultDelegate->Unbind();
		ResultDelegate.Reset();
		RebindExit.Clear();
	});

	Describe(TEXT("Unbind"), [this]
	{
		It(TEXT("cancels a pending future whose continuation registers another handler"), [this]
		{
			TPair<FString, TFuture<FResult>> Pending =
				ResultDelegate->RegisterResultHandlerForFuture();
			bool bContinuationRan = false;
			FString IdRegisteredByContinuation = TEXT("unset");
			Pending.Value.Next(
				[this, &bContinuationRan, &IdRegisteredByContinuation](const FResult& Result)
				{
					bContinuationRan = true;
					TestEqual(
						TEXT("FutureIsCanceled"), Result.Json,
						UAIAssistantWebJavaScriptResultDelegate::CanceledError);
					IdRegisteredByContinuation =
						ResultDelegate->RegisterResultHandler(&IgnoreResult);
				});

			ResultDelegate->Unbind();

			TestTrue(TEXT("ContinuationRan"), bContinuationRan);
			TestNotEqual(TEXT("HandlerId"), IdRegisteredByContinuation, FString());
			TestEqual(TEXT("ContinuationHandlerPending"), GetNumberOfPendingCalls(), 1);
		});

		It(TEXT("keeps the exit subscription of a continuation that binds again"), [this]
		{
			TPair<FString, TFuture<FResult>> Pending =
				ResultDelegate->RegisterResultHandlerForFuture();
			Pending.Value.Next([this](const FResult&)
			{
				ResultDelegate->Bind(Binder, RebindExit);
			});
			ResultDelegate->Unbind();
			TPair<FString, TFuture<FResult>> AfterRebind =
				ResultDelegate->RegisterResultHandlerForFuture();

			RebindExit.Broadcast();

			TestTrue(TEXT("ExitCancelsTheFuture"), AfterRebind.Value.IsReady());
		});

		It(TEXT("drops a callback handler that was still registered"), [this]
		{
			ResultDelegate->RegisterResultHandlerForCallback(
				[](FResult) -> EHandlerStatus
				{
					return EHandlerStatus::Continue;
				});
			TestEqual(TEXT("PendingCallsBefore"), GetNumberOfPendingCalls(), 1);

			ResultDelegate->Unbind();

			TestEqual(TEXT("PendingCallsAfter"), GetNumberOfPendingCalls(), 0);
		});

	});

	Describe(TEXT("UnregisterResultHandler"), [this]
	{
		It(TEXT("cancels the future of a handler withdrawn before it ran"), [this]
		{
			TPair<FString, TFuture<FResult>> Pending =
				ResultDelegate->RegisterResultHandlerForFuture();

			ResultDelegate->UnregisterResultHandler(Pending.Key);

			if (!TestTrue(TEXT("FutureIsReady"), Pending.Value.IsReady()))
			{
				return;
			}
			const FResult Result = Pending.Value.Consume();
			TestEqual(
				TEXT("FutureIsCanceled"), Result.Json,
				UAIAssistantWebJavaScriptResultDelegate::CanceledError);
			TestTrue(TEXT("FutureHasError"), Result.bJsonIsError);
			TestEqual(TEXT("NoPendingCalls"), GetNumberOfPendingCalls(), 0);
		});
	});
}

BEGIN_DEFINE_SPEC(
	FAIAssistantWebJavaScriptResultDelegateReplySpec,
	"AIAssistant.Assistant.WebJavaScriptResultDelegate.Reply",
	AIAssistantTest::Flags)

	using FResult = UAIAssistantWebJavaScriptResultDelegate::FResult;
	using FHandlerReply = UAIAssistantWebJavaScriptResultDelegate::FHandlerReply;
	using EHandlerStatus = UAIAssistantWebJavaScriptResultDelegate::EHandlerStatus;

	FFakeWebJavaScriptDelegateBinder Binder;
	TStrongObjectPtr<UAIAssistantWebJavaScriptResultDelegate> ResultDelegate;
	// Every result the replying callback registered in BeforeEach was called with, in order.
	TArray<FString> ReceivedJson;
	FString ReplyingHandlerId;

	FString CallHandleResultWithReply(const FString& HandlerId, const FString& ResultJson)
	{
		return FWebJavaScriptResultDelegateAccessor::CallHandleResultWithReply(
			*ResultDelegate, HandlerId, ResultJson, false);
	}

END_DEFINE_SPEC(FAIAssistantWebJavaScriptResultDelegateReplySpec)

void FAIAssistantWebJavaScriptResultDelegateReplySpec::Define()
{
	BeforeEach([this]
	{
		ResultDelegate.Reset(NewObject<UAIAssistantWebJavaScriptResultDelegate>());
		ResultDelegate->Bind(Binder);
		ReceivedJson.Reset();
		ReplyingHandlerId = ResultDelegate->RegisterResultHandlerForReplyingCallback(
			[this](FResult Result)
			{
				ReceivedJson.Add(Result.Json);
				return FHandlerReply{
					EHandlerStatus::Continue, TEXT(R"json({"applied":true})json") };
			});
	});

	AfterEach([this]
	{
		ResultDelegate->Unbind();
		ResultDelegate.Reset();
	});

	Describe(TEXT("HandleResultWithReply"), [this]
	{
		It(TEXT("returns the reply of a replying callback"), [this]
		{
			const FString Reply = CallHandleResultWithReply(ReplyingHandlerId, TEXT("{}"));

			TestEqualSensitive(TEXT("Reply"), Reply, FString(TEXT(R"json({"applied":true})json")));
			TestEqual(TEXT("Received"), ReceivedJson, TArray<FString>{ TEXT("{}") });
		});

		It(TEXT("returns an empty reply from a callback that does not reply"), [this]
		{
			int32 CallCount = 0;
			const FString HandlerId = ResultDelegate->RegisterResultHandlerForCallback(
				[&CallCount](FResult) -> EHandlerStatus
				{
					++CallCount;
					return EHandlerStatus::Continue;
				});

			const FString Reply = CallHandleResultWithReply(HandlerId, TEXT("{}"));

			TestEqual(TEXT("Reply"), Reply, FString());
			TestEqual(TEXT("CallCount"), CallCount, 1);
		});

		It(TEXT("returns an empty reply for a handler that is not registered"), [this]
		{
			TestEqual(
				TEXT("Reply"), CallHandleResultWithReply(TEXT("not-registered"), TEXT("{}")),
				FString());
		});

		It(TEXT("unregisters a replying callback that asks to be"), [this]
		{
			const FString HandlerId = ResultDelegate->RegisterResultHandlerForReplyingCallback(
				[](FResult) -> FHandlerReply
				{
					return FHandlerReply{ EHandlerStatus::Unregister, TEXT("1") };
				});

			TestEqual(TEXT("FirstReply"), CallHandleResultWithReply(HandlerId, TEXT("{}")),
				FString(TEXT("1")));
			TestEqual(TEXT("SecondReply"), CallHandleResultWithReply(HandlerId, TEXT("{}")),
				FString());
		});
	});

	Describe(TEXT("HandleResult"), [this]
	{
		It(TEXT("runs a replying callback and keeps it registered"), [this]
		{
			FWebJavaScriptResultDelegateAccessor::CallHandleResult(
				*ResultDelegate, ReplyingHandlerId, TEXT("1"), false);
			FWebJavaScriptResultDelegateAccessor::CallHandleResult(
				*ResultDelegate, ReplyingHandlerId, TEXT("2"), false);

			TestEqual(
				TEXT("Received"), ReceivedJson, TArray<FString>{ TEXT("1"), TEXT("2") });
		});
	});

	Describe(TEXT("FormatJavaScriptReplyingHandler"), [this]
	{
		It(TEXT("returns the Promise of the bound reply function's return value"), [this]
		{
			TestEqualSensitive(
				TEXT("Format"),
				ResultDelegate->FormatJavaScriptReplyingHandler(TEXT("foobar")),
				FString::Printf(
					TEXT(R"js(window.ue.%s.handleresultwithreply()js")
					TEXT(R"js("foobar", JSON.stringify({0}), {1}))js"),
					*ResultDelegate->GetName()));
		});
	});
}

#endif  // WITH_DEV_AUTOMATION_TESTS
