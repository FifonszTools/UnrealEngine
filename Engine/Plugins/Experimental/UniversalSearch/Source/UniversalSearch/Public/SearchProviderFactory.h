// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include <atomic>
#include "DataStorage/Handles.h"
#include "Containers/Map.h"
#include "Containers/Set.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Internationalization/Text.h"
#include "Misc/ScopeLock.h"
#include "Misc/Timespan.h"
#include "Templates/FunctionFwd.h"
#include "Textures/SlateIcon.h"
#include "UObject/NameTypes.h"

#include "SearchProviderFactory.generated.h"

namespace UE::UniversalSearch
{
	class FSearchResults
	{
	public:
		using GroupId = FName;

		/** A temporary view of the data. This locks further access to the search results and should therefore not be stored beyond function scope. */
		class FScopedDataGroup
		{
			friend class FSearchResults;
		public:
			UNIVERSALSEARCH_API ~FScopedDataGroup();

			UNIVERSALSEARCH_API UE::Editor::DataStorage::FRowHandleArray& GetData();
			UNIVERSALSEARCH_API const UE::Editor::DataStorage::FRowHandleArray& GetData() const;

		private:
			FScopedDataGroup(UE::Editor::DataStorage::FRowHandleArray& InData, FCriticalSection& InDataLock);
			
			UE::Editor::DataStorage::FRowHandleArray& Data;
			FCriticalSection& DataLock;
		};

		UNIVERSALSEARCH_API void ListGroups(const TFunctionRef<void(const GroupId&)>& Callback) const;
		UNIVERSALSEARCH_API bool HasGroup(const GroupId& GroupId) const;

		UNIVERSALSEARCH_API FScopedDataGroup GetResultsFor(const GroupId& Group);
		
		UNIVERSALSEARCH_API uint32 GetRevisionFor(const GroupId& Group) const;
		UNIVERSALSEARCH_API uint32 GetRevision() const;
		UNIVERSALSEARCH_API void IncrementRevisionFor(const GroupId& Group);

		UNIVERSALSEARCH_API int32 GetTotalResultCount() const;
		UNIVERSALSEARCH_API void AddAdditionalStatisticsText(const FString& Text);
		UNIVERSALSEARCH_API const FString& GetAdditionalStatisticsText() const;
		UNIVERSALSEARCH_API FTimespan GetTotalSearchTime() const;
		UNIVERSALSEARCH_API void AddToSearchTime(FTimespan Time);

		UNIVERSALSEARCH_API void AddSearchProvider(int32 Count = 1);
		UNIVERSALSEARCH_API void MarkSearchCompleted();
		UNIVERSALSEARCH_API bool HasPendingSearches() const;

		UNIVERSALSEARCH_API void MarkInactive();
		UNIVERSALSEARCH_API bool IsActive() const;

	private:
		TMap<GroupId, UE::Editor::DataStorage::FRowHandleArray> Results;
		TMap<GroupId, uint32> Revisions;
		FString AdditionalStatisticsDescription;
		FTimespan TotalSearchTime{};
		uint32 Revision = 1;
		mutable FCriticalSection ResultDataLock;
		int32 SearchProviderCount = 0;
		std::atomic<bool> bIsActive = true;
	};

	/** Information related a group of results. The information is used to create filters and groups in the results. */
	struct FGroupDescription
	{
		/** Unique identifier used for fast lookups of the group. */
		FSearchResults::GroupId Id;
		/** Name shown on the filter button and group section in the results. */
		FText Name;
		/** Name for the icon to be shown on the filter button and group section in the results. */
		FName IconName;
		/** The style set of the icon, or none for the app style. */
		FName IconStyleSetName;
		/**
		 * If a search provider has at least one group that's on demand that search provider will not receive a call to start
		 * a search unless the user explicitly opens the group in the search results. This also means the group is always
		 * visible and isn't filtered out. When a new search is started, for instance by adding an extra letter, the group
		 * is automatically collapsed.
		 */
		bool bOnDemand = false;
	};
} // namespace UE::UniversalSearch

/**
 * Base class used to extend the search capabilities of the Universal Search. Factories are automatically discovered and initialized
 * by the Universal Search. The factories execute a search on a particular set of data. Each factory can provide a group which users
 * can filter on and are shown in the UI as filter buttons. Results can incrementally be added to FSearchResults, which can be used
 * to spread the cost of searching across multiple frames or delay providing results to a later point in time.
 */
UCLASS(MinimalAPI)
class UUniversalSearchProviderFactory : public UObject
{
	GENERATED_BODY()

public:
	~UUniversalSearchProviderFactory() override = default;

	/** 
	 * Opportunity to initialize the search factory. Not all data may be available when the constructor is called, while this call provides
	 * better guarantees the search factory is ready to be initialized.
	 */
	UNIVERSALSEARCH_API virtual void Initialize();

	/** Disabled providers are never initialized nor shown. */
	virtual bool IsEnabled() const { return true; }

	/** 
	 * Retrieve the search groups supported by this search factory. Search groups are presented to users as filters so they can limit the
	 * area of data being searched.
	 */
	UNIVERSALSEARCH_API virtual void GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups);
	/**
	 * Sets up a new search, measures the amount of time it took to process and adds that time to the total search time in the results.
	 * It's recommended to not perform searches that take a long time here as it locks the UI. Override this function if timing needs to
	 * be done locally, otherwise implement Search to let this call handle recording the time.
	 */
	UNIVERSALSEARCH_API virtual void TimedSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text);
	/** Alerts that the provided results are about be invalidated and no longer used. */
	UNIVERSALSEARCH_API virtual void ClearSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results);

protected:
	/** Same as TimedSearch, but does not require recording any time spend processing. */
	UNIVERSALSEARCH_API virtual void Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text);
};
