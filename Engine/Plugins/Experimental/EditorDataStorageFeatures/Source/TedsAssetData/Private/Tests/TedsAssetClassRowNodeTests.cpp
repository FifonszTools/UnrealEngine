// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "QueryStack/TedsAssetClassRowNode.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "TedsAssetDataColumns.h"

#include "AssetRegistry/AssetData.h"
#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "DataStorage/Features.h"
#include "DataStorage/Handles.h"
#include "Elements/Framework/TypedElementRowHandleArrayView.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "Engine/Texture.h"
#include "Engine/Texture2D.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopeExit.h"
#include "TedsQueryStackExecutor.h"
#include "Templates/Function.h"
#include "Templates/SharedPointer.h"
#include "UObject/NameTypes.h"
#include "UObject/TopLevelAssetPath.h"

namespace UE::Editor::AssetData::AssetClassRowNode::Tests
{
	using namespace UE::Editor::DataStorage;

	// No real asset has these classes, so only the rows the tests add can match them.
	constexpr const TCHAR* FakeRootClassPath = TEXT("/Script/TedsAssetDataTests.AssetClassRowNodeFakeRoot");
	constexpr const TCHAR* FakeOtherRootClassPath = TEXT("/Script/TedsAssetDataTests.AssetClassRowNodeFakeOtherRoot");
	constexpr const TCHAR* FakeUnrelatedClassPath = TEXT("/Script/TedsAssetDataTests.AssetClassRowNodeFakeUnrelated");

	TableHandle FindOrRegisterAssetTable(ICoreProvider& Storage)
	{
		const FName TableName("AssetClassRowNodeTest");
		TableHandle Table = Storage.FindTable(TableName);
		if (Table == InvalidTableHandle)
		{
			Table = Storage.RegisterTable<FAssetTag, FAssetClassColumn, FAssetDataColumn_Experimental>(TableName);
		}
		return Table;
	}

	RowHandle AddAssetRow(ICoreProvider& Storage, TableHandle Table, TArray<RowHandle>& Rows, const FTopLevelAssetPath& ClassPath, const TCHAR* AssetName)
	{
		const RowHandle Row = Rows.Add_GetRef(Storage.AddRow(Table));
		if (FAssetClassColumn* ClassColumn = Storage.GetColumn<FAssetClassColumn>(Row))
		{
			ClassColumn->ClassPath = ClassPath;
		}
		if (FAssetDataColumn_Experimental* AssetDataColumn = Storage.GetColumn<FAssetDataColumn_Experimental>(Row))
		{
			const FName PackagePath(TEXT("/TedsAssetDataTests"));
			const FName PackageName(*FString::Printf(TEXT("%s/%s"), *PackagePath.ToString(), AssetName));
			AssetDataColumn->AssetData = FAssetData(PackageName, PackagePath, FName(AssetName), ClassPath);
		}
		return Row;
	}

	void RemoveRows(ICoreProvider& Storage, TConstArrayView<RowHandle> Rows)
	{
		for (RowHandle Row : Rows)
		{
			if (Storage.IsRowAvailable(Row))
			{
				Storage.RemoveRow(Row);
			}
		}
	}

	// The table viewer reads the rows after its executor updates the stack, so the same checks run before and after an update.
	void CheckRowsBeforeAndAfterUpdate(const TSharedRef<FAssetClassRowNode>& Node, TFunctionRef<void(FRowHandleArrayView ListedRows, const TCHAR* Stage)> CheckRows)
	{
		CheckRows(Node->GetRows(), TEXT("once constructed"));
		QueryStack::FExplicitUpdateExecutor Executor(FName("AssetClassRowNodeTest"), Node);
		Executor.Update();
		CheckRows(Node->GetRows(), TEXT("after an update"));
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeRootClassTest, "Editor.DataStorage.AssetData.AssetClassRowNode.RootClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeRootClassTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		const FTopLevelAssetPath RootClass(FakeRootClassPath);
		const RowHandle RootRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeRoot"));

		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass });
		CheckRowsBeforeAndAfterUpdate(Node, [this, RootRow](FRowHandleArrayView ListedRows, const TCHAR* Stage)
			{
				TestTrue(FString::Printf(TEXT("A row of a root class is listed %s"), Stage), ListedRows.Contains(RootRow));
			});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeDerivedClassTest, "Editor.DataStorage.AssetData.AssetClassRowNode.DerivedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeDerivedClassTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		// Fake classes have no derived classes in the asset registry, so this uses a native pair it always knows.
		// The class paths come from the classes, so moving them to another module cannot break the test.
		const FTopLevelAssetPath RootClass = UTexture::StaticClass()->GetClassPathName();
		const RowHandle DerivedRow = AddAssetRow(*Storage, Table, Rows, UTexture2D::StaticClass()->GetClassPathName(), TEXT("AssetClassRowNodeDerived"));

		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass });
		CheckRowsBeforeAndAfterUpdate(Node, [this, DerivedRow](FRowHandleArrayView ListedRows, const TCHAR* Stage)
			{
				TestTrue(FString::Printf(TEXT("A row of a class derived from a root is listed %s"), Stage), ListedRows.Contains(DerivedRow));
			});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeUnrelatedClassTest, "Editor.DataStorage.AssetData.AssetClassRowNode.UnrelatedClass", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeUnrelatedClassTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		// The root row shows the node lists rows at all, so the missing unrelated row is down to its class.
		const FTopLevelAssetPath RootClass(FakeRootClassPath);
		const RowHandle RootRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeRoot"));
		const RowHandle UnrelatedRow = AddAssetRow(*Storage, Table, Rows, FTopLevelAssetPath(FakeUnrelatedClassPath), TEXT("AssetClassRowNodeUnrelated"));

		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass });
		CheckRowsBeforeAndAfterUpdate(Node, [this, RootRow, UnrelatedRow](FRowHandleArrayView ListedRows, const TCHAR* Stage)
			{
				TestFalse(FString::Printf(TEXT("A row of an unrelated class is not listed %s"), Stage), ListedRows.Contains(UnrelatedRow));
				TestTrue(FString::Printf(TEXT("A row of a root class is listed beside it %s"), Stage), ListedRows.Contains(RootRow));
			});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeMultipleRootClassesTest, "Editor.DataStorage.AssetData.AssetClassRowNode.MultipleRootClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeMultipleRootClassesTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		const FTopLevelAssetPath RootClass(FakeRootClassPath);
		const FTopLevelAssetPath OtherRootClass(FakeOtherRootClassPath);
		const RowHandle RootRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeRoot"));
		const RowHandle SecondRootRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeSecondRoot"));
		const RowHandle OtherRootRow = AddAssetRow(*Storage, Table, Rows, OtherRootClass, TEXT("AssetClassRowNodeOtherRoot"));

		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass, OtherRootClass });
		CheckRowsBeforeAndAfterUpdate(Node, [this, RootRow, SecondRootRow, OtherRootRow](FRowHandleArrayView ListedRows, const TCHAR* Stage)
			{
				TestTrue(FString::Printf(TEXT("The first row of a root class is listed %s"), Stage), ListedRows.Contains(RootRow));
				TestTrue(FString::Printf(TEXT("The second row of the same root class is listed %s"), Stage), ListedRows.Contains(SecondRootRow));
				TestTrue(FString::Printf(TEXT("The row of the other root class is listed %s"), Stage), ListedRows.Contains(OtherRootRow));
			});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeNoRootClassesTest, "Editor.DataStorage.AssetData.AssetClassRowNode.NoRootClasses", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeNoRootClassesTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		const FTopLevelAssetPath RootClass(FakeRootClassPath);
		const RowHandle Row = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeRoot"));

		// Shows the row can be listed, so its absence below is down to the empty root list.
		const TSharedRef<FAssetClassRowNode> ControlNode = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass });
		TestTrue(TEXT("The row is listed when its class is a root"), ControlNode->GetRows().Contains(Row));

		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>());
		CheckRowsBeforeAndAfterUpdate(Node, [this, Row](FRowHandleArrayView ListedRows, const TCHAR* Stage)
			{
				TestFalse(FString::Printf(TEXT("A node without root classes does not list the row %s"), Stage), ListedRows.Contains(Row));
			});
		return true;
	}

	IMPLEMENT_SIMPLE_AUTOMATION_TEST(FAssetClassRowNodeRefreshTest, "Editor.DataStorage.AssetData.AssetClassRowNode.Refresh", EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

	bool FAssetClassRowNodeRefreshTest::RunTest(const FString& Parameters)
	{
		ICoreProvider* Storage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
		if (!TestNotNull(TEXT("TEDS is available"), Storage))
		{
			return false;
		}
		const TableHandle Table = FindOrRegisterAssetTable(*Storage);

		TArray<RowHandle> Rows;
		ON_SCOPE_EXIT
		{
			RemoveRows(*Storage, Rows);
		};

		const FTopLevelAssetPath RootClass(FakeRootClassPath);
		const RowHandle EarlyRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeEarly"));
		const TSharedRef<FAssetClassRowNode> Node = MakeShared<FAssetClassRowNode>(*Storage, TArray<FTopLevelAssetPath>{ RootClass });
		const RowHandle LateRow = AddAssetRow(*Storage, Table, Rows, RootClass, TEXT("AssetClassRowNodeLate"));

		TestTrue(TEXT("A row added before construction is listed once constructed"), Node->GetRows().Contains(EarlyRow));
		TestFalse(TEXT("A row added after construction is not listed once constructed"), Node->GetRows().Contains(LateRow));

		// The scan only runs on construction and on Refresh, so an update alone must not pick up the late row.
		QueryStack::FExplicitUpdateExecutor Executor(FName("AssetClassRowNodeTest"), Node);
		Executor.Update();
		TestTrue(TEXT("A row added before construction is listed after an update"), Node->GetRows().Contains(EarlyRow));
		TestFalse(TEXT("A row added after construction is not listed after an update"), Node->GetRows().Contains(LateRow));

		Node->Refresh();
		TestTrue(TEXT("A row added after construction is listed after a refresh"), Node->GetRows().Contains(LateRow));
		TestTrue(TEXT("A row added before construction is listed after a refresh"), Node->GetRows().Contains(EarlyRow));

		Executor.Update();
		TestTrue(TEXT("A row added after construction stays listed after an update that follows the refresh"), Node->GetRows().Contains(LateRow));
		return true;
	}
} // namespace UE::Editor::AssetData::AssetClassRowNode::Tests

#endif // WITH_DEV_AUTOMATION_TESTS
