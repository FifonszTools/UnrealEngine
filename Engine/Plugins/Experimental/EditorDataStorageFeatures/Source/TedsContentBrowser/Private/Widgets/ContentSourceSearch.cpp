// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ContentSourceSearch.h"

#include "Algo/AllOf.h"
#include "Algo/AnyOf.h"
#include "Algo/StableSort.h"
#include "ContentSourceItemFilter.h"
#include "DataStorage/Queries/Conditions.h"
#include "Misc/TextFilterExpressionEvaluator.h"
#include "SContentSourceSearchBox.h"
#include "Widgets/SNullWidget.h"

#define LOCTEXT_NAMESPACE "NavigableContentView"

namespace TedsContentBrowser::Private
{
	// The text around a query which hides the rows of its filter, as the not operator of Verse
	const FStringView HidingQueryPrefix = TEXTVIEW("not(");
	const FStringView HidingQuerySuffix = TEXTVIEW(")");

	FString FSearchBadgeQuery::ToString() const
	{
		const FString Query = GetQueryText();
		return bHidesRows ? FString(HidingQueryPrefix) + Query + FString(HidingQuerySuffix) : Query;
	}

	FString FSearchBadgeQuery::GetQueryText() const
	{
		return Key + TEXT(":") + Value;
	}

	TArray<FString> FSearchPill::GetQueryTexts() const
	{
		TArray<FString> Texts;
		for (const FSearchBadgeQuery& Query : Queries)
		{
			Texts.Add(Query.ToString());
		}
		return Texts;
	}

	using FItemFilterRef = TSharedRef<const FContentSourceItemFilter>;

	// Groups the filters of the active badges of Badges: one group for each key of the showing badges, and the hiding badges
	static void GroupBadgeFilters(TConstArrayView<FSearchBadgeQuery> Badges, TArray<TArray<FItemFilterRef>>& OutShowingByKey, TArray<FItemFilterRef>& OutHiding)
	{
		TArray<FString> Keys;
		for (const FSearchBadgeQuery& Badge : Badges)
		{
			if (!Badge.bIsActive || !Badge.Filter)
			{
				continue;
			}
			if (Badge.bHidesRows)
			{
				OutHiding.Add(Badge.Filter.ToSharedRef());
				continue;
			}
			int32 KeyIndex = Keys.IndexOfByPredicate([&Badge](const FString& Key)
			{
				return Key.Equals(Badge.Key, ESearchCase::IgnoreCase);
			});
			if (KeyIndex == INDEX_NONE)
			{
				KeyIndex = Keys.Add(Badge.Key);
				OutShowingByKey.AddDefaulted();
			}
			OutShowingByKey[KeyIndex].Add(Badge.Filter.ToSharedRef());
		}
	}

	static bool PassesFilterGroups(TConstArrayView<TArray<FItemFilterRef>> ShowingByKey, TConstArrayView<FItemFilterRef> Hiding, UE::Editor::DataStorage::RowHandle Row)
	{
		auto Matches = [Row](const FItemFilterRef& Filter)
		{
			return Filter->PassesFilter(Row);
		};
		return Algo::AllOf(ShowingByKey, [&Matches](const TArray<FItemFilterRef>& KeyFilters)
			{
				return Algo::AnyOf(KeyFilters, Matches);
			})
			&& !Algo::AnyOf(Hiding, Matches);
	}

	static bool CanTestFilterGroupsOnAnyThread(TConstArrayView<TArray<FItemFilterRef>> ShowingByKey, TConstArrayView<FItemFilterRef> Hiding)
	{
		auto CanTest = [](const FItemFilterRef& Filter)
		{
			return Filter->CanTestOnAnyThread();
		};
		return Algo::AllOf(Hiding, CanTest) && Algo::AllOf(ShowingByKey, [&CanTest](const TArray<FItemFilterRef>& Filters)
		{
			return Algo::AllOf(Filters, CanTest);
		});
	}

	bool FSearchBadgeFilters::PassesFilters(UE::Editor::DataStorage::RowHandle Row) const
	{
		return PassesFilterGroups(ShowingFiltersByKey, HidingFilters, Row) && PassesPills(Row);
	}

	bool FSearchBadgeFilters::PassesPills(UE::Editor::DataStorage::RowHandle Row) const
	{
		if (PillFilters.IsEmpty())
		{
			return true;
		}
		auto PassesPill = [Row](const FPillFilters& Pill)
		{
			return PassesFilterGroups(Pill.ShowingFiltersByKey, Pill.HidingFilters, Row);
		};
		return bActivePillsMatchAll ? Algo::AllOf(PillFilters, PassesPill) : Algo::AnyOf(PillFilters, PassesPill);
	}

	bool FSearchBadgeFilters::HasRowFilters() const
	{
		return !ShowingFiltersByKey.IsEmpty() || !HidingFilters.IsEmpty() || !PillFilters.IsEmpty();
	}

	bool FSearchBadgeFilters::CanTestOnAnyThread() const
	{
		return CanTestFilterGroupsOnAnyThread(ShowingFiltersByKey, HidingFilters)
			&& Algo::AllOf(PillFilters, [](const FPillFilters& Pill)
			{
				return CanTestFilterGroupsOnAnyThread(Pill.ShowingFiltersByKey, Pill.HidingFilters);
			});
	}

	FContentSourceSearch::FContentSourceSearch(
		TSharedRef<UE::Editor::ContentBrowser::IContentSource> InContentSource,
		TSet<FName> InColumnKeys,
		UE::Editor::DataStorage::ICoreProvider& InStorage)
		: ContentSource(MoveTemp(InContentSource))
		, Storage(InStorage)
		, ColumnKeys(MoveTemp(InColumnKeys))
	{
		UpdateQueryKeys();
	}

	const FText& FContentSourceSearch::GetSearchText() const
	{
		return SearchText;
	}

	// Tracks the open quote of a search text. The search quotes a text with '"' or '\'', as
	// FTextFilterExpressionEvaluator, so an apostrophe also opens a quoted text. A quote after an odd number of backslashes is a part
	// of the quoted text, as in the evaluator
	struct FSearchQuoteReader
	{
		// The quote character of the quoted text after the last character read, or 0 outside quotes
		TCHAR OpenQuote = 0;
		// The number of backslashes in quotes just before the next character
		int32 NumBackslashes = 0;

		void Read(TCHAR Character)
		{
			if (OpenQuote == 0)
			{
				if (Character == TEXT('"') || Character == TEXT('\''))
				{
					OpenQuote = Character;
					NumBackslashes = 0;
				}
				return;
			}
			if (Character == OpenQuote && NumBackslashes % 2 == 0)
			{
				OpenQuote = 0;
			}
			NumBackslashes = Character == TEXT('\\') ? NumBackslashes + 1 : 0;
		}
	};

	// Returns true for the words which FTextFilterExpressionEvaluator reads as AND or OR. A lower case "and" or "or" is text
	static bool IsBinarySearchOperator(FStringView Word)
	{
		return Word.Equals(TEXT("AND"), ESearchCase::CaseSensitive)
			|| Word.Equals(TEXT("OR"), ESearchCase::CaseSensitive)
			|| Word == TEXT("&&")
			|| Word == TEXT("||")
			|| Word == TEXT("&")
			|| Word == TEXT("|");
	}

	// Returns true for the words which FTextFilterExpressionEvaluator reads as NOT
	static bool IsNotSearchOperator(FStringView Word)
	{
		return Word.Equals(TEXT("NOT"), ESearchCase::CaseSensitive) || Word == TEXT("!");
	}

	// Removes each operator at the end of Text, which has no right operand
	static void RemoveTrailingSearchOperators(FString& Text)
	{
		while (true)
		{
			Text.TrimEndInline();
			const int32 LastWordStart = Text.FindLastCharByPredicate(FChar::IsWhitespace) + 1;
			const FStringView LastWord = FStringView(Text).RightChop(LastWordStart);
			if (LastWord.IsEmpty() || (!IsBinarySearchOperator(LastWord) && !IsNotSearchOperator(LastWord)))
			{
				return;
			}
			Text.LeftInline(LastWordStart);
		}
	}

	FString FContentSourceSearch::SetSearchText(const FText& InSearchText)
	{
		return UpdateSearchText(InSearchText, /*bInIsTyping=*/ true);
	}

	FString FContentSourceSearch::CommitSearchText(const FText& InSearchText)
	{
		return UpdateSearchText(InSearchText, /*bInIsTyping=*/ false);
	}

	FString FContentSourceSearch::UpdateSearchText(const FText& InSearchText, bool bInIsTyping)
	{
		const FString Text = InSearchText.ToString();
		FString RemainingText = TakeSearchBadges(Text, bInIsTyping);
		const FText NewSearchText = RemainingText == Text ? InSearchText : FText::FromString(RemainingText);
		// A commit of the same text changes the filtering search text, which keeps a query start such as "type:" once committed. A
		// case-sensitive compare, as FTextFilterExpressionEvaluator::SetFilterText, and not the compare of the locale of FText
		if (!NewSearchText.ToString().Equals(SearchText.ToString(), ESearchCase::CaseSensitive) || bInIsTyping != bIsTyping)
		{
			SearchText = NewSearchText;
			bIsTyping = bInIsTyping;
			OnSearchTextChanged.Broadcast();
		}
		return RemainingText;
	}

	FString FContentSourceSearch::GetFilteringSearchText() const
	{
		// The evaluator makes an FName of each key of the search, which is fatal for a key of NAME_SIZE characters or more, so the
		// search text stays shorter
		FString Text = SearchText.ToString().Left(NAME_SIZE - 1);
		if (!bIsTyping)
		{
			return Text;
		}
		const int32 LastSpaceIndex = Text.FindLastCharByPredicate(FChar::IsWhitespace);
		// A last word inside quotes is a part of the quoted text, not a query
		FSearchQuoteReader Quotes;
		for (const TCHAR Character : FStringView(Text).Left(LastSpaceIndex + 1))
		{
			Quotes.Read(Character);
		}
		if (Quotes.OpenQuote == 0 && IsQueryStart(FStringView(Text).RightChop(LastSpaceIndex + 1)))
		{
			Text.LeftInline(LastSpaceIndex + 1);
			// An operator before the query being typed, such as the AND of "chair AND kind:", gets its operand once the query is a badge
			RemoveTrailingSearchOperators(Text);
		}
		return Text;
	}

	FText FContentSourceSearch::GetSearchError() const
	{
		FTextFilterExpressionEvaluator SearchEvaluator(ETextFilterExpressionEvaluatorMode::Complex);
		SearchEvaluator.SetFilterText(FText::FromString(GetFilteringSearchText()));
		return SearchEvaluator.GetFilterErrorText();
	}

	TConstArrayView<FSearchBadgeQuery> FContentSourceSearch::GetSearchBadges() const
	{
		return SearchBadges;
	}

	bool FContentSourceSearch::AddSearchBadge(FStringView Query)
	{
		TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query);
		if (!Badge.IsSet())
		{
			return false;
		}
		AddOrReplaceSearchBadge(MoveTemp(Badge.GetValue()));
		OnSearchBadgesChanged.Broadcast();
		return true;
	}

	void FContentSourceSearch::RemoveSearchBadge(int32 BadgeIndex)
	{
		if (SearchBadges.IsValidIndex(BadgeIndex))
		{
			SearchBadges.RemoveAt(BadgeIndex);
			OnSearchBadgesChanged.Broadcast();
		}
	}

	void FContentSourceSearch::InvertSearchBadge(int32 BadgeIndex)
	{
		if (SearchBadges.IsValidIndex(BadgeIndex))
		{
			SearchBadges[BadgeIndex].bHidesRows = !SearchBadges[BadgeIndex].bHidesRows;
			OnSearchBadgesChanged.Broadcast();
		}
	}

	void FContentSourceSearch::ToggleSearchBadge(int32 BadgeIndex)
	{
		if (SearchBadges.IsValidIndex(BadgeIndex))
		{
			SearchBadges[BadgeIndex].bIsActive = !SearchBadges[BadgeIndex].bIsActive;
			OnSearchBadgesChanged.Broadcast();
		}
	}

	void FContentSourceSearch::TurnOffSearchBadgesHidingRow(UE::Editor::DataStorage::RowHandle Row)
	{
		// The badges of one key which show their rows show a row which any of them matches, as in MakeSearchBadgeFilters
		TArray<FString> KeysShowingRow;
		for (const FSearchBadgeQuery& Badge : SearchBadges)
		{
			if (Badge.bIsActive && !Badge.bHidesRows && Badge.Filter->PassesFilter(Row))
			{
				KeysShowingRow.Add(Badge.Key);
			}
		}
		bool bChanged = false;
		for (FSearchBadgeQuery& Badge : SearchBadges)
		{
			if (!Badge.bIsActive)
			{
				continue;
			}
			const bool bHidesRow = Badge.bHidesRows
				? Badge.Filter->PassesFilter(Row)
				: !KeysShowingRow.ContainsByPredicate([&Badge](const FString& Key)
				{
					return Key.Equals(Badge.Key, ESearchCase::IgnoreCase);
				});
			if (bHidesRow)
			{
				Badge.bIsActive = false;
				bChanged = true;
			}
		}
		// The active pills which do not let the row through turn off together
		FSearchBadgeFilters PillTest;
		for (const FSearchPill& Pill : SearchPills)
		{
			if (Pill.bIsActive)
			{
				FSearchBadgeFilters::FPillFilters& PillFilters = PillTest.PillFilters.AddDefaulted_GetRef();
				GroupBadgeFilters(Pill.Queries, PillFilters.ShowingFiltersByKey, PillFilters.HidingFilters);
			}
		}
		if (!PillTest.PassesPills(Row))
		{
			for (FSearchPill& Pill : SearchPills)
			{
				Pill.bIsActive = false;
			}
			bChanged = true;
		}
		if (bChanged)
		{
			OnSearchBadgesChanged.Broadcast();
		}
	}

	bool FContentSourceSearch::HasShowingSearchBadge() const
	{
		auto Shows = [](const FSearchBadgeQuery& Badge)
		{
			return Badge.bIsActive && !Badge.bHidesRows;
		};
		return Algo::AnyOf(SearchBadges, Shows) || Algo::AnyOf(SearchPills, [&Shows](const FSearchPill& Pill)
		{
			return Pill.bIsActive && Algo::AnyOf(Pill.Queries, Shows);
		});
	}

	FSearchBadgeFilters FContentSourceSearch::MakeSearchBadgeFilters(const UE::Editor::DataStorage::FQueryDescription& Query, bool bFilterInQuery) const
	{
		FSearchBadgeFilters BadgeFilters;
		GroupBadgeFilters(SearchBadges, BadgeFilters.ShowingFiltersByKey, BadgeFilters.HidingFilters);
		for (const FSearchPill& Pill : SearchPills)
		{
			if (Pill.bIsActive)
			{
				FSearchBadgeFilters::FPillFilters& PillFilters = BadgeFilters.PillFilters.AddDefaulted_GetRef();
				GroupBadgeFilters(Pill.Queries, PillFilters.ShowingFiltersByKey, PillFilters.HidingFilters);
			}
		}
		// A key whose badges all have conditions filters in the query. TEDS ignores the All, Any and None conditions of a query which
		// also has FConditions (SetupConditions), also the dynamic ones, so the badges of a query with such conditions test each row
		const bool bCanFilterInQuery = bFilterInQuery && Query.ConditionTypes.IsEmpty() && Query.DynamicConditionDescriptions.IsEmpty();
		// FConditions::AppendQuery checks that the merged conditions hold less than 32 columns and 64 operations. Each column after the
		// first adds at most 5 operations, so 12 columns stay below both. The badges of a key beyond that test each row
		constexpr int32 MaxMergedColumns = 12;
		int32 MergedColumns = 0;
		if (bCanFilterInQuery && Query.Conditions.IsSet())
		{
			UE::Editor::DataStorage::Queries::FConditions QueryConditions = Query.Conditions.GetValue();
			QueryConditions.Compile(UE::Editor::DataStorage::Queries::FEditorStorageQueryConditionCompileContext(&Storage));
			MergedColumns = QueryConditions.GetColumns().Num();
		}
		for (int32 KeyIndex = BadgeFilters.ShowingFiltersByKey.Num() - 1; bCanFilterInQuery && KeyIndex >= 0; --KeyIndex)
		{
			const TArray<TSharedRef<const FContentSourceItemFilter>>& KeyFilters = BadgeFilters.ShowingFiltersByKey[KeyIndex];
			const bool bAllHaveConditions = Algo::AllOf(KeyFilters, [](const TSharedRef<const FContentSourceItemFilter>& Filter)
			{
				return Filter->GetConditions() != nullptr;
			});
			if (!bAllHaveConditions)
			{
				continue;
			}
			int32 KeyColumns = 0;
			for (const TSharedRef<const FContentSourceItemFilter>& Filter : KeyFilters)
			{
				KeyColumns += Filter->GetConditions()->GetColumns().Num();
			}
			if (MergedColumns + KeyColumns > MaxMergedColumns)
			{
				continue;
			}
			MergedColumns += KeyColumns;
			UE::Editor::DataStorage::Queries::FConditions KeyConditions = *KeyFilters[0]->GetConditions();
			for (int32 FilterIndex = 1; FilterIndex < KeyFilters.Num(); ++FilterIndex)
			{
				KeyConditions = KeyConditions || *KeyFilters[FilterIndex]->GetConditions();
			}
			BadgeFilters.QueryConditions = BadgeFilters.QueryConditions.IsSet()
				? BadgeFilters.QueryConditions.GetValue() && KeyConditions
				: KeyConditions;
			BadgeFilters.ShowingFiltersByKey.RemoveAt(KeyIndex);
		}
		if (BadgeFilters.QueryConditions.IsSet())
		{
			BadgeFilters.QueryConditions->Compile(UE::Editor::DataStorage::Queries::FEditorStorageQueryConditionCompileContext(&Storage));
		}
		return BadgeFilters;
	}

	TArray<FString> FContentSourceSearch::GetSearchBadgeQueries() const
	{
		TArray<FString> Queries;
		for (const FSearchBadgeQuery& Badge : SearchBadges)
		{
			Queries.Add(Badge.ToString());
		}
		return Queries;
	}

	TArray<FString> FContentSourceSearch::GetInactiveSearchBadgeQueries() const
	{
		TArray<FString> Queries;
		for (const FSearchBadgeQuery& Badge : SearchBadges)
		{
			if (!Badge.bIsActive)
			{
				Queries.Add(Badge.ToString());
			}
		}
		return Queries;
	}

	void FContentSourceSearch::SetSearchBadges(TConstArrayView<FString> Queries, TConstArrayView<FString> InactiveQueries)
	{
		SearchBadges.Reset();
		for (const FString& Query : Queries)
		{
			if (TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query))
			{
				Badge->bIsActive = !InactiveQueries.ContainsByPredicate([&Query](const FString& InactiveQuery)
				{
					return InactiveQuery.Equals(Query, ESearchCase::IgnoreCase);
				});
				AddOrReplaceSearchBadge(MoveTemp(Badge.GetValue()));
			}
		}
		OnSearchBadgesChanged.Broadcast();
	}

	TArray<FSearchSuggestion> FContentSourceSearch::GetSearchSuggestions(const FString& Text) const
	{
		// A last word inside quotes is a part of the quoted text, not a query
		FSearchQuoteReader Quotes;
		for (const TCHAR Character : Text)
		{
			Quotes.Read(Character);
		}
		if (Quotes.OpenQuote != 0)
		{
			return {};
		}
		FStringView Word = FStringView(Text).RightChop(Text.FindLastCharByPredicate(FChar::IsWhitespace) + 1);
		bool bHidesRows = false;
		if (Word.StartsWith(HidingQueryPrefix, ESearchCase::IgnoreCase))
		{
			bHidesRows = true;
			Word.RightChopInline(HidingQueryPrefix.Len());
		}
		// A text which starts with the typed word comes first, then a text which holds it elsewhere, as in the completion list of an
		// IDE, so "acc" also suggests "<access>:"
		TArray<FSearchSuggestion> Suggestions;
		TArray<FSearchSuggestion> InnerMatches;
		auto AddIfMatches = [&Suggestions, &InnerMatches](FStringView Text, FStringView TypedWord, FSearchSuggestion&& Suggestion)
		{
			// FStringView, as FString::StartsWith is false for an empty word, such as the word after "not(", which lists every text
			if (Text.StartsWith(TypedWord, ESearchCase::IgnoreCase))
			{
				Suggestions.Add(MoveTemp(Suggestion));
			}
			else if (Text.Contains(TypedWord, ESearchCase::IgnoreCase))
			{
				InnerMatches.Add(MoveTemp(Suggestion));
			}
		};
		const TOptional<FQueryWordParts> Parts = SplitQueryWord(Word);
		if (!Parts)
		{
			const FText KeysCategory = LOCTEXT("QueryKeysCategory", "Filters");
			const FString Prefix = bHidesRows ? FString(HidingQueryPrefix) : FString();
			for (const FQueryKeySuggestions& QueryKey : QueryKeys)
			{
				AddIfMatches(QueryKey.Key, Word, { .Text = Prefix + QueryKey.Key + TEXT(":"), .Category = KeysCategory });
			}
			Suggestions.Append(MoveTemp(InnerMatches));
			return Suggestions;
		}
		if (Parts->bTestsColumn)
		{
			return Suggestions;
		}
		// Each suggestion has the sign of its badge, so "kind!=i" suggests "not(kind:item)"
		bHidesRows = bHidesRows != Parts->bNotEqual;
		for (const FQueryKeySuggestions& QueryKey : QueryKeys)
		{
			if (!Parts->Key.Equals(QueryKey.Key, ESearchCase::IgnoreCase))
			{
				continue;
			}
			// A value typed in full stays, so Tab still chooses it
			for (const FString& Value : QueryKey.Values)
			{
				const FSearchBadgeQuery Query{ .Key = QueryKey.Key, .Value = Value, .bHidesRows = bHidesRows };
				AddIfMatches(Value, Parts->Value, { .Text = Query.ToString(), .Category = FText::FromString(QueryKey.Key) });
			}
		}
		Suggestions.Append(MoveTemp(InnerMatches));
		return Suggestions;
	}

	bool FContentSourceSearch::HasQueryKeys() const
	{
		return !QueryKeys.IsEmpty();
	}

	void FContentSourceSearch::UpdateQueryKeys()
	{
		QueryKeys.Reset();
		for (FString& Key : ContentSource->GetQuerySuggestions({}))
		{
			TArray<FString> Values = ContentSource->GetQuerySuggestions(Key);
			Values.StableSort([](const FString& Left, const FString& Right)
			{
				return Left.Compare(Right, ESearchCase::IgnoreCase) < 0;
			});
			QueryKeys.Add({ .Key = MoveTemp(Key), .Values = MoveTemp(Values) });
		}
	}

	TConstArrayView<FQueryKeySuggestions> FContentSourceSearch::GetQueryKeys() const
	{
		return QueryKeys;
	}

	TSharedRef<SWidget> FContentSourceSearch::MakeFilterMenu(
		TFunction<TArray<FString>()> GetQueries,
		TFunction<void(TConstArrayView<FString>)> SetQueries)
	{
		UpdateQueryKeys();
		const TSharedPtr<SWidget> Menu = ContentSource->MakeFilterMenu(MoveTemp(GetQueries), MoveTemp(SetQueries));
		return Menu.IsValid() ? Menu.ToSharedRef() : SNullWidget::NullWidget;
	}

	TOptional<FString> FContentSourceSearch::GetQueryText(FStringView Query, bool* bOutHidesRows) const
	{
		const TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query);
		if (bOutHidesRows)
		{
			*bOutHidesRows = Badge && Badge->bHidesRows;
		}
		return Badge ? TOptional<FString>(Badge->GetQueryText()) : TOptional<FString>();
	}

	int32 FContentSourceSearch::FindSearchBadge(FStringView Query) const
	{
		const TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query);
		return Badge ? IndexOfSearchBadge(Badge->Key, Badge->Value) : INDEX_NONE;
	}

	TArray<FString> FContentSourceSearch::GetActiveSearchBadgeQueries() const
	{
		TArray<FString> Queries;
		for (const FSearchBadgeQuery& Badge : SearchBadges)
		{
			if (Badge.bIsActive)
			{
				Queries.Add(Badge.ToString());
			}
		}
		return Queries;
	}

	void FContentSourceSearch::SetActiveSearchBadges(TConstArrayView<FString> Queries)
	{
		TArray<FSearchBadgeQuery> NewBadges;
		for (const FString& Query : Queries)
		{
			if (TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query))
			{
				NewBadges.Add(MoveTemp(Badge.GetValue()));
			}
		}
		TArray<FSearchBadgeQuery> Badges;
		for (FSearchBadgeQuery& Badge : SearchBadges)
		{
			const int32 NewIndex = NewBadges.IndexOfByPredicate([&Badge](const FSearchBadgeQuery& NewBadge)
			{
				return NewBadge.Key.Equals(Badge.Key, ESearchCase::IgnoreCase) && NewBadge.Value.Equals(Badge.Value, ESearchCase::IgnoreCase);
			});
			if (NewIndex != INDEX_NONE)
			{
				Badges.Add(MoveTemp(NewBadges[NewIndex]));
				NewBadges.RemoveAt(NewIndex);
			}
			else if (!Badge.bIsActive)
			{
				Badges.Add(MoveTemp(Badge));
			}
		}
		Badges.Append(MoveTemp(NewBadges));
		SearchBadges = MoveTemp(Badges);
		OnSearchBadgesChanged.Broadcast();
	}

	TConstArrayView<FSearchPill> FContentSourceSearch::GetSearchPills() const
	{
		return SearchPills;
	}

	const FSearchPill* FContentSourceSearch::FindSearchPill(int32 PillId) const
	{
		return SearchPills.FindByPredicate([PillId](const FSearchPill& Pill) { return Pill.Id == PillId; });
	}

	FSearchPill* FContentSourceSearch::FindSearchPillMutable(int32 PillId)
	{
		return SearchPills.FindByPredicate([PillId](const FSearchPill& Pill) { return Pill.Id == PillId; });
	}

	TArray<FSearchBadgeQuery> FContentSourceSearch::ParsePillQueries(TConstArrayView<FString> Queries) const
	{
		TArray<FSearchBadgeQuery> Badges;
		for (const FString& Query : Queries)
		{
			TOptional<FSearchBadgeQuery> Badge = ParseSearchBadge(Query);
			if (!Badge)
			{
				continue;
			}
			// A query of the other sign replaces the earlier one, as for the badges
			Badges.RemoveAll([&Badge](const FSearchBadgeQuery& Other)
			{
				return Other.Key.Equals(Badge->Key, ESearchCase::IgnoreCase) && Other.Value.Equals(Badge->Value, ESearchCase::IgnoreCase);
			});
			Badges.Add(MoveTemp(Badge.GetValue()));
		}
		return Badges;
	}

	int32 FContentSourceSearch::AddSearchPill(TConstArrayView<FString> Queries)
	{
		TArray<FSearchBadgeQuery> Badges = ParsePillQueries(Queries);
		if (Badges.IsEmpty())
		{
			return INDEX_NONE;
		}
		FSearchPill& Pill = SearchPills.AddDefaulted_GetRef();
		Pill.Id = NextPillId++;
		Pill.Queries = MoveTemp(Badges);
		Pill.Name = MakeSearchPillName(Pill.GetQueryTexts());
		Pill.bIsActive = true;
		const int32 PillId = Pill.Id;
		OnSearchBadgesChanged.Broadcast();
		return PillId;
	}

	void FContentSourceSearch::EditSearchPill(int32 PillId, TConstArrayView<FString> Queries)
	{
		FSearchPill* Pill = FindSearchPillMutable(PillId);
		if (!Pill)
		{
			return;
		}
		TArray<FSearchBadgeQuery> Badges = ParsePillQueries(Queries);
		if (Badges.IsEmpty())
		{
			RemoveSearchPill(PillId);
			return;
		}
		Pill->Queries = MoveTemp(Badges);
		Pill->Name = MakeSearchPillName(Pill->GetQueryTexts());
		OnSearchBadgesChanged.Broadcast();
	}

	void FContentSourceSearch::RemoveSearchPill(int32 PillId)
	{
		if (SearchPills.RemoveAll([PillId](const FSearchPill& Pill) { return Pill.Id == PillId; }) > 0)
		{
			OnSearchBadgesChanged.Broadcast();
		}
	}

	void FContentSourceSearch::ToggleSearchPill(int32 PillId)
	{
		if (FSearchPill* Pill = FindSearchPillMutable(PillId))
		{
			Pill->bIsActive = !Pill->bIsActive;
			OnSearchBadgesChanged.Broadcast();
		}
	}

	void FContentSourceSearch::ShowOnlySearchPill(int32 PillId)
	{
		if (!FindSearchPill(PillId))
		{
			return;
		}
		for (FSearchPill& Pill : SearchPills)
		{
			Pill.bIsActive = Pill.Id == PillId;
		}
		OnSearchBadgesChanged.Broadcast();
	}

	FString FContentSourceSearch::MakeSearchPillName(TConstArrayView<FString> Queries) const
	{
		// Reads like Verse: kind<access><specifier> type, with components as types, then a path as it is and other keys as key:value
		struct FPart
		{
			FString Key;
			TArray<FString> Values;
		};
		TArray<FPart> Parts;
		for (FStringView Query : Queries)
		{
			const bool bHides = Query.StartsWith(HidingQueryPrefix, ESearchCase::IgnoreCase) && Query.EndsWith(HidingQuerySuffix);
			if (bHides)
			{
				Query = Query.Mid(HidingQueryPrefix.Len(), Query.Len() - HidingQueryPrefix.Len() - HidingQuerySuffix.Len());
			}
			int32 SignIndex = INDEX_NONE;
			if (!Query.FindChar(TEXT(':'), SignIndex))
			{
				continue;
			}
			const FString Key(Query.Left(SignIndex));
			const FString Value = (bHides ? TEXT("not ") : TEXT("")) + FString(Query.RightChop(SignIndex + 1));
			FPart* Part = Parts.FindByPredicate([&Key](const FPart& Other) { return Other.Key.Equals(Key, ESearchCase::IgnoreCase); });
			(Part ? *Part : Parts.Add_GetRef({ .Key = Key })).Values.Add(Value);
		}
		auto GetRank = [](const FString& Key)
		{
			if (Key.Equals(TEXT("kind"), ESearchCase::IgnoreCase))
			{
				return 0;
			}
			if (Key.StartsWith(TEXT("<")))
			{
				return 1;
			}
			if (Key.Equals(TEXT("type"), ESearchCase::IgnoreCase) || Key.Equals(TEXT("asset"), ESearchCase::IgnoreCase)
				|| Key.Equals(TEXT("component"), ESearchCase::IgnoreCase))
			{
				return 2;
			}
			return Key.Equals(TEXT("path"), ESearchCase::IgnoreCase) ? 3 : 4;
		};
		Algo::StableSortBy(Parts, [&GetRank](const FPart& Part) { return GetRank(Part.Key); });
		FString Code;
		bool bHasType = false;
		for (const FPart& Part : Parts)
		{
			const FString Values = FString::Join(Part.Values, TEXT("|"));
			switch (GetRank(Part.Key))
			{
			case 0:
				Code += Values;
				break;
			case 1:
				// A specifier key, such as "<access>", shows its values as specifiers: "<public>"
				Code += TEXT("<") + Values + TEXT(">");
				break;
			case 2:
				// The types of two keys must both match
				Code += (bHasType ? TEXT("&") : (Code.IsEmpty() ? TEXT("") : TEXT(" "))) + Values;
				bHasType = true;
				break;
			case 3:
				Code += (Code.IsEmpty() ? TEXT("") : TEXT(" ")) + Values;
				break;
			default:
				Code += (Code.IsEmpty() ? TEXT("") : TEXT(" ")) + Part.Key + TEXT(":") + Values;
				break;
			}
		}
		return Code;
	}

	TArray<FSearchPillDesc> FContentSourceSearch::GetSearchPillDescs() const
	{
		TArray<FSearchPillDesc> Descs;
		for (const FSearchPill& Pill : SearchPills)
		{
			Descs.Add({ .Queries = Pill.GetQueryTexts(), .bIsActive = Pill.bIsActive });
		}
		return Descs;
	}

	void FContentSourceSearch::SetSearchPills(TConstArrayView<FSearchPillDesc> Pills)
	{
		SearchPills.Reset();
		for (const FSearchPillDesc& Desc : Pills)
		{
			TArray<FSearchBadgeQuery> Badges = ParsePillQueries(Desc.Queries);
			if (Badges.IsEmpty())
			{
				continue;
			}
			FSearchPill& Pill = SearchPills.AddDefaulted_GetRef();
			Pill.Id = NextPillId++;
			Pill.Queries = MoveTemp(Badges);
			Pill.Name = MakeSearchPillName(Pill.GetQueryTexts());
			Pill.bIsActive = Desc.bIsActive;
		}
		OnSearchBadgesChanged.Broadcast();
	}

	TArray<FString> FContentSourceSearch::GetActiveSearchPillKeys() const
	{
		TArray<FString> Keys;
		for (const FSearchPill& Pill : SearchPills)
		{
			if (Pill.bIsActive)
			{
				Keys.Add(TEXT("pill:") + FString::Join(Pill.GetQueryTexts(), TEXT(" ")));
			}
		}
		return Keys;
	}

	FString FContentSourceSearch::TakeSearchBadges(const FString& Text, bool bInIsTyping)
	{
		// The start and the end of each word, so the text which stays keeps its own spaces, also the spaces in a quoted text
		TArray<TPair<int32, int32>> WordSpans;
		for (int32 Index = 0; Index < Text.Len();)
		{
			if (FChar::IsWhitespace(Text[Index]))
			{
				++Index;
				continue;
			}
			const int32 Start = Index;
			while (Index < Text.Len() && !FChar::IsWhitespace(Text[Index]))
			{
				++Index;
			}
			WordSpans.Emplace(Start, Index);
		}
		const auto GetWord = [&Text, &WordSpans](int32 WordIndex)
		{
			return FStringView(Text).Mid(WordSpans[WordIndex].Key, WordSpans[WordIndex].Value - WordSpans[WordIndex].Key);
		};
		const bool bIsLastWordComplete = !bInIsTyping || (!Text.IsEmpty() && FChar::IsWhitespace(Text[Text.Len() - 1]));
		bool bTookBadge = false;
		// The quote character of the quoted text of the current word, or 0 outside quotes
		TCHAR OpenQuote = 0;
		// The parentheses open before the current word, outside quotes. A query in a group, such as kind:class in
		// "(apple OR kind:class)", stays a part of the group, as a badge would change the meaning of the group
		int32 GroupDepth = 0;
		// The indices in WordSpans of the words which stay in the search text
		TArray<int32> SearchWords;
		for (int32 Index = 0; Index < WordSpans.Num(); ++Index)
		{
			const FStringView Word = GetWord(Index);
			// A word in quotes, such as kind:class in "red kind:class", stays a part of the quoted text and makes no badge
			bool bHasQuote = false;
			const bool bStartsInQuotes = OpenQuote != 0;
			const bool bStartsInGroup = GroupDepth > 0;
			// The space before the word ends any run of backslashes
			FSearchQuoteReader Quotes{ .OpenQuote = OpenQuote };
			for (const TCHAR Character : Word)
			{
				const bool bWasInQuotes = Quotes.OpenQuote != 0;
				Quotes.Read(Character);
				bHasQuote |= Quotes.OpenQuote != OpenQuote;
				OpenQuote = Quotes.OpenQuote;
				if (!bWasInQuotes && OpenQuote == 0)
				{
					GroupDepth = Character == TEXT('(') ? GroupDepth + 1 : (Character == TEXT(')') ? FMath::Max(GroupDepth - 1, 0) : GroupDepth);
				}
			}
			const bool bIsComplete = Index < WordSpans.Num() - 1 || bIsLastWordComplete;
			TOptional<FSearchBadgeQuery> Badge = (bIsComplete && !bStartsInQuotes && !bStartsInGroup && !bHasQuote)
				? ParseSearchBadge(Word)
				: TOptional<FSearchBadgeQuery>();
			if (!Badge.IsSet())
			{
				SearchWords.Add(Index);
				continue;
			}
			bTookBadge = true;
			// The NOT of "NOT kind:class" has no operand once the badge leaves, so the badge hides its rows, as "not(kind:class)". Each
			// NOT of "NOT NOT kind:class" goes, and the two cancel out
			while (!SearchWords.IsEmpty() && IsNotSearchOperator(GetWord(SearchWords.Last())))
			{
				SearchWords.Pop();
				Badge->bHidesRows = !Badge->bHidesRows;
			}
			AddOrReplaceSearchBadge(MoveTemp(Badge.GetValue()));
			// The badges filter the rows with the search text, so an operator before a badge has no right operand once the badge
			// leaves. A badge and the text always both filter the rows, also after an OR, as the filter pills and the search text of
			// the Content Browser
			if (!SearchWords.IsEmpty() && IsBinarySearchOperator(GetWord(SearchWords.Last())))
			{
				SearchWords.Pop();
			}
		}
		if (!bTookBadge)
		{
			return Text;
		}
		// An operator before the first word which stays has no left operand once the badges before it leave
		while (!SearchWords.IsEmpty() && IsBinarySearchOperator(GetWord(SearchWords[0])))
		{
			SearchWords.RemoveAt(0);
		}
		// The view builds its rows on this event with the old search text, then again on OnSearchTextChanged. That second build costs
		// one query for each typed badge, a keystroke of the user
		OnSearchBadgesChanged.Broadcast();
		// Two words which were next to each other keep the spaces between them, and one space takes the place of a badge
		FString RemainingText;
		for (int32 KeptIndex = 0; KeptIndex < SearchWords.Num(); ++KeptIndex)
		{
			const int32 WordIndex = SearchWords[KeptIndex];
			if (KeptIndex > 0)
			{
				const int32 PreviousWordIndex = SearchWords[KeptIndex - 1];
				RemainingText.Append(PreviousWordIndex == WordIndex - 1
					? FStringView(Text).Mid(WordSpans[PreviousWordIndex].Value, WordSpans[WordIndex].Key - WordSpans[PreviousWordIndex].Value)
					: FStringView(TEXT(" ")));
			}
			RemainingText.Append(GetWord(WordIndex));
		}
		// A complete last word gets a space after it, so the next typed word starts apart. A last word which stays keeps the spaces
		// typed after it, which can be a part of a quoted text
		if (bIsLastWordComplete && !RemainingText.IsEmpty())
		{
			const FStringView TypedSpaces = SearchWords.Last() == WordSpans.Num() - 1 ? FStringView(Text).Mid(WordSpans.Last().Value) : FStringView();
			RemainingText.Append(TypedSpaces.IsEmpty() ? FStringView(TEXT(" ")) : TypedSpaces);
		}
		return RemainingText;
	}

	TOptional<FSearchBadgeQuery> FContentSourceSearch::ParseSearchBadge(FStringView Text) const
	{
		FSearchBadgeQuery Badge;
		if (Text.StartsWith(HidingQueryPrefix, ESearchCase::IgnoreCase) && Text.EndsWith(HidingQuerySuffix))
		{
			Badge.bHidesRows = true;
			Text = Text.Mid(HidingQueryPrefix.Len(), Text.Len() - HidingQueryPrefix.Len() - HidingQuerySuffix.Len());
		}
		const TOptional<FQueryWordParts> Parts = SplitQueryWord(Text);
		if (!Parts || Parts->Value.IsEmpty() || Parts->bTestsColumn)
		{
			return {};
		}
		// Leaves a word with an operator of the search, such as "type:mesh||kind:module", in the search text
		if (Parts->Value.Contains(TEXT("&")) || Parts->Value.Contains(TEXT("|")))
		{
			return {};
		}
		// "not(kind!=folder)" shows the folders
		Badge.bHidesRows = Badge.bHidesRows != Parts->bNotEqual;
		Badge.Key = FString(Parts->Key);
		Badge.Value = FString(Parts->Value);
		TOptional<UE::Editor::ContentBrowser::FSearchFilter> SourceFilter = ContentSource->MakeSearchFilter(Badge.Key, Badge.Value);
		if (!SourceFilter.IsSet() || (!SourceFilter->PassesFilter && !SourceFilter->Conditions.IsSet()))
		{
			return {};
		}
		ensureMsgf(!SourceFilter->PassesFilter || !SourceFilter->Conditions.IsSet(),
			TEXT("The search badge %s sets both PassesFilter and Conditions, so the view tests only its conditions."), *Badge.GetQueryText());
		if (SourceFilter->Conditions.IsSet() && !SourceFilter->Conditions->IsCompiled())
		{
			SourceFilter->Conditions->Compile(UE::Editor::DataStorage::Queries::FEditorStorageQueryConditionCompileContext(&Storage));
		}
		// The badge shows the key and the value as the content source suggests them, so "KIND=Folder" shows "kind:folder"
		if (const FQueryKeySuggestions* QueryKey = QueryKeys.FindByPredicate([&Badge](const FQueryKeySuggestions& Key)
			{
				return Key.Key.Equals(Badge.Key, ESearchCase::IgnoreCase);
			}))
		{
			Badge.Key = QueryKey->Key;
			if (const FString* Value = QueryKey->Values.FindByPredicate([&Badge](const FString& SuggestedValue)
				{
					return SuggestedValue.Equals(Badge.Value, ESearchCase::IgnoreCase);
				}))
			{
				Badge.Value = *Value;
			}
		}
		Badge.Filter = MakeShared<const FContentSourceItemFilter>(Badge.GetQueryText(), MoveTemp(SourceFilter.GetValue()), Storage);
		return Badge;
	}

	void FContentSourceSearch::AddOrReplaceSearchBadge(FSearchBadgeQuery Badge)
	{
		const int32 BadgeIndex = IndexOfSearchBadge(Badge.Key, Badge.Value);
		if (BadgeIndex == INDEX_NONE)
		{
			SearchBadges.Add(MoveTemp(Badge));
		}
		else
		{
			SearchBadges[BadgeIndex] = MoveTemp(Badge);
		}
	}

	int32 FContentSourceSearch::IndexOfSearchBadge(FStringView Key, FStringView Value) const
	{
		return SearchBadges.IndexOfByPredicate([Key, Value](const FSearchBadgeQuery& Badge)
		{
			return Key.Equals(Badge.Key, ESearchCase::IgnoreCase) && Value.Equals(Badge.Value, ESearchCase::IgnoreCase);
		});
	}

	bool FContentSourceSearch::IsQueryStart(FStringView Word) const
	{
		if (Word.StartsWith(HidingQueryPrefix, ESearchCase::IgnoreCase))
		{
			// A closed "not(...)" with no query in it, such as "not(Apple)", is a search
			const FStringView InnerWord = Word.RightChop(HidingQueryPrefix.Len());
			return !InnerWord.EndsWith(HidingQuerySuffix) || IsQueryStart(InnerWord.LeftChop(HidingQuerySuffix.Len()));
		}
		if (const TOptional<FQueryWordParts> Parts = SplitQueryWord(Word))
		{
			if (Parts->bTestsColumn)
			{
				return false;
			}
			const FQueryKeySuggestions* QueryKey = QueryKeys.FindByPredicate([&Parts](const FQueryKeySuggestions& Key)
			{
				return Parts->Key.Equals(Key.Key, ESearchCase::IgnoreCase);
			});
			// A value which no suggested value holds and no badge takes, such as "kind:struct", is a search, so the view shows its
			// result instead of all the rows
			return QueryKey && (Parts->Value.IsEmpty()
				|| QueryKey->Values.ContainsByPredicate([&Parts](const FString& Value)
				{
					return Value.Contains(Parts->Value, ESearchCase::IgnoreCase);
				})
				|| ContentSource->MakeSearchFilter(QueryKey->Key, Parts->Value).IsSet());
		}
		// A part of a key with an operator of the search, such as "<ke" for a key "<key>", is a search with an error. A part of another
		// key, such as "ty" for a key "type", is a valid search, so the view searches for it at once
		FTextFilterExpressionEvaluator SearchEvaluator(ETextFilterExpressionEvaluatorMode::Complex);
		SearchEvaluator.SetFilterText(FText::FromString(FString(Word)));
		if (SearchEvaluator.GetFilterErrorText().IsEmpty())
		{
			return false;
		}
		// A part of a key and the '!' of "!:" or "!=", such as "kind!", also starts a query
		const FStringView KeyPart = Word.EndsWith(TEXT('!')) ? Word.LeftChop(1) : Word;
		return !KeyPart.IsEmpty() && QueryKeys.ContainsByPredicate([KeyPart](const FQueryKeySuggestions& QueryKey)
		{
			return QueryKey.Key.Contains(KeyPart, ESearchCase::IgnoreCase);
		});
	}

	TOptional<FQueryWordParts> FContentSourceSearch::SplitQueryWord(FStringView Word) const
	{
		int32 SignIndex = 0;
		while (SignIndex < Word.Len() && Word[SignIndex] != TEXT(':') && Word[SignIndex] != TEXT('='))
		{
			++SignIndex;
		}
		if (SignIndex == Word.Len())
		{
			return {};
		}
		FQueryWordParts Parts;
		int32 KeyLength = SignIndex;
		if (KeyLength > 0 && Word[KeyLength - 1] == TEXT('!'))
		{
			Parts.bNotEqual = true;
			--KeyLength;
		}
		if (KeyLength == 0)
		{
			return {};
		}
		Parts.Key = Word.Left(KeyLength);
		int32 ValueIndex = SignIndex + 1;
		if (Word[SignIndex] == TEXT('='))
		{
			if (!Parts.bNotEqual && ValueIndex < Word.Len() && Word[ValueIndex] == TEXT('='))
			{
				++ValueIndex;
			}
			// FNAME_Find, so a word typed in the search box adds no name
			const FName KeyName(Parts.Key, FNAME_Find);
			Parts.bTestsColumn = !KeyName.IsNone() && ColumnKeys.Contains(KeyName);
		}
		Parts.Value = Word.RightChop(ValueIndex);
		return Parts;
	}
}

#undef LOCTEXT_NAMESPACE
