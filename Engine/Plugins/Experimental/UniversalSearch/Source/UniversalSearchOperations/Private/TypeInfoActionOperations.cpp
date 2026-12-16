// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "TypeInfoActionOperations.h"

#include "Elements/Columns/TedsTypeInfoColumns.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "SourceCodeNavigation.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(TypeInfoActionOperations)

#define LOCTEXT_NAMESPACE "TypeInfoActionOperations"

namespace UE::Editor::TypeInfo::Private
{
	using namespace UE::Editor::DataStorage;

	/** The native class or struct of a type row. Not of an object row, which has the type info of its object's class. */
	static const UStruct* GetNativeType(const ICoreProvider& Storage, RowHandle Input)
	{
		const RowHandle Source = Operations::Utilities::GetSourceRow(Storage, Input);
		if (!Storage.HasColumns<FDataStorageTypeInfoTag>(Source))
		{
			return nullptr;
		}
		if (const FTypedElementClassTypeInfoColumn* Class = Storage.GetColumn<FTypedElementClassTypeInfoColumn>(Source))
		{
			const UClass* Type = Class->TypeInfo.Get();
			return Type && Type->HasAnyClassFlags(CLASS_Native) ? Type : nullptr;
		}
		if (const FTypedElementScriptStructTypeInfoColumn* Struct = Storage.GetColumn<FTypedElementScriptStructTypeInfoColumn>(Source))
		{
			const UScriptStruct* Type = Struct->TypeInfo.Get();
			return Type && (Type->StructFlags & STRUCT_Native) ? Type : nullptr;
		}
		return nullptr;
	}

	static bool ProbeOpenSource(const ICoreProvider& Storage, RowHandle Input)
	{
		return GetNativeType(Storage, Input) != nullptr;
	}

	static bool TestOpenSource(ICoreProvider& Storage, RowHandle Input)
	{
		const UStruct* Type = GetNativeType(Storage, Input);
		const bool bCanOpen = Type && FSourceCodeNavigation::CanNavigateToStruct(Type);
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = bCanOpen
				? FText::Format(LOCTEXT("OpenSource", "Open the source file in {0}."), FSourceCodeNavigation::GetSelectedSourceCodeIDE())
				: LOCTEXT("NoSource", "The type's source file can't be found, or no code IDE is set up.");
		}
		return bCanOpen;
	}

	static TOptional<Operations::FResult> ApplyOpenSource(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestOpenSource(Storage, Input))
		{
			return {};
		}
		if (!FSourceCodeNavigation::NavigateToStruct(GetNativeType(Storage, Input)))
		{
			if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
			{
				*Description = LOCTEXT("OpenSourceFailed", "The source file couldn't be opened.");
			}
			return {};
		}
		return Operations::FResult();
	}
}

void UTypeInfoActionOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::Editor::TypeInfo::Private;

	if (UOpenOperationSystem* System = DataStorage.FindFactory<UOpenOperationSystem>())
	{
		OpenSourceRow = System->AddOperation(TEXT("OpenNativeTypeSource"), &ApplyOpenSource, &TestOpenSource, &ProbeOpenSource);
		if (DataStorage.IsRowAvailable(OpenSourceRow))
		{
			DataStorage.AddColumn(OpenSourceRow, Operations::FLabelColumn{ .Value = NSLOCTEXT("TypeInfoActionOperations", "CodeEditorLabel", "Code Editor") });
		}
	}
}

void UTypeInfoActionOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	if (DataStorage.IsRowAvailable(OpenSourceRow))
	{
		DataStorage.RemoveRow(OpenSourceRow);
	}
	OpenSourceRow = UE::Editor::DataStorage::InvalidRowHandle;
}

#undef LOCTEXT_NAMESPACE
