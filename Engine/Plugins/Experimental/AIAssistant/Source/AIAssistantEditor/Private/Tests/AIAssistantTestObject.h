// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "ContentBrowserDataSource.h"
#include "ContentBrowserItemData.h"
#include "ContentBrowserItemPath.h"
#include "UObject/Object.h"
#include "UObject/SoftObjectPath.h"

#include "AIAssistantInstance.h"

#include "AIAssistantTestObject.generated.h"


// Content Browser data source that gives one asset an alias.
UCLASS()
class UAIAssistantTestAliasDataSource : public UContentBrowserDataSource
{
	GENERATED_BODY()

public:
	void AddAlias(const FSoftObjectPath& InAsset, const FName InAlias)
	{
		Asset = InAsset;
		Alias = InAlias;
		QueueItemDataUpdate(FContentBrowserItemDataUpdate::MakeItemAddedUpdate(FContentBrowserItemData(
			this, EContentBrowserItemFlags::Type_File, InAlias, InAlias, FText(), nullptr, NAME_None)));
	}

	virtual TArray<FContentBrowserItemPath> GetAliasesForPath(const FSoftObjectPath& InInternalPath) const override
	{
		TArray<FContentBrowserItemPath> Aliases;
		if (!Alias.IsNone() && InInternalPath == Asset)
		{
			Aliases.Emplace(Alias, EContentBrowserPathType::Internal);
		}
		return Aliases;
	}

private:
	FSoftObjectPath Asset;
	FName Alias;
};

// Simple UObject used by tests.
UCLASS()
class UAIAssistantTestObject : public UObject
{
	GENERATED_BODY()

public:
	void SetName(const FString& InstanceName)
	{
		Name = InstanceName;
	}

	const FString& GetName() const
	{
		return Name;
	}

	// UFUNCTION-bound listener for dynamic multicast delegates that carry a
	// single FString. Appended values are observable via ReceivedStrings.
	UFUNCTION()
	void ReceiveString(const FString& Value)
	{
		ReceivedStrings.Add(Value);
	}

	// UFUNCTION-bound listener for FAIAssistantOnConversationUpdated.
	// Appended events are observable via ReceivedConversationUpdates.
	UFUNCTION()
	void ReceiveConversationUpdate(
		const FString& ConversationId, EAIAssistantConversationUpdateType UpdateType)
	{
		ReceivedConversationUpdates.Add({ConversationId, UpdateType});
	}

	struct FCapturedConversationUpdate
	{
		FString ConversationId;
		EAIAssistantConversationUpdateType UpdateType;
	};

	UPROPERTY()
	int32 TestValue = 0;

	UPROPERTY()
	TArray<FString> ReceivedStrings;

	TArray<FCapturedConversationUpdate> ReceivedConversationUpdates;

private:
	FString Name;
};
