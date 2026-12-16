// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "OnlineDocSearchProviderFactory.h"

#include "DataStorage/Features.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "HttpModule.h"
#include "Interfaces/IHttpResponse.h"
#include "OnlineDocColumns.h"
#include "OnlineDocTedsFactory.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "UniversalSearchSettings.h"

bool UOnlineDocSearchProviderFactory::IsEnabled() const
{
	const UUniversalSearchSettings* Settings = GetDefault<UUniversalSearchSettings>();
	return Settings && Settings->bSearchOnlineDocumentation;
}

#define LOCTEXT_NAMESPACE "OnlineDocUniversalSearchModule"

const FName UOnlineDocSearchProviderFactory::GroupName = FName(TEXT("OnlineDoc"));
const FTimespan UOnlineDocSearchProviderFactory::MinSearchRequestDelay = FTimespan::FromSeconds(1.0);

void UOnlineDocSearchProviderFactory::Initialize()
{
	using namespace UE::Editor::DataStorage;

	Teds = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	checkf(Teds, TEXT("Online documentation search requires the TEDS Editor Data Storage to function."));

	const UOnlineDocTedsFactory* OnlineDocData = Teds->FindFactory<UOnlineDocTedsFactory>();
	OnlineDocTable = OnlineDocData->GetOnlineDocTable();

	Teds->RegisterCooperativeUpdate(FName("UniSearch::OnlineDocs"), ICoreProvider::ECooperativeTaskPriority::Low, 
		[this](FTimespan)
		{
			QueueUpdate();
		});
}

void UOnlineDocSearchProviderFactory::GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups)
{
	using namespace UE::UniversalSearch;

	Groups.Add(FGroupDescription
		{
			.Id = GroupName,
			.Name = LOCTEXT("FilterName", "Online Documentation"),
			.IconName = FName(TEXT("LevelEditor.Tutorials")),
			.bOnDemand = true
		});
}

void UOnlineDocSearchProviderFactory::ClearSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results)
{
	using namespace UE::Editor::DataStorage;
	
	if (FWebSearchResult* WebSearch = WebSearchResults.Find(Results))
	{
		for (RowHandle Row : WebSearch->Rows.GetRows())
		{
			Teds->RemoveRow(Row);
		}
		WebSearchResults.Remove(Results);
	}
}

void UOnlineDocSearchProviderFactory::Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results,
	TConstArrayView<FName> Groups, FStringView Text)
{
	using namespace UE::Editor::DataStorage;
	
	if (Groups.Contains(GroupName))
	{
		FString SanitizedString = FString(Text);
		SanitizedString.ReplaceInline(TEXT(" "), TEXT("%20"));
		
		if (FTimespan::FromSeconds(FPlatformTime::Seconds() - LastSearchRequestTime) >= MinSearchRequestDelay)
		{
			StartSearch(Results, SanitizedString);
		}
		else
		{
			PendingSearches.Enqueue(FPendingSearch{ .Results = MoveTemp(Results), .Input = MoveTemp(SanitizedString) });
		}
	}
}

void UOnlineDocSearchProviderFactory::StartSearch(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, const FString& Input)
{
	if (!WebSearchResults.Contains(Results))
	{
		TSharedRef<IHttpRequest> HttpRequest = FHttpModule::Get().CreateRequest();
		HttpRequest->SetVerb("GET");
		HttpRequest->SetHeader("Content-Type", "application/json");
		HttpRequest->SetURL(FString::Printf(
			TEXT("https://dev.epicgames.com/community/api/search/index.json?")
			TEXT("page=1&")
			TEXT("per_page=25&")
			TEXT("query=%s&")
			TEXT("application=unreal_engine&")
			TEXT("published_at_range=any_time&")
			TEXT("sort_by=relevancy&")
			TEXT("preferred_locale=en-us"),
			*Input));
		HttpRequest->OnProcessRequestComplete().BindLambda(
			[this, Results = Results.ToWeakPtr()](FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful)
			{
				OnSearchCompleted(Results, Request, Response, bWasSuccessful);
			});
		HttpRequest->ProcessRequest();
		
		LastSearchRequestTime = FPlatformTime::Seconds();
		WebSearchResults.Add(Results, FWebSearchResult{ .StartTime = LastSearchRequestTime });
	}
}

void UOnlineDocSearchProviderFactory::OnSearchCompleted(
	TWeakPtr<UE::UniversalSearch::FSearchResults> Results, FHttpRequestPtr Request, FHttpResponsePtr Response, bool bWasSuccessful)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::UniversalSearch;

	checkf(IsInGameThread(), TEXT("Expected results from an online documentation search to be processed on the game thread."));

	FString ContentType = bWasSuccessful ? Response->GetContentType() : FString();
	if (bWasSuccessful && Response->GetContentType().StartsWith(TEXT("application/json")))
	{
		if (FWebSearchResult* SearchResults = WebSearchResults.Find(Results))
		{
			if (TSharedPtr<UE::UniversalSearch::FSearchResults> ResultsPinned = Results.Pin())
			{
				TSharedPtr<FJsonObject> JsonResults = MakeShareable(new FJsonObject());
				TSharedRef<TJsonReader<TCHAR>> JsonReader = TJsonReaderFactory<TCHAR>::Create(Response->GetContentAsString());
				FJsonSerializer::Deserialize(JsonReader, JsonResults);

				const TArray<TSharedPtr<FJsonValue>>* Data = nullptr;
				if (JsonResults->TryGetArrayField(TEXT("Data"), Data); Data && !Data->IsEmpty())
				{
					SearchResults->Rows.Reserve(Data->Num());
					for (const TSharedPtr<FJsonValue>& SiteLink : *Data)
					{
						const TSharedPtr<FJsonObject>* SiteLinkObject = nullptr;
						if (SiteLink->TryGetObject(SiteLinkObject))
						{
							FOnlineDocLinkColumn Link;
							(*SiteLinkObject)->TryGetStringField(TEXT("title"), Link.Title);
							(*SiteLinkObject)->TryGetStringField(TEXT("url"), Link.Url);
							(*SiteLinkObject)->TryGetStringField(TEXT("excerpt"), Link.Excerpt);
							RowHandle Row = Teds->AddRow(OnlineDocTable, [this, Link = MoveTemp(Link)](RowHandle Row) mutable
								{
									Teds->AddColumn(Row, MoveTemp(Link));
								});
							SearchResults->Rows.Add(Row);
						}
					}

					if (!SearchResults->Rows.IsEmpty())
					{
						FSearchResults::FScopedDataGroup GroupData = ResultsPinned->GetResultsFor(GroupName);
						GroupData.GetData() = SearchResults->Rows;
						ResultsPinned->IncrementRevisionFor(GroupName);
					}
					double EndTime = FPlatformTime::Seconds();
					ResultsPinned->AddAdditionalStatisticsText(FString::Printf(TEXT("Online search took %.2fms"),
						FTimespan::FromSeconds(EndTime - SearchResults->StartTime).GetTotalMilliseconds()));
				}
				ResultsPinned->MarkSearchCompleted();
			}

			return;
		}
	}
	
	if (TSharedPtr<UE::UniversalSearch::FSearchResults> ResultsPin = Results.Pin(); ResultsPin && ResultsPin->IsActive())
	{
		ResultsPin->MarkSearchCompleted();
	}
}

void UOnlineDocSearchProviderFactory::QueueUpdate()
{
	using namespace UE::UniversalSearch;

	// Generally check for any pending searches and if enough time has passed.
	if (FPendingSearch* Pending = PendingSearches.Peek();
		Pending && FTimespan::FromSeconds(FPlatformTime::Seconds() - LastSearchRequestTime) >= MinSearchRequestDelay)
	{
		if (TSharedPtr<UE::UniversalSearch::FSearchResults> PendingResults = Pending->Results.Pin();
			PendingResults && PendingResults->IsActive())
		{
			StartSearch(PendingResults, Pending->Input);
		}
		PendingSearches.Pop();
	}
}

#undef LOCTEXT_NAMESPACE
