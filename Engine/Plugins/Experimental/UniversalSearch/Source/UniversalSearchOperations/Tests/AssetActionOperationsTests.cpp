// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "AssetRegistry/AssetData.h"
#include "DataStorage/Features.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "MaterialDomain.h"
#include "Materials/Material.h"
#include "Misc/ScopeExit.h"
#include "TedsActionSystem.h"
#include "TedsAssetDataColumns.h"
#include "TedsStandardActions.h"

namespace UE::Editor::AssetData::Tests
{
	using namespace UE::Editor::DataStorage;

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetActionOperationsBrowseTest, "Editor.DataStorage.Actions.AssetOperations.Browse",
		EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetActionOperationsBrowseTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		UActionSystem* ActionSystem = Storage ? Storage->FindFactory<UActionSystem>() : nullptr;
		if (!TestNotNull(TEXT("Action system"), ActionSystem))
		{
			return false;
		}

		static const FName TableName = TEXT("AssetActionOperationsTest");
		TableHandle Table = Storage->FindTable(TableName);
		if (Table == InvalidTableHandle)
		{
			Table = Storage->RegisterTable({ FAssetDataColumn_Experimental::StaticStruct() }, TableName);
		}
		const RowHandle Asset = Storage->AddRow(Table);
		const RowHandle Missing = Storage->AddRow(Table);
		ON_SCOPE_EXIT
		{
			Storage->RemoveRow(Asset);
			Storage->RemoveRow(Missing);
		};
		Storage->GetColumn<FAssetDataColumn_Experimental>(Asset)->AssetData = FAssetData(UMaterial::GetDefaultMaterial(MD_Surface));

		const RowHandle Browse = ActionSystem->FindAction(Actions::Standard::Browse);
		TArray<RowHandle> Found;
		ActionSystem->GetActions(Found, FRowHandleArrayView(&Asset, 1, FRowHandleArrayView::EFlags::IsSorted | FRowHandleArrayView::EFlags::IsUnique));
		TestTrue(TEXT("Open applies to an asset"), Found.Contains(ActionSystem->FindAction(Actions::Standard::Open)));
		TestTrue(TEXT("Browse applies to an asset"), Browse != InvalidRowHandle);

		TArray<Actions::FRowOutcome> Outcomes;
		const RowHandle Rows[] = { Asset, Missing };
		ActionSystem->Test(Outcomes, Browse, FRowHandleArrayView(Rows, 2, FRowHandleArrayView::EFlags::None));
		if (TestEqual(TEXT("Outcomes"), Outcomes.Num(), 2))
		{
			const Actions::FRowOutcome* AssetOutcome = Outcomes.FindByPredicate([Asset](const Actions::FRowOutcome& Outcome) { return Outcome.Source == Asset; });
			const Actions::FRowOutcome* MissingOutcome = Outcomes.FindByPredicate([Missing](const Actions::FRowOutcome& Outcome) { return Outcome.Source == Missing; });
			TestTrue(TEXT("Can browse to an asset"), AssetOutcome && AssetOutcome->bSuccess);
			TestTrue(TEXT("Can't browse to a row without asset data"), MissingOutcome && !MissingOutcome->bSuccess);
		}
		return true;
	}
}

#endif // WITH_DEV_AUTOMATION_TESTS
