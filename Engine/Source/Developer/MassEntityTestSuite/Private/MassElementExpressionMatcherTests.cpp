// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AITestsCommon.h"
#include "MassElementExpression.h"
#include "MassElementExpressionMatcher.h"
#include "MassEntityTestTypes.h"
#include "MassElementExpressionTestCommon.h"

#define LOCTEXT_NAMESPACE "MassElementMatcherTests"

namespace FMassElementExpressionMatcherTest
{
	using namespace UE::Mass;
	using namespace MassElementExpressionTestCommon;

	using FTestMatcher = TMassElementExpressionMatcher<FMassNoCompileArguments, FMassMatchContext>;
	using FInstanceMatcher = TMassInstanceExpressionMatcher<FMassNoCompileArguments, FMassMatchContext>;
	using EPerInstanceNarrowing = TMassDefaultExpressionDomain::FElement::EPerInstanceNarrowing;

	static bool RunMatch(const FMassExpression& Expression, TConstArrayView<TWeakObjectPtr<const UScriptStruct>> Available)
	{
		FMassMatchContext Context{ Available };
		return FTestMatcher{}.Match(Expression, Context);
	}

	// =======================================================================
	// TMassElementExpressionMatcher - boolean expression correctness
	// Truth-table tests for all operator combinations.
	// =======================================================================

	struct FMatcher_TruthTable : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassNoCompileArguments Args{};
			UScriptStruct* const Float        = FTestFragment_Float::StaticStruct();
			UScriptStruct* const Int          = FTestFragment_Int::StaticStruct();
			UScriptStruct* const Bool         = FTestFragment_Bool::StaticStruct();
			UScriptStruct* const Large        = FTestFragment_Large::StaticStruct();
			UScriptStruct* const EntityHandle = FTestFragment_EntityHandle::StaticStruct();

			struct FCheck { TArray<TWeakObjectPtr<const UScriptStruct>> Available; bool bExpected; };

			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMassExpression()> Build;
				TArray<FCheck> Checks;
			};

			const FCase Cases[] =
			{
				{
					TEXT("EmptyAlwaysTrue"),
					[&](){ return FMassExpression{}; },
					{ {{}, true}, {{Float}, true} }
				},
				{
					TEXT("SingleElement"),
					[&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); },
					{ {{Float}, true}, {{Int}, false}, {{}, false} }
				},
				{
					TEXT("AAndB"),
					[&](){ return (ElemA() && ElemB()).Compile(Args); },
					{ {{Float, Int}, true}, {{Float}, false}, {{Int}, false}, {{}, false} }
				},
				{
					TEXT("AOrB"),
					[&](){ return (ElemA() || ElemB()).Compile(Args); },
					{ {{Float, Int}, true}, {{Float}, true}, {{Int}, true}, {{}, false} }
				},
				{
					TEXT("ThreeWayAnd"),
					[&](){ return (ElemA() && ElemB() && ElemC()).Compile(Args); },
					{ {{Float, Int, Bool}, true}, {{Float, Int}, false}, {{Float, Bool}, false}, {{Int, Bool}, false}, {{}, false} }
				},
				{
					TEXT("ThreeWayOr"),
					[&](){ return (ElemA() || ElemB() || ElemC()).Compile(Args); },
					{ {{}, false}, {{Float}, true}, {{Int}, true}, {{Bool}, true}, {{Float, Int, Bool}, true} }
				},
				{
					TEXT("GroupAOrB_AndC"),
					[&](){ return ((ElemA() || ElemB()) && ElemC()).Compile(Args); },
					{ {{Float, Bool}, true}, {{Int, Bool}, true}, {{Float, Int, Bool}, true}, {{Float}, false}, {{Bool}, false}, {{}, false} }
				},
				{
					TEXT("A_And_GroupBOrC"),
					[&](){ return (ElemA() && (ElemB() || ElemC())).Compile(Args); },
					{ {{Float, Int}, true}, {{Float, Bool}, true}, {{Float}, false}, {{Int, Bool}, false} }
				},
				{
					TEXT("NotA"),
					[&](){ return (!ElemA()).Compile(Args); },
					{ {{}, true}, {{Int}, true}, {{Float}, false} }
				},
				{
					TEXT("NotA_AndB"),
					[&](){ return (!ElemA() && ElemB()).Compile(Args); },
					{ {{Int}, true}, {{Float, Int}, false}, {{}, false} }
				},
				{
					TEXT("A_And_NotB"),
					[&](){ return (ElemA() && !ElemB()).Compile(Args); },
					{ {{Float}, true}, {{Float, Int}, false}, {{}, false} }
				},
				{
					TEXT("Not_GroupAOrB"),
					[&](){ return (!(ElemA() || ElemB())).Compile(Args); },
					{ {{}, true}, {{Float}, false}, {{Int}, false}, {{Float, Int}, false} }
				},
				{
					TEXT("A_And_Not_GroupBOrC"),
					[&](){ return (ElemA() && !(ElemB() || ElemC())).Compile(Args); },
					{ {{Float}, true}, {{Float, Int}, false}, {{Float, Bool}, false}, {{}, false} }
				},
				{
					TEXT("DoubleNegation"),
					[&](){ return (!!ElemA()).Compile(Args); },
					{ {{Float}, true}, {{}, false} }
				},
				{
					TEXT("NotOnLeftOfOr"),
					[&](){ return (!ElemA() || ElemB()).Compile(Args); },
					{ {{Float, Int}, true}, {{Float}, false}, {{Int}, true}, {{}, true} }
				},
				{
					TEXT("NotOnBothSidesOfOr"),
					[&](){ return (!ElemA() || !ElemB()).Compile(Args); },
					{ {{Float, Int}, false}, {{Float}, true}, {{Int}, true}, {{}, true} }
				},
				{
					TEXT("DeeplyNested"),
					[&](){ return (ElemA() && (ElemB() || (ElemC() && (ElemD() || ElemE())))).Compile(Args); },
					{
						{ {Float, Int}, true },
						{ {Float, Bool, Large}, true },
						{ {Float, Bool, EntityHandle}, true },
						{ {Float, Int, Bool, Large, EntityHandle}, true },
						{ {Float, Bool}, false },
						{ {Bool, Large}, false },
						{ {}, false },
					}
				},
				{
					TEXT("DeeplyNested_WithNot"),
					[&](){ return ((ElemA() || !ElemB()) && (ElemC() && (ElemD() || !ElemE()))).Compile(Args); },
					{
						{ {Float, Bool, Large}, true },
						{ {Bool, Large}, true },
						{ {Float, Bool}, true },
						{ {Int, Bool, Large}, false },
						{ {Float, Large}, false },
						{ {Float, Bool, Large, EntityHandle}, true },
						{ {Float, Bool, EntityHandle}, false },
					}
				},
				{
					TEXT("VoidElement_Single"),
					[&](){ return FMassExpressionBuilder(TMassElement(Float)).Compile(Args); },
					{ {{Float}, true}, {{Int}, false}, {{}, false} }
				},
				{
					TEXT("VoidElement_AOrB"),
					[&](){ return (TMassElement(Float) || TMassElement(Int)).Compile(Args); },
					{ {{Float}, true}, {{Int}, true}, {{}, false} }
				},
			};

			bool bOK = true;
			for (const FCase& Case : Cases)
			{
				FMassExpression Expr = Case.Build();
				for (const FCheck& Check : Case.Checks)
				{
					bOK &= GetTestRunner().TestEqual(
						*FString::Printf(TEXT("Matcher %s"), Case.Name),
						RunMatch(Expr, Check.Available), Check.bExpected);
				}
			}
			return bOK;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMatcher_TruthTable, "System.Mass.ElementMatcher.TruthTable");

	struct FMatchExpression_FreeFunction : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression ExprA = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

			TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
			TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
			FMassMatchContext ContextWithA{ WithA };
			FMassMatchContext ContextWithoutA{ WithoutA };

			AITEST_TRUE("MatchExpression(expr, ctx) with A present -> true",  MatchExpression(ExprA, ContextWithA));
			AITEST_FALSE("MatchExpression(expr, ctx) with A absent -> false", MatchExpression(ExprA, ContextWithoutA));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMatchExpression_FreeFunction, "System.Mass.ElementMatcher.MatchExpression.FreeFunction");

	// =======================================================================
	// TraverseExpression - base traversal behaviour (always evaluates all elements)
	// =======================================================================

	struct FTraversal_ElementIndexOrder : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (ElemA() && ElemB() && ElemC()).Compile(FMassNoCompileArguments{});

			TArray<int32> VisitedIndices;
			TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 Index) -> bool
			{
				VisitedIndices.Add(Index);
				return true;
			});

			AITEST_EQUAL("Three elements visited", VisitedIndices.Num(), 3);
			AITEST_EQUAL("Index 0 first",  VisitedIndices[0], 0);
			AITEST_EQUAL("Index 1 second", VisitedIndices[1], 1);
			AITEST_EQUAL("Index 2 third",  VisitedIndices[2], 2);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FTraversal_ElementIndexOrder, "System.Mass.ElementMatcher.Traversal.ElementIndexOrder");

	struct FTraversal_AndCallCount : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (ElemA() && ElemB() && ElemC()).Compile(FMassNoCompileArguments{});

			int32 CallCount = 0;
			bool bResult = TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
			{
				++CallCount;
				return false;  // always fail
			});

			AITEST_FALSE("AND all-false -> false", bResult);
			AITEST_EQUAL("All elements evaluated (no base-level short-circuit)", CallCount, 3);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FTraversal_AndCallCount, "System.Mass.ElementMatcher.Traversal.AndCallCount");

	struct FTraversal_OrCallCount : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (ElemA() || ElemB() || ElemC()).Compile(FMassNoCompileArguments{});

			int32 CallCount = 0;
			bool bResult = TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
			{
				++CallCount;
				return true;  // always succeed
			});

			AITEST_TRUE("OR all-true -> true", bResult);
			AITEST_EQUAL("All elements evaluated (no base-level short-circuit)", CallCount, 3);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FTraversal_OrCallCount, "System.Mass.ElementMatcher.Traversal.OrCallCount");

	struct FTraversal_NotPrefix : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (!ElemA()).Compile(FMassNoCompileArguments{});

			int32 CallCount = 0;
			bool bResult = TraverseExpression(Expr,
				[&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
				{
					++CallCount;
					return true;  // callback says "present"
				});

			AITEST_FALSE("!A with callback=true -> Not negates to false", bResult);
			AITEST_EQUAL("Callback fired once for the negated element", CallCount, 1);

			CallCount = 0;
			bResult = TraverseExpression(Expr,
				[&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
				{
					++CallCount;
					return false;  // callback says "absent"
				});

			AITEST_TRUE("!A with callback=false -> Not negates to true", bResult);
			AITEST_EQUAL("Callback fired once in second traversal", CallCount, 1);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FTraversal_NotPrefix, "System.Mass.ElementMatcher.Traversal.NotPrefix");

	// =======================================================================
	// Compile-time expression data - masks and scope table
	// =======================================================================

	struct FExpression_Compile_PerInstanceNarrowingMask_AllArchetype : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// TMassElement<T> has PerInstanceNarrowing = EPerInstanceNarrowing::Disabled by default.
			FMassExpression ExprA       = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});
			FMassExpression ExprAAndB   = (ElemA() && ElemB()).Compile(FMassNoCompileArguments{});
			FMassExpression ExprComplex = ((ElemA() || ElemB()) && ElemC()).Compile(FMassNoCompileArguments{});

			AITEST_EQUAL("Single element -> mask 0",  ExprA.GetPerInstanceNarrowingMask(),       uint64(0));
			AITEST_EQUAL("A&&B -> mask 0",            ExprAAndB.GetPerInstanceNarrowingMask(),   uint64(0));
			AITEST_EQUAL("Complex -> mask 0",         ExprComplex.GetPerInstanceNarrowingMask(), uint64(0));
			AITEST_FALSE("HasPerInstanceNarrowing false for archetype expr", ExprComplex.HasPerInstanceNarrowing());
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FExpression_Compile_PerInstanceNarrowingMask_AllArchetype, "System.Mass.ElementMatcher.Expression.Compile.PerInstanceNarrowingMask.AllArchetype");

	struct FExpression_Compile_PureArchetypeScopeMask_AllArchetype : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// (A&&B)||(C&&D): two multi-element collectors -> two scopes, both pure archetype.
			FMassExpression Expr = ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(FMassNoCompileArguments{});

			const TConstArrayView<FMassExpression::FScopeEntry> Scopes = Expr.GetScopeTable();
			AITEST_EQUAL("Two scopes for (A&&B)||(C&&D)", Scopes.Num(), 2);

			const uint64 ExpectedMask = (1ULL << 0) | (1ULL << 1);
			AITEST_EQUAL("Both scopes pure archetype", Expr.GetPureArchetypeScopeMask(), ExpectedMask);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FExpression_Compile_PureArchetypeScopeMask_AllArchetype, "System.Mass.ElementMatcher.Expression.Compile.PureArchetypeScopeMask.AllArchetype");

	struct FExpression_Compile_ScopeTable_TokenPositions : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// ((A||B)&&C)||(D&&E): two scopes (inner A||B uses no scope tokens).
			FMassExpression Expr = (((ElemA() || ElemB()) && ElemC()) || (ElemD() && ElemE())).Compile(FMassNoCompileArguments{});

			const TConstArrayView<FMassExpression::FScopeEntry> Scopes = Expr.GetScopeTable();
			AITEST_EQUAL("Two scopes for ((A||B)&&C)||(D&&E)", Scopes.Num(), 2);

			for (int32 Index = 0; Index < Scopes.Num(); ++Index)
			{
				AITEST_TRUE("OpenTokenPos < CloseTokenPos for each scope",
					Scopes[Index].OpenTokenPos < Scopes[Index].CloseTokenPos);
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FExpression_Compile_ScopeTable_TokenPositions, "System.Mass.ElementMatcher.Expression.Compile.ScopeTable.TokenPositions");

	struct FExpression_Compile_ScopeTable_NoScopes : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression ExprSingle = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});
			AITEST_EQUAL("Single element -> no scopes", ExprSingle.GetScopeTable().Num(), 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FExpression_Compile_ScopeTable_NoScopes, "System.Mass.ElementMatcher.Expression.Compile.ScopeTable.NoScopes");

	// =======================================================================
	// Test element infrastructure for TMassInstanceExpressionMatcher tests
	// =======================================================================

	/** Tracks Match() and MatchInstance() calls separately. */
	struct FTrackedTestElement final : public TMassDefaultExpressionDomain::FElementBase
	{
		mutable int32 MatchCalls = 0;
		mutable int32 MatchInstanceCalls = 0;
		mutable bool bMatchResult = true;
		mutable bool bInstanceResult = true;

		bool Match(FMassMatchContext& /*Context*/) const override
		{
			++MatchCalls;
			return bMatchResult;
		}

		bool MatchInstance(FMassMatchContext& /*Context*/, const FMassEntityHandle& /*Handle*/) const override
		{
			++MatchInstanceCalls;
			return bInstanceResult;
		}

#if WITH_MASS_EXPRESSION_SERIALIZATION
		void Export(FMassExpressionStream& /*Stream*/) const override
		{
		}
#endif
	};

	/** Builder for FTrackedTestElement. Pass EPerInstanceNarrowing::Enabled to enable per-instance narrowing. */
	struct FTrackedTestElementBuilder final : public TMassDefaultExpressionDomain::FElement
	{
		explicit FTrackedTestElementBuilder(EPerInstanceNarrowing InNarrowing)
			: TMassDefaultExpressionDomain::FElement(sizeof(FTrackedTestElement), alignof(FTrackedTestElement), InNarrowing,
				[](void* Address, const FMassNoCompileArguments&)
				{
					new(Address) FTrackedTestElement();
				})
		{}
	};

	/** Element whose MatchInstance returns a caller-supplied per-call result sequence. */
	struct FVariableInstanceElement final : public TMassDefaultExpressionDomain::FElementBase
	{
		mutable int32 CallIndex = 0;
		TArray<bool> Results;

		bool Match(FMassMatchContext&) const override { return true; }

		bool MatchInstance(FMassMatchContext&, const FMassEntityHandle&) const override
		{
			return CallIndex < Results.Num() ? Results[CallIndex++] : false;
		}

#if WITH_MASS_EXPRESSION_SERIALIZATION
		void Export(FMassExpressionStream&) const override
		{
		}
#endif
	};

	struct FVariableInstanceElementBuilder final : public TMassDefaultExpressionDomain::FElement
	{
		explicit FVariableInstanceElementBuilder(TArray<bool> InResults)
			: TMassDefaultExpressionDomain::FElement(
				sizeof(FVariableInstanceElement), alignof(FVariableInstanceElement),
				EPerInstanceNarrowing::Enabled,
				[Results = MoveTemp(InResults)](void* Address, const FMassNoCompileArguments&)
				{
					FVariableInstanceElement* Element = new(Address) FVariableInstanceElement();
					Element->Results = Results;
				})
		{}
	};

	// Const aliases - FExpression elements are immutable after Compile().
	using FTestElement = const FTrackedTestElement;
	using FVarElement = const FVariableInstanceElement;

	static FTestElement& GetTrackedElement(FMassExpression& Expr, int32 Index)
	{
		return static_cast<FTestElement&>(Expr.GetElement(Index));
	}

	static FVarElement& GetVariableElement(FMassExpression& Expr, int32 Index)
	{
		return static_cast<FVarElement&>(Expr.GetElement(Index));
	}

	// =======================================================================
	// TMassInstanceExpressionMatcher - cache and narrowing correctness
	// =======================================================================

	struct FInstanceMatcher_NonNarrowingUsesCacheAfterConstruct : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

			TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
			TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
			FMassMatchContext Context{ WithA };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_TRUE("A present at construction -> true", Matcher.Match(FMassEntityHandle{}));

			Context.AvailableTypes = WithoutA;
			AITEST_TRUE("Context mutated to remove A; cache keeps result true", Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_NonNarrowingUsesCacheAfterConstruct,
		"System.Mass.ElementMatcher.InstanceMatcher.NonNarrowingUsesCacheAfterConstruct");

	struct FInstanceMatcher_ResetRebuildsCache : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

			TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
			TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
			FMassMatchContext ContextWithA{ WithA };
			FMassMatchContext ContextWithoutA{ WithoutA };

			FInstanceMatcher Matcher(Expr, ContextWithA);
			AITEST_TRUE("A present at construction -> true", Matcher.Match(FMassEntityHandle{}));

			Matcher.ResetMatchArguments(ContextWithoutA);
			AITEST_FALSE("After reset to empty context -> false", Matcher.Match(FMassEntityHandle{}));

			Matcher.ResetMatchArguments(ContextWithA);
			AITEST_TRUE("After reset back to context with A -> true", Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ResetRebuildsCache,
		"System.Mass.ElementMatcher.InstanceMatcher.ResetRebuildsCache");

	struct FInstanceMatcher_NarrowingCalledPerMatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			Element.bInstanceResult = true;
			AITEST_TRUE("bInstanceResult=true -> true", Matcher.Match(FMassEntityHandle{}));

			Element.bInstanceResult = false;
			AITEST_FALSE("bInstanceResult=false -> false (re-evaluated, not cached)", Matcher.Match(FMassEntityHandle{}));

			Element.bInstanceResult = true;
			AITEST_TRUE("bInstanceResult=true again -> true", Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_NarrowingCalledPerMatch,
		"System.Mass.ElementMatcher.InstanceMatcher.NarrowingCalledPerMatch");

	struct FInstanceMatcher_MixedCachedAndNarrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A (non-narrowing, index 0) && B (narrowing, index 1)
			FMassExpression Expr = (ElemA() && FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& ElementB = GetTrackedElement(Expr, 1);

			TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
			TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
			FMassMatchContext Context{ WithA };
			FInstanceMatcher Matcher(Expr, Context);

			ElementB.bInstanceResult = true;
			AITEST_TRUE("A cached true + B instance true -> true", Matcher.Match(FMassEntityHandle{}));

			Context.AvailableTypes = WithoutA;
			AITEST_TRUE("A removed from context (cache holds true) + B instance true -> true",
				Matcher.Match(FMassEntityHandle{}));

			ElementB.bInstanceResult = false;
			AITEST_FALSE("A cached true + B instance false -> false", Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_MixedCachedAndNarrowing,
		"System.Mass.ElementMatcher.InstanceMatcher.MixedCachedAndNarrowing");

	struct FInstanceMatcher_BothNarrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr =
				(FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) && //-V501
					 FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("A.Match() never called (narrowing)", EA.MatchCalls, 0);
			AITEST_EQUAL("B.Match() never called (narrowing)", EB.MatchCalls, 0);
			AITEST_TRUE("Both narrowing -> narrowing required", Matcher.IsNarrowingRequired());

			EA.bInstanceResult = true;
			EB.bInstanceResult = true;
			AITEST_TRUE("A=true && B=true -> true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("A.MatchInstance called", EA.MatchInstanceCalls, 1);
			AITEST_EQUAL("B.MatchInstance called", EB.MatchInstanceCalls, 1);

			EA.MatchInstanceCalls = EB.MatchInstanceCalls = 0;
			EB.bInstanceResult = false;
			AITEST_FALSE("A=true && B=false -> false", Matcher.Match(FMassEntityHandle{}));

			EA.MatchInstanceCalls = EB.MatchInstanceCalls = 0;
			EA.bInstanceResult = false;
			EB.bInstanceResult = true;
			AITEST_FALSE("A=false && B=true -> false", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("B skipped when A=false (AND short-circuit)", EB.MatchInstanceCalls, 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_BothNarrowing,
		"System.Mass.ElementMatcher.InstanceMatcher.BothNarrowing");

	struct FInstanceMatcher_NarrowingOnLeft : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr =
				(FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) ||
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			EB.bMatchResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("A.Match() never called (narrowing)", EA.MatchCalls, 0);
			AITEST_EQUAL("B.Match() called in Pass 1 (non-narrowing)", EB.MatchCalls, 1);
			AITEST_TRUE("Narrowing required (A is narrowing and reachable)", Matcher.IsNarrowingRequired());

			EA.bInstanceResult = true;
			AITEST_TRUE("A=true -> OR short-circuits -> true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("B.MatchInstance not called when A=true", EB.MatchInstanceCalls, 0);

			EA.bInstanceResult = false;
			AITEST_TRUE("A=false -> B cached true -> true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("B.MatchInstance not called (non-narrowing, uses cache)", EB.MatchInstanceCalls, 0);

			EB.bMatchResult = false;
			Matcher.ResetMatchArguments(Context);
			AITEST_FALSE("After reset with B=false: A=false -> B cached false -> false",
				Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_NarrowingOnLeft,
		"System.Mass.ElementMatcher.InstanceMatcher.NarrowingOnLeft");

	struct FInstanceMatcher_NegatedNarrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (!FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("Match() never called on narrowing element", EA.MatchCalls, 0);
			AITEST_TRUE("Narrowing required", Matcher.IsNarrowingRequired());

			EA.bInstanceResult = true;
			AITEST_FALSE("!A with A_instance=true -> false", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("MatchInstance called once", EA.MatchInstanceCalls, 1);

			EA.bInstanceResult = false;
			AITEST_TRUE("!A with A_instance=false -> true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("MatchInstance called again", EA.MatchInstanceCalls, 2);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_NegatedNarrowing,
		"System.Mass.ElementMatcher.InstanceMatcher.NegatedNarrowing");

	// =======================================================================
	// TMassInstanceExpressionMatcher - early-out: call count verification
	// =======================================================================

	struct FInstanceMatcher_EarlyOut_NonNarrowingMatchCalledOnce : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("Match() called once during construction", Element.MatchCalls, 1);
			AITEST_EQUAL("MatchInstance() never called during construction", Element.MatchInstanceCalls, 0);

			Matcher.Match(FMassEntityHandle{});
			Matcher.Match(FMassEntityHandle{});
			Matcher.Match(FMassEntityHandle{});

			AITEST_EQUAL("Match() still exactly 1 after three Match(instance) calls", Element.MatchCalls, 1);
			AITEST_EQUAL("MatchInstance() never called for non-narrowing element", Element.MatchInstanceCalls, 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_EarlyOut_NonNarrowingMatchCalledOnce,
		"System.Mass.ElementMatcher.InstanceMatcher.EarlyOut.NonNarrowingMatchCalledOnce");

	struct FInstanceMatcher_EarlyOut_NarrowingMatchNeverCalled : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("Match() never called for narrowing element during construction", Element.MatchCalls, 0);
			AITEST_EQUAL("MatchInstance() not called during construction", Element.MatchInstanceCalls, 0);

			Matcher.Match(FMassEntityHandle{});
			AITEST_EQUAL("Match() still 0 after first Match(instance)", Element.MatchCalls, 0);
			AITEST_EQUAL("MatchInstance() called once after first Match(instance)", Element.MatchInstanceCalls, 1);

			Matcher.Match(FMassEntityHandle{});
			Matcher.Match(FMassEntityHandle{});
			AITEST_EQUAL("Match() still 0 after three total calls", Element.MatchCalls, 0);
			AITEST_EQUAL("MatchInstance() called once per Match(instance) call", Element.MatchInstanceCalls, 3);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_EarlyOut_NarrowingMatchNeverCalled,
		"System.Mass.ElementMatcher.InstanceMatcher.EarlyOut.NarrowingMatchNeverCalled");

	// =======================================================================
	// TShortCircuitExpressionTraversal - AND/OR short-circuit
	// Verifies that SkipValue() fires for both leaf and scope operands,
	// and that Not-prefixed operands are handled correctly.
	// =======================================================================

	// Table-driven: each case builds a fresh expression, sets bMatchResult per element,
	// runs RunMatch, then verifies the overall result and MatchCalls per element.
	struct FShortCircuit_Table : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassNoCompileArguments Args{};
			const TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			auto T = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled); };

			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMassExpression()> Build;
				TArray<bool> MatchResults;    // bMatchResult[i] per element, assigned in order
				bool bExpectedResult;
				TArray<int32> ExpectedCalls;  // MatchCalls[i] per element
			};

			const FCase Cases[] =
			{
				{ TEXT("Or: A||B, A=true"),             [&](){ return (T() || T()).Compile(Args); }, {true, false}, true, {1, 0} }, //-V501
				{ TEXT("Or: A||(B&&C), A=true"),        [&](){ return (T() || (T() && T())).Compile(Args); }, {true}, true, {1, 0, 0} },
				{ TEXT("And: A&&B, A=false"),           [&](){ return (T() && T()).Compile(Args); }, {false, true}, false, {1, 0} }, //-V501
				{ TEXT("And: A&&(B||C), A=false"),      [&](){ return (T() && (T() || T())).Compile(Args); }, {false}, false, {1, 0, 0} },
				{ TEXT("And: A&&(B||(C&&D)), A=false"), [&](){ return (T() && (T() || (T() && T()))).Compile(Args); }, {false}, false, {1, 0, 0, 0} },
				{ TEXT("Not: A||!B, A=true"),           [&](){ return (T() || !T()).Compile(Args); }, {true, false}, true,  {1, 0} },
				{ TEXT("And3: A&&B&&C, A=false"),       [&](){ return (T() && T() && T()).Compile(Args); }, {false}, false, {1, 0, 0} },
				{ TEXT("And3: A&&B&&C, B=false"),       [&](){ return (T() && T() && T()).Compile(Args); }, {true, false}, false, {1, 1, 0} },
				{ TEXT("Or3: A||B||C, A=true"),         [&](){ return (T() || T() || T()).Compile(Args); }, {true}, true,  {1, 0, 0} },
				{ TEXT("Or3: A||B||C, B=true"),         [&](){ return (T() || T() || T()).Compile(Args); }, {false, true}, true,  {1, 1, 0} },
				{ TEXT("NotLeft: !A||B, A=false"),      [&](){ return (!T() || T()).Compile(Args); }, {false, true}, true,  {1, 0} },
				{ TEXT("NotBoth: !A||!B, A=false"),  [&](){ return (!T() || !T()).Compile(Args); }, {false, true}, true, {1, 0} }, //-V501
			};

			bool bOK = true;
			for (const FCase& Case : Cases)
			{
				FMassExpression Expr = Case.Build();
				for (int32 Index = 0; Index < Case.MatchResults.Num(); ++Index)
				{
					GetTrackedElement(Expr, Index).bMatchResult = Case.MatchResults[Index];
				}
				const bool bResult = RunMatch(Expr, Empty);
				bOK &= GetTestRunner().TestEqual(*FString::Printf(TEXT("%s result"), Case.Name), bResult, Case.bExpectedResult);
				for (int32 Index = 0; Index < Case.ExpectedCalls.Num(); ++Index)
				{
					bOK &= GetTestRunner().TestEqual(
						*FString::Printf(TEXT("%s element[%d] MatchCalls"), Case.Name, Index),
						GetTrackedElement(Expr, Index).MatchCalls, Case.ExpectedCalls[Index]);
				}
			}
			return bOK;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FShortCircuit_Table, "System.Mass.ElementMatcher.ShortCircuit.Table");

	// =======================================================================
	// TMassInstanceExpressionMatcher - scope cache
	// =======================================================================

	struct FInstanceMatcher_ScopeCache_True : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) && //-V501
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			EA.bMatchResult = true;
			EB.bMatchResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			const int32 MatchCallsAfterConstruct = EA.MatchCalls + EB.MatchCalls;
			AITEST_TRUE("Scope cached true -> Match returns true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("No additional Match() calls after construction", EA.MatchCalls + EB.MatchCalls, MatchCallsAfterConstruct);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_True, "System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.True");

	struct FInstanceMatcher_ScopeCache_False : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) && //-V501
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			EA.bMatchResult = true;
			EB.bMatchResult = false;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			const int32 CallsAfterConstruct = EA.MatchCalls + EB.MatchCalls;
			AITEST_FALSE("Scope cached false -> Match returns false", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("No additional Match() calls after construction", EA.MatchCalls + EB.MatchCalls, CallsAfterConstruct);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_False, "System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.False");

	struct FInstanceMatcher_ScopeCache_NegatedScope : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// !(A&&B): pure-archetype scope cached; TNarrowMatchTraversal applies bNegate to CachedScopeResultFor.
			FMassExpression Expr =
				(!(FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) && //-V501
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled))).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			EA.bMatchResult = true;
			EB.bMatchResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			const int32 MatchCallsAfterConstruct = EA.MatchCalls + EB.MatchCalls;
			AITEST_FALSE("!(A&&B) with A&&B both matching -> false", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("Scope served from cache - no additional Match() calls",
				EA.MatchCalls + EB.MatchCalls, MatchCallsAfterConstruct);

			EA.bMatchResult = false;
			Matcher.ResetMatchArguments(Context);
			AITEST_TRUE("!(A&&B) with A failing -> true", Matcher.Match(FMassEntityHandle{}));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_NegatedScope,
		"System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.NegatedScope");

	struct FInstanceMatcher_ScopeCache_OrSkipsNarrowingScope : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr =
				((FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) && //-V501
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)) ||
					FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			FTestElement& EC = GetTrackedElement(Expr, 2);
			EA.bMatchResult = true;
			EB.bMatchResult = true;
			EC.bInstanceResult = false;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_TRUE("(A&&B) cached true || C_narrowing -> true", Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("C MatchInstance never called (OR short-circuit on cached scope)", EC.MatchInstanceCalls, 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_OrSkipsNarrowingScope,
		"System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.OrSkipsNarrowingScope");

	struct FInstanceMatcher_ScopeCache_MixedEntersNarrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr =
				((FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) && //-V501
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)) ||
				  FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EC = GetTrackedElement(Expr, 2);
			EA.bMatchResult = false;
			EC.bInstanceResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			Matcher.Match(FMassEntityHandle{});
			Matcher.Match(FMassEntityHandle{});
			AITEST_EQUAL("C MatchInstance called once per Match() call", EC.MatchInstanceCalls, 2);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_MixedEntersNarrowing,
		"System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.MixedEntersNarrowing");

	struct FInstanceMatcher_ScopeCache_ScopeBehindDecidingNarrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// N is per-instance, (A&&B) is a pure-archetype scope.
			// In every expression an N that passes decides the operator in front of the scope, and an N that fails leads into the scope.
			const auto Narrowing = []() { return FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled); };
			const auto Invariant = []() { return FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled); };

			struct FCase
			{
				const TCHAR* Text;
				FMassExpression Expression;
				/** What the expression answers for an instance N fails, by what the scope evaluates to. */
				bool bExpectedWithScopeTrue;
				bool bExpectedWithScopeFalse;
			};
			FCase Cases[] = {
				{ TEXT("N || (A && B)"), (Narrowing() || (Invariant() && Invariant())).Compile(FMassNoCompileArguments{}), true, false }, //-V501
				{ TEXT("!N && (A && B)"), (!Narrowing() && (Invariant() && Invariant())).Compile(FMassNoCompileArguments{}), true, false }, //-V501
				{ TEXT("N || !(A && B)"), (Narrowing() || !(Invariant() && Invariant())).Compile(FMassNoCompileArguments{}), false, true }, //-V501
				{ TEXT("N || (N2 && (A && B))")
					, (Narrowing() || (Narrowing() && (Invariant() && Invariant()))).Compile(FMassNoCompileArguments{}), true, false }, //-V501
			};

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			TArray<FMassEntityHandle> Handles;
			Handles.SetNum(3);

			for (FCase& Case : Cases)
			{
				const int32 NumElements = Case.Expression.NumElements();
				FTestElement& EN = GetTrackedElement(Case.Expression, 0);
				FTestElement& EA = GetTrackedElement(Case.Expression, NumElements - 2);
				FTestElement& EB = GetTrackedElement(Case.Expression, NumElements - 1);
				EN.bInstanceResult = false;
				if (NumElements == 4)
				{
					GetTrackedElement(Case.Expression, 1).bInstanceResult = true;
				}

				for (const bool bScopeResult : { true, false })
				{
					EB.bMatchResult = bScopeResult;
					FInstanceMatcher Matcher(Case.Expression, Context);
					const bool bExpected = bScopeResult ? Case.bExpectedWithScopeTrue : Case.bExpectedWithScopeFalse;
					const int32 MatchCallsAfterConstruct = EA.MatchCalls + EB.MatchCalls;
					const FString What = FString::Printf(TEXT("%s with N failing and the scope %s")
						, Case.Text, bScopeResult ? TEXT("holding") : TEXT("failing"));

					AITEST_TRUE(*(What + TEXT(": narrowing required")), Matcher.IsNarrowingRequired());
					AITEST_EQUAL(*(What + TEXT(": Match")), Matcher.Match(FMassEntityHandle{}), bExpected);
					AITEST_EQUAL(*(What + TEXT(": scope served from cache - no additional Match() calls"))
						, EA.MatchCalls + EB.MatchCalls, MatchCallsAfterConstruct);

					TBitArray<> PassMask;
					Matcher.BatchMatchInstances(PassMask, Handles);
					AITEST_EQUAL(*(What + TEXT(": PassMask size")), PassMask.Num(), Handles.Num());
					AITEST_EQUAL(*(What + TEXT(": BatchMatchInstances answers what Match does"))
						, PassMask.CountSetBits(), bExpected ? Handles.Num() : 0);
				}
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_ScopeCache_ScopeBehindDecidingNarrowing,
		"System.Mass.ElementMatcher.InstanceMatcher.ScopeCache.ScopeBehindDecidingNarrowing");

	struct FInstanceMatcher_MixedScope : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// (A(non-narrowing) && B(narrowing)) || C(non-narrowing)
			// Left scope is mixed -> PureArchetypeScopeMask bit 0 = 0 (not cached).
			FMassExpression Expr =
				((FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) &&
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)) ||
				  FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);
			FTestElement& EB = GetTrackedElement(Expr, 1);
			FTestElement& EC = GetTrackedElement(Expr, 2);
			EA.bMatchResult = true;
			EC.bMatchResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_EQUAL("Mixed scope not cached: PureArchetypeScopeMask = 0",
				Expr.GetPureArchetypeScopeMask(), uint64(0));
			AITEST_EQUAL("A.Match() called in Pass 1", EA.MatchCalls, 1);
			AITEST_EQUAL("B.Match() not called (narrowing)", EB.MatchCalls, 0);
			AITEST_EQUAL("C.Match() called in Pass 1", EC.MatchCalls, 1);

			EB.bInstanceResult = true;
			AITEST_TRUE("A=true(cached) && B=true(instance) -> scope true, C skipped",
				Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("C.MatchInstance not called (OR short-circuit)", EC.MatchInstanceCalls, 0);

			EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
			EB.bInstanceResult = false;
			AITEST_TRUE("A=true(cached) && B=false(instance) || C=true(cached) -> true",
				Matcher.Match(FMassEntityHandle{}));

			EC.bMatchResult = false;
			Matcher.ResetMatchArguments(Context);
			EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
			EB.bInstanceResult = false;
			AITEST_FALSE("A=true && B=false || C=false -> false", Matcher.Match(FMassEntityHandle{}));

			EA.bMatchResult = false;
			Matcher.ResetMatchArguments(Context);
			EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
			AITEST_FALSE("A=false(cached) -> B skipped, C=false(cached) -> false",
				Matcher.Match(FMassEntityHandle{}));
			AITEST_EQUAL("B.MatchInstance not called when A=false (AND short-circuit)",
				EB.MatchInstanceCalls, 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_MixedScope,
		"System.Mass.ElementMatcher.InstanceMatcher.MixedScope");

	// =======================================================================
	// TMassInstanceExpressionMatcher - IsNarrowingRequired() flag
	// =======================================================================

	// Five single-assertion cases share: build expression, optionally set element 0
	// bMatchResult, construct matcher, assert flag.  UpdatesAfterReset (multi-step
	// reset) and EmptyExpression (also tests Match) remain as individual fixtures.
	struct FInstanceMatcher_Flag_Table : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassNoCompileArguments Args{};
			const TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			auto Disabled = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled); };
			auto Enabled  = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled); };

			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMassExpression()> Build;
				bool EA0MatchResult;  // bMatchResult for element 0 before constructing matcher
				bool bExpectedFlag;
			};

			const FCase Cases[] =
			{
				{ TEXT("PureArchetype: D&&D"),           [&](){ return (Disabled() && Disabled()).Compile(Args); }, true,  false }, //-V501
				{ TEXT("NarrowingRequired: D&&E"),       [&](){ return (Disabled() && Enabled()).Compile(Args); },  true,  true  },
				{ TEXT("NarrowingShortCircuited: D||E"), [&](){ return (Disabled() || Enabled()).Compile(Args); },  true,  false },
				{ TEXT("FalseExpression: D"),            [&](){ return FMassExpressionBuilder(Disabled()).Compile(Args); }, false, false },
				{ TEXT("SingleNarrowing: E"),            [&](){ return FMassExpressionBuilder(Enabled()).Compile(Args); },  true,  true  },
			};

			bool bOK = true;
			for (const FCase& Case : Cases)
			{
				FMassExpression Expr = Case.Build();
				GetTrackedElement(Expr, 0).bMatchResult = Case.EA0MatchResult;
				FInstanceMatcher Matcher(Expr, Context);
				bOK &= GetTestRunner().TestEqual(
					*FString::Printf(TEXT("Flag %s"), Case.Name),
					Matcher.IsNarrowingRequired(), Case.bExpectedFlag);
			}
			return bOK;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_Flag_Table, "System.Mass.ElementMatcher.InstanceMatcher.Flag.Table");

	struct FInstanceMatcher_Flag_UpdatesAfterReset : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr =
				(FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) ||
				 FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& EA = GetTrackedElement(Expr, 0);

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };

			EA.bMatchResult = true;
			FInstanceMatcher Matcher(Expr, Context);
			AITEST_FALSE("A=true -> B short-circuited -> IsNarrowingRequired()=false", Matcher.IsNarrowingRequired());

			EA.bMatchResult = false;
			Matcher.ResetMatchArguments(Context);
			AITEST_TRUE("A=false after reset -> B now needed -> IsNarrowingRequired()=true", Matcher.IsNarrowingRequired());

			EA.bMatchResult = true;
			Matcher.ResetMatchArguments(Context);
			AITEST_FALSE("A=true after second reset -> IsNarrowingRequired()=false", Matcher.IsNarrowingRequired());
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_Flag_UpdatesAfterReset,
		"System.Mass.ElementMatcher.InstanceMatcher.Flag.UpdatesAfterReset");

	struct FInstanceMatcher_EmptyExpression : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			AITEST_TRUE("Empty expression always matches", Matcher.Match(FMassEntityHandle{}));
			AITEST_FALSE("Empty expression has no narrowing elements", Matcher.IsNarrowingRequired());
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_EmptyExpression, "System.Mass.ElementMatcher.InstanceMatcher.EmptyExpression");

	// =======================================================================
	// MatchExpressionWithMask - bitmask contribution tracking
	//
	// Element callback returns {1<<Index, true} when the element's index is in
	// the caller-supplied match set, {0, false} otherwise. This isolates the
	// bitmask propagation logic from any domain-specific struct matching.
	// =======================================================================

	/** Builds a result for a leaf element: sets bit Index when bMatch is true. */
	static FMassExpressionBitmaskResult MakeBitmaskResult(int32 Index, bool bMatch)
	{
		return FMassExpressionBitmaskResult{bMatch ? (1ULL << Index) : 0u, bMatch};
	}

	/**
	 * Runs MatchExpressionWithMask with a callback controlled by a bool array.
	 * MatchResults[i] == true means element i "matches"; absent indices default to false.
	 */
	static FMassExpressionBitmaskResult RunMaskMatch(
		const FMassExpression& Expression,
		TConstArrayView<bool> MatchResults,
		EMassExpressionContributionMode Mode = EMassExpressionContributionMode::Greedy)
	{
		return MatchExpressionWithMask(Expression,
			[&](const TMassDefaultExpressionDomain::FElementBase&, int32 Index) -> FMassExpressionBitmaskResult
			{
				const bool bMatch = Index < MatchResults.Num() && MatchResults[Index];
				return MakeBitmaskResult(Index, bMatch);
			},
			Mode);
	}

	// NOT operands contribute 0 to the mask even when the expression matches.
	// AND clears the accumulated mask on failure - no spurious bits leak through.
	// Greedy OR: first matching branch wins; Inclusive OR: all matching branches contribute.
	struct FMaskMatch_Table : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassNoCompileArguments Args{};
			const EMassExpressionContributionMode Greedy = EMassExpressionContributionMode::Greedy;
			const EMassExpressionContributionMode Inclusive = EMassExpressionContributionMode::Inclusive;

			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMassExpression()> Build;
				TArray<bool> MatchResults;
				EMassExpressionContributionMode Mode;
				bool bExpectedMatched;
				uint64 ExpectedMask;
			};

			const FCase Cases[] =
			{
				{ TEXT("Empty"),                      [&](){ return FMassExpression{}; }, {}, Greedy, true, 0 },
				{ TEXT("SingleElement_Match"),        [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, {true}, Greedy, true, 1 },
				{ TEXT("SingleElement_NoMatch"),      [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, {false}, Greedy, false, 0 },
				{ TEXT("And_BothMatch"),              [&](){ return (ElemA() && ElemB()).Compile(Args); }, {true, true}, Greedy, true, 0b11 },
				{ TEXT("And_FirstFails"),             [&](){ return (ElemA() && ElemB()).Compile(Args); }, {false, true}, Greedy, false, 0 },
				{ TEXT("And_SecondFails"),            [&](){ return (ElemA() && ElemB()).Compile(Args); }, {true, false}, Greedy, false, 0 },
				{ TEXT("Not_AbsentContributesZero"),  [&](){ return (!ElemA()).Compile(Args); }, {false}, Greedy, true, 0 },
				{ TEXT("Not_PresentFails"),           [&](){ return (!ElemA()).Compile(Args); }, {true}, Greedy, false, 0 },
				{ TEXT("Not_And_Positive"),           [&](){ return (!ElemA() && ElemB()).Compile(Args); }, {false, true}, Greedy, true, 0b10 },
				{ TEXT("Or_Greedy_FirstWins"),        [&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, true}, Greedy, true, 0b01 },
				{ TEXT("Or_Greedy_SecondWins"),       [&](){ return (ElemA() || ElemB()).Compile(Args); }, {false, true}, Greedy, true, 0b10 },
				{ TEXT("Or_Greedy_NeitherMatches"),   [&](){ return (ElemA() || ElemB()).Compile(Args); }, {false, false}, Greedy, false, 0 },
				{ TEXT("Or_Inclusive_BothContribute"),[&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, true}, Inclusive, true, 0b11 },
				{ TEXT("Or_Inclusive_OnlyOneMatches"),[&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, false}, Inclusive, true, 0b01 },
				{
					TEXT("AndOfOr_AndClears"),
					[&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); },
					{true, false, true, true}, Greedy, true, 0b1100
				},
				{
					TEXT("AndOfOr_Inclusive_AllBranches"),
					[&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); },
					{true, true, true, true}, Inclusive, true, 0b1111
				},
				{ TEXT("NotScope_ZerosMask"),         [&](){ return (!(ElemA() && ElemB())).Compile(Args); }, {false, true}, Greedy, true, 0 },
			};

			bool bOK = true;
			for (const FCase& Case : Cases)
			{
				const FMassExpressionBitmaskResult Result = RunMaskMatch(Case.Build(), Case.MatchResults, Case.Mode);
				bOK &= GetTestRunner().TestEqual(*FString::Printf(TEXT("%s bMatched"), Case.Name), Result.bMatched, Case.bExpectedMatched);
				bOK &= GetTestRunner().TestEqual(*FString::Printf(TEXT("%s Mask"), Case.Name), Result.ContributingMask, Case.ExpectedMask);
			}
			return bOK;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMaskMatch_Table, "System.Mass.ElementMatcher.MaskMatch.Table");

	// Verifies the always-evaluate contract of TExpressionTraversal (Inclusive mode):
	// every element's callback must be called regardless of accumulated result, because
	// ReadNextValue() advances the token cursor and must not be skipped via short-circuit.
	// Greedy mode (TShortCircuitExpressionTraversal) skips B when A fails - included here
	// to document the intended difference between the two modes.
	struct FMaskMatch_InclusiveAlwaysEvaluates : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassExpression Expr = (ElemA() && ElemB()).Compile(FMassNoCompileArguments{});

			int32 CallCount = 0;
			auto Callback = [&](const TMassDefaultExpressionDomain::FElementBase&, int32 Index) -> FMassExpressionBitmaskResult
			{
				++CallCount;
				const bool bMatch = (Index == 1); // only B matches; A always fails
				return FMassExpressionBitmaskResult{bMatch ? (1ULL << Index) : 0ULL, bMatch};
			};

			CallCount = 0;
			MatchExpressionWithMask(Expr, Callback, EMassExpressionContributionMode::Inclusive);
			AITEST_EQUAL("Inclusive AND: both elements called even though A fails", CallCount, 2);

			CallCount = 0;
			MatchExpressionWithMask(Expr, Callback, EMassExpressionContributionMode::Greedy);
			AITEST_EQUAL("Greedy AND: B skipped when A fails", CallCount, 1);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMaskMatch_InclusiveAlwaysEvaluates, "System.Mass.ElementMatcher.MaskMatch.InclusiveAlwaysEvaluates");

	// =======================================================================
	// ComputeExpressionMinPositive - minimum positive element count
	// Ported from WidgetExpressionMatcherTests: same token-fold semantics,
	// no domain-specific element evaluation needed.
	// =======================================================================

	// !!A: double negation cancels, so the element contributes its positive count.
	// !!!A: net-negated, contributes 0.
	struct FMinPositive_Table : FAITestBase
	{
		virtual bool InstantTest() override
		{
			const FMassNoCompileArguments Args{};

			struct FCase
			{
				const TCHAR* Name;
				TFunction<FMassExpression()> Build;
				uint8 Expected;
			};

			const FCase Cases[] =
			{
				{ TEXT("Empty"),          [&](){ return FMassExpression{}; }, 0 },
				{ TEXT("A"),              [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, 1 },
				{ TEXT("!A"),             [&](){ return (!ElemA()).Compile(Args); }, 0 },
				{ TEXT("A&&B"),           [&](){ return (ElemA() && ElemB()).Compile(Args); }, 2 },
				{ TEXT("A||B"),           [&](){ return (ElemA() || ElemB()).Compile(Args); }, 1 },
				{ TEXT("A&&B&&C"),        [&](){ return (ElemA() && ElemB() && ElemC()).Compile(Args); }, 3 },
				{ TEXT("A||B||C"),        [&](){ return (ElemA() || ElemB() || ElemC()).Compile(Args); }, 1 },
				{ TEXT("!A&&B"),          [&](){ return (!ElemA() && ElemB()).Compile(Args); }, 1 },
				{ TEXT("!(A&&B)"),        [&](){ return (!(ElemA() && ElemB())).Compile(Args); }, 0 },
				{ TEXT("!!A"),            [&](){ return (!(!ElemA())).Compile(Args); }, 1 },
				{ TEXT("!!(A&&B)"),       [&](){ return (!( !(ElemA() && ElemB()) )).Compile(Args); }, 2 },
				{ TEXT("!!!A"),           [&](){ return (!(!(!ElemA()))).Compile(Args); }, 0 },
				{ TEXT("(A&&B)||C"),      [&](){ return ((ElemA() && ElemB()) || ElemC()).Compile(Args); }, 1 },
				{ TEXT("(A||B)&&C"),      [&](){ return ((ElemA() || ElemB()) && ElemC()).Compile(Args); }, 2 },
				{ TEXT("(A&&B)||(C&&D)"), [&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); }, 2 },
			};

			bool bOK = true;
			for (const FCase& Case : Cases)
			{
				bOK &= GetTestRunner().TestEqual(
					*FString::Printf(TEXT("MinPositive %s"), Case.Name),
					ComputeExpressionMinPositive(Case.Build()), Case.Expected);
			}
			return bOK;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FMinPositive_Table, "System.Mass.ElementMatcher.MinPositive.Table");

	// =======================================================================
	// TMassInstanceExpressionMatcher - BatchMatchInstances
	//
	// Verifies the batch per-instance path: PassMask initialisation, correct
	// bit-setting for failing instances, and the non-narrowing early-out.
	// Uses FTrackedTestElement (uniform pass/fail) and FVariableInstanceElement
	// (per-call result sequence) to exercise specific bit patterns.
	// =======================================================================

	static TArray<FMassEntityHandle> MakeFakeHandles(int32 Count)
	{
		TArray<FMassEntityHandle> Handles;
		Handles.SetNum(Count);
		return Handles;
	}

	struct FBatchMatchInstances_NonNarrowingEarlyOut : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Non-narrowing expression: IsNarrowingRequired() == false.
			// BatchMatchInstances should set every PassMask bit without calling MatchInstance.
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);
			Element.bMatchResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);
			AITEST_FALSE("Non-narrowing -> IsNarrowingRequired() false", Matcher.IsNarrowingRequired());

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask initialised to 5 bits", PassMask.Num(), 5);
			for (int32 i = 0; i < 5; ++i)
			{
				AITEST_TRUE("All bits set for non-narrowing expression (all pass)", IsBitSet(PassMask, i));
			}
			AITEST_EQUAL("MatchInstance never called (early out)", Element.MatchInstanceCalls, 0);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_NonNarrowingEarlyOut,
		"System.Mass.ElementMatcher.BatchMatchInstances.NonNarrowingEarlyOut");

	struct FBatchMatchInstances_AllInstancesPass : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);
			Element.bInstanceResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask has 5 bits", PassMask.Num(), 5);
			for (int32 i = 0; i < 5; ++i)
			{
				AITEST_TRUE("All bits set when every instance passes", IsBitSet(PassMask, i));
			}
			AITEST_EQUAL("MatchInstance called once per instance", Element.MatchInstanceCalls, 5);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_AllInstancesPass,
		"System.Mass.ElementMatcher.BatchMatchInstances.AllInstancesPass");

	struct FBatchMatchInstances_AllInstancesFail : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			FTestElement& Element = GetTrackedElement(Expr, 0);
			Element.bInstanceResult = false;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask has 5 bits", PassMask.Num(), 5);
			for (int32 i = 0; i < 5; ++i)
			{
				AITEST_FALSE("All bits clear when every instance fails", IsBitSet(PassMask, i));
			}
			AITEST_EQUAL("MatchInstance called once per instance", Element.MatchInstanceCalls, 5);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_AllInstancesFail,
		"System.Mass.ElementMatcher.BatchMatchInstances.AllInstancesFail");

	struct FBatchMatchInstances_MixedResults : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Alternating pass/fail: T,F,T,F,T,F -> bits 0,2,4 set; bits 1,3,5 clear.
			FMassExpression Expr = FMassExpressionBuilder(
				FVariableInstanceElementBuilder({true, false, true, false, true, false}))
				.Compile(FMassNoCompileArguments{});

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(6);
			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask has 6 bits", PassMask.Num(), 6);
			AITEST_TRUE( "Bit 0 set   (instance 0 passes)", IsBitSet(PassMask, 0));
			AITEST_FALSE("Bit 1 clear (instance 1 fails)",  IsBitSet(PassMask, 1));
			AITEST_TRUE( "Bit 2 set   (instance 2 passes)", IsBitSet(PassMask, 2));
			AITEST_FALSE("Bit 3 clear (instance 3 fails)",  IsBitSet(PassMask, 3));
			AITEST_TRUE( "Bit 4 set   (instance 4 passes)", IsBitSet(PassMask, 4));
			AITEST_FALSE("Bit 5 clear (instance 5 fails)",  IsBitSet(PassMask, 5));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_MixedResults,
		"System.Mass.ElementMatcher.BatchMatchInstances.MixedResults");

	struct FBatchMatchInstances_InitializesPassMask : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// BatchMatchInstances must resize AND wipe: the pre-fill below is all-set and larger than
			// the batch, while the batch itself is all-fail, so retaining any pre-existing bit shows
			// up as a set bit.
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = false;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> PassMask;
			PassMask.Init(true, 10);  // pre-fill with all-ones and a different size

			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask resized to match instance count", PassMask.Num(), 4);
			for (int32 i = 0; i < 4; ++i)
			{
				AITEST_FALSE("Pre-existing bits not retained - all clear after all-fail batch",
					IsBitSet(PassMask, i));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_InitializesPassMask,
		"System.Mass.ElementMatcher.BatchMatchInstances.InitializesPassMask");

	struct FBatchMatchInstances_LargeBatch_CrossWordBoundary : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// 40 instances spans two uint32 words; all pass.
			// Exercises the multi-word path in the PassMask and verifies no stray bits.
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = true;

			TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
			FMassMatchContext Context{ Empty };
			FInstanceMatcher Matcher(Expr, Context);

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(40);
			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);

			AITEST_EQUAL("PassMask has 40 bits", PassMask.Num(), 40);
			for (int32 i = 0; i < 40; ++i)
			{
				AITEST_TRUE("All 40 bits set (all instances pass)", IsBitSet(PassMask, i));
			}
			AITEST_EQUAL("MatchInstance called once per instance", GetTrackedElement(Expr, 0).MatchInstanceCalls, 40);
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchMatchInstances_LargeBatch_CrossWordBoundary,
		"System.Mass.ElementMatcher.BatchMatchInstances.LargeBatch.CrossWordBoundary");

	// =======================================================================
	// BatchMatchInstances free function - correctness and WorkMask short-circuit
	//
	// Uses UE::Mass::BatchMatchInstances(Results, Expression, Context, Instances)
	// where Results bit i=1 means instance i passed the expression.
	//
	// Every test verifies both the Results output AND how many WorkMask rows each
	// element was asked to evaluate (via MatchInstanceCalls / CallIndex). This
	// confirms that elements beyond the decision point are never called even when
	// only *some* rows are decided early (mixed-batch early-out).
	// =======================================================================

	// -----------------------------------------------------------------------
	// AND - basic correctness
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_AND_BothPass : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) && //-V501
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = true;
			FTestElement& ElementB = GetTrackedElement(Expr, 1);
			ElementB.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(3);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B evaluated for all 3 rows", ElementB.MatchInstanceCalls, 3);
			for (int32 Index = 0; Index < 3; ++Index)
			{
				AITEST_TRUE("All rows pass", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_AND_BothPass, "System.Mass.ElementMatcher.BatchEvaluate.AND.BothPass");

	struct FBatchEvaluate_AND_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A fails rows {0,1}; B only evaluated for {2,3} and passes both.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({false, false, true, true}) &&
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			FVarElement& ElementA = GetVariableElement(Expr, 0);
			FTestElement& ElementB = GetTrackedElement(Expr, 1);
			ElementB.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("A evaluated all 4 rows", ElementA.CallIndex,          4);
			AITEST_EQUAL("B only evaluated the 2 A passed", ElementB.MatchInstanceCalls, 2);
			AITEST_FALSE("Row 0 fails (A failed it)", IsBitSet(Results, 0));
			AITEST_FALSE("Row 1 fails (A failed it)", IsBitSet(Results, 1));
			AITEST_TRUE( "Row 2 passes (A+B passed)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (A+B passed)", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_AND_MixedBatch, "System.Mass.ElementMatcher.BatchEvaluate.AND.MixedBatch");

	// -----------------------------------------------------------------------
	// OR - basic correctness
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_OR_BothFail : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) || //-V501
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = false;
			FTestElement& ElementB = GetTrackedElement(Expr, 1);
			ElementB.bInstanceResult = false;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(3);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B evaluated for all 3 rows", ElementB.MatchInstanceCalls, 3);
			for (int32 Index = 0; Index < 3; ++Index)
			{
				AITEST_FALSE("All rows fail", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_OR_BothFail, "System.Mass.ElementMatcher.BatchEvaluate.OR.BothFail");

	struct FBatchEvaluate_OR_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A passes rows {0,3}; B only evaluated for {1,2}. B.Results[0]=row1=true, [1]=row2=false.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({true, false, false, true}) ||
				FVariableInstanceElementBuilder({true, false}))
				.Compile(FMassNoCompileArguments{});

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B only evaluated the 2 rows A failed", GetVariableElement(Expr, 1).CallIndex, 2);
			AITEST_TRUE( "Row 0 passes (A passed it)", IsBitSet(Results, 0));
			AITEST_TRUE( "Row 1 passes (B passed it)", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails (both failed it)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (A passed it)", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_OR_MixedBatch, "System.Mass.ElementMatcher.BatchEvaluate.OR.MixedBatch");

	// -----------------------------------------------------------------------
	// NOT - basic correctness
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_NOT_AllPassInverted : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (!FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(3);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			for (int32 Index = 0; Index < 3; ++Index)
			{
				AITEST_FALSE("All rows fail after NOT of all-pass", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_NOT_AllPassInverted, "System.Mass.ElementMatcher.BatchEvaluate.NOT.AllPassInverted");

	struct FBatchEvaluate_NOT_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// !A where A passes {0,2,4} - those rows should fail after inversion.
			FMassExpression Expr = (!FVariableInstanceElementBuilder({true, false, true, false, true}))
				.Compile(FMassNoCompileArguments{});

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_FALSE("Row 0 fails  (!A, A passed)", IsBitSet(Results, 0));
			AITEST_TRUE( "Row 1 passes (!A, A failed)", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails  (!A, A passed)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (!A, A failed)", IsBitSet(Results, 3));
			AITEST_FALSE("Row 4 fails  (!A, A passed)", IsBitSet(Results, 4));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_NOT_MixedBatch, "System.Mass.ElementMatcher.BatchEvaluate.NOT.MixedBatch");

	// -----------------------------------------------------------------------
	// Group 1 - Early exit: WorkMask reaches zero and SkipValue fires
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_EarlyExit_AND_FirstDecidesAll : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) && //-V501
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = false;
			FTestElement& ElementB = GetTrackedElement(Expr, 1);
			ElementB.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B never called - WorkMask exhausted after A", ElementB.MatchInstanceCalls, 0);
			for (int32 Index = 0; Index < 4; ++Index)
			{
				AITEST_FALSE("All rows fail", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_EarlyExit_AND_FirstDecidesAll,
		"System.Mass.ElementMatcher.BatchEvaluate.EarlyExit.AND_FirstDecidesAll");

	struct FBatchEvaluate_EarlyExit_OR_FirstDecidesAll : FAITestBase
	{
		virtual bool InstantTest() override
		{
			FMassExpression Expr = (
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) || //-V501
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = true;
			FTestElement& ElementB = GetTrackedElement(Expr, 1);
			ElementB.bInstanceResult = false;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B never called - WorkMask exhausted after A", ElementB.MatchInstanceCalls, 0);
			for (int32 Index = 0; Index < 4; ++Index)
			{
				AITEST_TRUE("All rows pass", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_EarlyExit_OR_FirstDecidesAll,
		"System.Mass.ElementMatcher.BatchEvaluate.EarlyExit.OR_FirstDecidesAll");

	struct FBatchEvaluate_EarlyExit_AND_ThreeWay_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A && B && C. A fails {0,1}; B fails {2,3}. WorkMask reaches zero before C.
			// C must never be called even though A alone didn't decide every row.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({false, false, true, true}) &&
				FVariableInstanceElementBuilder({false, false}) &&
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			FTestElement& ElementC = GetTrackedElement(Expr, 2);
			ElementC.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("C never called - WorkMask exhausted by A then B", ElementC.MatchInstanceCalls, 0);
			for (int32 Index = 0; Index < 4; ++Index)
			{
				AITEST_FALSE("All rows fail", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_EarlyExit_AND_ThreeWay_MixedBatch,
		"System.Mass.ElementMatcher.BatchEvaluate.EarlyExit.AND_ThreeWay_MixedBatch");

	// -----------------------------------------------------------------------
	// Group 2 - Compound / scoped expressions
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_Compound_AndOfOr_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// (A || B) && C, 4 rows.
			// A passes {0,3}; B (WorkMask {1,2}) passes row 1 only - (A||B) passes {0,1,3}.
			// C only evaluated for {0,1,3} (row 2 excluded). C passes all its WorkMask rows.
			FMassExpression Expr = (
				(FVariableInstanceElementBuilder({true, false, false, true}) ||
				 FVariableInstanceElementBuilder({true, false})) &&
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			FTestElement& ElementC = GetTrackedElement(Expr, 2);
			ElementC.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("C not called for row 2 (excluded by A||B)", ElementC.MatchInstanceCalls, 3);
			AITEST_TRUE( "Row 0 passes", IsBitSet(Results, 0));
			AITEST_TRUE( "Row 1 passes", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_Compound_AndOfOr_MixedBatch,
		"System.Mass.ElementMatcher.BatchEvaluate.Compound.AndOfOr_MixedBatch");

	struct FBatchEvaluate_Compound_OrOfAnd_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// (A && B) || C, 4 rows.
			// A passes {0,1,2}; B passes {0,1} - (A&&B) passes {0,1}.
			// C evaluated for {2,3}. C.Results[0]=row2=false, [1]=row3=true.
			FMassExpression Expr = (
				(FVariableInstanceElementBuilder({true, true, true, false}) &&
				 FVariableInstanceElementBuilder({true, true, false})) ||
				FVariableInstanceElementBuilder({false, true}))
				.Compile(FMassNoCompileArguments{});

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("C only called for 2 rows (A&&B) didn't decide", GetVariableElement(Expr, 2).CallIndex, 2);
			AITEST_TRUE( "Row 0 passes", IsBitSet(Results, 0));
			AITEST_TRUE( "Row 1 passes", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_Compound_OrOfAnd_MixedBatch,
		"System.Mass.ElementMatcher.BatchEvaluate.Compound.OrOfAnd_MixedBatch");

	struct FBatchEvaluate_Compound_NOT_Scope_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// !(A && B), 4 rows. A passes all; B passes {0,1} - (A&&B) passes {0,1}.
			// NOT inverts: rows {0,1} fail, rows {2,3} pass.
			FMassExpression Expr = (!(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) &&
				FVariableInstanceElementBuilder({true, true, false, false})))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_FALSE("Row 0 fails  (!(A&&B), both passed)", IsBitSet(Results, 0));
			AITEST_FALSE("Row 1 fails  (!(A&&B), both passed)", IsBitSet(Results, 1));
			AITEST_TRUE( "Row 2 passes (!(A&&B), B failed)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (!(A&&B), B failed)", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_Compound_NOT_Scope_MixedBatch,
		"System.Mass.ElementMatcher.BatchEvaluate.Compound.NOT_Scope_MixedBatch");

	// -----------------------------------------------------------------------
	// Group 3 - Non-narrowing elements in batch expressions
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_NonNarrowing_CachedPass_AND_Narrowing : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A (non-narrowing, Match()=true) && B (narrowing, per-row varying).
			// A's cached result (true) passes all rows through to B. B fails rows {1,3}.
			FMassExpression Expr = (
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) &&
				FVariableInstanceElementBuilder({true, false, true, false}))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bMatchResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B evaluated for all 4 rows (A cached-pass)", GetVariableElement(Expr, 1).CallIndex, 4);
			AITEST_TRUE( "Row 0 passes", IsBitSet(Results, 0));
			AITEST_FALSE("Row 1 fails", IsBitSet(Results, 1));
			AITEST_TRUE( "Row 2 passes", IsBitSet(Results, 2));
			AITEST_FALSE("Row 3 fails", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_NonNarrowing_CachedPass_AND_Narrowing,
		"System.Mass.ElementMatcher.BatchEvaluate.NonNarrowing.CachedPass_AND_Narrowing");

	struct FBatchEvaluate_NonNarrowing_Narrowing_OR_CachedFail : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A (narrowing, fails {0,2}) || B (non-narrowing, Match()=false).
			// After A passes {1,3}, WorkMask={0,2}. B's cached fail leaves those rows failed.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({false, true, false, true}) ||
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 1).bMatchResult = false;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(4);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_FALSE("Row 0 fails  (A and B both failed)", IsBitSet(Results, 0));
			AITEST_TRUE( "Row 1 passes (A passed it)", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails  (A and B both failed)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (A passed it)", IsBitSet(Results, 3));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_NonNarrowing_Narrowing_OR_CachedFail,
		"System.Mass.ElementMatcher.BatchEvaluate.NonNarrowing.Narrowing_OR_CachedFail");

	// -----------------------------------------------------------------------
	// Group 4 - Cross-word boundary (> 32 instances)
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_CrossWord_AND_MixedBatch : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// 40 instances. A fails rows {28..35} spanning the word-0/word-1 boundary.
			// B only evaluated for the 32 rows A passed.
			TArray<bool> AResults;
			AResults.SetNum(40);
			for (int32 Index = 0; Index < 40; ++Index)
			{
				AResults[Index] = (Index < 28 || Index >= 36);
			}
			FMassExpression Expr = (
				FVariableInstanceElementBuilder(MoveTemp(AResults)) &&
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 1).bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(40);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("B evaluated for the 32 rows A passed", GetTrackedElement(Expr, 1).MatchInstanceCalls, 32);
			for (int32 Index = 0; Index < 28; ++Index)
			{
				AITEST_TRUE("Rows 0-27 pass", IsBitSet(Results, Index));
			}
			for (int32 Index = 28; Index < 36; ++Index)
			{
				AITEST_FALSE("Rows 28-35 fail (A failed them)", IsBitSet(Results, Index));
			}
			for (int32 Index = 36; Index < 40; ++Index)
			{
				AITEST_TRUE("Rows 36-39 pass", IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_CrossWord_AND_MixedBatch,
		"System.Mass.ElementMatcher.BatchEvaluate.CrossWord.AND_MixedBatch");

	// -----------------------------------------------------------------------
	// Group 5 - Three-way operators at the same scope level
	// -----------------------------------------------------------------------

	struct FBatchEvaluate_ThreeWay_AND_ProgressiveWorkMask : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A && B && C (tokens: [And, And]), 5 rows.
			// A fails {0,1} -> WorkMask={2,3,4}. B fails row 2 (first WorkMask row) -> WorkMask={3,4}.
			// C evaluated for {3,4} and passes both.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({false, false, true, true, true}) &&
				FVariableInstanceElementBuilder({false, true, true}) &&
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
				.Compile(FMassNoCompileArguments{});
			FTestElement& ElementC = GetTrackedElement(Expr, 2);
			ElementC.bInstanceResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("C only evaluated for the 2 rows both A and B passed", ElementC.MatchInstanceCalls, 2);
			AITEST_FALSE("Row 0 fails (A failed it)", IsBitSet(Results, 0));
			AITEST_FALSE("Row 1 fails (A failed it)", IsBitSet(Results, 1));
			AITEST_FALSE("Row 2 fails (B failed it)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (A+B+C passed)", IsBitSet(Results, 3));
			AITEST_TRUE( "Row 4 passes (A+B+C passed)", IsBitSet(Results, 4));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_ThreeWay_AND_ProgressiveWorkMask,
		"System.Mass.ElementMatcher.BatchEvaluate.ThreeWay.AND_ProgressiveWorkMask");

	struct FBatchEvaluate_ThreeWay_OR_ProgressiveWorkMask : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// (A || B) || C (tokens: [ScopeOpen, Or, ScopeClose, Or]), 5 rows.
			// A passes {0}. B (scope WorkMask {1,2,3,4}) passes row 2 (Results[1]).
			// (A||B) passes {0,2}. C evaluated for {1,3,4}. C.Results[1]=true (row 3).
			// Final pass set = {0,2,3}; rows {1,4} fail.
			FMassExpression Expr = (
				FVariableInstanceElementBuilder({true, false, false, false, false}) ||
				FVariableInstanceElementBuilder({false, true, false, false}) ||
				FVariableInstanceElementBuilder({false, true, false}))
				.Compile(FMassNoCompileArguments{});

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("C only called for 3 rows (A||B) didn't decide", GetVariableElement(Expr, 2).CallIndex, 3);
			AITEST_TRUE( "Row 0 passes (A passed it)", IsBitSet(Results, 0));
			AITEST_FALSE("Row 1 fails  (all three failed)", IsBitSet(Results, 1));
			AITEST_TRUE( "Row 2 passes (B passed it)", IsBitSet(Results, 2));
			AITEST_TRUE( "Row 3 passes (C passed it)", IsBitSet(Results, 3));
			AITEST_FALSE("Row 4 fails  (all three failed)", IsBitSet(Results, 4));
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FBatchEvaluate_ThreeWay_OR_ProgressiveWorkMask,
		"System.Mass.ElementMatcher.BatchEvaluate.ThreeWay.OR_ProgressiveWorkMask");

	// =======================================================================
	// Multi-element expression - scope table integrity and matcher correctness
	// =======================================================================

	struct FExpression_Compile_MultiElement_ScopeTableIntegrity : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// A 5-element OR chain validates scope entry integrity and both matchers.
			// The code paths for scope table building and bitmask operations are identical
			// for any number of elements; 5 exercises nested scopes while remaining
			// expressible as a single compound statement (required to avoid an MSVC ADL
			// limitation when FCollector appears on both sides of || in a loop).
			FMassExpression Expr =
				(ElemA() || ElemB() || ElemC() || ElemD() || ElemE()).Compile(FMassNoCompileArguments{});

			AITEST_EQUAL("NumElements == 5", Expr.NumElements(), 5);
			AITEST_FALSE("HasPerInstanceNarrowing is false", Expr.HasPerInstanceNarrowing());
			AITEST_EQUAL("PerInstanceNarrowingMask is 0", Expr.GetPerInstanceNarrowingMask(), uint64(0));

			// Every scope entry must point to an actual ScopeOpen/ScopeClose in the token stream.
			TConstArrayView<EMassExpressionToken> Tokens = Expr.GetTokens();
			for (const auto& Entry : Expr.GetScopeTable())
			{
				AITEST_TRUE("OpenTokenPos in range",
					static_cast<int32>(Entry.OpenTokenPos) < Tokens.Num());
				AITEST_TRUE("CloseTokenPos in range",
					static_cast<int32>(Entry.CloseTokenPos) < Tokens.Num());
				AITEST_TRUE("Token at OpenTokenPos is ScopeOpen",
					Tokens[Entry.OpenTokenPos] == EMassExpressionToken::ScopeOpen);
				AITEST_TRUE("Token at CloseTokenPos is ScopeClose",
					Tokens[Entry.CloseTokenPos] == EMassExpressionToken::ScopeClose);
			}

			// Matcher correctness: ElemA present -> match, nothing -> no match.
			TArray<TWeakObjectPtr<const UScriptStruct>> WithA = MakeAvailable<FTestFragment_Float>();
			TArray<TWeakObjectPtr<const UScriptStruct>> Empty;
			AITEST_TRUE("5-elem OR with A present -> match",   RunMatch(Expr, WithA));
			AITEST_FALSE("5-elem OR with nothing -> no match", RunMatch(Expr, Empty));

			FMassMatchContext ContextWithA{ WithA };
			FInstanceMatcher InstanceMatcher(Expr, ContextWithA);
			AITEST_FALSE("No narrowing elements -> IsNarrowingRequired false", InstanceMatcher.IsNarrowingRequired());

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FExpression_Compile_MultiElement_ScopeTableIntegrity,
		"System.Mass.ElementMatcher.Expression.Compile.MultiElement.ScopeTableIntegrity");

	// =======================================================================
	// Narrowing scope nested inside AND with a pure-archetype operand
	// =======================================================================

	struct FInstanceMatcher_NarrowingScopeInsideAnd : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Expression: (Narrowing || Archetype) && PureArchetype
			// - The left scope contains a narrowing element, so it is not pure-archetype and
			//   cannot be scope-cached.
			// - The right AND operand (PureArchetype / ElemA) is pure-archetype and IS cached.
			// - IsNarrowingRequired() must be true: the narrowing element is reachable once
			//   PureArchetype's cached result allows the AND to proceed.
			FMassExpression Expr =
				((FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) ||
				  FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)) &&
				 ElemA()).Compile(FMassNoCompileArguments{});

			// ElemA (index 2) is in the available set so PureArchetype passes, letting the AND
			// proceed into the scope where the narrowing element lives.
			TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<FTestFragment_Float>();
			FMassMatchContext Context{ Available };
			FInstanceMatcher Matcher(Expr, Context);

			// (a) Narrowing is reachable after PureArchetype passes.
			AITEST_TRUE("(a) IsNarrowingRequired", Matcher.IsNarrowingRequired());

			// (b) The Archetype element (index 1) had Match() called during cache build and was
			//     cached - MatchInstance() has not been called.
			FTestElement& Archetype = GetTrackedElement(Expr, 1);
			AITEST_EQUAL("(b) Archetype.Match called once during cache build", Archetype.MatchCalls, 1);
			AITEST_EQUAL("(b) Archetype.MatchInstance not called during cache build", Archetype.MatchInstanceCalls, 0);

			// (c) Calling Match(instance) should invoke MatchInstance on the Narrowing element.
			FTestElement& Narrowing = GetTrackedElement(Expr, 0);
			const FMassEntityHandle TestHandle{};
			Matcher.Match(TestHandle);
			AITEST_TRUE("(c) Narrowing.MatchInstance called during instance evaluation", Narrowing.MatchInstanceCalls > 0);
			AITEST_EQUAL("(c) Archetype.Match not called again (cache used)", Archetype.MatchCalls, 1);

			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FInstanceMatcher_NarrowingScopeInsideAnd,
		"System.Mass.ElementMatcher.InstanceMatcher.NarrowingScopeInsideAnd");

	// =======================================================================
	// BatchMatchInstances free function - non-narrowing archetype result
	//
	// The free function has no upstream archetype filter. When IsNarrowingRequired()
	// is false it must still evaluate the archetype level explicitly and fill Results
	// with that verdict uniformly, rather than defaulting every instance to a pass.
	// =======================================================================

	struct FFreeBatch_NonNarrowingArchetypeFalse_AllInstancesFail : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Non-narrowing element whose Match() returns false.
			// A false archetype-level verdict has to reach every instance: the free function calls
			// MatchExpression and fills Results with false, so all bits stay clear and all instances fail.
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bMatchResult = false;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("Results has 5 bits", Results.Num(), 5);
			for (int32 Index = 0; Index < 5; ++Index)
			{
				AITEST_FALSE("All instances fail when archetype-level match is false",
					IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FFreeBatch_NonNarrowingArchetypeFalse_AllInstancesFail,
		"System.Mass.ElementMatcher.BatchMatchInstances.Free.NonNarrowing.ArchetypeFalse_AllFail");

	struct FFreeBatch_NonNarrowingArchetypeTrue_AllInstancesPass : FAITestBase
	{
		virtual bool InstantTest() override
		{
			// Non-narrowing element whose Match() returns true.
			// All instances should pass.
			FMassExpression Expr = FMassExpressionBuilder(
				FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
			GetTrackedElement(Expr, 0).bMatchResult = true;

			TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
			TBitArray<> Results;
			const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
			FMassMatchContext Context{ Available };
			BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

			AITEST_EQUAL("Results has 5 bits", Results.Num(), 5);
			for (int32 Index = 0; Index < 5; ++Index)
			{
				AITEST_TRUE("All instances pass when archetype-level match is true",
					IsBitSet(Results, Index));
			}
			return true;
		}
	};
	IMPLEMENT_AI_INSTANT_TEST(FFreeBatch_NonNarrowingArchetypeTrue_AllInstancesPass,
		"System.Mass.ElementMatcher.BatchMatchInstances.Free.NonNarrowing.ArchetypeTrue_AllPass");

} // namespace FMassElementExpressionMatcherTest

#undef LOCTEXT_NAMESPACE
