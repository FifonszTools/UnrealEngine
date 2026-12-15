// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

namespace UE::Mass
{

	inline FMassExpressionBitmaskResult::operator bool() const
	{
		return bMatched;
	}

	namespace Private
	{
		/** Stands in for FScopeCloseCallback in a traversal that has no use for scope results. */
		struct FIgnoreScopeClose
		{
		};

		/**
		 * Internal traversal helper for TraverseExpression and TMassInstanceExpressionMatcher::RebuildCache.
		 * All state — both permanent (expression, callback, slab pointers) and iteration
		 * (token/offset/element cursors) — lives in the struct. MatchRange and ReadNextValue
		 * operate directly on member state with no argument passing.
		 * Single-use: construct, call Match() once, discard.
		 *
		 * TResult is the return type that propagates through AND/OR/NOT.
		 * Semantics are supplied by TResult itself via CMassExpressionResult.
		 * For bool these collapse to the built-in operators with no overhead.
		 *
		 * FScopeCloseCallback is called when any scope closes, receiving the scope's ScopeTable index and boolean result.
		 * Every scope closes exactly once per Match(), since no operand is skipped.
		 * With FIgnoreScopeClose the traversal does no scope bookkeeping at all.
		 */
		template<CMassExpressionResult TResult, typename TExpression, typename FElementCheckCallback, typename FScopeCloseCallback>
			requires CMassExpressionElementCallback<FElementCheckCallback, TExpression, TResult>
		struct TExpressionTraversal
		{
			using FElementBase = std::decay_t<decltype(std::declval<const TExpression&>().GetElement(0))>;

			TExpressionTraversal(
				const TExpression& InExpression,
				FElementCheckCallback& InElementCheckCallback,
				FScopeCloseCallback& InScopeCloseCallback)
				: Expression(InExpression)
				, ElementCheckCallback(InElementCheckCallback)
				, ScopeCloseCallback(InScopeCloseCallback)
				, SlabBase(InExpression.GetSlabBase())
				, ElementOffsetsBase(InExpression.GetElementOffsets().GetData())
			{
			}

			TResult Match()
			{
				TokenIndex = 0;
				OffsetCursor = ElementOffsetsBase;
				ElementIndex = 0;
				NextScopeIndex = 0;
				return MatchRange();
			}

		private:
			// Permanent state — set at construction.
			const TExpression& Expression;
			FElementCheckCallback& ElementCheckCallback;
			FScopeCloseCallback& ScopeCloseCallback;
			const uint8* SlabBase;
			const uint16* ElementOffsetsBase;

			// Iteration state — initialised by Match(), advanced during traversal.
			int32 TokenIndex = 0;
			const uint16* OffsetCursor = nullptr;
			int32 ElementIndex = 0;
			int32 NextScopeIndex = 0;

			TResult MatchRange()
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				TResult Result = ReadNextValue();

				while (TokenIndex < NumTokens)
				{
					const EMassExpressionToken Token = Tokens[TokenIndex++];
					switch (Token)
					{
					case EMassExpressionToken::And:
						// ReadNextValue() is on the left intentionally: TExpressionTraversal is the
						// always-evaluate traversal and must advance the cursor for every operand.
						// If the order were Result && ReadNextValue(), built-in bool short-circuit would
						// skip ReadNextValue() when Result is already false, stalling the cursor.
						// Safe because TResult's && and || are assumed symmetric/commutative.
						Result = ReadNextValue() && Result;
						break;
					case EMassExpressionToken::Or:
						// Same reasoning as And above — ReadNextValue() must be on the left.
						Result = ReadNextValue() || Result;
						break;
					case EMassExpressionToken::ScopeClose:
						return Result;
					default:
						checkf(false, TEXT("TraverseExpression: unexpected token %d at index %d."),
							static_cast<int32>(Token), TokenIndex - 1);
						return Result;
					}
				}
				return Result;
			}

			TResult ReadNextValue()
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				// Consume all leading Not tokens; an even count cancels out.
				bool bNegate = false;
				while (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::Not)
				{
					bNegate = !bNegate;
					++TokenIndex;
				}

				TResult Result;
				if (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					++TokenIndex;
					if constexpr (std::is_same_v<FScopeCloseCallback, FIgnoreScopeClose>)
					{
						Result = MatchRange();
					}
					else
					{
						// Compile() numbers scopes in ScopeOpen token order and every ScopeOpen is read here, so the n-th one read is scope n
						const int32 ScopeIndex = NextScopeIndex++;
						Result = MatchRange();
						ScopeCloseCallback(ScopeIndex, static_cast<bool>(Result));
					}
				}
				else
				{
					const FElementBase& Element = *reinterpret_cast<const FElementBase*>(SlabBase + *OffsetCursor);
					Result = ElementCheckCallback(Element, ElementIndex);
					++OffsetCursor;
					++ElementIndex;
				}

				return bNegate ? !Result : Result;
			}
		};

		/**
		 * Short-circuit traversal used by concrete matchers' Match() implementations.
		 * Identical to TExpressionTraversal except MatchRange() short-circuits AND/OR:
		 * when the result is already determined, the remaining operand is skipped via
		 * SkipValue() rather than evaluated.
		 *
		 * TExpressionTraversal (and thus TraverseExpression) is deliberately kept without
		 * short-circuit — it guarantees every element callback fires, which TraverseExpression
		 * documents and the traversal call-count tests assert.
		 *
		 * Short-circuit decisions use static_cast<bool>(Result) to extract the boolean
		 * from TResult without invoking TResult::operator!. AND combination when both sides
		 * are evaluated uses TResult::operator&&. OR short-circuit assigns the RHS result
		 * directly when LHS is false — operator|| is not required by this traversal.
		 * For bool these all collapse to built-in operations with no overhead.
		 *
		 * An optional FScopeCloseCallback (default no-op) is called when any scope closes,
		 * receiving the scope's ScopeTable index and boolean result.
		 *
		 * The ScopeTable is assumed sorted by OpenTokenPos (guaranteed by FCollector::Compile).
		 * FindScopeByOpenPosition exploits this with a forward cursor rather than a linear scan.
		 */
		template<CMassExpressionResult TResult, typename TExpression, typename FElementCheckCallback, typename FScopeCloseCallback>
			requires CMassExpressionElementCallback<FElementCheckCallback, TExpression, TResult>
		struct TShortCircuitExpressionTraversal
		{
			using FElementBase = std::decay_t<decltype(std::declval<const TExpression&>().GetElement(0))>;
			using FScopeEntry  = typename TExpression::FScopeEntry;

			TShortCircuitExpressionTraversal(
				const TExpression& InExpression,
				FElementCheckCallback& InElementCheckCallback,
				FScopeCloseCallback& InScopeCloseCallback)
				: Expression(InExpression)
				, ElementCheckCallback(InElementCheckCallback)
				, ScopeCloseCallback(InScopeCloseCallback)
				, ScopeTable(InExpression.GetScopeTable())
				, SlabBase(InExpression.GetSlabBase())
				, ElementOffsetsBase(InExpression.GetElementOffsets().GetData())
			{
			}

			TResult Match()
			{
				TokenIndex = 0;
				OffsetCursor = ElementOffsetsBase;
				ElementIndex = 0;
				ScopeCursor = 0;
				return MatchRange(-1);
			}

		protected:
			// Permanent state.
			const TExpression& Expression;
			FElementCheckCallback& ElementCheckCallback;
			FScopeCloseCallback& ScopeCloseCallback;
			TConstArrayView<FScopeEntry> ScopeTable;
			const uint8* SlabBase;
			const uint16* ElementOffsetsBase;

			// Iteration state.
			int32 TokenIndex = 0;
			const uint16* OffsetCursor = nullptr;
			int32 ElementIndex = 0;
			int32 ScopeCursor = 0;

			// Locates the ScopeTable entry whose OpenTokenPos == Position using a forward cursor.
			// The ScopeTable is sorted by OpenTokenPos and traversal is strictly left-to-right,
			// so each call returns a position at or ahead of the previous call — O(1) amortized.
			int32 FindScopeByOpenPosition(int32 Position)
			{
				while (ScopeCursor < ScopeTable.Num() && ScopeTable[ScopeCursor].OpenTokenPos < static_cast<uint8>(Position))
				{
					++ScopeCursor;
				}
				if (ScopeCursor < ScopeTable.Num() && ScopeTable[ScopeCursor].OpenTokenPos == static_cast<uint8>(Position))
				{
					return ScopeCursor++;
				}
				return -1;
			}

			// Advances all cursors past the next operand without calling any callback.
			void SkipValue()
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				// Skip all leading Not tokens — their negation effect is irrelevant when skipping.
				while (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::Not)
				{
					++TokenIndex;
				}

				if (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					const int32 FoundIndex = FindScopeByOpenPosition(TokenIndex);
					checkf(FoundIndex >= 0, TEXT("TShortCircuitExpressionTraversal: ScopeOpen at %d not found in ScopeTable."), TokenIndex);
					const FScopeEntry& Scope = ScopeTable[FoundIndex];
					TokenIndex    = Scope.CloseTokenPos + 1;
					OffsetCursor += Scope.ElementCount;
					ElementIndex += Scope.ElementCount;
				}
				else
				{
					++OffsetCursor;
					++ElementIndex;
				}
			}

			TResult MatchRange(int32 OpenedByScopeIndex)
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				TResult Result = ReadNextValue();

				while (TokenIndex < NumTokens)
				{
					const EMassExpressionToken Token = Tokens[TokenIndex++];
					switch (Token)
					{
					case EMassExpressionToken::And:
						if (static_cast<bool>(Result))
						{
							Result = Result && ReadNextValue();
						}
						else
						{
							SkipValue();
						}
						break;
					case EMassExpressionToken::Or:
						if (!static_cast<bool>(Result))
						{
							Result = ReadNextValue();
						}
						else
						{
							SkipValue();
						}
						break;
					case EMassExpressionToken::ScopeClose:
						ScopeCloseCallback(OpenedByScopeIndex, static_cast<bool>(Result));
						return Result;
					default:
						checkf(false, TEXT("TShortCircuitExpressionTraversal: unexpected token %d at index %d."),
							static_cast<int32>(Token), TokenIndex - 1);
						return Result;
					}
				}
				return Result;
			}

			virtual TResult ReadNextValue()
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				// Consume all leading Not tokens; an even count cancels out.
				bool bNegate = false;
				while (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::Not)
				{
					bNegate = !bNegate;
					++TokenIndex;
				}

				TResult Result;
				if (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					const int32 ScopeIndex = FindScopeByOpenPosition(TokenIndex);
					++TokenIndex;
					Result = MatchRange(ScopeIndex);
				}
				else
				{
					const FElementBase& Element = *reinterpret_cast<const FElementBase*>(SlabBase + *OffsetCursor);
					Result = ElementCheckCallback(Element, ElementIndex);
					++OffsetCursor;
					++ElementIndex;
				}

				return bNegate ? !Result : Result;
			}
		};

		/**
		 * Extends TShortCircuitExpressionTraversal with a scope-cache check at ScopeOpen.
		 * When a pure-archetype scope is encountered, its cached result is returned immediately
		 * without entering the scope or calling any element callbacks.
		 * Always operates on bool — TResult is fixed to bool in the base class instantiation.
		 */
		template<typename TExpression, typename FElementCheckCallback, typename FScopeCloseCallback>
		struct TNarrowMatchTraversal final
			: public TShortCircuitExpressionTraversal<bool, TExpression, FElementCheckCallback, FScopeCloseCallback>
		{
			using Super = TShortCircuitExpressionTraversal<bool, TExpression, FElementCheckCallback, FScopeCloseCallback>;
			using typename Super::FScopeEntry;

			TNarrowMatchTraversal(
				const TExpression& InExpression,
				FElementCheckCallback& InElementCheckCallback,
				FScopeCloseCallback& InScopeCloseCallback,
				uint64 InPureArchetypeScopeMask,
				uint64 InCachedScopeResults)
				: Super(InExpression, InElementCheckCallback, InScopeCloseCallback)
				, PureArchetypeScopeMask(InPureArchetypeScopeMask)
				, CachedScopeResults(InCachedScopeResults)
			{
			}

		private:
			uint64 PureArchetypeScopeMask;
			uint64 CachedScopeResults;

			bool IsPureArchetypeScope(int32 ScopeIndex) const
			{
				checkSlow(ScopeIndex < 64);
				return ((PureArchetypeScopeMask >> ScopeIndex) & 1) != 0;
			}

			bool CachedScopeResultFor(int32 ScopeIndex) const
			{
				checkSlow(ScopeIndex < 64);
				return ((CachedScopeResults >> ScopeIndex) & 1) != 0;
			}

			bool ReadNextValue() override
			{
				TConstArrayView<EMassExpressionToken> Tokens = Super::Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				// Consume all leading Not tokens; an even count cancels out.
				bool bNegate = false;
				while (Super::TokenIndex < NumTokens && Tokens[Super::TokenIndex] == EMassExpressionToken::Not)
				{
					bNegate = !bNegate;
					++Super::TokenIndex;
				}

				bool bResult;
				if (Super::TokenIndex < NumTokens && Tokens[Super::TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					// FindScopeByOpenPosition returns -1 when this scope has no entry in the scope table.
					const int32 ScopeIndex = Super::FindScopeByOpenPosition(Super::TokenIndex);
					if (ScopeIndex >= 0 && IsPureArchetypeScope(ScopeIndex))
					{
						bResult = CachedScopeResultFor(ScopeIndex);
						const FScopeEntry& Scope = Super::ScopeTable[ScopeIndex];
						Super::TokenIndex    = Scope.CloseTokenPos + 1;
						Super::OffsetCursor += Scope.ElementCount;
						Super::ElementIndex += Scope.ElementCount;
					}
					else
					{
						++Super::TokenIndex;
						bResult = Super::MatchRange(ScopeIndex);
					}
				}
				else
				{
					const typename Super::FElementBase& Element =
						*reinterpret_cast<const typename Super::FElementBase*>(Super::SlabBase + *Super::OffsetCursor);
					bResult = Super::ElementCheckCallback(Element, Super::ElementIndex);
					++Super::OffsetCursor;
					++Super::ElementIndex;
				}

				return bNegate ? !bResult : bResult;
			}
		};

		/**
		 * Batch expression traversal implementing the two-mask model:
		 *   ResultMask  (bit i=1 — instance i passes the expression evaluated so far)
		 *   WorkMask    (bit i=1 — instance i still needs evaluation at this scope level)
		 *
		 * AND: WorkMask &= ResultMask before next operand; ResultMask &= ElemResult after.
		 * OR:  WorkMask &= ~ResultMask before next operand; ResultMask |= ElemResult after.
		 * NOT: ElemResult = ~ElemResult & WorkMask after evaluating the sub-expression.
		 *
		 * When WorkMask reaches all-zeros after a WorkMask update, the remaining operands
		 * at that scope level are skipped (short-circuit at the instance-batch level).
		 *
		 * ElementBatchCallback signature:
		 *   void(const FElementBase&, int32 ElementIndex,
		 *        FMassExpressionFrameMask& ElemResult, const FMassExpressionFrameMask& WorkMask)
		 * The callback writes 1 (passes) or 0 (fails) into ElemResult for each WorkMask instance.
		 * ElemResult is already zero-initialized on entry; non-WorkMask bits are ignored.
		 */
		template<typename TExpression, typename FElementBatchCallback>
		struct TBatchExpressionTraversal
		{
			using FElementBase = std::decay_t<decltype(std::declval<const TExpression&>().GetElement(0))>;
			using FScopeEntry = typename TExpression::FScopeEntry;

			TBatchExpressionTraversal(
				const TExpression& InExpression,
				FElementBatchCallback& InCallback,
				int32 InNumInstances)
				: Expression(InExpression)
				, ElementCallback(InCallback)
				, SlabBase(InExpression.GetSlabBase())
				, ElementOffsetsBase(InExpression.GetElementOffsets().GetData())
				, OffsetCursor(nullptr)
				, ScopeTable(InExpression.GetScopeTable())
				, NumInstances(InNumInstances)
				, TokenIndex(0)
				, ElementIndex(0)
				, ScopeCursor(0)
			{}

			// Runs the full traversal on FMemStack and copies the result to PassMask (heap) on exit.
			void Match(FMassExpressionMask& PassMask)
			{
				TokenIndex = 0;
				OffsetCursor = ElementOffsetsBase;
				ElementIndex = 0;
				ScopeCursor = 0;

				FMemMark Mark(FMemStack::Get());
				FMassExpressionFrameMask WorkMask;
				WorkMask.Init(true, NumInstances);
				FMassExpressionFrameMask InternalResult;
				InternalResult.Init(false, NumInstances);
				MatchRange(InternalResult, WorkMask);
				PassMask = InternalResult;
			}

			// FMemStack overload: PassMask must be pre-initialized to NumInstances bits by the caller.
			// Writes the result directly into PassMask without an internal copy.
			void Match(FMassExpressionFrameMask& PassMask)
			{
				TokenIndex = 0;
				OffsetCursor = ElementOffsetsBase;
				ElementIndex = 0;
				ScopeCursor = 0;

				FMemMark Mark(FMemStack::Get());
				FMassExpressionFrameMask WorkMask;
				WorkMask.Init(true, NumInstances);
				MatchRange(PassMask, WorkMask);
			}

		private:
			// 8-byte members grouped first to avoid inter-member padding.
			const TExpression& Expression;
			FElementBatchCallback& ElementCallback;
			const uint8* SlabBase;
			const uint16* ElementOffsetsBase;
			const uint16* OffsetCursor;
			// TConstArrayView contains a pointer (8 bytes) + int32 (4 bytes), padded to 16.
			TConstArrayView<FScopeEntry> ScopeTable;
			// 4-byte members grouped together.
			int32 NumInstances;
			int32 TokenIndex;
			int32 ElementIndex;
			int32 ScopeCursor;

			int32 FindScopeByOpenPosition(int32 Position)
			{
				while (ScopeCursor < ScopeTable.Num() && ScopeTable[ScopeCursor].OpenTokenPos < static_cast<uint8>(Position))
				{
					++ScopeCursor;
				}
				if (ScopeCursor < ScopeTable.Num() && ScopeTable[ScopeCursor].OpenTokenPos == static_cast<uint8>(Position))
				{
					return ScopeCursor++;
				}
				return -1;
			}

			void SkipValue()
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();
				while (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::Not)
				{
					++TokenIndex;
				}
				if (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					const int32 FoundIndex = FindScopeByOpenPosition(TokenIndex);
					checkf(FoundIndex >= 0, TEXT("TBatchExpressionTraversal: ScopeOpen not found in ScopeTable."));
					const FScopeEntry& Scope = ScopeTable[FoundIndex];
					TokenIndex = Scope.CloseTokenPos + 1;
					OffsetCursor += Scope.ElementCount;
					ElementIndex += Scope.ElementCount;
				}
				else
				{
					++OffsetCursor;
					++ElementIndex;
				}
			}

			// Fills ElemResult (zeroed on entry) for WorkMask instances; applies NOT if flagged.
			void ReadNextValue(FMassExpressionFrameMask& ElemResult, const FMassExpressionFrameMask& WorkMask)
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				bool bNegate = false;
				while (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::Not)
				{
					bNegate = !bNegate;
					++TokenIndex;
				}

				ElemResult.Init(false, NumInstances);

				if (TokenIndex < NumTokens && Tokens[TokenIndex] == EMassExpressionToken::ScopeOpen)
				{
					++TokenIndex;
					MatchRange(ElemResult, WorkMask);
				}
				else
				{
					const FElementBase& Element = *reinterpret_cast<const FElementBase*>(SlabBase + *OffsetCursor);
					ElementCallback(Element, ElementIndex, ElemResult, WorkMask);
					++OffsetCursor;
					++ElementIndex;
				}

				if (bNegate)
				{
					// ElemResult = ~ElemResult & WorkMask (invert within active instances only).
					// CombineWithBinaryOp calls Op(this_word, other_word): InA=ElemResult, InB=WorkMask.
					ElemResult.CombineWithBinaryOp(WorkMask, EBitwiseOperatorFlags::MaxSize,
						[](uint32 InA, uint32 InB)
						{
							return ~InA & InB;
						});
				}
			}

			// WorkMask is passed by const ref. A mutable copy is made under the FMemMark so both
			// MutableWorkMask and ElemResult are freed on FMemStack when MatchRange returns.
			void MatchRange(FMassExpressionFrameMask& ResultMask, const FMassExpressionFrameMask& WorkMask)
			{
				TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
				const int32 NumTokens = Tokens.Num();

				ReadNextValue(ResultMask, WorkMask);

				FMemMark Mark(FMemStack::Get());
				FMassExpressionFrameMask MutableWorkMask = WorkMask;
				FMassExpressionFrameMask ElemResult;

				while (TokenIndex < NumTokens)
				{
					const EMassExpressionToken Token = Tokens[TokenIndex++];

					if (Token == EMassExpressionToken::ScopeClose)
					{
						return;
					}

					if (Token == EMassExpressionToken::And)
					{
						// Reset MutableWorkMask to instances currently passing. Necessary for mixed AND/OR
						// sequences (e.g. [Or, And]): after OR, MutableWorkMask holds instances still failing,
						// but AND must evaluate all currently-passing instances.
						MutableWorkMask = ResultMask;
						if (MutableWorkMask.FindFrom(true, 0) == INDEX_NONE)
						{
							SkipValue();
							continue;
						}
						ReadNextValue(ElemResult, MutableWorkMask);
						ResultMask.CombineWithBitwiseAND(ElemResult, EBitwiseOperatorFlags::MaxSize);
					}
					else if (Token == EMassExpressionToken::Or)
					{
						// Drop instances that already pass; skip next operand if nothing remains.
						// CombineWithBinaryOp calls Op(this_word, other_word): InA=MutableWorkMask, InB=ResultMask.
						MutableWorkMask.CombineWithBinaryOp(ResultMask, EBitwiseOperatorFlags::MaxSize,
							[](uint32 InA, uint32 InB)
							{
								return InA & ~InB;
							});
						if (MutableWorkMask.FindFrom(true, 0) == INDEX_NONE)
						{
							SkipValue();
							continue;
						}
						ReadNextValue(ElemResult, MutableWorkMask);
						ResultMask.CombineWithBitwiseOR(ElemResult, EBitwiseOperatorFlags::MaxSize);
					}
					else
					{
						checkf(false, TEXT("TBatchExpressionTraversal: unexpected token %d at index %d."),
							static_cast<int32>(Token), TokenIndex - 1);
					}
				}
			}
		};

	} // namespace Private

	// ---------------------------------------------------------------------------
	// FMassExpressionBitmaskResult operators
	// ---------------------------------------------------------------------------

	inline FMassExpressionBitmaskResult operator!(FMassExpressionBitmaskResult Value)
	{
		return FMassExpressionBitmaskResult{ 0, !Value.bMatched };
	}

	inline FMassExpressionBitmaskResult operator&&(FMassExpressionBitmaskResult Left, FMassExpressionBitmaskResult Right)
	{
		const bool bMatched = Left.bMatched && Right.bMatched;
		return FMassExpressionBitmaskResult{ bMatched ? Left.ContributingMask | Right.ContributingMask : 0u, bMatched };
	}

	inline FMassExpressionBitmaskResult operator||(FMassExpressionBitmaskResult Left, FMassExpressionBitmaskResult Right)
	{
		return FMassExpressionBitmaskResult{
			(Left.bMatched ? Left.ContributingMask : 0u) | (Right.bMatched ? Right.ContributingMask : 0u),
			Left.bMatched || Right.bMatched
		};
	}

	// ---------------------------------------------------------------------------
	// TraverseExpression
	// ---------------------------------------------------------------------------

	template<CMassExpression TExpression, typename FElementCheckCallback>
		requires requires(FElementCheckCallback Callback, const TExpression& Expr, int32 Index)
		{
			{ Callback(Expr.GetElement(Index), Index) } -> CConvertibleTo<bool>;
		}
	bool TraverseExpression(const TExpression& Expression, FElementCheckCallback&& ElementCheckCallback)
	{
		TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();

		if (Tokens.IsEmpty())
		{
			return Expression.NumElements() != 1 || ElementCheckCallback(Expression.GetElement(0), 0);
		}

		Private::FIgnoreScopeClose IgnoreScopeClose;
		return Private::TExpressionTraversal<bool, TExpression, FElementCheckCallback, Private::FIgnoreScopeClose>(
			Expression, ElementCheckCallback, IgnoreScopeClose).Match();
	}

	// ---------------------------------------------------------------------------
	// MatchExpressionWithMask
	// ---------------------------------------------------------------------------

	template<CMassExpression TExpression, typename FElementCheckCallback>
		requires CMassExpressionElementCallback<FElementCheckCallback, TExpression, FMassExpressionBitmaskResult>
	FMassExpressionBitmaskResult MatchExpressionWithMask(
		const TExpression& Expression, FElementCheckCallback&& ElementCheckCallback, EMassExpressionContributionMode ContributionMode)
	{
		if (Expression.IsEmpty())
		{
			return FMassExpressionBitmaskResult{0, true};
		}

		TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
		if (Tokens.IsEmpty())
		{
			// Single element, no operators — result applies regardless of contribution mode.
			return ElementCheckCallback(Expression.GetElement(0), 0);
		}

		if (ContributionMode == EMassExpressionContributionMode::Greedy)
		{
			// Greedy: short-circuit OR — first matching branch contributes; remaining branches are skipped.
			auto NoOpScopeClose = [](int32 /*ScopeIndex*/, bool /*bResult*/) {};
			return Private::TShortCircuitExpressionTraversal<
				FMassExpressionBitmaskResult, TExpression, FElementCheckCallback, decltype(NoOpScopeClose)>(
				Expression, ElementCheckCallback, NoOpScopeClose).Match();
		}
		else // Inclusive
		{
			// Inclusive: always-evaluate OR — all matching branches union their masks.
			Private::FIgnoreScopeClose IgnoreScopeClose;
			return Private::TExpressionTraversal<
				FMassExpressionBitmaskResult, TExpression, FElementCheckCallback, Private::FIgnoreScopeClose>(
				Expression, ElementCheckCallback, IgnoreScopeClose).Match();
		}
	}

	// ---------------------------------------------------------------------------
	// ComputeExpressionMinPositive
	// ---------------------------------------------------------------------------

	namespace Private
	{
		// Carries both polarities so negation can swap them without losing information.
		struct FMinPair
		{
			uint8 WhenTrue; // Minimum positive elements needed for the expression to be true.
			uint8 WhenFalse; // Minimum positive elements needed for the expression to be false.
		};

		template<typename TExpression>
		FMinPair MinPositive_Range(TConstArrayView<EMassExpressionToken> Tokens, int32& Index);

		template<typename TExpression>
		FMinPair MinPositive_NextValue(TConstArrayView<EMassExpressionToken> Tokens, int32& Index)
		{
			if (Index >= Tokens.Num())
			{
				return {1, 0};
			}
			bool bNegated = false;
			while (Index < Tokens.Num() && Tokens[Index] == EMassExpressionToken::Not)
			{
				bNegated = !bNegated;
				++Index;
			}
			if (Index < Tokens.Num() && Tokens[Index] == EMassExpressionToken::ScopeOpen)
			{
				++Index;
				const FMinPair Pair = MinPositive_Range<TExpression>(Tokens, Index);
				checkSlow(Index < Tokens.Num() && Tokens[Index] == EMassExpressionToken::ScopeClose);
				++Index; // consume ScopeClose
				return bNegated ? FMinPair{Pair.WhenFalse, Pair.WhenTrue} : Pair;
			}
			return bNegated ? FMinPair{0, 1} : FMinPair{1, 0};
		}

		template<typename TExpression>
		FMinPair MinPositive_Range(TConstArrayView<EMassExpressionToken> Tokens, int32& Index)
		{
			FMinPair Lhs = MinPositive_NextValue<TExpression>(Tokens, Index);
			while (Index < Tokens.Num() && Tokens[Index] != EMassExpressionToken::ScopeClose)
			{
				const EMassExpressionToken Op = Tokens[Index++];
				const FMinPair Rhs = MinPositive_NextValue<TExpression>(Tokens, Index);
				if (Op == EMassExpressionToken::And)
				{
					// AND is true when both sides are true; false when either side is false.
					Lhs = {static_cast<uint8>(Lhs.WhenTrue + Rhs.WhenTrue), FMath::Min(Lhs.WhenFalse, Rhs.WhenFalse)};
				}
				else
				{
					// OR is true when either side is true; false when both sides are false.
					Lhs = {FMath::Min(Lhs.WhenTrue, Rhs.WhenTrue), static_cast<uint8>(Lhs.WhenFalse + Rhs.WhenFalse)};
				}
			}
			return Lhs;
		}
	} // namespace Private

	template<CMassExpression TExpression>
	uint8 ComputeExpressionMinPositive(const TExpression& Expression)
	{
		if (Expression.IsEmpty())
		{
			return 0;
		}
		TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();
		if (Tokens.IsEmpty())
		{
			return 1;
		}
		int32 Index = 0;
		return Private::MinPositive_Range<TExpression>(Tokens, Index).WhenTrue;
	}

	// ---------------------------------------------------------------------------
	// TMassElementExpressionMatcher
	// ---------------------------------------------------------------------------

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassElementExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::Match(
		const FExpression& Expression, MatchArguments& Context)
	{
		TConstArrayView<EMassExpressionToken> Tokens = Expression.GetTokens();

		if (Tokens.IsEmpty())
		{
			return Expression.NumElements() != 1 || Expression.GetElement(0).Match(Context);
		}
		else
		{
			auto NoOpScopeClose = [](int32 /*ScopeIndex*/, bool /*bResult*/) {};
			auto ElementCallback = [&](const typename FDomain::FElementBase& Element, int32 /*ElementIndex*/) -> bool
			{
				return Element.Match(Context);
			};
			return Private::TShortCircuitExpressionTraversal<
				bool, FExpression, decltype(ElementCallback), decltype(NoOpScopeClose)>(
				Expression, ElementCallback, NoOpScopeClose).Match();
		}
	}

	// ---------------------------------------------------------------------------
	// MatchExpression free functions
	// ---------------------------------------------------------------------------

	template<typename TExpression>
	bool MatchExpression(const TExpression& Expression, typename TExpression::FMatchArguments& Context)
	{
		return TMassElementExpressionMatcher<
			typename TExpression::FCompileArguments,
			typename TExpression::FMatchArguments,
			typename TExpression::FStream,
			typename TExpression::FInstance>::Match(Expression, Context);
	}

	template<typename TExpression> requires std::is_same_v<typename TExpression::FMatchArguments, FMassNoMatchArguments>
	bool MatchExpression(const TExpression& Expression)
	{
		FMassNoMatchArguments NoArgs;
		return TMassElementExpressionMatcher<
			typename TExpression::FCompileArguments,
			FMassNoMatchArguments,
			typename TExpression::FStream,
			typename TExpression::FInstance>::Match(Expression, NoArgs);
	}

	template<typename TExpression>
	void BatchMatchInstances(FMassExpressionMask& Results, const TExpression& Expression, typename TExpression::FMatchArguments& Context,
		TConstArrayView<typename TExpression::FInstance> Instances)
	{
		TMassInstanceExpressionMatcher<typename TExpression::FCompileArguments, typename TExpression::FMatchArguments,
			typename TExpression::FStream, typename TExpression::FInstance> Matcher(Expression, Context);

		if (!Matcher.IsNarrowingRequired())
		{
			// No per-instance elements are reachable given the current match arguments.
			// The expression result is uniform across all instances — evaluate at archetype level once.
			// Unlike the member BatchMatchInstances, this free function has no upstream archetype filter,
			// so MatchExpression is called explicitly rather than assuming all instances pass.
			Results.Init(MatchExpression(Expression, Context), Instances.Num());
			return;
		}

		Matcher.BatchMatchInstances(Results, Instances);
	}

	// ---------------------------------------------------------------------------
	// TMassInstanceExpressionMatcher
	// ---------------------------------------------------------------------------

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::TMassInstanceExpressionMatcher(
		const FExpression& InExpression, MatchArguments& InArgs)
		: BoundExpression(&InExpression)
		, BoundArgs(&InArgs)
	{
		RebuildCache();
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	void TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::ResetMatchArguments(
		MatchArguments& NewArgs)
	{
		BoundArgs = &NewArgs;
		RebuildCache();
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::Match(
		Instance InInstance)
	{
		checkf(BoundExpression != nullptr,
			TEXT("TMassInstanceExpressionMatcher::Match called after the bound FExpression was destroyed or moved. "
			     "Ensure the expression outlives the matcher, or construct a new matcher after the expression changes."));
		TConstArrayView<EMassExpressionToken> Tokens = BoundExpression->GetTokens();
		if (Tokens.IsEmpty())
		{
			if (BoundExpression->NumElements() != 1)
			{
				return true;
			}
			return SupportsNarrowing(0)
				? BoundExpression->GetElement(0).MatchInstance(*BoundArgs, InInstance)
				: CachedResultFor(0);
		}

		auto NoOpScopeClose = [](int32 /*ScopeIndex*/, bool /*bResult*/) {};
		auto ElementCallback = [&](const typename FDomain::FElementBase& Element, int32 ElementIndex) -> bool
		{
			return SupportsNarrowing(ElementIndex)
				? Element.MatchInstance(*BoundArgs, InInstance)
				: CachedResultFor(ElementIndex);
		};

		using FTraversal = Private::TNarrowMatchTraversal<
			FExpression,
			decltype(ElementCallback),
			decltype(NoOpScopeClose)>;

		return FTraversal(
			*BoundExpression, ElementCallback, NoOpScopeClose,
			BoundExpression->GetPureArchetypeScopeMask(), CachedScopeResults).Match();
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::IsNarrowingRequired() const
	{
		return bMatchUsesNarrowingElements;
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	void TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::RebuildCache()
	{
		CachedInvariantResults = 0;
		CachedScopeResults = 0;

		// Pass 1: evaluate all non-narrowing elements via Match() and cache their results, and the result of every pure-archetype scope.
		// Short-circuit is intentionally absent here. Consider B(narrowing) || A(non-narrowing):
		// if short-circuit were used, the narrowing callback for B would optimistically return true,
		// causing OR to skip A without setting A's cache bit. Later, when B.MatchInstance() returns
		// false in Match(), A is reached but CachedResultFor(A) returns 0 even if A matches — wrong.
		// The same holds when A is a pure-archetype scope: Match() reads its cached result whenever B's answer leads there.
		auto CacheElementResult = [&](const typename FDomain::FElementBase& Element, int32 ElementIndex) -> bool
		{
			bool bResult = true;
			if (!SupportsNarrowing(ElementIndex))
			{
				bResult = Element.Match(*BoundArgs);
				if (bResult)
				{
					CachedInvariantResults |= (1ULL << ElementIndex);
				}
			}
			return bResult;
		};

		// a pure-archetype scope holds no narrowing element, so what it closes with here is its result for every instance
		auto RecordScopeResult = [&](int32 ScopeIndex, bool bResult)
		{
			// a scope past the 64 bits of the pure-archetype mask has no bit to cache its result in
			if (ScopeIndex >= 0 && ScopeIndex < 64 && IsPureArchetypeScope(ScopeIndex) && bResult)
			{
				CachedScopeResults |= (1ULL << ScopeIndex);
			}
		};

		TConstArrayView<EMassExpressionToken> Tokens = BoundExpression->GetTokens();
		if (Tokens.IsEmpty())
		{
			const bool bHasElement = BoundExpression->NumElements() == 1;
			if (bHasElement)
			{
				CacheElementResult(BoundExpression->GetElement(0), 0);
			}
			bMatchUsesNarrowingElements = bHasElement && SupportsNarrowing(0);
			return;
		}

		Private::TExpressionTraversal<bool, FExpression, decltype(CacheElementResult), decltype(RecordScopeResult)>(
			*BoundExpression, CacheElementResult, RecordScopeResult).Match();

		// Pass 2: simulate Match() using cached bits to determine whether any narrowing element would need to be evaluated.
		bool bNarrowingReached = false;

		auto NoOpScopeClose = [](int32 /*ScopeIndex*/, bool /*bResult*/) {};

		auto ElementCallback = [&](const typename FDomain::FElementBase& /*Element*/, int32 ElementIndex) -> bool
		{
			if (SupportsNarrowing(ElementIndex))
			{
				bNarrowingReached = true;
				return true;
			}
			return CachedResultFor(ElementIndex);
		};

		using FTraversal = Private::TShortCircuitExpressionTraversal<
			bool, FExpression, decltype(ElementCallback), decltype(NoOpScopeClose)>;

		FTraversal(*BoundExpression, ElementCallback, NoOpScopeClose).Match();

		bMatchUsesNarrowingElements = bNarrowingReached;
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	void TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::BatchMatchInstances(
		FMassExpressionMask& PassMask, TConstArrayView<Instance> Instances)
	{
		const int32 NumInstances = Instances.Num();

		if (bMatchUsesNarrowingElements && NumInstances > 0)
		{
			auto ElementCallback = [&](const typename FDomain::FElementBase& Element, int32 ElementIndex,
				FMassExpressionFrameMask& ElemResult, const FMassExpressionFrameMask& WorkMask)
			{
				if (SupportsNarrowing(ElementIndex))
				{
					Element.BatchEvaluate(ElemResult, WorkMask, *BoundArgs, Instances);
				}
				else
				{
					// Non-narrowing: cached result is uniform across all instances.
					// Since ElemResult is already zero, OR-ing WorkMask sets all active instances to pass.
					if (CachedResultFor(ElementIndex))
					{
						ElemResult.CombineWithBitwiseOR(WorkMask, EBitwiseOperatorFlags::MaxSize);
					}
				}
			};

			Private::TBatchExpressionTraversal<FExpression, decltype(ElementCallback)>(
				*BoundExpression, ElementCallback, NumInstances).Match(PassMask);
		}
		else
		{
			// No narrowing elements: all instances pass (archetype filter already accepted the chunk).
			PassMask.Init(true, NumInstances);
		}
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	void TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::BatchMatchInstances(
		FMassExpressionFrameMask& PassMask, TConstArrayView<Instance> Instances)
	{
		const int32 NumInstances = Instances.Num();
		checkf(PassMask.Num() == NumInstances,
			TEXT("FMassExpressionFrameMask passed to BatchMatchInstances must be pre-initialized to %d bit(s). "
			     "Call PassMask.SetNumUninitialized(Instances.Num()) to allocate FMemStack storage before this call."),
			NumInstances);
		checkSlow(FMemStack::Get().ContainsPointer(PassMask.GetData()));

		if (bMatchUsesNarrowingElements && NumInstances > 0)
		{
			auto ElementCallback = [&](const typename FDomain::FElementBase& Element, int32 ElementIndex,
				FMassExpressionFrameMask& ElemResult, const FMassExpressionFrameMask& WorkMask)
			{
				if (SupportsNarrowing(ElementIndex))
				{
					Element.BatchEvaluate(ElemResult, WorkMask, *BoundArgs, Instances);
				}
				else
				{
					// Non-narrowing: cached result is uniform across all instances.
					// Since ElemResult is already zero, OR-ing WorkMask sets all active instances to pass.
					if (CachedResultFor(ElementIndex))
					{
						ElemResult.CombineWithBitwiseOR(WorkMask, EBitwiseOperatorFlags::MaxSize);
					}
				}
			};

			Private::TBatchExpressionTraversal<FExpression, decltype(ElementCallback)>(
				*BoundExpression, ElementCallback, NumInstances).Match(PassMask);
		}
		else
		{
			// No narrowing elements: all instances pass (archetype filter already accepted the chunk).
			PassMask.Init(true, NumInstances);
		}
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::SupportsNarrowing(int32 Index) const
	{
		return ((BoundExpression->GetPerInstanceNarrowingMask() >> Index) & 1) != 0;
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::CachedResultFor(int32 Index) const
	{
		return ((CachedInvariantResults >> Index) & 1) != 0;
	}

	template<typename CompileArguments, typename MatchArguments, CMassExpressionStreamType StreamArguments, typename Instance>
	bool TMassInstanceExpressionMatcher<CompileArguments, MatchArguments, StreamArguments, Instance>::IsPureArchetypeScope(int32 ScopeIndex) const
	{
		checkSlow(ScopeIndex < 64);
		return ((BoundExpression->GetPureArchetypeScopeMask() >> ScopeIndex) & 1) != 0;
	}

} // namespace UE::Mass
