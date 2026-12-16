// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SearchProviderFactory.h"

#include "UniversalSearchTestProvider.generated.h"

/** Finds the rows a test gives it, whatever the text. Disabled, so the module skips it and only the tests that create it use it. */
UCLASS(Transient)
class UUniversalSearchTestProviderFactory : public UUniversalSearchProviderFactory
{
	GENERATED_BODY()

public:
	static FName GetGroupId() { return TEXT("UniSearch::Tests"); }

	TArray<UE::Editor::DataStorage::RowHandle> Rows;

	bool IsEnabled() const override { return false; }

	void GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups) override
	{
		Groups.Add({ .Id = GetGroupId(), .Name = INVTEXT("Tests") });
	}

protected:
	void Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text) override
	{
		{
			UE::UniversalSearch::FSearchResults::FScopedDataGroup Data = Results->GetResultsFor(GetGroupId());
			Data.GetData().Append(Rows);
		}
		Results->IncrementRevisionFor(GetGroupId());
		Results->MarkSearchCompleted();
	}
};
