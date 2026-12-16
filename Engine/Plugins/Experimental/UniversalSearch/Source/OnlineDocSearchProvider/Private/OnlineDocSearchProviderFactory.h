// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "DataStorage/Handles.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/Queue.h"
#include "Elements/Framework/TypedElementRowHandleArray.h"
#include "Interfaces/IHttpRequest.h"
#include "Misc/TVariant.h"
#include "SearchProviderFactory.h"
#include "Templates/UniquePtr.h"

#include "OnlineDocSearchProviderFactory.generated.h"

namespace UE::UniversalSearch::TedsSearchProviders
{
	class FQueryBasedSearchProviders;
}
class UScriptStruct;
namespace UE::Editor::DataStorage
{
	class ICoreProvider;
} // namespace UE::Editor::DataStorage

UCLASS()
class UOnlineDocSearchProviderFactory : public UUniversalSearchProviderFactory
{
	GENERATED_BODY()

public:
	virtual ~UOnlineDocSearchProviderFactory() override = default;

	virtual void Initialize() override;
	virtual bool IsEnabled() const override;

	virtual void GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups) override;
	virtual void ClearSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results) override;

protected:
	virtual void Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text) override;

private:
	static const FName GroupName;
	static const FTimespan MinSearchRequestDelay;
	
	void StartSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, const FString& Input);
	void OnSearchCompleted(
		TWeakPtr<UE::UniversalSearch::FSearchResults> Results, FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful);
	void QueueUpdate();

	struct FWebSearchResult
	{
		UE::Editor::DataStorage::FRowHandleArray Rows;
		double StartTime = 0;
	};
	using WebSearchResultMap = TMap<TWeakPtr<UE::UniversalSearch::FSearchResults>, FWebSearchResult>;
	WebSearchResultMap WebSearchResults;

	struct FPendingSearch
	{
		TWeakPtr<UE::UniversalSearch::FSearchResults> Results;
		FString Input;
	};
	TQueue<FPendingSearch> PendingSearches;
	double LastSearchRequestTime = 0.0;

	UE::Editor::DataStorage::ICoreProvider* Teds = nullptr;
	UE::Editor::DataStorage::TableHandle OnlineDocTable = UE::Editor::DataStorage::InvalidTableHandle;
};