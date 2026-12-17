// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "SearchProviderFactory.h"

#include "TabSearchProviderFactory.generated.h"

/** Searches the tabs the Window and Tools menus of the focused editor open. */
UCLASS()
class UUniversalSearchTabProviderFactory final : public UUniversalSearchProviderFactory
{
	GENERATED_BODY()

public:
	virtual void GetGroups(TArray<UE::UniversalSearch::FGroupDescription>& Groups) override;

protected:
	virtual void Search(TSharedPtr<UE::UniversalSearch::FSearchResults> Results, TConstArrayView<FName> Groups, FStringView Text) override;
};
