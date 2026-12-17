// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Tabs/TabSearchProviderFactory.h"

#include "Tabs/TabSearchColumns.h"
#include "Tabs/TabSearchIndex.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TabSearchProviderFactory)

#define LOCTEXT_NAMESPACE "UniversalSearchTabs"

void UUniversalSearchTabProviderFactory::GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups)
{
	Groups.Add(UE::UniversalSearch::FGroupDescription{
		.Id = UE::UniversalSearch::Tabs::GroupName,
		.Name = LOCTEXT("GroupName", "Panels"),
		.IconName = FName(TEXT("Icons.Layout")) });
}

void UUniversalSearchTabProviderFactory::Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups,
	FStringView Text)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::UniversalSearch;

	constexpr int32 MaxResults = 30;
	Tabs::FTabIndex* Index = Tabs::FTabIndex::Get();
	if (Index && Groups.Contains(Tabs::GroupName))
	{
		TArray<RowHandle> Rows;
		Index->Search(Text, MaxResults, Rows);
		if (!Rows.IsEmpty())
		{
			FSearchResults::FScopedDataGroup Data = Results->GetResultsFor(Tabs::GroupName);
			for (RowHandle Row : Rows)
			{
				Data.GetData().Add(Row);
			}
		}
		Results->IncrementRevisionFor(Tabs::GroupName);
	}
	Results->MarkSearchCompleted();
}

#undef LOCTEXT_NAMESPACE
