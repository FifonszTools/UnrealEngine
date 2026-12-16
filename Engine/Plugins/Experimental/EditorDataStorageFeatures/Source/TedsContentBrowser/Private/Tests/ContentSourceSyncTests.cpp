// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/Build.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "ContentSources/Columns/ContentSourcesColumns.h"
#include "DataStorage/Features.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Misc/AutomationTest.h"
#include "Widgets/ContentSourceSync.h"

BEGIN_DEFINE_SPEC(FContentSourceSyncSpec, "VEI.TedsContentBrowser.ContentSourceSync",
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
	UE::Editor::DataStorage::ICoreProvider* Storage = nullptr;
	TArray<UE::Editor::DataStorage::RowHandle> AddedRows;
END_DEFINE_SPEC(FContentSourceSyncSpec)

void FContentSourceSyncSpec::Define()
{
	using namespace UE::Editor::DataStorage;
	using namespace TedsContentBrowser::Private;

	BeforeEach([this]()
	{
		Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	});

	AfterEach([this]()
	{
		for (const RowHandle Row : AddedRows)
		{
			if (Storage && Storage->IsRowAvailable(Row))
			{
				Storage->RemoveRow(Row);
			}
		}
		AddedRows.Reset();
	});

	It("takes the rows of a sync request once, from its own widget row only", [this]()
	{
		if (!Storage)
		{
			AddError(TEXT("No data storage"));
			return;
		}
		const TableHandle WidgetTable = Storage->FindTable(TEXT("Editor_WidgetTable"));
		if (WidgetTable == InvalidTableHandle)
		{
			AddError(TEXT("No widget table"));
			return;
		}
		const RowHandle WidgetRow = AddedRows.Add_GetRef(Storage->AddRow(WidgetTable));
		const RowHandle OtherWidgetRow = AddedRows.Add_GetRef(Storage->AddRow(WidgetTable));
		const RowHandle Shown = AddedRows.Add_GetRef(Storage->AddRow(WidgetTable));

		TestFalse(TEXT("No request"), TakeSyncRequest(*Storage, WidgetRow).IsSet());
		Storage->AddColumn(WidgetRow, FContentSourceSyncRequestColumn{ .Rows = { Shown } });
		TestFalse(TEXT("Not the request of another view"), TakeSyncRequest(*Storage, OtherWidgetRow).IsSet());
		const TOptional<TArray<RowHandle>> Rows = TakeSyncRequest(*Storage, WidgetRow);
		TestTrue(TEXT("The requested rows"), Rows.IsSet() && Rows.GetValue() == TArray<RowHandle>({ Shown }));
		TestFalse(TEXT("The request is removed"), Storage->HasColumns<FContentSourceSyncRequestColumn>(WidgetRow));
		TestFalse(TEXT("Taken once"), TakeSyncRequest(*Storage, WidgetRow).IsSet());
	});
}

#endif
