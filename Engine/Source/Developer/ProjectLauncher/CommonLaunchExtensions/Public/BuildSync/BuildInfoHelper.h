// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Experimental/BuildListRetriever.h"
#include "Shared/UGSBuildInfoRetriever.h"
#include "Shared/BackendRetriever.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include <atomic>

#define UE_API COMMONLAUNCHEXTENSIONS_API


class FBuildInfoHelper : public TSharedFromThis<FBuildInfoHelper>
{
public:
	UE_API FBuildInfoHelper();
	UE_API ~FBuildInfoHelper();

	struct FBuildInfo : public TSharedFromThis<FBuildInfo>
	{
		TSharedPtr<UE::Zen::Build::FBuildListRetriever::FBuildGroup> Group;

		TSharedPtr<FUGSBuildInfoRetriever::FUGSBuildInfo> UGSBuildInfo;
		TArray<FString> Backends;

		TSet<FName> Platforms;
		TMap<FName,TArray<FString>> PlatformToArtifacts;
	};


	UE_API void SetProjectName( const FString& InProjectName );
	UE_API void SetBuildType( const FString& InBuildType );
	UE_API FString GetBuildType() const;
	UE_API void SetBuildsRefreshedHandler(TFunction<void()> OnBuildsRefreshed);


	// build service connection
	UE_API void Connect();
	UE_API bool IsConnected() const;
	UE_API bool IsConfigured() const;
	UE_API FText GetErrorText() const;

	// build list refresh
	UE_API void Refresh( bool bFullRefresh );
	UE_API bool IsRefreshing() const;

	// list filtering
	struct FFilter
	{
		FTimespan MaxAge = FTimespan::FromDays(14); // zero means no age limit - the default matches the window BuildStorageTool shows
		int32 MaxItems = 0; // zero means no item limit
	};
	void SetFilter( const FFilter& Filter );



	UE_API TSharedRef<UE::Zen::Build::FBuildServiceInstance> GetServiceInstance() const;

	UE_API const TArray<TSharedPtr<FBuildInfo>>& GetBuildInfos() const;

	UE_API const TMap<FString,TSharedRef<UE::Zen::Build::FBuildListRetriever::FBuildType>>& GetBuildTypesMap() const;

	UE_API const TSet<FString>& GetAllKnownNamedArtifacts() const;

	UE_API FString GetPlatformNameFromNamedArtifact( const FString& NamedArtifact, const UE::Zen::Build::FBuildServiceInstance::FBuildRecord* BuildRecord = nullptr ) const;

	UE_API static const TCHAR* DefaultBuildType;

	

private:


	TFunction<void()> OnBuildsRefreshed;
	FString ProjectName;
	FString BuildType;
	std::atomic<bool> bBuildListRetrieverInitComplete;
	TSharedPtr<UE::Zen::Build::FBuildListRetriever> BuildListRetriever;
	TSharedPtr<FBackendRetriever> BackendRetriever;
	TSharedPtr<FUGSBuildInfoRetriever> UGSBuildInfoRetriever;
	TSet<FString> KnownPlatformNames;


	FFilter Filter;




	// build list details
	void RefreshBackend();
	void RefreshUGSBuildInfo();
	void RefreshBuildGroups();
	void CreateFilteredBuildGroups( const TArrayView<TSharedRef<UE::Zen::Build::FBuildListRetriever::FBuildGroup>>& BuildGroups ); 

	TArray<TSharedRef<UE::Zen::Build::FBuildListRetriever::FBuildGroup>> FilteredBuildGroups;
	std::atomic<bool> bBuildGroupsRequestComplete;

	// build info
	std::atomic<bool> bIsRefreshing = false;
	void CheckRefreshComplete();
	void RebuildBuildInfos();
	TArray<TSharedPtr<FBuildInfo>> BuildInfos;
	TMap<FString,TSharedRef<UE::Zen::Build::FBuildListRetriever::FBuildType>> BuildTypesMap;
	TSet<FString> AllKnownNamedArtifacts;



};

#undef UE_API
