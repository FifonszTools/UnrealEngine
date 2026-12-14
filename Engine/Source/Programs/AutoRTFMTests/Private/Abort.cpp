// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "AutoRTFM/Testing.h"
#include "AutoRTFMTestUtils.h"
#include "AutoRTFM/AutoRTFMUE.h"
#include "BuildMacros.h"
#include "Async/Mutex.h"
#include "Async/RecursiveMutex.h"
#include "Async/SharedMutex.h"
#include "Catch2Includes.h"
#include "Containers/MpscQueue.h"
#include "Containers/SpscQueue.h"
#include "HAL/PlatformAtomics.h"
#include "HAL/PlatformMutex.h"
#include "HAL/PlatformProcess.h"
#include "Misc/ScopeExit.h"
#include "Misc/StringOutputDevice.h"
#include "Misc/OutputDeviceRedirector.h"
#include "Logging/LogScopedVerbosityOverride.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <thread>
#include <vector>

TEST_CASE("Abort")
{
    int x = 42;
    std::vector<int> v;
    std::map<int, std::vector<int>> m;
    v.push_back(100);
    m[1].push_back(2);
    m[1].push_back(3);
    m[4].push_back(5);
    m[6].push_back(7);
    m[6].push_back(8);
    m[6].push_back(9);

	auto transaction = AutoRTFM::Transact([&]()
    {
		x = 5;
    	for (size_t n = 10; n--;)
    		v.push_back(2 * n);
    	m.clear();
    	m[10].push_back(11);
    	m[12].push_back(13);
    	m[12].push_back(14);
    	AutoRTFM::AbortTransaction();
	});

    REQUIRE(
        AutoRTFM::ETransactionResult::AbortedByRequest ==
		transaction);
    REQUIRE(x == 42);
    REQUIRE(v.size() == 1);
    REQUIRE(v[0] == 100);
    REQUIRE(m.size() == 3);
    REQUIRE(m[1].size() == 2);
    REQUIRE(m[1][0] == 2);
    REQUIRE(m[1][1] == 3);
    REQUIRE(m[4].size() == 1);
    REQUIRE(m[4][0] == 5);
    REQUIRE(m[6].size() == 3);
    REQUIRE(m[6][0] == 7);
    REQUIRE(m[6][1] == 8);
    REQUIRE(m[6][2] == 9);
}

TEST_CASE("Abort.NestedAbortOrder")
{
	unsigned Orderer = 0;

	AutoRTFM::Testing::Commit([&]
	{
		// If we are retrying transactions, need to reset the test state.
		AutoRTFM::OnAbort([&]
		{
			Orderer = 0;
		});

		AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			AutoRTFM::OnAbort([&]
				{
					REQUIRE(3 == Orderer);
					Orderer += 1;
				});

			AutoRTFM::OnPreAbort([&]
				{
					REQUIRE(1 == Orderer);
					Orderer += 1;
				});

			AutoRTFM::OnAbort([&]
				{
					REQUIRE(2 == Orderer);
					Orderer += 1;
				});

			AutoRTFM::OnPreAbort([&]
				{
					REQUIRE(0 == Orderer);
					Orderer += 1;
				});

			AutoRTFM::AbortTransaction();
		});
		REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	});

	REQUIRE(4 == Orderer);
}

TEST_CASE("Abort.AbortInInnerTransaction")
{
	int Value = 1;

	AutoRTFM::Transact([&]
	{
		Value = 2;
		AutoRTFM::Transact([&]
		{
			Value = 3;
			AutoRTFM::AbortTransaction();  // Only cancels innermost nest.
		});
	});

	REQUIRE(Value == 2);
}

TEST_CASE("Abort.OnAbortInOuterTransaction_AbortInInnerTransaction")
{
	int Value = 1;

	AutoRTFM::Transact([&]
	{
		AutoRTFM::OnAbort([&]
		{
			if (AutoRTFM::ForTheRuntime::GetRetryTransaction() == AutoRTFM::ForTheRuntime::NoRetry)
			{
				REQUIRE(!"This should not be reached.");
				Value = 2;
			}
		});

		AutoRTFM::Transact([&]
		{
			REQUIRE(Value == 1);
			Value = 3;
			AutoRTFM::AbortTransaction();  // Only cancels innermost nest.
		});

		REQUIRE(Value == 1);
		Value = 4;
	});

	REQUIRE(Value == 4);
}

TEST_CASE("Abort.OnPreAbortInOuterTransaction_AbortInInnerTransaction")
{
	int Value = 1;

	AutoRTFM::Transact([&]
	{
		AutoRTFM::OnPreAbort([&]
		{
			if (AutoRTFM::ForTheRuntime::GetRetryTransaction() == AutoRTFM::ForTheRuntime::NoRetry)
			{
				REQUIRE(!"This should not be reached.");
				Value = 2;
			}
		});

		AutoRTFM::Transact([&]
		{
			REQUIRE(Value == 1);
			Value = 3;
			AutoRTFM::AbortTransaction();  // Only cancels innermost nest.
		});

		REQUIRE(Value == 1);
		Value = 4;
	});

	REQUIRE(Value == 4);
}

TEST_CASE("Abort.Cascade")
{
	bool bTouched = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;
		AutoRTFM::Transact([&]
		{
			AutoRTFM::CascadingAbortTransaction();
		});

		FAIL("Execution should never reach this point");
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(false == bTouched);
}

TEST_CASE("Abort.CascadeWithOnCompleteCallback")
{
	bool bTouched = false;
	bool bPostAbortCallbackWasExecuted = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;
		AutoRTFM::Transact([&]
		{
			AutoRTFM::OnComplete([&]
			{
				REQUIRE(!bTouched);  // Rollbacks must occur before the post-abort callback is invoked.
				bPostAbortCallbackWasExecuted = true;
			});
			AutoRTFM::CascadingAbortTransaction();
		});

		FAIL("Execution should never reach this point");
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(!bTouched);
	REQUIRE(bPostAbortCallbackWasExecuted);
}

TEST_CASE("Abort.CascadingAbortMustRunOnAbortsBeforeOnComplete")
{
	bool bOnPreAbortWasCalled = false;
	bool bOnAbortWasCalled = false;
	bool bPostAbortCallbackWasExecuted = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::OnPreAbort([&]
		{
			REQUIRE(!bOnAbortWasCalled);  // OnPreAborts must be before OnAborts.
			bOnPreAbortWasCalled = true;
		});
		AutoRTFM::OnAbort([&]
		{
			REQUIRE(bOnPreAbortWasCalled);  // OnAborts must be after OnPreAborts.
			bOnAbortWasCalled = true;
		});
		AutoRTFM::OnComplete([&]
		{
			REQUIRE(bOnAbortWasCalled);  // OnAborts must before the post-abort callback is invoked.
			bPostAbortCallbackWasExecuted = true;
		});
		AutoRTFM::CascadingAbortTransaction();
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(bOnAbortWasCalled);
	REQUIRE(bOnPreAbortWasCalled);
	REQUIRE(bPostAbortCallbackWasExecuted);
}

TEST_CASE("Abort.CascadingAbortRollbackTransaction")
{
	bool bTouched = false;
	bool bExecutedCodeAfterCascadingRollback = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;

		AutoRTFM::Open([&]
		{
			AutoRTFM::CascadingAbortTransaction();
			bExecutedCodeAfterCascadingRollback = true;
		});
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(!bTouched);
	REQUIRE(bExecutedCodeAfterCascadingRollback);
}

TEST_CASE("Abort.CascadeThroughOpen")
{
	bool bTouched = false;
	bool bOnAbortCallbackWasExecuted = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;

		AutoRTFM::OnAbort([&]
		{
			REQUIRE(!bTouched);  // Rollbacks must occur before the post-abort callback is invoked.
			bOnAbortCallbackWasExecuted = true;
		});
		
		AutoRTFM::Open([&]
		{
			const AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				AutoRTFM::Transact([&]
				{
					AutoRTFM::CascadingAbortTransaction();
				});

				FAIL("AutoRTFM::Transact() failed to throw after a cascading abort");
			});

			REQUIRE(Status == AutoRTFM::ETransactionStatus::AbortedByCascadingAbort);
		});
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(bOnAbortCallbackWasExecuted);
	REQUIRE(!bTouched);
}

TEST_CASE("Abort.CascadeWithOnCompleteThroughOpen")
{
	bool bTouched = false;
	bool bOnCompleteCallbackWasExecuted = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;

		AutoRTFM::Open([&]
		{
			const AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				AutoRTFM::Transact([&]
				{
					AutoRTFM::OnComplete([&]
					{
						REQUIRE(!bTouched);  // Rollbacks must occur before the complete callback is invoked.
						bOnCompleteCallbackWasExecuted = true;
					});
					AutoRTFM::CascadingAbortTransaction();
				});

				FAIL("AutoRTFM::Transact() failed to throw after a cascading abort");
			});

			REQUIRE(Status == AutoRTFM::ETransactionStatus::AbortedByCascadingAbort);
		});
		FAIL("AutoRTFM::Open() failed to throw after a cascading abort");
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(!bTouched);
	REQUIRE(bOnCompleteCallbackWasExecuted);
}

TEST_CASE("Abort.CascadeWithOnCompleteThroughFunctionAttribute")
{
	struct FState
	{
		AUTORTFM_OPEN void AutoRTFMOpen()
		{
			CallCloseTransactCascadingAbort();
		}

		AUTORTFM_OPEN_NO_VALIDATION void AutoRTFMOpenNoValidation()
		{
			CallCloseTransactCascadingAbort();
		}

		void CallCloseTransactCascadingAbort()
		{
			const AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				AutoRTFM::Transact([&]
				{
					AutoRTFM::OnComplete([&]
					{
						REQUIRE(!bTouched);  // Rollbacks must occur before the post-abort callback is invoked.
						bOnCompleteCallbackWasExecuted = true;
					});
					AutoRTFM::CascadingAbortTransaction();
				});
			});
			REQUIRE(Status == AutoRTFM::ETransactionStatus::AbortedByCascadingAbort);
		}

		bool bTouched = false;
		bool bOnCompleteCallbackWasExecuted = false;
	};
	FState State;

	AutoRTFM::ETransactionResult Result = AutoRTFM::ETransactionResult::Committed;
	SECTION("AUTORTFM_OPEN")
	{
		Result = AutoRTFM::Transact([&]
		{
			State.bTouched = true;
			State.AutoRTFMOpen();
			FAIL("AUTORTFM_OPEN function failed to throw after an abort");
		});
	}
	SECTION("AUTORTFM_OPEN_NO_VALIDATION")
	{
		Result = AutoRTFM::Transact([&]
		{
			State.bTouched = true;
			State.AutoRTFMOpenNoValidation();
			FAIL("AUTORTFM_OPEN_NO_VALIDATION function failed to throw after an abort");
		});
	}
	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(!State.bTouched);
	REQUIRE(State.bOnCompleteCallbackWasExecuted);
}

TEST_CASE("Abort.CascadeThroughManualTransaction")
{
	bool bOnCompleteCallbackWasExecuted = false;
	bool bTouched = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;

		AutoRTFM::Open([&]
		{
			AutoRTFM::StartTransaction();

			const AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				AutoRTFM::OnComplete([&]
				{
					REQUIRE(!bTouched);  // Rollbacks must occur before the post-abort callback is invoked.
					bOnCompleteCallbackWasExecuted = true;
				});
				AutoRTFM::CascadingAbortTransaction();
			});

			REQUIRE(Status == AutoRTFM::ETransactionStatus::AbortedByCascadingAbort);
		});
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByCascadingAbort);
	REQUIRE(!bTouched);
	REQUIRE(bOnCompleteCallbackWasExecuted);
}

static int SAbortKey;

TEST_CASE("Abort.PushOnAbortHandler_NoAbort")
{
	int Value = 55;

	AutoRTFM::Testing::Commit([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value = 77; });
	});

	REQUIRE(Value == 66);
}

TEST_CASE("Abort.PushOnAbortHandler_WithAbort")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value = 77; });

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Value == 77);
}

TEST_CASE("Abort.PushOnAbortHandler_MutableCapture")
{
	FString Message = "Hello";

	AutoRTFM::Transact([&]
	{
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [MessageCopy = Message]() mutable
		{
			MessageCopy += " World!";
			REQUIRE(MessageCopy == "Hello World!");
		});

		AutoRTFM::AbortTransaction();
	});
}

TEST_CASE("Abort.PushOnAbortHandler_WithPop_NoAbort")
{
	int Value = 55;

	AutoRTFM::Testing::Commit([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 77; });
		Value = 88;

		AutoRTFM::PopOnAbortHandler(&SAbortKey);
	});

	REQUIRE(Value == 88);
}

TEST_CASE("Abort.PushOnAbortHandler_WithPopAll_NoAbort")
{
	int Value = 55;

	AutoRTFM::Testing::Commit([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value = 77; });
		Value = 88;

		AutoRTFM::PopAllOnAbortHandlers(&SAbortKey);
	});

	REQUIRE(Value == 88);
}

TEST_CASE("Abort.PushOnAbortHandler_WithPop_WithAbort")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value = 77; });
		Value = 88;

		AutoRTFM::PopOnAbortHandler(&SAbortKey);

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Value == 55);
}

TEST_CASE("Abort.PushOnAbortHandler_WithPopAll_WithAbort")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 77; });
		Value = 88;

		AutoRTFM::PopAllOnAbortHandlers(&SAbortKey);

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Value == 55);
}

TEST_CASE("Abort.PushOnAbortHandler_Duplicates1")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 77; });
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 88; });
		Value = 99;

		AutoRTFM::PopOnAbortHandler(&SAbortKey);

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);

	// The first push on abort will still go through.
	REQUIRE(Value == 77);
}

TEST_CASE("Abort.PushOnAbortHandler_PopAll_Duplicates")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 77; });
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { Value = 88; });
		Value = 99;

		AutoRTFM::PopAllOnAbortHandlers(&SAbortKey);

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);

	// No abort handlers should execute.
	REQUIRE(Value == 55);
}

TEST_CASE("Abort.PushOnAbortHandler_Duplicates2")
{
	int Value = 55;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		Value = 66;
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value += 12; });
		AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value](){ Value = 65; });
		Value = 99;

		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Value == 77);
}

TEST_CASE("Abort.PushOnAbortHandler_Order")
{
	SECTION("HandlerSandwich")
	{
		SECTION("WithoutPop")
		{
			int Value = 37;

			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::OnAbort([&Value] { REQUIRE(42 == Value); Value += 1; });
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { REQUIRE(40 == Value); Value += 2; });
				AutoRTFM::OnAbort([&Value] { REQUIRE(37 == Value); Value += 3; });

				Value = 99;

				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(Value == 43);
		}

		SECTION("WithPop")
		{
			int Value = 37;

			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::OnAbort([&Value] { REQUIRE(40 == Value); Value += 1; });
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { REQUIRE(false); });
				AutoRTFM::OnAbort([&Value] { REQUIRE(37 == Value); Value += 3; });

				AutoRTFM::PopOnAbortHandler(&SAbortKey);

				Value = 99;

				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(Value == 41);
		}
	}

	SECTION("HandlerInChild")
	{
		SECTION("WithoutPop")
		{
			int Value = 37;

			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::OnAbort([&Value]
				{
					REQUIRE(42 == Value);
					Value += 1;
				});

				// Make a child transaction.
				AutoRTFM::Testing::Commit([&]
				{
					AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]()
					{
						// If we are retrying nested transactions too, we can't check that
						// the value was something specific before hand!
						if (!AutoRTFM::ForTheRuntime::ShouldRetryNestedTransactionsToo())
						{
							REQUIRE(40 == Value);
							Value += 2;
						}
						else
						{
							Value += 1;
						}
					});
				});

				AutoRTFM::OnAbort([&Value]
				{
					// If we are retrying nested transactions too, we've ran the on-abort in the
					// child transaction once, so our value will be larger.
					if (!AutoRTFM::ForTheRuntime::ShouldRetryNestedTransactionsToo())
					{
						REQUIRE(37 == Value);
					}
					else
					{
						REQUIRE(38 == Value);
					}

					Value += 3;
				});

				Value = 99;

				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(Value == 43);
		}

		SECTION("WithPop")
		{
			int Value = 37;

			const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::OnAbort([&Value] { REQUIRE(40 == Value); Value += 1; });

				// Make a child transaction.
				AutoRTFM::Testing::Commit([&]
				{
					AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]()
					{
						// Only if we are retrying on
						REQUIRE(AutoRTFM::ForTheRuntime::ShouldRetryNestedTransactionsToo());
					});
				});

				AutoRTFM::OnAbort([&Value] { REQUIRE(37 == Value); Value += 3; });

				// Bit funky, but we can pop the child's push here!
				AutoRTFM::PopOnAbortHandler(&SAbortKey);

				Value = 99;

				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(Value == 41);
		}

		SECTION("AbortInChild")
		{
			int Value = 99;

			AutoRTFM::ETransactionResult Result = AutoRTFM::ETransactionResult::Committed;
			AutoRTFM::Testing::Commit([&]
			{
				AutoRTFM::OnCommit([&Value] { REQUIRE(37 == Value); Value += 1; });

				// Make a child transaction.
				Result = AutoRTFM::Transact([&]
				{
					AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value]() { REQUIRE(99 == Value); Value += 2; });
					AutoRTFM::AbortTransaction();
				});

				AutoRTFM::Open([&]
				{
					REQUIRE(Value == 101);
				});

				AutoRTFM::OnCommit([&Value] { REQUIRE(38 == Value); Value += 3; });

				Value = 37;

				AutoRTFM::OnAbort([&Value] { Value = 99; });
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(Value == 41);
		}

		SECTION("PopInChild")
		{
			int Value = 99;
			AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 42; });
				AutoRTFM::Testing::Commit([&] { AutoRTFM::PopOnAbortHandler(&SAbortKey); });
				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(99 == Value);
		}

		SECTION("PopInChildAndAbort")
		{
			int Value = 99;
			AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 42; });

				AutoRTFM::Transact([&]
				{
					AutoRTFM::PopOnAbortHandler(&SAbortKey);

					// This abort means the pop on abort handler *should not* propagate
					// to the parent scope (meaning the parents push on abort should
					// run as normal).
					AutoRTFM::AbortTransaction();
				});

				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(42 == Value);
		}

		SECTION("PopInChildsChild")
		{
			int Value = 99;
			AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 42; });
				AutoRTFM::Testing::Commit([&] { AutoRTFM::Testing::Commit([&] { AutoRTFM::PopOnAbortHandler(&SAbortKey); }); });
				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(99 == Value);
		}

		SECTION("PopAllInChild")
		{
			int Value = 99;
			AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 42; });
				AutoRTFM::Testing::Commit([&]
				{
					AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 13; });
					AutoRTFM::PopAllOnAbortHandlers(&SAbortKey);
				});
				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(99 == Value);
		}

		SECTION("PopAllInChildAbort")
		{
			int Value = 99;
			AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
			{
				AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 42; });
				AutoRTFM::Transact([&]
				{
					AutoRTFM::PushOnAbortHandler(&SAbortKey, [&Value] { Value = 13; });
					AutoRTFM::PopAllOnAbortHandlers(&SAbortKey);

					// This abort will ensure that the pop-all cannot affect the outer transactions
					// push on abort!
					AutoRTFM::AbortTransaction();
				});
				AutoRTFM::AbortTransaction();
			});

			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
			REQUIRE(42 == Value);
		}
	}
}

TEST_CASE("Abort.OnAbortTiming")
{
	bool bOnPreAbortRan = false;
	bool bOnAbortRan = false;
	int Memory = 666;
	AutoRTFM::Testing::Commit([&]
	{
		// If we are retrying transactions, need to reset the test state.
		AutoRTFM::OnPreAbort([&]
		{
			REQUIRE(bOnPreAbortRan);
			REQUIRE(Memory == 666);
			bOnPreAbortRan = false;
		});
		AutoRTFM::OnAbort([&]
		{
			REQUIRE(bOnAbortRan);
			REQUIRE(Memory == 666);
			bOnAbortRan = false;
		});

		REQUIRE(bOnAbortRan == false);
		REQUIRE(Memory == 666);

		AutoRTFM::Transact([&]
		{
			Memory = 1234;
			REQUIRE(Memory == 1234);

			AutoRTFM::OnPreAbort([&]
			{
				REQUIRE(Memory == 1234);
				REQUIRE(bOnAbortRan == false);
				bOnPreAbortRan = true;
			});
			AutoRTFM::OnAbort([&]
			{
				REQUIRE(Memory == 666);
				REQUIRE(bOnPreAbortRan == true);
				bOnAbortRan = true;
			});

			AutoRTFM::AbortTransaction();
		});
	});
	REQUIRE(Memory == 666);
	REQUIRE(bOnAbortRan == true);
	REQUIRE(bOnPreAbortRan == true);
}

static void FnHasNoClosed()
{
	(void)fopen("fopen() is not supported in a closed transaction", "rb");
}

TEST_CASE("Abort.Language")
{
	AutoRTFMTestUtils::FScopedInternalAbortAction Scoped1(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Abort);
	AutoRTFMTestUtils::FScopedEnsureOnInternalAbort Scoped2(false);

	bool bTouched = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;
		FnHasNoClosed();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);
	REQUIRE(false == bTouched);
}

TEST_CASE("Abort.LanguageThroughOpen")
{
	AutoRTFMTestUtils::FScopedInternalAbortAction Scoped1(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Abort);
	AutoRTFMTestUtils::FScopedEnsureOnInternalAbort Scoped2(false);

	bool bTouched = false;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		bTouched = true;

		AutoRTFM::Open([&]
		{
			const AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				FnHasNoClosed();
			});

			REQUIRE(Status == AutoRTFM::ETransactionStatus::AbortedByLanguage);
		});
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);
	REQUIRE(false == bTouched);
}

// Test for SOL-5804
TEST_CASE("Abort.StackWriteToOuterOpen")
{
	bool WritesUndone = true;
	bool Success = false;

	AutoRTFM::Testing::Abort([&]
	{
		AutoRTFM::Open([&]
		{
			std::array<int, 64> Values{};

			AutoRTFM::ETransactionStatus Status = AutoRTFM::Close([&]
			{
				// On stack outside transaction.
				// Should be reverted as part of the abort.
				WritesUndone = false;

				// On stack inside transaction.
				// Writes should not be reverted as part of the abort.
				for (size_t I = 0; I < Values.size(); I++)
				{
					Values[I] = static_cast<int>(I * 10);
				}
			});

			REQUIRE(Status == AutoRTFM::ETransactionStatus::Executing);
		});

		// If any of the variables on the stack within the Open() get written to
		// on abort, then it should change the values of this array.
		std::array<int, 64> StackGuard{};

		// The OnPreAbort handler should be called *before* the memory is reverted.
		AutoRTFM::OnPreAbort([&]
		{
			if (WritesUndone)
			{
				FAIL("OnPreAbort was called after reverting memory");
			}
			else if (StackGuard != std::array<int, 64>{})
			{
				FAIL("StackGuard was corrupted");
			}
		});
		// The OnAbort handler should be called *after* the memory is reverted.
		AutoRTFM::OnAbort([&]
		{
			if (!WritesUndone)
			{
				FAIL("OnAbort was called without first reverting memory");
			}
			else if (StackGuard != std::array<int, 64>{})
			{
				FAIL("StackGuard was corrupted");
			}
			else
			{
				Success = true;
			}
		});

		// Do the abort!
		AutoRTFM::AbortTransaction();
	});

	REQUIRE(Success);
}

TEST_CASE("Abort.PushOnAbortOrdering")
{
	SECTION("InParent")
	{
		unsigned Orderer = 0;
		AutoRTFM::Testing::Abort([&]
		{
			AutoRTFM::OnAbort([&] { REQUIRE(6 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(5 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(4 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(false); });
			AutoRTFM::OnAbort([&] { REQUIRE(3 == Orderer++); });
			AutoRTFM::PopOnAbortHandler(&Orderer);
			AutoRTFM::OnAbort([&] { REQUIRE(2 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(1 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(0 == Orderer++); });
			AutoRTFM::AbortTransaction();
		});
	}

	SECTION("InChild")
	{
		// The inner transaction cannot fail in this example so lets skip the test if we are testing that.
		if (AutoRTFM::ForTheRuntime::ShouldRetryNestedTransactionsToo())
		{
			return;
		}

		unsigned Orderer = 0;
		AutoRTFM::Testing::Abort([&]
		{
			AutoRTFM::OnAbort([&] { REQUIRE(20 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(19 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(18 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(false); });
			AutoRTFM::OnAbort([&] { REQUIRE(17 == Orderer++); });
			AutoRTFM::PopOnAbortHandler(&Orderer);
			AutoRTFM::OnAbort([&] { REQUIRE(16 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(15 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(14 == Orderer++); });

			// This commits which will add the on abort handlers to the parent scope.
			AutoRTFM::Testing::Commit([&]
			{
				AutoRTFM::OnAbort([&] { REQUIRE(13 == Orderer++); });
				AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(12 == Orderer++); });
				AutoRTFM::OnAbort([&] { REQUIRE(11 == Orderer++); });
				AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(false); });
				AutoRTFM::OnAbort([&] { REQUIRE(10 == Orderer++); });
				AutoRTFM::PopOnAbortHandler(&Orderer);
				AutoRTFM::OnAbort([&] { REQUIRE(9 == Orderer++); });
				AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(8 == Orderer++); });
				AutoRTFM::OnAbort([&] { REQUIRE(7 == Orderer++); });
			});

			AutoRTFM::OnAbort([&] { REQUIRE(6 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(5 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(4 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(false); });
			AutoRTFM::OnAbort([&] { REQUIRE(3 == Orderer++); });
			AutoRTFM::PopOnAbortHandler(&Orderer);
			AutoRTFM::OnAbort([&] { REQUIRE(2 == Orderer++); });
			AutoRTFM::PushOnAbortHandler(&Orderer, [&] { REQUIRE(1 == Orderer++); });
			AutoRTFM::OnAbort([&] { REQUIRE(0 == Orderer++); });

			AutoRTFM::AbortTransaction();
		});
	}
}

#if AUTORTFM_SANITIZER
TEST_CASE("Abort.CallbackModifiesTransactionalMemory")
{
	AUTORTFM_SCOPED_SANITIZER_MODE_WARN();
	FCaptureWarningContext WarningContext;

	int Memory = 0;

	SECTION("OnAbort")
	{
		AutoRTFM::Testing::Commit([&]
		{
			Memory = 10;
			AutoRTFM::Testing::Abort([&]
			{
				AutoRTFM::OnAbort([&]
				{
					Memory = 20;
				});
				AutoRTFM::AbortTransaction();
			});
		});

		REQUIRE(WarningContext.HasWarningSubstring(AutoRTFMTestUtils::kMemoryModifiedInOpenWarning));
	}

	SECTION("OnPreAbort")
	{
		AutoRTFM::Testing::Commit([&]
		{
			Memory = 10;
			AutoRTFM::Testing::Abort([&]
			{
				AutoRTFM::OnPreAbort([&]
				{
					Memory = 20;
				});
				AutoRTFM::AbortTransaction();
			});
		});

		REQUIRE(WarningContext.HasWarningSubstring(AutoRTFMTestUtils::kMemoryModifiedInOpenWarning));
	}

	SECTION("Destructor")
	{
		struct AUTORTFM_ENABLE IncrementOnDtor
		{
			~IncrementOnDtor() { (*Ptr)++; }
			int* const Ptr;
		};

		SECTION("OnAbort")
		{
			AutoRTFM::Testing::Commit([&]
			{
				Memory = 10;
				AutoRTFM::Testing::Abort([&]
				{
					AutoRTFM::OnAbort([Dtor = IncrementOnDtor{&Memory}]
					{
					});
					AutoRTFM::AbortTransaction();
				});
			});

			REQUIRE(WarningContext.HasWarningSubstring(AutoRTFMTestUtils::kMemoryModifiedInOpenWarning));
		}

		SECTION("OnPreAbort")
		{
			AutoRTFM::Testing::Commit([&]
			{
				Memory = 10;
				AutoRTFM::Testing::Abort([&]
				{
					AutoRTFM::OnPreAbort([Dtor = IncrementOnDtor{&Memory}]
					{
					});
					AutoRTFM::AbortTransaction();
				});
			});

			REQUIRE(WarningContext.HasWarningSubstring(AutoRTFMTestUtils::kMemoryModifiedInOpenWarning));
		}

		SECTION("OnCommit")
		{
			AutoRTFM::Testing::Commit([&]
			{
				Memory = 10;
				AutoRTFM::Testing::Abort([&]
				{
					AutoRTFM::OnCommit([Dtor = IncrementOnDtor{&Memory}]
					{
					});
					AutoRTFM::AbortTransaction();
				});
			});

			REQUIRE(WarningContext.HasWarningSubstring(AutoRTFMTestUtils::kMemoryModifiedInOpenWarning));
		}
	}
}
#endif // AUTORTFM_SANITIZER

namespace
{

class FScopedErrorHintTest
{
	private:
		AutoRTFMTestUtils::FScopedInternalAbortAction Scoped1{AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Abort};
		AutoRTFMTestUtils::FScopedEnsureOnInternalAbort Scoped2{false};
};

}

// The PlatformRecursiveMutex and PlatformSharedMutex tests exercise the OS lock diagnostics.
TEST_CASE("Abort.Language.ErrorHints.PlatformRecursiveMutex")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;
	AutoRTFM::ETransactionResult Result;

	SECTION("Construct")
	{
		Result = AutoRTFM::Transact([&]
		{
			UE::FPlatformRecursiveMutex Mutex;
		});
	};

	SECTION("Lock")
	{
		UE::FPlatformRecursiveMutex Mutex;

		Result = AutoRTFM::Transact([&]
		{
			Mutex.Lock();
		});
	};

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our detailed error message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("A critical section was accessed while inside an AutoRTFM transaction.")));
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("AutoRTFM/Documentation/README.md")));
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("Use the call stack below to find the FCriticalSection")));
}

TEST_CASE("Abort.Language.ErrorHints.PlatformSharedMutex")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	UE::FPlatformSharedMutex Mutex;
	AutoRTFM::ETransactionResult Result;

	SECTION("Lock")
	{
		Result = AutoRTFM::Transact([&]
		{
			Mutex.Lock();
		});
	}

	SECTION("TryLockShared")
	{
		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(Mutex.TryLockShared());
		});
	}

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("A read-write lock was accessed while inside an AutoRTFM transaction.")));
}

TEST_CASE("Abort.Language.ErrorHints.Mutex")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	UE::FMutex Mutex;
	AutoRTFM::ETransactionResult Result;

	SECTION("Lock")
	{
		Result = AutoRTFM::Transact([&]
		{
			Mutex.Lock();
		});
	}

	SECTION("IsLocked?")
	{
		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(!Mutex.IsLocked());
		});
	}

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("A mutex was accessed while inside an AutoRTFM transaction.")));
}

TEST_CASE("Abort.Language.ErrorHints.SharedMutex")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	UE::FSharedMutex Mutex;
	AutoRTFM::ETransactionResult Result;

	SECTION("LockShared")
	{
		Result = AutoRTFM::Transact([&]
		{
			Mutex.LockShared();
		});
	}

	SECTION("IsLocked?")
	{
		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(!Mutex.IsLockShared());
		});
	}

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("A shared mutex was accessed while inside an AutoRTFM transaction.")));
}

TEST_CASE("Abort.Language.ErrorHints.RecursiveMutex")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	UE::FRecursiveMutex Mutex;
	AutoRTFM::ETransactionResult Result;

	SECTION("Lock")
	{
		Result = AutoRTFM::Transact([&]
		{
			Mutex.Lock();
		});
	}

	SECTION("IsLocked?")
	{
		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(!Mutex.IsLocked());
		});
	}

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("A recursive mutex was accessed while inside an AutoRTFM transaction.")));
}

TEST_CASE("Abort.Language.ErrorHints.Atomic")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	std::atomic<int> Counter{0};

	SECTION("FetchAdd")
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			Counter.fetch_add(1, std::memory_order_seq_cst);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByLanguage);
		REQUIRE(WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("CompareExchange")
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			int Expected = 0;
			Counter.compare_exchange_strong(Expected, 1, std::memory_order_seq_cst);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByLanguage);
		REQUIRE(WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("FetchAddInOpen")
	{
		// Atomics are allowed from the open, so this should commit cleanly with no hazard report.
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&]
			{
				Counter.fetch_add(1, std::memory_order_seq_cst);
			});
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
		REQUIRE(!WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}
}

TEST_CASE("Abort.Language.ErrorHints.PlatformAtomics")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	int32 Counter = 0;

	SECTION("InterlockedIncrement")
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			FPlatformAtomics::InterlockedIncrement(&Counter);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByLanguage);
		REQUIRE(WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("InterlockedCompareExchange")
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			FPlatformAtomics::InterlockedCompareExchange(&Counter, 1, 0);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByLanguage);
		REQUIRE(WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("AtomicStore")
	{
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			FPlatformAtomics::AtomicStore(&Counter, 42);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::AbortedByLanguage);
		REQUIRE(WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("AtomicRead")
	{
		// Atomic reads are not flagged as hazards. Verify they commit cleanly.
		Counter = 7;
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			REQUIRE(FPlatformAtomics::AtomicRead(&Counter) == 7);
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
		REQUIRE(!WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}

	SECTION("InterlockedIncrementInOpen")
	{
		// Atomics are allowed from the open, so this should commit cleanly with no hazard report.
		const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&]
			{
				FPlatformAtomics::InterlockedIncrement(&Counter);
			});
		});

		REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
		REQUIRE(!WarningContext.HasWarningSubstring(TEXT("An atomic memory operation was attempted while inside an AutoRTFM transaction.")));
	}
}

#if 0
// Testing an open free is flaky, since it leads to a double free--one inside the open block, and one during the
// transactional abort caused by an AutoRTFM hazard. This can cause the unit test harness to fail on a subsequent test,
// or during shutdown. In normal operation, this doesn't matter, because AutoRTFM hazards are designed to abort.
TEST_CASE("Abort.Language.ErrorHints.MallocOpenFree")
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	const AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		void* Data = FMemory::Malloc(100);

		AutoRTFM::Open([&]
		{
			FMemory::Free(Data);
		});
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	REQUIRE(WarningContext.HasWarningSubstring(TEXT("Memory has been freed from the open while inside an AutoRTFM transaction.")));
}
#endif

TEMPLATE_TEST_CASE("Abort.Language.SpscMpscQueue.SafeCtorDtor", "", TSpscQueue<int>, TMpscQueue<int>)
{
	SECTION("Ctor")
	{
		AutoRTFM::Testing::Commit([&]
		{
			TestType Queue;
		});
	}

	SECTION("Dtor, Commit")
	{
		TUniquePtr<TestType> Queue = MakeUnique<TestType>();
		Queue->Enqueue(123);
		Queue->Enqueue(456);

		AutoRTFM::Testing::Commit([&]
		{
			Queue = nullptr;
		});
	}

	SECTION("Dtor, Abort")
	{
		TUniquePtr<TestType> Queue = MakeUnique<TestType>();
		Queue->Enqueue(123);
		Queue->Enqueue(456);

		AutoRTFM::Testing::Abort([&]
		{
			Queue = nullptr;
			AutoRTFM::AbortTransaction();
		});

		REQUIRE(!Queue->IsEmpty());
	}
}

TEMPLATE_TEST_CASE("Abort.Language.ErrorHints.SpscMpscQueue", "", TSpscQueue<int>, TMpscQueue<int>)
{
	FScopedErrorHintTest ScopedTest;
    FCaptureWarningContext WarningContext;

	TestType Queue;
	AutoRTFM::ETransactionResult Result;

	SECTION("Enqueue")
	{
		Result = AutoRTFM::Transact([&]
		{
			Queue.Enqueue(42);
		});
	}

	SECTION("Dequeue -> int")
	{
		Queue.Enqueue(42);

		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(Queue.Dequeue() == 42);
		});
	}

	SECTION("Dequeue(int&)")
	{
		Queue.Enqueue(42);

		Result = AutoRTFM::Transact([&]
		{
			int FortyTwo;
			Queue.Dequeue(FortyTwo);
		});
	}

	SECTION("Peek")
	{
		Queue.Enqueue(42);

		Result = AutoRTFM::Transact([&]
		{
			REQUIRE(*Queue.Peek() == 42);
		});
	}

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByLanguage == Result);

	// Did we print our message?
	const TCHAR* ExpectedMessage = nullptr;
	if constexpr (std::is_same_v<TestType, TSpscQueue<int>>)
	{
		ExpectedMessage = TEXT("An SPSC queue was accessed while inside an AutoRTFM transaction.");
	}
	else if constexpr (std::is_same_v<TestType, TMpscQueue<int>>)
	{
		ExpectedMessage = TEXT("An MPSC queue was accessed while inside an AutoRTFM transaction.");
	}
	else
	{
		static_assert(!"unexpected TestType");
	}
	REQUIRE(WarningContext.HasWarningSubstring(ExpectedMessage));
}

TEST_CASE("Abort.UndoSizesAndOverlaps")
{
	constexpr size_t BufferSize = 64 * 1024;
	std::vector<uint8_t> Buffer(BufferSize);
	for (size_t I = 0; I < BufferSize; I++)
	{
		Buffer[I] = static_cast<uint8_t>(I * 131 + 7);
	}
	const std::vector<uint8_t> Original = Buffer;

	auto Result = AutoRTFM::Transact([&]
	{
		uint8_t* const P = Buffer.data();
		// Use odd offsets for the multi-byte copies.
		P[1] = 0xA1;
		const uint8_t Bytes2[] = {0x11, 0x22};
		const uint32_t Value4 = 0xDEADBEEF;
		const uint64_t Value8 = 0x0123456789ABCDEFull;
		uint8_t Bytes16[16];
		memset(Bytes16, 0x5C, sizeof(Bytes16));
		const uint8_t Bytes3[] = {1, 2, 3};

		memcpy(P + 3, Bytes2, sizeof(Bytes2));
		memcpy(P + 9, &Value4, sizeof(Value4));
		memcpy(P + 17, &Value8, sizeof(Value8));
		memcpy(P + 33, Bytes16, sizeof(Bytes16));
		memcpy(P + 61, Bytes3, sizeof(Bytes3));
		// Overlapping writes with different sizes to the same bytes.
		for (int Round = 0; Round < 3; Round++)
		{
			{ uint64_t V = 0x1111111111111111ull * (Round + 1); memcpy(P + 128, &V, 8); }
			{ uint32_t V = 0x22222222u * (Round + 1); memcpy(P + 130, &V, 4); }
			P[131] = static_cast<uint8_t>(Round);
			{ uint16_t V = static_cast<uint16_t>(0x3333 * (Round + 1)); memcpy(P + 133, &V, 2); }
		}
		// Many separate small writes and a few large ones, spanning multiple write log blocks.
		for (size_t I = 256; I < BufferSize / 2; I += 3)
		{
			P[I] = static_cast<uint8_t>(~P[I]);
		}
		memset(P + BufferSize / 2, 0xEE, BufferSize / 4);
		memset(P + BufferSize / 2 + 100, 0x77, 1000);
		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Buffer == Original);
}

// The child abort restores the parent's writes. The parent abort restores the original bytes.
TEST_CASE("Abort.UndoNestedOverlaps")
{
	std::vector<uint64_t> Buffer(512);
	for (size_t I = 0; I < Buffer.size(); I++)
	{
		Buffer[I] = I * 0x9E3779B97F4A7C15ull;
	}
	const std::vector<uint64_t> Original = Buffer;

	auto Result = AutoRTFM::Transact([&]
	{
		for (size_t I = 0; I < Buffer.size(); I += 2)
		{
			Buffer[I] = I;
		}
		const std::vector<uint64_t> ParentState = Buffer;

		auto Inner = AutoRTFM::Transact([&]
		{
			for (size_t I = 0; I < Buffer.size(); I++)
			{
				Buffer[I] = ~Buffer[I];
				reinterpret_cast<uint8_t*>(&Buffer[I])[3] = 0xAB;
			}
			AutoRTFM::AbortTransaction();
		});
		AutoRTFM::Open([&]
		{
			REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Inner);
			REQUIRE(Buffer == ParentState);
		});
		AutoRTFM::AbortTransaction();
	});

	REQUIRE(AutoRTFM::ETransactionResult::AbortedByRequest == Result);
	REQUIRE(Buffer == Original);
}

TEST_CASE("Abort.Fallback")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	int Attempts = 0;
	int Value = 10;
	int AbortCount = 0;
	int RetryCount = 0;
	int CompleteCount = 0;

	AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::Open([&] { Attempts += 1; });
		AutoRTFM::OnAbort([&] { AbortCount += 1; });
		AutoRTFM::OnRetry([&] { RetryCount += 1; });
		AutoRTFM::OnComplete([&] { CompleteCount += 1; });

		Value += 1;

		AutoRTFM::Transact([&]
		{
			Value += 2;
			if (AutoRTFM::IsClosed())
			{
				AutoRTFM::Testing::TriggerLanguageAbort();
			}
		});
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(Attempts == 2);
	REQUIRE(Value == 13);
	REQUIRE(AbortCount == 1);
	REQUIRE(RetryCount == 1);
	REQUIRE(CompleteCount == 0);
	REQUIRE(!AutoRTFM::IsTransactional());
	REQUIRE(autortfm_get_context_status() == autortfm_status_idle);

	// OverriddenDisabled must reject a normal Enabled transition.
	REQUIRE(!AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled));
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
}

TEST_CASE("Abort.Fallback.InnerContext")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	int InnerContextTransactionRan = 0;
	int OuterAttempts = 0;

	AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::Open([&] { OuterAttempts += 1; });

		// The abort callback starts a transaction in a fresh context. The outer
		// transaction requests fallback after that context exits.
		if (AutoRTFM::IsClosed())
		{
			AutoRTFM::Transact([&]
			{
				AutoRTFM::OnAbort([&]
				{
					AutoRTFM::Transact([&]
					{
						InnerContextTransactionRan += 1;
					});
				});
				AutoRTFM::AbortTransaction();
			});

			AutoRTFM::Testing::TriggerLanguageAbort();
		}
	});

	REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(OuterAttempts == 2);
	REQUIRE(InnerContextTransactionRan == 1);
}

TEST_CASE("Abort.Fallback.ConcurrentThreadWaits")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	// Hold an active transaction open so CompleteFallback() stays in its quiescence wait
	// with FallbackInProgressBit published while WaitingThread attempts to enter Transact().
	std::atomic<bool> bActiveTxEntered{false};
	std::atomic<bool> bFallbackEnteringBarrier{false};
	std::atomic<bool> bReleaseActiveTx{false};
	std::atomic<bool> bWaitingThreadSawClosed{true};

	std::thread ActiveThread([&]
	{
		AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&]
			{
				bActiveTxEntered.store(true, std::memory_order_release);
				while (!bReleaseActiveTx.load(std::memory_order_acquire))
				{
					std::this_thread::yield();
				}
			});
		});
	});

	std::thread WaitingThread([&]
	{
		while (!bFallbackEnteringBarrier.load(std::memory_order_acquire))
		{
			std::this_thread::yield();
		}
		// Give the fallback thread time to enter CompleteFallback() and publish FallbackInProgressBit.
		std::this_thread::sleep_for(std::chrono::milliseconds(10));
		std::thread Releaser([&]
		{
			// Give WaitingThread time to block in EnterOutermostTransaction(), then release ActiveThread.
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
			bReleaseActiveTx.store(true, std::memory_order_release);
		});
		AutoRTFM::Transact([&]
		{
			bWaitingThreadSawClosed.store(AutoRTFM::IsClosed(), std::memory_order_release);
		});
		Releaser.join();
	});

	while (!bActiveTxEntered.load(std::memory_order_acquire))
	{
		std::this_thread::yield();
	}

	AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::OnRetry([&]
		{
			bFallbackEnteringBarrier.store(true, std::memory_order_release);
		});

		if (AutoRTFM::IsClosed())
		{
			AutoRTFM::Testing::TriggerLanguageAbort();
		}
	});

	ActiveThread.join();
	WaitingThread.join();

	REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(!bWaitingThreadSawClosed.load(std::memory_order_acquire));
}

TEST_CASE("Abort.Fallback.WaitsForConcurrentTransaction")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	std::atomic<bool> bOtherInTransaction{false};
	std::atomic<bool> bFallbackAbortSignaled{false};
	std::atomic<bool> bOtherCommitted{false};
	AutoRTFM::ETransactionResult OtherResult = AutoRTFM::ETransactionResult::AbortedByRequest;
	bool bOtherSawClosed = false;
	bool bOtherCommittedBeforeRetry = false;
	int OtherLocalValue = 0;
	int FallbackAttempts = 0;

	std::thread OtherThread([&]
	{
		OtherResult = AutoRTFM::Transact([&]
		{
			OtherLocalValue = 42;
			AutoRTFM::Open([&]
			{
				bOtherInTransaction.store(true, std::memory_order_release);
				while (!bFallbackAbortSignaled.load(std::memory_order_acquire))
				{
					std::this_thread::yield();
				}
				// Give fallback time to reach its quiescence wait while this transaction is still active.
				std::this_thread::sleep_for(std::chrono::milliseconds(10));
			});
			// AutoRTFM must still be enabled while this active transaction completes.
			bOtherSawClosed = AutoRTFM::IsClosed();
			AutoRTFM::OnComplete([&]
			{
				bOtherCommitted.store(true, std::memory_order_release);
			});
		});
	});

	while (!bOtherInTransaction.load(std::memory_order_acquire))
	{
		std::this_thread::yield();
	}

	AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::Open([&] { FallbackAttempts += 1; });
		AutoRTFM::OnAbort([&]
		{
			bFallbackAbortSignaled.store(true, std::memory_order_release);
		});

		if (AutoRTFM::IsClosed())
		{
			AutoRTFM::Testing::TriggerLanguageAbort();
		}
		else
		{
			// Must not run uninstrumented retry until OtherThread has finished its transaction.
			bOtherCommittedBeforeRetry = bOtherCommitted.load(std::memory_order_acquire);
		}
	});

	OtherThread.join();

	REQUIRE(OtherResult == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(bOtherSawClosed);
	REQUIRE(OtherLocalValue == 42);
	REQUIRE(bOtherCommittedBeforeRetry);
	REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(FallbackAttempts == 2);
}

TEST_CASE("Abort.Fallback.DoesNotBlockDuringAbort")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	std::atomic<bool> bStartOtherThread{false};
	std::atomic<bool> bOtherThreadFinished{false};
	std::atomic<bool> bOtherThreadSawClosed{false};

	std::thread OtherThread([&]
	{
		while (!bStartOtherThread.load(std::memory_order_acquire))
		{
			std::this_thread::yield();
		}
		AutoRTFM::Transact([&]
		{
			bOtherThreadSawClosed.store(AutoRTFM::IsClosed(), std::memory_order_release);
		});
		bOtherThreadFinished.store(true, std::memory_order_release);
	});

	AutoRTFM::ETransactionResult Result = AutoRTFM::Transact([&]
	{
		AutoRTFM::OnAbort([&]
		{
			// Signal OtherThread to run a transaction while we are still inside OnAbort.
			// Fallback must not hold the admission barrier during abort callbacks.
			bStartOtherThread.store(true, std::memory_order_release);
			while (!bOtherThreadFinished.load(std::memory_order_acquire))
			{
				std::this_thread::yield();
			}
		});

		if (AutoRTFM::IsClosed())
		{
			AutoRTFM::Testing::TriggerLanguageAbort();
		}
	});

	OtherThread.join();

	REQUIRE(Result == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(bOtherThreadSawClosed.load(std::memory_order_acquire));
}

#if AUTORTFM_EXCEPTIONS_ENABLED
TEST_CASE("Abort.Fallback.ExceptionInOnRetryDoesNotOrphanFallback")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	bool bCaughtException = false;
	try
	{
		AutoRTFM::Transact([&]
		{
			AutoRTFM::OnRetry([]
			{
				throw 42;
			});

			if (AutoRTFM::IsClosed())
			{
				AutoRTFM::Testing::TriggerLanguageAbort();
			}
		});
	}
	catch (int Value)
	{
		bCaughtException = (Value == 42);
	}

	REQUIRE(bCaughtException);

	// A subsequent transaction on another thread must not hang on an orphaned FallbackInProgressBit.
	bool bOtherThreadRan = false;
	std::thread OtherThread([&]
	{
		AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&] { bOtherThreadRan = true; });
		});
	});
	OtherThread.join();

	REQUIRE(bOtherThreadRan);
}
#endif // AUTORTFM_EXCEPTIONS_ENABLED

TEST_CASE("Abort.Fallback.SimultaneousFallbacks")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	ON_SCOPE_EXIT
	{
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	std::atomic<int> ReadyCount{0};
	int AttemptsA = 0;
	int AttemptsB = 0;
	AutoRTFM::ETransactionResult ResultA = AutoRTFM::ETransactionResult::AbortedByRequest;
	AutoRTFM::ETransactionResult ResultB = AutoRTFM::ETransactionResult::AbortedByRequest;

	auto Worker = [&](int& Attempts, AutoRTFM::ETransactionResult& OutResult)
	{
		OutResult = AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&]
			{
				++Attempts;
			});

			if (AutoRTFM::IsClosed())
			{
				AutoRTFM::Open([&]
				{
					ReadyCount.fetch_add(1, std::memory_order_acq_rel);
					while (ReadyCount.load(std::memory_order_acquire) < 2)
					{
						std::this_thread::yield();
					}
				});
				AutoRTFM::Testing::TriggerLanguageAbort();
			}
		});
	};

	std::thread ThreadA(Worker, std::ref(AttemptsA), std::ref(ResultA));
	std::thread ThreadB(Worker, std::ref(AttemptsB), std::ref(ResultB));
	ThreadA.join();
	ThreadB.join();

	REQUIRE(ResultA == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(ResultB == AutoRTFM::ETransactionResult::Committed);
	REQUIRE(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled());
	REQUIRE(AttemptsA == 2);
	REQUIRE(AttemptsB == 2);
}

TEST_CASE("FallbackDeadlockChild", "[.fallback-deadlock]")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	AutoRTFM::Testing::FEnabledStateResetterScoped RuntimeState(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
	const auto PrevAction = AutoRTFM::ForTheRuntime::GetInternalAbortAction();
	const bool PrevEnsure = AutoRTFM::ForTheRuntime::GetEnsureOnInternalAbort();
	const uint32_t PrevTimeoutMs = AutoRTFM::Testing::SetFallbackQuiescenceTimeoutMs(1);
	ON_SCOPE_EXIT
	{
		AutoRTFM::Testing::SetFallbackQuiescenceTimeoutMs(PrevTimeoutMs);
		AutoRTFM::ForTheRuntime::SetInternalAbortAction(PrevAction);
		AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(PrevEnsure);
	};

	AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
	AutoRTFM::ForTheRuntime::SetInternalAbortAction(AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);

	// Keep the worker transaction active while fallback waits for quiescence.
	std::atomic<bool> bThreadBActive{false};
	std::atomic<bool> bReleaseThreadB{false};

	std::thread ThreadB([&]
	{
		AutoRTFM::Transact([&]
		{
			AutoRTFM::Open([&]
			{
				bThreadBActive.store(true, std::memory_order_release);
				while (!bReleaseThreadB.load(std::memory_order_acquire))
				{
					std::this_thread::yield();
				}
			});
		});
	});

	while (!bThreadBActive.load(std::memory_order_acquire))
	{
		std::this_thread::yield();
	}

	AutoRTFM::Transact([&]
	{
		if (AutoRTFM::IsClosed())
		{
			AutoRTFM::Testing::TriggerLanguageAbort();
		}
	});

	bReleaseThreadB.store(true, std::memory_order_release);
	ThreadB.join();
}

TEST_CASE("Abort.Fallback.QuiescenceDeadlockTimesOut")
{
	if (!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
	{
		return;
	}

	void* PipeRead = nullptr;
	void* PipeWrite = nullptr;
	REQUIRE(FPlatformProcess::CreatePipe(PipeRead, PipeWrite));
	ON_SCOPE_EXIT
	{
		FPlatformProcess::ClosePipe(PipeRead, PipeWrite);
	};

	const TCHAR* ExePath = FPlatformProcess::ExecutablePath();
	FProcHandle ChildProc = FPlatformProcess::CreateProc(
		ExePath,
		TEXT("\"FallbackDeadlockChild\""),
		/* bLaunchDetached */ false,
		/* bLaunchHidden */ true,
		/* bLaunchReallyHidden */ true,
		/* OutProcessID */ nullptr,
		/* PriorityModifier */ 0,
		/* OptionalWorkingDirectory */ nullptr,
		/* PipeWriteChild */ PipeWrite);

	REQUIRE(ChildProc.IsValid());
	ON_SCOPE_EXIT
	{
		if (FPlatformProcess::IsProcRunning(ChildProc))
		{
			FPlatformProcess::TerminateProc(ChildProc, /* bKillTree */ true);
		}
		FPlatformProcess::CloseProc(ChildProc);
	};

	FString ChildOutput;
	while (FPlatformProcess::IsProcRunning(ChildProc))
	{
		ChildOutput += FPlatformProcess::ReadPipe(PipeRead);
		std::this_thread::yield();
	}
	ChildOutput += FPlatformProcess::ReadPipe(PipeRead);

	int32 ReturnCode = 0;
	const bool bHasReturnCode = FPlatformProcess::GetProcReturnCode(ChildProc, &ReturnCode);

	// A signal can terminate the child without an exit code on Unix.
	// The diagnostic distinguishes a quiescence timeout from other failures.
	REQUIRE((!bHasReturnCode || ReturnCode != 0));
	REQUIRE(ChildOutput.Contains(TEXT("Timed out after 1 ms waiting for 1 active AutoRTFM transaction(s) to finish before fallback")));
}
