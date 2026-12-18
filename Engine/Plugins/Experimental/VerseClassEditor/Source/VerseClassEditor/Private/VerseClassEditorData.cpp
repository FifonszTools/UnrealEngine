// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorData.h"

#include "Containers/VersePath.h"
#include "DataStorage/Features.h"
#include "Elements/Columns/TedsTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "TedsNavigationContextColumns.h"
#include "TedsNavigationContextController.h"
#include "Api/VerseCodeModelQuery.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

namespace UE::VerseClassEditor
{

UE::Editor::DataStorage::RowHandle FindOrAddClassTarget(UE::Editor::DataStorage::ICoreProvider& DataStorage, const FString& ClassPath)
{
	using namespace UE::Editor::DataStorage;

	if (ClassPath.IsEmpty())
	{
		return InvalidRowHandle;
	}

	// A row navigation already knows the path by, whoever made it, is the target: every view of the class shares it.
	const RowHandle MappedRow = DataStorage.LookupMappedRow(NavigationContext::NavigationTargetMappingDomain, FMapKey(ClassPath));
	if (DataStorage.IsRowAvailable(MappedRow))
	{
		return MappedRow;
	}

	const TableHandle ClassTargetTable = DataStorage.FindTable(ClassTargetTableName);
	if (ClassTargetTable == InvalidTableHandle)
	{
		return InvalidRowHandle;
	}

	const RowHandle TargetRow = DataStorage.AddRow(ClassTargetTable, [&DataStorage, &ClassPath](RowHandle Row)
	{
		DataStorage.AddColumn(Row, FDataStorageTypeInfoVersePathColumn{ .VersePath = FText::FromString(ClassPath) });
	});

	// Mapped, so the next lookup of the path finds this row rather than making another.
	if (DataStorage.IsRowAvailable(TargetRow))
	{
		NavigationContext::IncorporateTarget(&DataStorage, TargetRow, NavigationContext::GetPathInfo(ClassPath));
	}
	return TargetRow;
}

FString GetClassPath(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle TargetRow)
{
	using namespace UE::Editor::DataStorage;

	if (!DataStorage.IsRowAvailable(TargetRow))
	{
		return FString();
	}

	if (const FDataStorageTypeInfoVersePathColumn* VersePath = DataStorage.GetColumn<FDataStorageTypeInfoVersePathColumn>(TargetRow))
	{
		return VersePath->VersePath.ToString();
	}

	if (const FNavigationPathColumn* Path = DataStorage.GetColumn<FNavigationPathColumn>(TargetRow))
	{
		return Path->FullPath;
	}

	return FString();
}

bool IsEditorContext(const UE::Editor::DataStorage::ICoreProvider& DataStorage, UE::Editor::DataStorage::RowHandle ContextRow)
{
	return DataStorage.IsRowAvailable(ContextRow) && DataStorage.HasColumns<FVerseClassEditorContextTag>(ContextRow);
}

UE::Editor::DataStorage::RowHandle FClassTargetProvider::ResolvePath(const UE::Editor::DataStorage::NavigationContext::FPathInfo& Info)
{
	using namespace UE::Editor::DataStorage;

	// Every provider is asked every path, object paths included: one that isn't a Verse path is no class, quietly.
	UE::Core::FVersePath VersePath;
	if (!Info.IsValid() || !UE::Core::FVersePath::TryMake(VersePath, Info.FullPath))
	{
		return InvalidRowHandle;
	}

	const UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
	if (!Subsystem)
	{
		return InvalidRowHandle;
	}

	switch (Subsystem->GetCodeModel().Query().GetVersePathKind(VersePath))
	{
	// The code model's kind; TEDS has an EVersePathKind of its own.
	case ::EVersePathKind::Class:
	case ::EVersePathKind::Interface:
	case ::EVersePathKind::Struct:
		break;
	default:
		return InvalidRowHandle;
	}

	ICoreProvider* DataStorage = GetMutableDataStorageFeature<ICoreProvider>(StorageFeatureName);
	return DataStorage ? FindOrAddClassTarget(*DataStorage, Info.FullPath) : InvalidRowHandle;
}

}

void UVerseClassEditorDataFactory::RegisterTables(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	Super::RegisterTables(DataStorage);

	DataStorage.RegisterTable({
		FDataStorageTypeInfoVersePathColumn::StaticStruct()
	}, UE::VerseClassEditor::ClassTargetTableName);
}
