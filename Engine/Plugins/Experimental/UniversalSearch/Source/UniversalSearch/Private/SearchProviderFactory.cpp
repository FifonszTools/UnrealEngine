// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SearchProviderFactory.h"

namespace UE::UniversalSearch
{
	//
	// FSearchResults::FScopedDataGroup
	//

	FSearchResults::FScopedDataGroup::FScopedDataGroup(UE::Editor::DataStorage::FRowHandleArray& InData, FCriticalSection& InDataLock)
		: Data(InData)
		, DataLock(InDataLock)
	{
		DataLock.Lock();
	}

	FSearchResults::FScopedDataGroup::~FScopedDataGroup()
	{
		DataLock.Unlock();
	}

	UE::Editor::DataStorage::FRowHandleArray& FSearchResults::FScopedDataGroup::GetData()
	{
		return Data;
	}

	const UE::Editor::DataStorage::FRowHandleArray& FSearchResults::FScopedDataGroup::GetData() const
	{
		return Data;
	}



	//
	// FSearchResults
	//

	void FSearchResults::ListGroups(const TFunctionRef<void(const GroupId&)>& Callback) const
	{
		FScopeLock DataLock(&ResultDataLock);

		for (const TPair<GroupId, UE::Editor::DataStorage::FRowHandleArray>& Data : Results)
		{
			if (!Data.Value.IsEmpty())
			{
				Callback(Data.Key);
			}
		}
	}

	bool FSearchResults::HasGroup(const GroupId& GroupId) const
	{
		FScopeLock DataLock(&ResultDataLock);
		return Results.Find(GroupId) != nullptr;
	}

	FSearchResults::FScopedDataGroup FSearchResults::GetResultsFor(const GroupId& Group)
	{
		FScopeLock DataLock(&ResultDataLock);
		return FScopedDataGroup(Results.FindOrAdd(Group), ResultDataLock);
	}

	uint32 FSearchResults::GetRevisionFor(const GroupId& Group) const
	{
		FScopeLock DataLock(&ResultDataLock);

		if (const uint32* Result = Revisions.Find(Group))
		{
			return *Result;
		}
		else
		{
			return 0;
		}
	}

	uint32 FSearchResults::GetRevision() const
	{
		FScopeLock DataLock(&ResultDataLock); 
		
		return Revision;
	}

	void FSearchResults::IncrementRevisionFor(const GroupId& Group)
	{
		FScopeLock DataLock(&ResultDataLock); 
		
		if (uint32* Result = Revisions.Find(Group))
		{
			(*Result)++;
		}
		else
		{
			Revisions.Add(Group, 1);
		}
		Revision++;
	}

	int32 FSearchResults::GetTotalResultCount() const
	{
		FScopeLock DataLock(&ResultDataLock); 
		
		int32 Result = 0;
		for (const TPair<FName, UE::Editor::DataStorage::FRowHandleArray>& Data : Results)
		{
			Result += Data.Value.GetRows().Num();
		}
		return Result;
	}

	void FSearchResults::AddAdditionalStatisticsText(const FString& Text)
	{
		if (!AdditionalStatisticsDescription.IsEmpty())
		{
			AdditionalStatisticsDescription += TEXT('\n');
		}
		AdditionalStatisticsDescription += Text;
	}

	const FString& FSearchResults::GetAdditionalStatisticsText() const
	{
		return AdditionalStatisticsDescription;
	}

	FTimespan FSearchResults::GetTotalSearchTime() const
	{
		FScopeLock DataLock(&ResultDataLock);

		return TotalSearchTime;
	}

	void FSearchResults::AddToSearchTime(FTimespan Time)
	{
		FScopeLock DataLock(&ResultDataLock);

		TotalSearchTime += Time;
	}

	void FSearchResults::AddSearchProvider(int32 Count)
	{
		FScopeLock DataLock(&ResultDataLock);

		SearchProviderCount += Count;
		Revision++;
	}

	void FSearchResults::MarkSearchCompleted()
	{
		FScopeLock DataLock(&ResultDataLock);

		checkf(SearchProviderCount > 0, TEXT("More Search Providers marked as complete then were provided."));
		SearchProviderCount--;
		Revision++;
	}

	bool FSearchResults::HasPendingSearches() const
	{
		return SearchProviderCount > 0;
	}

	void FSearchResults::MarkInactive()
	{
		bIsActive = false;
	}

	bool FSearchResults::IsActive() const
	{
		return bIsActive;
	}
} // namespace UE::UniversalSearch

void UUniversalSearchProviderFactory::Initialize()
{
}

void UUniversalSearchProviderFactory::GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups)
{
}

void UUniversalSearchProviderFactory::TimedSearch(
	TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text)
{
	double StartTime = FPlatformTime::Seconds();

	Search(Results, Groups, Text);
	
	double EndTime = FPlatformTime::Seconds();
	Results->AddToSearchTime(FTimespan::FromSeconds(EndTime - StartTime));
}

void UUniversalSearchProviderFactory::ClearSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results)
{
}

void UUniversalSearchProviderFactory::Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results,
	TConstArrayView<FName> Groups, FStringView Text)
{

}

