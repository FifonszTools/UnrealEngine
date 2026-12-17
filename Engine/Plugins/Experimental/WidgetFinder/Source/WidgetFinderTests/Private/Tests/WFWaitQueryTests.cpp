// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CQTest.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Shared/WFTestScope.h"
#include "WFQueryTermTypes.h"
#include "WFSubsystem.h"
#include "WFWaitAsyncResult.h"
#include "Widgets/SWFTestPanel.h"

namespace UE::WidgetFinderTests::WaitQuery
{
	TEST_CLASS_WITH_FLAGS(WidgetFinderWaitQuery, "Editor.WidgetFinder.WaitQuery", WidgetFinderTestFlags)
	{
		FTestScope Scope;

		BEFORE_EACH() { Scope.Setup(); }
		AFTER_EACH() { Scope.TearDown(); }

		/** A removed widget lingers as detached until destroyed, so waiting for rows to go asks for the live ones. */
		static FString LiveRowQuery()
		{
			return Scoped(TEXT("and(tag(WFTestRow), detached(false))"));
		}

		TEST_METHOD(ResolvesAtOnceWhenAlreadySatisfied)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]()
				{
					const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(
						Scoped(TEXT("tag(WFTestButton)")),
						EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 10.0);

					ASSERT_THAT(IsTrue(Result->bIsComplete,
						TEXT("A satisfied condition resolves during registration")));
					ASSERT_THAT(IsTrue(Result->Error.IsEmpty(), TEXT("Resolving is not an error")));
					ASSERT_THAT(IsTrue(WaitFlag(*Result, TEXT("bConditionMet")), TEXT("The condition was met")));
					ASSERT_THAT(AreEqual(1, WaitMatchCount(*Result), TEXT("The match came back with it")));
				});
		}

		TEST_METHOD(ReturnsTypedFieldValues)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]()
				{
					const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(
						Scoped(TEXT("tag(WFTestButton)")),
						EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 10.0);
					ASSERT_THAT(IsTrue(Result->bIsComplete, TEXT("A satisfied condition resolves during registration")));

					// The wire form an agent reads, where each field must keep its JSON type.
					const TSharedPtr<FJsonObject> Json = WaitJson(*Result);
					const TArray<TSharedPtr<FJsonValue>>* Results = nullptr;
					ASSERT_THAT(IsTrue(Json.IsValid() && Json->TryGetArrayField(TEXT("results"), Results) && Results != nullptr && Results->Num() == 1,
						TEXT("One match came back")));
					CA_ASSUME(Results != nullptr);

					const TSharedPtr<FJsonObject>* Fields = nullptr;
					ASSERT_THAT(IsTrue((*Results)[0]->AsObject()->TryGetObjectField(TEXT("fields"), Fields),
						TEXT("The match carries its fields")));

					const TSharedPtr<FJsonValue> Visible = (*Fields)->TryGetField(TEXT("visible"));
					const TSharedPtr<FJsonValue> X = (*Fields)->TryGetField(TEXT("x"));
					const TSharedPtr<FJsonValue> Type = (*Fields)->TryGetField(TEXT("type"));
					ASSERT_THAT(IsTrue(Visible.IsValid() && Visible->Type == EJson::Boolean, TEXT("visible is a JSON boolean")));
					ASSERT_THAT(IsTrue(X.IsValid() && X->Type == EJson::Number, TEXT("x is a JSON number")));
					ASSERT_THAT(IsTrue(Type.IsValid() && Type->Type == EJson::String, TEXT("type is a JSON string")));
				});
		}

		TEST_METHOD(ResolvesWhenARowAppears)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]()
				{
					const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(
						Scoped(TEXT("tag(WFTestRow)")),
						EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 30.0);
					ASSERT_THAT(IsTrue(!Result->bIsComplete, TEXT("The list has no rows yet")));

					Scope.Panel->AddRow(TEXT("WFTestRowOne"));
				})
				.Until([this]()
				{
					TickSlate();
					return Scope.WaitResult->bIsComplete;
				})
				.Then([this]()
				{
					ASSERT_THAT(IsTrue(Scope.WaitResult->Error.IsEmpty(), TEXT("The wait succeeded")));
					ASSERT_THAT(IsTrue(WaitFlag(*Scope.WaitResult, TEXT("bConditionMet")),
						TEXT("It resolved on the condition")));
					ASSERT_THAT(IsTrue(!WaitFlag(*Scope.WaitResult, TEXT("bTimedOut")),
						TEXT("Not on the timeout")));
					ASSERT_THAT(AreEqual(1, WaitMatchCount(*Scope.WaitResult),
						TEXT("The new row came back")));
				});
		}

		TEST_METHOD(ResolvesWhenARowDisappears)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]() { Scope.Panel->AddRow(TEXT("WFTestRowOne")); })
				.Until([]()
				{
					TickSlate();
					return RunQuery(LiveRowQuery()).TotalMatchCount > 0;
				})
				.Then([this]()
				{
					Scope.StartWait(LiveRowQuery(), EWidgetFinderQueryComparisonOperator::Equal, 0, 30.0);
					Scope.Panel->RemoveLastRow();
				})
				.Until([this]()
				{
					TickSlate();
					return Scope.WaitResult->bIsComplete;
				})
				.Then([this]()
				{
					ASSERT_THAT(IsTrue(WaitFlag(*Scope.WaitResult, TEXT("bConditionMet")),
						TEXT("The count reached zero")));
					ASSERT_THAT(AreEqual(0, WaitMatchCount(*Scope.WaitResult),
						TEXT("Nothing is left to return")));
				});
		}

		TEST_METHOD(TimesOutAsASuccessfulCall)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]()
				{
					Scope.StartWait(Scoped(TEXT("tag(WFNoSuchTag)")),
						EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 0.5);
				})
				.Until([this]()
				{
					TickSlate();
					return Scope.WaitResult->bIsComplete;
				})
				.Then([this]()
				{
					ASSERT_THAT(IsTrue(Scope.WaitResult->Error.IsEmpty(),
						TEXT("A timeout is not a call failure")));
					ASSERT_THAT(IsTrue(WaitFlag(*Scope.WaitResult, TEXT("bSuccess")),
						TEXT("The call itself succeeded")));
					ASSERT_THAT(IsTrue(WaitFlag(*Scope.WaitResult, TEXT("bTimedOut")),
						TEXT("It resolved on the timeout")));
					ASSERT_THAT(IsTrue(!WaitFlag(*Scope.WaitResult, TEXT("bConditionMet")),
						TEXT("The condition never held")));
				});
		}

		TEST_METHOD(StoppingTheServiceCancelsAPendingWait)
		{
			if (SkipWithoutPainting(*TestRunner))
			{
				return;
			}

			TestCommandBuilder
				.StartWhen([]() { return IsPanelStored(); })
				.Then([this]()
				{
					// Negative waits indefinitely, so only the stop below can resolve this.
					const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(
						Scoped(TEXT("tag(WFNoSuchTag)")),
						EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, -1.0);
					ASSERT_THAT(IsTrue(!Result->bIsComplete, TEXT("The wait is pending")));

					Finder().StopService();
				})
				.Until([this]()
				{
					TickSlate();
					return Scope.WaitResult->bIsComplete;
				})
				.Then([this]()
				{
					ASSERT_THAT(IsTrue(!Scope.WaitResult->Error.IsEmpty(),
						TEXT("Stopping fails the wait rather than leaving it hanging")));
				});
		}

		TEST_METHOD(FailsWhileTheServiceIsStopped)
		{
			Finder().StopService();

			const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(
				Scoped(TEXT("tag(WFTestButton)")),
				EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 30.0);

			ASSERT_THAT(IsTrue(Result->bIsComplete, TEXT("There is no store to observe")));
			ASSERT_THAT(IsTrue(!Result->Error.IsEmpty(), TEXT("The reason is reported")));
		}

		TEST_METHOD(UnknownFieldIsReportedBeforeAQueryError)
		{
			FWidgetFinderWaitRequest Request;
			Request.Query = TEXT("visibl(true)");
			Request.Fields = { "nosuchfield" };
			Request.TimeoutSeconds = 30.0;
			const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(Request);

			ASSERT_THAT(IsTrue(Result->bIsComplete, TEXT("An unknown field queues nothing")));
			ASSERT_THAT(IsTrue(Result->Error.Contains(TEXT("nosuchfield")), TEXT("Fields are checked before the query, as in Query")));
		}

		TEST_METHOD(MalformedQueryFailsAtOnce)
		{
			const UWidgetFinderWaitAsyncResult* Result = Scope.StartWait(TEXT("visibl(true)"),
				EWidgetFinderQueryComparisonOperator::GreaterOrEqual, 1, 30.0);

			ASSERT_THAT(IsTrue(Result->bIsComplete, TEXT("An unparseable query queues nothing")));
			ASSERT_THAT(IsTrue(!Result->Error.IsEmpty(),
				TEXT("It errors rather than waiting out the timeout")));
		}
	};
}
