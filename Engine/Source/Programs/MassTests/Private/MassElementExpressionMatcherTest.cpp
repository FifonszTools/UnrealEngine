// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "MassElementExpression.h"
#include "MassElementExpressionMatcher.h"
#include "MassElementExpressionTestCommon.h"
#include "MassEntityLLTTypes.h"

#include "TestHarness.h"

UE_DISABLE_OPTIMIZATION_SHIP

namespace UE::Mass::LLT
{

namespace ElementMatcherTest
{
	using FTestMatcher = TMassElementExpressionMatcher<FMassNoCompileArguments, FMassMatchContext>;
	using FInstanceMatcher = TMassInstanceExpressionMatcher<FMassNoCompileArguments, FMassMatchContext>;
	using EPerInstanceNarrowing = TMassDefaultExpressionDomain::FElement::EPerInstanceNarrowing;

	static bool RunMatch(const FMassExpression& Expression, TConstArrayView<TWeakObjectPtr<const UScriptStruct>> Available)
	{
		FMassMatchContext Context{ Available };
		return FTestMatcher{}.Match(Expression, Context);
	}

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

	static TArray<FMassEntityHandle> MakeFakeHandles(int32 Count)
	{
		TArray<FMassEntityHandle> Handles;
		Handles.SetNum(Count);
		return Handles;
	}
}

using namespace ElementMatcherTest;

// =======================================================================
// TMassElementExpressionMatcher - boolean expression correctness
// Truth-table tests for all operator combinations.
// =======================================================================

TEST_CASE("Mass::ElementMatcher::TruthTable", "[Mass][ElementExpression][Matcher]")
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
		const ANSICHAR* Name;
		TFunction<FMassExpression()> Build;
		TArray<FCheck> Checks;
	};

	const FCase Cases[] =
	{
		{
			"EmptyAlwaysTrue",
			[&](){ return FMassExpression{}; },
			{ {{}, true}, {{Float}, true} }
		},
		{
			"SingleElement",
			[&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); },
			{ {{Float}, true}, {{Int}, false}, {{}, false} }
		},
		{
			"AAndB",
			[&](){ return (ElemA() && ElemB()).Compile(Args); },
			{ {{Float, Int}, true}, {{Float}, false}, {{Int}, false}, {{}, false} }
		},
		{
			"AOrB",
			[&](){ return (ElemA() || ElemB()).Compile(Args); },
			{ {{Float, Int}, true}, {{Float}, true}, {{Int}, true}, {{}, false} }
		},
		{
			"ThreeWayAnd",
			[&](){ return (ElemA() && ElemB() && ElemC()).Compile(Args); },
			{ {{Float, Int, Bool}, true}, {{Float, Int}, false}, {{Float, Bool}, false}, {{Int, Bool}, false}, {{}, false} }
		},
		{
			"ThreeWayOr",
			[&](){ return (ElemA() || ElemB() || ElemC()).Compile(Args); },
			{ {{}, false}, {{Float}, true}, {{Int}, true}, {{Bool}, true}, {{Float, Int, Bool}, true} }
		},
		{
			"GroupAOrB_AndC",
			[&](){ return ((ElemA() || ElemB()) && ElemC()).Compile(Args); },
			{ {{Float, Bool}, true}, {{Int, Bool}, true}, {{Float, Int, Bool}, true}, {{Float}, false}, {{Bool}, false}, {{}, false} }
		},
		{
			"A_And_GroupBOrC",
			[&](){ return (ElemA() && (ElemB() || ElemC())).Compile(Args); },
			{ {{Float, Int}, true}, {{Float, Bool}, true}, {{Float}, false}, {{Int, Bool}, false} }
		},
		{
			"NotA",
			[&](){ return (!ElemA()).Compile(Args); },
			{ {{}, true}, {{Int}, true}, {{Float}, false} }
		},
		{
			"NotA_AndB",
			[&](){ return (!ElemA() && ElemB()).Compile(Args); },
			{ {{Int}, true}, {{Float, Int}, false}, {{}, false} }
		},
		{
			"A_And_NotB",
			[&](){ return (ElemA() && !ElemB()).Compile(Args); },
			{ {{Float}, true}, {{Float, Int}, false}, {{}, false} }
		},
		{
			"Not_GroupAOrB",
			[&](){ return (!(ElemA() || ElemB())).Compile(Args); },
			{ {{}, true}, {{Float}, false}, {{Int}, false}, {{Float, Int}, false} }
		},
		{
			"A_And_Not_GroupBOrC",
			[&](){ return (ElemA() && !(ElemB() || ElemC())).Compile(Args); },
			{ {{Float}, true}, {{Float, Int}, false}, {{Float, Bool}, false}, {{}, false} }
		},
		{
			"DoubleNegation",
			[&](){ return (!!ElemA()).Compile(Args); },
			{ {{Float}, true}, {{}, false} }
		},
		{
			"NotOnLeftOfOr",
			[&](){ return (!ElemA() || ElemB()).Compile(Args); },
			{ {{Float, Int}, true}, {{Float}, false}, {{Int}, true}, {{}, true} }
		},
		{
			"NotOnBothSidesOfOr",
			[&](){ return (!ElemA() || !ElemB()).Compile(Args); },
			{ {{Float, Int}, false}, {{Float}, true}, {{Int}, true}, {{}, true} }
		},
		{
			"DeeplyNested",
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
			"DeeplyNested_WithNot",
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
			"VoidElement_Single",
			[&](){ return FMassExpressionBuilder(TMassElement(Float)).Compile(Args); },
			{ {{Float}, true}, {{Int}, false}, {{}, false} }
		},
		{
			"VoidElement_AOrB",
			[&](){ return (TMassElement(Float) || TMassElement(Int)).Compile(Args); },
			{ {{Float}, true}, {{Int}, true}, {{}, false} }
		},
	};

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.Name);
		FMassExpression Expr = Case.Build();
		for (int32 CheckIndex = 0; CheckIndex < Case.Checks.Num(); ++CheckIndex)
		{
			CAPTURE(CheckIndex);
			const FCheck& Check = Case.Checks[CheckIndex];
			CHECK(RunMatch(Expr, Check.Available) == Check.bExpected);
		}
	}
}

TEST_CASE("Mass::ElementMatcher::MatchExpression::FreeFunction", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression ExprA = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

	TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
	TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
	FMassMatchContext ContextWithA{ WithA };
	FMassMatchContext ContextWithoutA{ WithoutA };

	INFO("MatchExpression(expr, ctx) with A present -> true");
	CHECK(MatchExpression(ExprA, ContextWithA));
	INFO("MatchExpression(expr, ctx) with A absent -> false");
	CHECK_FALSE(MatchExpression(ExprA, ContextWithoutA));
}

// =======================================================================
// TraverseExpression - base traversal behaviour (always evaluates all elements)
// =======================================================================

TEST_CASE("Mass::ElementMatcher::Traversal::ElementIndexOrder", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (ElemA() && ElemB() && ElemC()).Compile(FMassNoCompileArguments{});

	TArray<int32> VisitedIndices;
	TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 Index) -> bool
	{
		VisitedIndices.Add(Index);
		return true;
	});

	INFO("Three elements visited");
	REQUIRE(VisitedIndices.Num() == 3);
	INFO("Index 0 first");
	CHECK(VisitedIndices[0] == 0);
	INFO("Index 1 second");
	CHECK(VisitedIndices[1] == 1);
	INFO("Index 2 third");
	CHECK(VisitedIndices[2] == 2);
}

TEST_CASE("Mass::ElementMatcher::Traversal::AndCallCount", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (ElemA() && ElemB() && ElemC()).Compile(FMassNoCompileArguments{});

	int32 CallCount = 0;
	bool bResult = TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
	{
		++CallCount;
		return false;  // always fail
	});

	INFO("AND all-false -> false");
	CHECK_FALSE(bResult);
	INFO("All elements evaluated (no base-level short-circuit)");
	CHECK(CallCount == 3);
}

TEST_CASE("Mass::ElementMatcher::Traversal::OrCallCount", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (ElemA() || ElemB() || ElemC()).Compile(FMassNoCompileArguments{});

	int32 CallCount = 0;
	bool bResult = TraverseExpression(Expr, [&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
	{
		++CallCount;
		return true;  // always succeed
	});

	INFO("OR all-true -> true");
	CHECK(bResult);
	INFO("All elements evaluated (no base-level short-circuit)");
	CHECK(CallCount == 3);
}

TEST_CASE("Mass::ElementMatcher::Traversal::NotPrefix", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (!ElemA()).Compile(FMassNoCompileArguments{});

	int32 CallCount = 0;
	bool bResult = TraverseExpression(Expr,
		[&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
		{
			++CallCount;
			return true;  // callback says "present"
		});

	INFO("!A with callback=true -> Not negates to false");
	CHECK_FALSE(bResult);
	INFO("Callback fired once for the negated element");
	CHECK(CallCount == 1);

	CallCount = 0;
	bResult = TraverseExpression(Expr,
		[&](const TMassDefaultExpressionDomain::FElementBase& /*Element*/, int32 /*Index*/) -> bool
		{
			++CallCount;
			return false;  // callback says "absent"
		});

	INFO("!A with callback=false -> Not negates to true");
	CHECK(bResult);
	INFO("Callback fired once in second traversal");
	CHECK(CallCount == 1);
}

// =======================================================================
// Compile-time expression data - masks and scope table
// =======================================================================

TEST_CASE("Mass::ElementMatcher::Expression::Compile::PerInstanceNarrowingMask::AllArchetype", "[Mass][ElementExpression][Matcher]")
{
	// TMassElement<T> has PerInstanceNarrowing = EPerInstanceNarrowing::Disabled by default.
	FMassExpression ExprA       = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});
	FMassExpression ExprAAndB   = (ElemA() && ElemB()).Compile(FMassNoCompileArguments{});
	FMassExpression ExprComplex = ((ElemA() || ElemB()) && ElemC()).Compile(FMassNoCompileArguments{});

	INFO("Single element -> mask 0");
	CHECK(ExprA.GetPerInstanceNarrowingMask() == uint64(0));
	INFO("A&&B -> mask 0");
	CHECK(ExprAAndB.GetPerInstanceNarrowingMask() == uint64(0));
	INFO("Complex -> mask 0");
	CHECK(ExprComplex.GetPerInstanceNarrowingMask() == uint64(0));
	INFO("HasPerInstanceNarrowing false for archetype expr");
	CHECK_FALSE(ExprComplex.HasPerInstanceNarrowing());
}

TEST_CASE("Mass::ElementMatcher::Expression::Compile::PureArchetypeScopeMask::AllArchetype", "[Mass][ElementExpression][Matcher]")
{
	// (A&&B)||(C&&D): two multi-element collectors -> two scopes, both pure archetype.
	FMassExpression Expr = ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(FMassNoCompileArguments{});

	const TConstArrayView<FMassExpression::FScopeEntry> Scopes = Expr.GetScopeTable();
	INFO("Two scopes for (A&&B)||(C&&D)");
	CHECK(Scopes.Num() == 2);

	const uint64 ExpectedMask = (1ULL << 0) | (1ULL << 1);
	INFO("Both scopes pure archetype");
	CHECK(Expr.GetPureArchetypeScopeMask() == ExpectedMask);
}

TEST_CASE("Mass::ElementMatcher::Expression::Compile::ScopeTable::TokenPositions", "[Mass][ElementExpression][Matcher]")
{
	// ((A||B)&&C)||(D&&E): two scopes (inner A||B uses no scope tokens).
	FMassExpression Expr = (((ElemA() || ElemB()) && ElemC()) || (ElemD() && ElemE())).Compile(FMassNoCompileArguments{});

	const TConstArrayView<FMassExpression::FScopeEntry> Scopes = Expr.GetScopeTable();
	INFO("Two scopes for ((A||B)&&C)||(D&&E)");
	CHECK(Scopes.Num() == 2);

	for (int32 Index = 0; Index < Scopes.Num(); ++Index)
	{
		CAPTURE(Index);
		INFO("OpenTokenPos < CloseTokenPos for each scope");
		CHECK(Scopes[Index].OpenTokenPos < Scopes[Index].CloseTokenPos);
	}
}

TEST_CASE("Mass::ElementMatcher::Expression::Compile::ScopeTable::NoScopes", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression ExprSingle = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});
	INFO("Single element -> no scopes");
	CHECK(ExprSingle.GetScopeTable().Num() == 0);
}

// =======================================================================
// TMassInstanceExpressionMatcher - cache and narrowing correctness
// =======================================================================

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::NonNarrowingUsesCacheAfterConstruct", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

	TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
	TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
	FMassMatchContext Context{ WithA };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("A present at construction -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	Context.AvailableTypes = WithoutA;
	INFO("Context mutated to remove A; cache keeps result true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ResetRebuildsCache", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = FMassExpressionBuilder(ElemA()).Compile(FMassNoCompileArguments{});

	TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
	TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
	FMassMatchContext ContextWithA{ WithA };
	FMassMatchContext ContextWithoutA{ WithoutA };

	FInstanceMatcher Matcher(Expr, ContextWithA);
	INFO("A present at construction -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	Matcher.ResetMatchArguments(ContextWithoutA);
	INFO("After reset to empty context -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));

	Matcher.ResetMatchArguments(ContextWithA);
	INFO("After reset back to context with A -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::NarrowingCalledPerMatch", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = FMassExpressionBuilder(
		FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& Element = GetTrackedElement(Expr, 0);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	Element.bInstanceResult = true;
	INFO("bInstanceResult=true -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	Element.bInstanceResult = false;
	INFO("bInstanceResult=false -> false (re-evaluated, not cached)");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));

	Element.bInstanceResult = true;
	INFO("bInstanceResult=true again -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::MixedCachedAndNarrowing", "[Mass][ElementExpression][Matcher]")
{
	// A (non-narrowing, index 0) && B (narrowing, index 1)
	FMassExpression Expr = (ElemA() && FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& ElementB = GetTrackedElement(Expr, 1);

	TArray<TWeakObjectPtr<const UScriptStruct>> WithA    = MakeAvailable<FTestFragment_Float>();
	TArray<TWeakObjectPtr<const UScriptStruct>> WithoutA = MakeAvailable<>();
	FMassMatchContext Context{ WithA };
	FInstanceMatcher Matcher(Expr, Context);

	ElementB.bInstanceResult = true;
	INFO("A cached true + B instance true -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	Context.AvailableTypes = WithoutA;
	INFO("A removed from context (cache holds true) + B instance true -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	ElementB.bInstanceResult = false;
	INFO("A cached true + B instance false -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::BothNarrowing", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr =
		(FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled) && //-V501
			 FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& EA = GetTrackedElement(Expr, 0);
	FTestElement& EB = GetTrackedElement(Expr, 1);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("A.Match() never called (narrowing)");
	CHECK(EA.MatchCalls == 0);
	INFO("B.Match() never called (narrowing)");
	CHECK(EB.MatchCalls == 0);
	INFO("Both narrowing -> narrowing required");
	CHECK(Matcher.IsNarrowingRequired());

	EA.bInstanceResult = true;
	EB.bInstanceResult = true;
	INFO("A=true && B=true -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("A.MatchInstance called");
	CHECK(EA.MatchInstanceCalls == 1);
	INFO("B.MatchInstance called");
	CHECK(EB.MatchInstanceCalls == 1);

	EA.MatchInstanceCalls = EB.MatchInstanceCalls = 0;
	EB.bInstanceResult = false;
	INFO("A=true && B=false -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));

	EA.MatchInstanceCalls = EB.MatchInstanceCalls = 0;
	EA.bInstanceResult = false;
	EB.bInstanceResult = true;
	INFO("A=false && B=true -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
	INFO("B skipped when A=false (AND short-circuit)");
	CHECK(EB.MatchInstanceCalls == 0);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::NarrowingOnLeft", "[Mass][ElementExpression][Matcher]")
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

	INFO("A.Match() never called (narrowing)");
	CHECK(EA.MatchCalls == 0);
	INFO("B.Match() called in Pass 1 (non-narrowing)");
	CHECK(EB.MatchCalls == 1);
	INFO("Narrowing required (A is narrowing and reachable)");
	CHECK(Matcher.IsNarrowingRequired());

	EA.bInstanceResult = true;
	INFO("A=true -> OR short-circuits -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("B.MatchInstance not called when A=true");
	CHECK(EB.MatchInstanceCalls == 0);

	EA.bInstanceResult = false;
	INFO("A=false -> B cached true -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("B.MatchInstance not called (non-narrowing, uses cache)");
	CHECK(EB.MatchInstanceCalls == 0);

	EB.bMatchResult = false;
	Matcher.ResetMatchArguments(Context);
	INFO("After reset with B=false: A=false -> B cached false -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::NegatedNarrowing", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (!FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& EA = GetTrackedElement(Expr, 0);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("Match() never called on narrowing element");
	CHECK(EA.MatchCalls == 0);
	INFO("Narrowing required");
	CHECK(Matcher.IsNarrowingRequired());

	EA.bInstanceResult = true;
	INFO("!A with A_instance=true -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
	INFO("MatchInstance called once");
	CHECK(EA.MatchInstanceCalls == 1);

	EA.bInstanceResult = false;
	INFO("!A with A_instance=false -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("MatchInstance called again");
	CHECK(EA.MatchInstanceCalls == 2);
}

// =======================================================================
// TMassInstanceExpressionMatcher - early-out: call count verification
// =======================================================================

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::EarlyOut::NonNarrowingMatchCalledOnce", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = FMassExpressionBuilder(
		FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled)).Compile(FMassNoCompileArguments{});
	FTestElement& Element = GetTrackedElement(Expr, 0);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("Match() called once during construction");
	CHECK(Element.MatchCalls == 1);
	INFO("MatchInstance() never called during construction");
	CHECK(Element.MatchInstanceCalls == 0);

	Matcher.Match(FMassEntityHandle{});
	Matcher.Match(FMassEntityHandle{});
	Matcher.Match(FMassEntityHandle{});

	INFO("Match() still exactly 1 after three Match(instance) calls");
	CHECK(Element.MatchCalls == 1);
	INFO("MatchInstance() never called for non-narrowing element");
	CHECK(Element.MatchInstanceCalls == 0);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::EarlyOut::NarrowingMatchNeverCalled", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = FMassExpressionBuilder(
		FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& Element = GetTrackedElement(Expr, 0);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("Match() never called for narrowing element during construction");
	CHECK(Element.MatchCalls == 0);
	INFO("MatchInstance() not called during construction");
	CHECK(Element.MatchInstanceCalls == 0);

	Matcher.Match(FMassEntityHandle{});
	INFO("Match() still 0 after first Match(instance)");
	CHECK(Element.MatchCalls == 0);
	INFO("MatchInstance() called once after first Match(instance)");
	CHECK(Element.MatchInstanceCalls == 1);

	Matcher.Match(FMassEntityHandle{});
	Matcher.Match(FMassEntityHandle{});
	INFO("Match() still 0 after three total calls");
	CHECK(Element.MatchCalls == 0);
	INFO("MatchInstance() called once per Match(instance) call");
	CHECK(Element.MatchInstanceCalls == 3);
}

// =======================================================================
// TShortCircuitExpressionTraversal - AND/OR short-circuit
// Verifies that SkipValue() fires for both leaf and scope operands,
// and that Not-prefixed operands are handled correctly.
// =======================================================================

// Table-driven: each case builds a fresh expression, sets bMatchResult per element,
// runs RunMatch, then verifies the overall result and MatchCalls per element.
TEST_CASE("Mass::ElementMatcher::ShortCircuit::Table", "[Mass][ElementExpression][Matcher]")
{
	const FMassNoCompileArguments Args{};
	const TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	auto T = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled); };

	struct FCase
	{
		const ANSICHAR* Name;
		TFunction<FMassExpression()> Build;
		TArray<bool> MatchResults;    // bMatchResult[i] per element, assigned in order
		bool bExpectedResult;
		TArray<int32> ExpectedCalls;  // MatchCalls[i] per element
	};

	const FCase Cases[] =
	{
		{ "Or: A||B, A=true",             [&](){ return (T() || T()).Compile(Args); }, {true, false}, true, {1, 0} }, //-V501
		{ "Or: A||(B&&C), A=true",        [&](){ return (T() || (T() && T())).Compile(Args); }, {true}, true, {1, 0, 0} },
		{ "And: A&&B, A=false",           [&](){ return (T() && T()).Compile(Args); }, {false, true}, false, {1, 0} }, //-V501
		{ "And: A&&(B||C), A=false",      [&](){ return (T() && (T() || T())).Compile(Args); }, {false}, false, {1, 0, 0} },
		{ "And: A&&(B||(C&&D)), A=false", [&](){ return (T() && (T() || (T() && T()))).Compile(Args); }, {false}, false, {1, 0, 0, 0} },
		{ "Not: A||!B, A=true",           [&](){ return (T() || !T()).Compile(Args); }, {true, false}, true,  {1, 0} },
		{ "And3: A&&B&&C, A=false",       [&](){ return (T() && T() && T()).Compile(Args); }, {false}, false, {1, 0, 0} },
		{ "And3: A&&B&&C, B=false",       [&](){ return (T() && T() && T()).Compile(Args); }, {true, false}, false, {1, 1, 0} },
		{ "Or3: A||B||C, A=true",         [&](){ return (T() || T() || T()).Compile(Args); }, {true}, true,  {1, 0, 0} },
		{ "Or3: A||B||C, B=true",         [&](){ return (T() || T() || T()).Compile(Args); }, {false, true}, true,  {1, 1, 0} },
		{ "NotLeft: !A||B, A=false",      [&](){ return (!T() || T()).Compile(Args); }, {false, true}, true,  {1, 0} },
		{ "NotBoth: !A||!B, A=false",     [&](){ return (!T() || !T()).Compile(Args); }, {false, true}, true, {1, 0} }, //-V501
	};

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.Name);
		FMassExpression Expr = Case.Build();
		for (int32 Index = 0; Index < Case.MatchResults.Num(); ++Index)
		{
			GetTrackedElement(Expr, Index).bMatchResult = Case.MatchResults[Index];
		}
		const bool bResult = RunMatch(Expr, Empty);
		{
			INFO("result");
			CHECK(bResult == Case.bExpectedResult);
		}
		for (int32 Index = 0; Index < Case.ExpectedCalls.Num(); ++Index)
		{
			CAPTURE(Index);
			INFO("element MatchCalls");
			CHECK(GetTrackedElement(Expr, Index).MatchCalls == Case.ExpectedCalls[Index]);
		}
	}
}

// =======================================================================
// TMassInstanceExpressionMatcher - scope cache
// =======================================================================

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::True", "[Mass][ElementExpression][Matcher]")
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
	INFO("Scope cached true -> Match returns true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("No additional Match() calls after construction");
	CHECK(EA.MatchCalls + EB.MatchCalls == MatchCallsAfterConstruct);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::False", "[Mass][ElementExpression][Matcher]")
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
	INFO("Scope cached false -> Match returns false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
	INFO("No additional Match() calls after construction");
	CHECK(EA.MatchCalls + EB.MatchCalls == CallsAfterConstruct);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::NegatedScope", "[Mass][ElementExpression][Matcher]")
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
	INFO("!(A&&B) with A&&B both matching -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
	INFO("Scope served from cache - no additional Match() calls");
	CHECK(EA.MatchCalls + EB.MatchCalls == MatchCallsAfterConstruct);

	EA.bMatchResult = false;
	Matcher.ResetMatchArguments(Context);
	INFO("!(A&&B) with A failing -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::OrSkipsNarrowingScope", "[Mass][ElementExpression][Matcher]")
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

	INFO("(A&&B) cached true || C_narrowing -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("C MatchInstance never called (OR short-circuit on cached scope)");
	CHECK(EC.MatchInstanceCalls == 0);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::MixedEntersNarrowing", "[Mass][ElementExpression][Matcher]")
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
	INFO("C MatchInstance called once per Match() call");
	CHECK(EC.MatchInstanceCalls == 2);
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::ScopeCache::ScopeBehindDecidingNarrowing", "[Mass][ElementExpression][Matcher]")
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
		{ TEXT("N || (N2 && (A && B))"), (Narrowing() || (Narrowing() && (Invariant() && Invariant()))).Compile(FMassNoCompileArguments{}) //-V501
			, true, false },
	};

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	const TArray<FMassEntityHandle> Handles = MakeFakeHandles(3);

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

			INFO(TCHAR_TO_UTF8(Case.Text) << " with N failing and the scope " << (bScopeResult ? "holding" : "failing"));
			CHECK(Matcher.IsNarrowingRequired());
			CHECK(Matcher.Match(FMassEntityHandle{}) == bExpected);
			INFO("Scope served from cache - no additional Match() calls");
			CHECK(EA.MatchCalls + EB.MatchCalls == MatchCallsAfterConstruct);

			TBitArray<> PassMask;
			Matcher.BatchMatchInstances(PassMask, Handles);
			REQUIRE(PassMask.Num() == Handles.Num());
			INFO("BatchMatchInstances answers what Match does");
			CHECK(PassMask.CountSetBits() == (bExpected ? Handles.Num() : 0));
		}
	}
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::MixedScope", "[Mass][ElementExpression][Matcher]")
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

	INFO("Mixed scope not cached: PureArchetypeScopeMask = 0");
	CHECK(Expr.GetPureArchetypeScopeMask() == uint64(0));
	INFO("A.Match() called in Pass 1");
	CHECK(EA.MatchCalls == 1);
	INFO("B.Match() not called (narrowing)");
	CHECK(EB.MatchCalls == 0);
	INFO("C.Match() called in Pass 1");
	CHECK(EC.MatchCalls == 1);

	EB.bInstanceResult = true;
	INFO("A=true(cached) && B=true(instance) -> scope true, C skipped");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("C.MatchInstance not called (OR short-circuit)");
	CHECK(EC.MatchInstanceCalls == 0);

	EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
	EB.bInstanceResult = false;
	INFO("A=true(cached) && B=false(instance) || C=true(cached) -> true");
	CHECK(Matcher.Match(FMassEntityHandle{}));

	EC.bMatchResult = false;
	Matcher.ResetMatchArguments(Context);
	EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
	EB.bInstanceResult = false;
	INFO("A=true && B=false || C=false -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));

	EA.bMatchResult = false;
	Matcher.ResetMatchArguments(Context);
	EB.MatchInstanceCalls = EC.MatchInstanceCalls = 0;
	INFO("A=false(cached) -> B skipped, C=false(cached) -> false");
	CHECK_FALSE(Matcher.Match(FMassEntityHandle{}));
	INFO("B.MatchInstance not called when A=false (AND short-circuit)");
	CHECK(EB.MatchInstanceCalls == 0);
}

// =======================================================================
// TMassInstanceExpressionMatcher - IsNarrowingRequired() flag
// =======================================================================

// Five single-assertion cases share: build expression, optionally set element 0
// bMatchResult, construct matcher, assert flag.  UpdatesAfterReset (multi-step
// reset) and EmptyExpression (also tests Match) remain as individual tests.
TEST_CASE("Mass::ElementMatcher::InstanceMatcher::Flag::Table", "[Mass][ElementExpression][Matcher]")
{
	const FMassNoCompileArguments Args{};
	const TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	auto Disabled = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled); };
	auto Enabled  = [](){ return FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled); };

	struct FCase
	{
		const ANSICHAR* Name;
		TFunction<FMassExpression()> Build;
		bool EA0MatchResult;  // bMatchResult for element 0 before constructing matcher
		bool bExpectedFlag;
	};

	const FCase Cases[] =
	{
		{ "PureArchetype: D&&D",           [&](){ return (Disabled() && Disabled()).Compile(Args); }, true,  false }, //-V501
		{ "NarrowingRequired: D&&E",       [&](){ return (Disabled() && Enabled()).Compile(Args); },  true,  true  },
		{ "NarrowingShortCircuited: D||E", [&](){ return (Disabled() || Enabled()).Compile(Args); },  true,  false },
		{ "FalseExpression: D",            [&](){ return FMassExpressionBuilder(Disabled()).Compile(Args); }, false, false },
		{ "SingleNarrowing: E",            [&](){ return FMassExpressionBuilder(Enabled()).Compile(Args); },  true,  true  },
	};

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.Name);
		FMassExpression Expr = Case.Build();
		GetTrackedElement(Expr, 0).bMatchResult = Case.EA0MatchResult;
		FInstanceMatcher Matcher(Expr, Context);
		CHECK(Matcher.IsNarrowingRequired() == Case.bExpectedFlag);
	}
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::Flag::UpdatesAfterReset", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr =
		(FTrackedTestElementBuilder(EPerInstanceNarrowing::Disabled) ||
		 FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled)).Compile(FMassNoCompileArguments{});
	FTestElement& EA = GetTrackedElement(Expr, 0);

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };

	EA.bMatchResult = true;
	FInstanceMatcher Matcher(Expr, Context);
	INFO("A=true -> B short-circuited -> IsNarrowingRequired()=false");
	CHECK_FALSE(Matcher.IsNarrowingRequired());

	EA.bMatchResult = false;
	Matcher.ResetMatchArguments(Context);
	INFO("A=false after reset -> B now needed -> IsNarrowingRequired()=true");
	CHECK(Matcher.IsNarrowingRequired());

	EA.bMatchResult = true;
	Matcher.ResetMatchArguments(Context);
	INFO("A=true after second reset -> IsNarrowingRequired()=false");
	CHECK_FALSE(Matcher.IsNarrowingRequired());
}

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::EmptyExpression", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr;

	TArray<TWeakObjectPtr<const UScriptStruct>> Empty = MakeAvailable<>();
	FMassMatchContext Context{ Empty };
	FInstanceMatcher Matcher(Expr, Context);

	INFO("Empty expression always matches");
	CHECK(Matcher.Match(FMassEntityHandle{}));
	INFO("Empty expression has no narrowing elements");
	CHECK_FALSE(Matcher.IsNarrowingRequired());
}

// =======================================================================
// MatchExpressionWithMask - bitmask contribution tracking
//
// Element callback returns {1<<Index, true} when the element's index is in
// the caller-supplied match set, {0, false} otherwise. This isolates the
// bitmask propagation logic from any domain-specific struct matching.
// =======================================================================

// NOT operands contribute 0 to the mask even when the expression matches.
// AND clears the accumulated mask on failure - no spurious bits leak through.
// Greedy OR: first matching branch wins; Inclusive OR: all matching branches contribute.
TEST_CASE("Mass::ElementMatcher::MaskMatch::Table", "[Mass][ElementExpression][Matcher]")
{
	const FMassNoCompileArguments Args{};
	const EMassExpressionContributionMode Greedy = EMassExpressionContributionMode::Greedy;
	const EMassExpressionContributionMode Inclusive = EMassExpressionContributionMode::Inclusive;

	struct FCase
	{
		const ANSICHAR* Name;
		TFunction<FMassExpression()> Build;
		TArray<bool> MatchResults;
		EMassExpressionContributionMode Mode;
		bool bExpectedMatched;
		uint64 ExpectedMask;
	};

	const FCase Cases[] =
	{
		{ "Empty",                      [&](){ return FMassExpression{}; }, {}, Greedy, true, 0 },
		{ "SingleElement_Match",        [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, {true}, Greedy, true, 1 },
		{ "SingleElement_NoMatch",      [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, {false}, Greedy, false, 0 },
		{ "And_BothMatch",              [&](){ return (ElemA() && ElemB()).Compile(Args); }, {true, true}, Greedy, true, 0b11 },
		{ "And_FirstFails",             [&](){ return (ElemA() && ElemB()).Compile(Args); }, {false, true}, Greedy, false, 0 },
		{ "And_SecondFails",            [&](){ return (ElemA() && ElemB()).Compile(Args); }, {true, false}, Greedy, false, 0 },
		{ "Not_AbsentContributesZero",  [&](){ return (!ElemA()).Compile(Args); }, {false}, Greedy, true, 0 },
		{ "Not_PresentFails",           [&](){ return (!ElemA()).Compile(Args); }, {true}, Greedy, false, 0 },
		{ "Not_And_Positive",           [&](){ return (!ElemA() && ElemB()).Compile(Args); }, {false, true}, Greedy, true, 0b10 },
		{ "Or_Greedy_FirstWins",        [&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, true}, Greedy, true, 0b01 },
		{ "Or_Greedy_SecondWins",       [&](){ return (ElemA() || ElemB()).Compile(Args); }, {false, true}, Greedy, true, 0b10 },
		{ "Or_Greedy_NeitherMatches",   [&](){ return (ElemA() || ElemB()).Compile(Args); }, {false, false}, Greedy, false, 0 },
		{ "Or_Inclusive_BothContribute",[&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, true}, Inclusive, true, 0b11 },
		{ "Or_Inclusive_OnlyOneMatches",[&](){ return (ElemA() || ElemB()).Compile(Args); }, {true, false}, Inclusive, true, 0b01 },
		{
			"AndOfOr_AndClears",
			[&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); },
			{true, false, true, true}, Greedy, true, 0b1100
		},
		{
			"AndOfOr_Inclusive_AllBranches",
			[&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); },
			{true, true, true, true}, Inclusive, true, 0b1111
		},
		{ "NotScope_ZerosMask",         [&](){ return (!(ElemA() && ElemB())).Compile(Args); }, {false, true}, Greedy, true, 0 },
	};

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.Name);
		const FMassExpressionBitmaskResult Result = RunMaskMatch(Case.Build(), Case.MatchResults, Case.Mode);
		{
			INFO("bMatched");
			CHECK(Result.bMatched == Case.bExpectedMatched);
		}
		{
			INFO("Mask");
			CHECK(Result.ContributingMask == Case.ExpectedMask);
		}
	}
}

// Verifies the always-evaluate contract of TExpressionTraversal (Inclusive mode):
// every element's callback must be called regardless of accumulated result, because
// ReadNextValue() advances the token cursor and must not be skipped via short-circuit.
// Greedy mode (TShortCircuitExpressionTraversal) skips B when A fails - included here
// to document the intended difference between the two modes.
TEST_CASE("Mass::ElementMatcher::MaskMatch::InclusiveAlwaysEvaluates", "[Mass][ElementExpression][Matcher]")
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
	INFO("Inclusive AND: both elements called even though A fails");
	CHECK(CallCount == 2);

	CallCount = 0;
	MatchExpressionWithMask(Expr, Callback, EMassExpressionContributionMode::Greedy);
	INFO("Greedy AND: B skipped when A fails");
	CHECK(CallCount == 1);
}

// =======================================================================
// ComputeExpressionMinPositive - minimum positive element count
// Ported from WidgetExpressionMatcherTests: same token-fold semantics,
// no domain-specific element evaluation needed.
// =======================================================================

// !!A: double negation cancels, so the element contributes its positive count.
// !!!A: net-negated, contributes 0.
TEST_CASE("Mass::ElementMatcher::MinPositive::Table", "[Mass][ElementExpression][Matcher]")
{
	const FMassNoCompileArguments Args{};

	struct FCase
	{
		const ANSICHAR* Name;
		TFunction<FMassExpression()> Build;
		uint8 Expected;
	};

	const FCase Cases[] =
	{
		{ "Empty",          [&](){ return FMassExpression{}; }, 0 },
		{ "A",              [&](){ return FMassExpressionBuilder(ElemA()).Compile(Args); }, 1 },
		{ "!A",             [&](){ return (!ElemA()).Compile(Args); }, 0 },
		{ "A&&B",           [&](){ return (ElemA() && ElemB()).Compile(Args); }, 2 },
		{ "A||B",           [&](){ return (ElemA() || ElemB()).Compile(Args); }, 1 },
		{ "A&&B&&C",        [&](){ return (ElemA() && ElemB() && ElemC()).Compile(Args); }, 3 },
		{ "A||B||C",        [&](){ return (ElemA() || ElemB() || ElemC()).Compile(Args); }, 1 },
		{ "!A&&B",          [&](){ return (!ElemA() && ElemB()).Compile(Args); }, 1 },
		{ "!(A&&B)",        [&](){ return (!(ElemA() && ElemB())).Compile(Args); }, 0 },
		{ "!!A",            [&](){ return (!(!ElemA())).Compile(Args); }, 1 },
		{ "!!(A&&B)",       [&](){ return (!( !(ElemA() && ElemB()) )).Compile(Args); }, 2 },
		{ "!!!A",           [&](){ return (!(!(!ElemA()))).Compile(Args); }, 0 },
		{ "(A&&B)||C",      [&](){ return ((ElemA() && ElemB()) || ElemC()).Compile(Args); }, 1 },
		{ "(A||B)&&C",      [&](){ return ((ElemA() || ElemB()) && ElemC()).Compile(Args); }, 2 },
		{ "(A&&B)||(C&&D)", [&](){ return ((ElemA() && ElemB()) || (ElemC() && ElemD())).Compile(Args); }, 2 },
	};

	for (const FCase& Case : Cases)
	{
		CAPTURE(Case.Name);
		CHECK(ComputeExpressionMinPositive(Case.Build()) == Case.Expected);
	}
}

// =======================================================================
// TMassInstanceExpressionMatcher - BatchMatchInstances
//
// Verifies the batch per-instance path: PassMask initialisation, correct
// bit-setting for failing instances, and the non-narrowing early-out.
// Uses FTrackedTestElement (uniform pass/fail) and FVariableInstanceElement
// (per-call result sequence) to exercise specific bit patterns.
// =======================================================================

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::NonNarrowingEarlyOut", "[Mass][ElementExpression][Matcher]")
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
	INFO("Non-narrowing -> IsNarrowingRequired() false");
	CHECK_FALSE(Matcher.IsNarrowingRequired());

	TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
	TBitArray<> PassMask;
	Matcher.BatchMatchInstances(PassMask, Handles);

	INFO("PassMask initialised to 5 bits");
	REQUIRE(PassMask.Num() == 5);
	for (int32 i = 0; i < 5; ++i)
	{
		CAPTURE(i);
		INFO("All bits set for non-narrowing expression (all pass)");
		CHECK(IsBitSet(PassMask, i));
	}
	INFO("MatchInstance never called (early out)");
	CHECK(Element.MatchInstanceCalls == 0);
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::AllInstancesPass", "[Mass][ElementExpression][Matcher]")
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

	INFO("PassMask has 5 bits");
	REQUIRE(PassMask.Num() == 5);
	for (int32 i = 0; i < 5; ++i)
	{
		CAPTURE(i);
		INFO("All bits set when every instance passes");
		CHECK(IsBitSet(PassMask, i));
	}
	INFO("MatchInstance called once per instance");
	CHECK(Element.MatchInstanceCalls == 5);
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::AllInstancesFail", "[Mass][ElementExpression][Matcher]")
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

	INFO("PassMask has 5 bits");
	REQUIRE(PassMask.Num() == 5);
	for (int32 i = 0; i < 5; ++i)
	{
		CAPTURE(i);
		INFO("All bits clear when every instance fails");
		CHECK_FALSE(IsBitSet(PassMask, i));
	}
	INFO("MatchInstance called once per instance");
	CHECK(Element.MatchInstanceCalls == 5);
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::MixedResults", "[Mass][ElementExpression][Matcher]")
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

	INFO("PassMask has 6 bits");
	REQUIRE(PassMask.Num() == 6);
	INFO("Bit 0 set   (instance 0 passes)");
	CHECK(IsBitSet(PassMask, 0));
	INFO("Bit 1 clear (instance 1 fails)");
	CHECK_FALSE(IsBitSet(PassMask, 1));
	INFO("Bit 2 set   (instance 2 passes)");
	CHECK(IsBitSet(PassMask, 2));
	INFO("Bit 3 clear (instance 3 fails)");
	CHECK_FALSE(IsBitSet(PassMask, 3));
	INFO("Bit 4 set   (instance 4 passes)");
	CHECK(IsBitSet(PassMask, 4));
	INFO("Bit 5 clear (instance 5 fails)");
	CHECK_FALSE(IsBitSet(PassMask, 5));
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::InitializesPassMask", "[Mass][ElementExpression][Matcher]")
{
	// BatchMatchInstances must resize AND wipe: the pre-fill below is all-set and larger than the batch,
	// while the batch itself is all-fail, so retaining any pre-existing bit shows up as a set bit.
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

	INFO("PassMask resized to match instance count");
	REQUIRE(PassMask.Num() == 4);
	for (int32 i = 0; i < 4; ++i)
	{
		CAPTURE(i);
		INFO("Pre-existing bits not retained - all clear after all-fail batch");
		CHECK_FALSE(IsBitSet(PassMask, i));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::LargeBatch::CrossWordBoundary", "[Mass][ElementExpression][Matcher]")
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

	INFO("PassMask has 40 bits");
	REQUIRE(PassMask.Num() == 40);
	for (int32 i = 0; i < 40; ++i)
	{
		CAPTURE(i);
		INFO("All 40 bits set (all instances pass)");
		CHECK(IsBitSet(PassMask, i));
	}
	INFO("MatchInstance called once per instance");
	CHECK(GetTrackedElement(Expr, 0).MatchInstanceCalls == 40);
}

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

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::AND::BothPass", "[Mass][ElementExpression][Matcher]")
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

	INFO("B evaluated for all 3 rows");
	CHECK(ElementB.MatchInstanceCalls == 3);
	REQUIRE(Results.Num() == 3);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows pass");
		CHECK(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::AND::MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("A evaluated all 4 rows");
	CHECK(ElementA.CallIndex == 4);
	INFO("B only evaluated the 2 A passed");
	CHECK(ElementB.MatchInstanceCalls == 2);
	REQUIRE(Results.Num() == 4);
	INFO("Row 0 fails (A failed it)");
	CHECK_FALSE(IsBitSet(Results, 0));
	INFO("Row 1 fails (A failed it)");
	CHECK_FALSE(IsBitSet(Results, 1));
	INFO("Row 2 passes (A+B passed)");
	CHECK(IsBitSet(Results, 2));
	INFO("Row 3 passes (A+B passed)");
	CHECK(IsBitSet(Results, 3));
}

// -----------------------------------------------------------------------
// OR - basic correctness
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::OR::BothFail", "[Mass][ElementExpression][Matcher]")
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

	INFO("B evaluated for all 3 rows");
	CHECK(ElementB.MatchInstanceCalls == 3);
	REQUIRE(Results.Num() == 3);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows fail");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::OR::MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("B only evaluated the 2 rows A failed");
	CHECK(GetVariableElement(Expr, 1).CallIndex == 2);
	REQUIRE(Results.Num() == 4);
	INFO("Row 0 passes (A passed it)");
	CHECK(IsBitSet(Results, 0));
	INFO("Row 1 passes (B passed it)");
	CHECK(IsBitSet(Results, 1));
	INFO("Row 2 fails (both failed it)");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes (A passed it)");
	CHECK(IsBitSet(Results, 3));
}

// -----------------------------------------------------------------------
// NOT - basic correctness
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::NOT::AllPassInverted", "[Mass][ElementExpression][Matcher]")
{
	FMassExpression Expr = (!FTrackedTestElementBuilder(EPerInstanceNarrowing::Enabled))
		.Compile(FMassNoCompileArguments{});
	GetTrackedElement(Expr, 0).bInstanceResult = true;

	TArray<FMassEntityHandle> Handles = MakeFakeHandles(3);
	TBitArray<> Results;
	const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
	FMassMatchContext Context{ Available };
	BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

	REQUIRE(Results.Num() == 3);
	for (int32 Index = 0; Index < 3; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows fail after NOT of all-pass");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::NOT::MixedBatch", "[Mass][ElementExpression][Matcher]")
{
	// !A where A passes {0,2,4} - those rows should fail after inversion.
	FMassExpression Expr = (!FVariableInstanceElementBuilder({true, false, true, false, true}))
		.Compile(FMassNoCompileArguments{});

	TArray<FMassEntityHandle> Handles = MakeFakeHandles(5);
	TBitArray<> Results;
	const TArray<TWeakObjectPtr<const UScriptStruct>> Available = MakeAvailable<>();
	FMassMatchContext Context{ Available };
	BatchMatchInstances(Results, Expr, Context, TConstArrayView<FMassEntityHandle>(Handles));

	REQUIRE(Results.Num() == 5);
	INFO("Row 0 fails  (!A, A passed)");
	CHECK_FALSE(IsBitSet(Results, 0));
	INFO("Row 1 passes (!A, A failed)");
	CHECK(IsBitSet(Results, 1));
	INFO("Row 2 fails  (!A, A passed)");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes (!A, A failed)");
	CHECK(IsBitSet(Results, 3));
	INFO("Row 4 fails  (!A, A passed)");
	CHECK_FALSE(IsBitSet(Results, 4));
}

// -----------------------------------------------------------------------
// Group 1 - Early exit: WorkMask reaches zero and SkipValue fires
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::EarlyExit::AND_FirstDecidesAll", "[Mass][ElementExpression][Matcher]")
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

	INFO("B never called - WorkMask exhausted after A");
	CHECK(ElementB.MatchInstanceCalls == 0);
	REQUIRE(Results.Num() == 4);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows fail");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::EarlyExit::OR_FirstDecidesAll", "[Mass][ElementExpression][Matcher]")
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

	INFO("B never called - WorkMask exhausted after A");
	CHECK(ElementB.MatchInstanceCalls == 0);
	REQUIRE(Results.Num() == 4);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows pass");
		CHECK(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::EarlyExit::AND_ThreeWay_MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("C never called - WorkMask exhausted by A then B");
	CHECK(ElementC.MatchInstanceCalls == 0);
	REQUIRE(Results.Num() == 4);
	for (int32 Index = 0; Index < 4; ++Index)
	{
		CAPTURE(Index);
		INFO("All rows fail");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
}

// -----------------------------------------------------------------------
// Group 2 - Compound / scoped expressions
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::Compound::AndOfOr_MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("C not called for row 2 (excluded by A||B)");
	CHECK(ElementC.MatchInstanceCalls == 3);
	REQUIRE(Results.Num() == 4);
	INFO("Row 0 passes");
	CHECK(IsBitSet(Results, 0));
	INFO("Row 1 passes");
	CHECK(IsBitSet(Results, 1));
	INFO("Row 2 fails");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes");
	CHECK(IsBitSet(Results, 3));
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::Compound::OrOfAnd_MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("C only called for 2 rows (A&&B) didn't decide");
	CHECK(GetVariableElement(Expr, 2).CallIndex == 2);
	REQUIRE(Results.Num() == 4);
	INFO("Row 0 passes");
	CHECK(IsBitSet(Results, 0));
	INFO("Row 1 passes");
	CHECK(IsBitSet(Results, 1));
	INFO("Row 2 fails");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes");
	CHECK(IsBitSet(Results, 3));
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::Compound::NOT_Scope_MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	REQUIRE(Results.Num() == 4);
	INFO("Row 0 fails  (!(A&&B), both passed)");
	CHECK_FALSE(IsBitSet(Results, 0));
	INFO("Row 1 fails  (!(A&&B), both passed)");
	CHECK_FALSE(IsBitSet(Results, 1));
	INFO("Row 2 passes (!(A&&B), B failed)");
	CHECK(IsBitSet(Results, 2));
	INFO("Row 3 passes (!(A&&B), B failed)");
	CHECK(IsBitSet(Results, 3));
}

// -----------------------------------------------------------------------
// Group 3 - Non-narrowing elements in batch expressions
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::NonNarrowing::CachedPass_AND_Narrowing", "[Mass][ElementExpression][Matcher]")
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

	INFO("B evaluated for all 4 rows (A cached-pass)");
	CHECK(GetVariableElement(Expr, 1).CallIndex == 4);
	REQUIRE(Results.Num() == 4);
	INFO("Row 0 passes");
	CHECK(IsBitSet(Results, 0));
	INFO("Row 1 fails");
	CHECK_FALSE(IsBitSet(Results, 1));
	INFO("Row 2 passes");
	CHECK(IsBitSet(Results, 2));
	INFO("Row 3 fails");
	CHECK_FALSE(IsBitSet(Results, 3));
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::NonNarrowing::Narrowing_OR_CachedFail", "[Mass][ElementExpression][Matcher]")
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

	REQUIRE(Results.Num() == 4);
	INFO("Row 0 fails  (A and B both failed)");
	CHECK_FALSE(IsBitSet(Results, 0));
	INFO("Row 1 passes (A passed it)");
	CHECK(IsBitSet(Results, 1));
	INFO("Row 2 fails  (A and B both failed)");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes (A passed it)");
	CHECK(IsBitSet(Results, 3));
}

// -----------------------------------------------------------------------
// Group 4 - Cross-word boundary (> 32 instances)
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::CrossWord::AND_MixedBatch", "[Mass][ElementExpression][Matcher]")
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

	INFO("B evaluated for the 32 rows A passed");
	CHECK(GetTrackedElement(Expr, 1).MatchInstanceCalls == 32);
	REQUIRE(Results.Num() == 40);
	for (int32 Index = 0; Index < 28; ++Index)
	{
		CAPTURE(Index);
		INFO("Rows 0-27 pass");
		CHECK(IsBitSet(Results, Index));
	}
	for (int32 Index = 28; Index < 36; ++Index)
	{
		CAPTURE(Index);
		INFO("Rows 28-35 fail (A failed them)");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
	for (int32 Index = 36; Index < 40; ++Index)
	{
		CAPTURE(Index);
		INFO("Rows 36-39 pass");
		CHECK(IsBitSet(Results, Index));
	}
}

// -----------------------------------------------------------------------
// Group 5 - Three-way operators at the same scope level
// -----------------------------------------------------------------------

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::ThreeWay::AND_ProgressiveWorkMask", "[Mass][ElementExpression][Matcher]")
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

	INFO("C only evaluated for the 2 rows both A and B passed");
	CHECK(ElementC.MatchInstanceCalls == 2);
	REQUIRE(Results.Num() == 5);
	INFO("Row 0 fails (A failed it)");
	CHECK_FALSE(IsBitSet(Results, 0));
	INFO("Row 1 fails (A failed it)");
	CHECK_FALSE(IsBitSet(Results, 1));
	INFO("Row 2 fails (B failed it)");
	CHECK_FALSE(IsBitSet(Results, 2));
	INFO("Row 3 passes (A+B+C passed)");
	CHECK(IsBitSet(Results, 3));
	INFO("Row 4 passes (A+B+C passed)");
	CHECK(IsBitSet(Results, 4));
}

TEST_CASE("Mass::ElementMatcher::BatchEvaluate::ThreeWay::OR_ProgressiveWorkMask", "[Mass][ElementExpression][Matcher]")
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

	INFO("C only called for 3 rows (A||B) didn't decide");
	CHECK(GetVariableElement(Expr, 2).CallIndex == 3);
	REQUIRE(Results.Num() == 5);
	INFO("Row 0 passes (A passed it)");
	CHECK(IsBitSet(Results, 0));
	INFO("Row 1 fails  (all three failed)");
	CHECK_FALSE(IsBitSet(Results, 1));
	INFO("Row 2 passes (B passed it)");
	CHECK(IsBitSet(Results, 2));
	INFO("Row 3 passes (C passed it)");
	CHECK(IsBitSet(Results, 3));
	INFO("Row 4 fails  (all three failed)");
	CHECK_FALSE(IsBitSet(Results, 4));
}

// =======================================================================
// Multi-element expression - scope table integrity and matcher correctness
// =======================================================================

TEST_CASE("Mass::ElementMatcher::Expression::Compile::MultiElement::ScopeTableIntegrity", "[Mass][ElementExpression][Matcher]")
{
	// A 5-element OR chain validates scope entry integrity and both matchers.
	// The code paths for scope table building and bitmask operations are identical
	// for any number of elements; 5 exercises nested scopes while remaining
	// expressible as a single compound statement (required to avoid an MSVC ADL
	// limitation when FCollector appears on both sides of || in a loop).
	FMassExpression Expr =
		(ElemA() || ElemB() || ElemC() || ElemD() || ElemE()).Compile(FMassNoCompileArguments{});

	INFO("NumElements == 5");
	CHECK(Expr.NumElements() == 5);
	INFO("HasPerInstanceNarrowing is false");
	CHECK_FALSE(Expr.HasPerInstanceNarrowing());
	INFO("PerInstanceNarrowingMask is 0");
	CHECK(Expr.GetPerInstanceNarrowingMask() == uint64(0));

	// Every scope entry must point to an actual ScopeOpen/ScopeClose in the token stream.
	TConstArrayView<EMassExpressionToken> Tokens = Expr.GetTokens();
	for (const auto& Entry : Expr.GetScopeTable())
	{
		INFO("OpenTokenPos in range");
		REQUIRE(static_cast<int32>(Entry.OpenTokenPos) < Tokens.Num());
		INFO("CloseTokenPos in range");
		REQUIRE(static_cast<int32>(Entry.CloseTokenPos) < Tokens.Num());
		INFO("Token at OpenTokenPos is ScopeOpen");
		CHECK(Tokens[Entry.OpenTokenPos] == EMassExpressionToken::ScopeOpen);
		INFO("Token at CloseTokenPos is ScopeClose");
		CHECK(Tokens[Entry.CloseTokenPos] == EMassExpressionToken::ScopeClose);
	}

	// Matcher correctness: ElemA present -> match, nothing -> no match.
	TArray<TWeakObjectPtr<const UScriptStruct>> WithA = MakeAvailable<FTestFragment_Float>();
	TArray<TWeakObjectPtr<const UScriptStruct>> Empty;
	INFO("5-elem OR with A present -> match");
	CHECK(RunMatch(Expr, WithA));
	INFO("5-elem OR with nothing -> no match");
	CHECK_FALSE(RunMatch(Expr, Empty));

	FMassMatchContext ContextWithA{ WithA };
	FInstanceMatcher InstanceMatcher(Expr, ContextWithA);
	INFO("No narrowing elements -> IsNarrowingRequired false");
	CHECK_FALSE(InstanceMatcher.IsNarrowingRequired());
}

// =======================================================================
// Narrowing scope nested inside AND with a pure-archetype operand
// =======================================================================

TEST_CASE("Mass::ElementMatcher::InstanceMatcher::NarrowingScopeInsideAnd", "[Mass][ElementExpression][Matcher]")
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
	INFO("(a) IsNarrowingRequired");
	CHECK(Matcher.IsNarrowingRequired());

	// (b) The Archetype element (index 1) had Match() called during cache build and was
	//     cached - MatchInstance() has not been called.
	FTestElement& Archetype = GetTrackedElement(Expr, 1);
	INFO("(b) Archetype.Match called once during cache build");
	CHECK(Archetype.MatchCalls == 1);
	INFO("(b) Archetype.MatchInstance not called during cache build");
	CHECK(Archetype.MatchInstanceCalls == 0);

	// (c) Calling Match(instance) should invoke MatchInstance on the Narrowing element.
	FTestElement& Narrowing = GetTrackedElement(Expr, 0);
	const FMassEntityHandle TestHandle{};
	Matcher.Match(TestHandle);
	INFO("(c) Narrowing.MatchInstance called during instance evaluation");
	CHECK(Narrowing.MatchInstanceCalls > 0);
	INFO("(c) Archetype.Match not called again (cache used)");
	CHECK(Archetype.MatchCalls == 1);
}

// =======================================================================
// BatchMatchInstances free function - non-narrowing archetype result
//
// The free function has no upstream archetype filter. When IsNarrowingRequired()
// is false it must still evaluate the archetype level explicitly and fill Results
// with that verdict uniformly, rather than defaulting every instance to a pass.
// =======================================================================

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::Free::NonNarrowing::ArchetypeFalse_AllFail", "[Mass][ElementExpression][Matcher]")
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

	INFO("Results has 5 bits");
	REQUIRE(Results.Num() == 5);
	for (int32 Index = 0; Index < 5; ++Index)
	{
		CAPTURE(Index);
		INFO("All instances fail when archetype-level match is false");
		CHECK_FALSE(IsBitSet(Results, Index));
	}
}

TEST_CASE("Mass::ElementMatcher::BatchMatchInstances::Free::NonNarrowing::ArchetypeTrue_AllPass", "[Mass][ElementExpression][Matcher]")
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

	INFO("Results has 5 bits");
	REQUIRE(Results.Num() == 5);
	for (int32 Index = 0; Index < 5; ++Index)
	{
		CAPTURE(Index);
		INFO("All instances pass when archetype-level match is true");
		CHECK(IsBitSet(Results, Index));
	}
}

} // namespace UE::Mass::LLT

UE_ENABLE_OPTIMIZATION_SHIP
