// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassEditorOperations.h"

#include "Containers/VersePath.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "IA2UIEditorModule.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsVersePathRegistry.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelSubsystem.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseClassEditorOperations)

#define LOCTEXT_NAMESPACE "VerseClassEditorOperations"

namespace UE::VerseClassEditor::Private
{
	using namespace UE::Editor::DataStorage;
	// The registry's kind, not the code model's.
	using UE::Editor::DataStorage::EVersePathKind;

	static const FName SurfaceId = TEXT("verse_class");

	static void SetDescription(ICoreProvider& Storage, RowHandle Input, FText Text)
	{
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = MoveTemp(Text);
		}
	}

	static bool IsClassKind(EVersePathKind Kind)
	{
		return Kind == EVersePathKind::Class || Kind == EVersePathKind::Interface;
	}

	static bool Probe(const ICoreProvider& Storage, RowHandle Input)
	{
		const EVersePathKind Kind = GetVersePathKind(Storage, Operations::Utilities::GetSourceRow(Storage, Input))
			.GetValueOr(EVersePathKind::Undetermined);
		return IsClassKind(Kind) || Kind == EVersePathKind::Function;
	}

	/** The surface's key for the row's class: the class's Verse path as the code model spells it. Sets the input's description. */
	static TOptional<FString> FindClassKey(ICoreProvider& Storage, RowHandle Input)
	{
		const UVerseCodeModelSubsystem* Subsystem = UVerseCodeModelSubsystem::Get();
		if (!IA2UIEditorModule::IsAvailable() || !IA2UIEditorModule::Get().FindSurfaceProvider(SurfaceId) || !Subsystem)
		{
			SetDescription(Storage, Input, LOCTEXT("NoClassEditor", "The Verse Class Editor isn't available."));
			return {};
		}
		const FVerseCodeModel& CodeModel = Subsystem->GetCodeModel();
		if (!CodeModel.IsProgramAvailable())
		{
			SetDescription(Storage, Input, LOCTEXT("NoProgram", "Verse classes open in the Verse Class Editor once Verse has been built."));
			return {};
		}

		// A function opens the class it's in.
		RowHandle ClassRow = Operations::Utilities::GetSourceRow(Storage, Input);
		if (GetVersePathKind(Storage, ClassRow).GetValueOr(EVersePathKind::Undetermined) == EVersePathKind::Function)
		{
			ClassRow = GetVersePathParentRow(Storage, ClassRow).GetValueOr(FTedsRowHandle{});
			if (!IsClassKind(GetVersePathKind(Storage, ClassRow).GetValueOr(EVersePathKind::Undetermined)))
			{
				SetDescription(Storage, Input, LOCTEXT("NotInClass", "Only functions of a class open in the Verse Class Editor."));
				return {};
			}
		}
		const TValueOrError<FString, UE::UnifiedError::FError> PathString = GetVersePathStringForRow(Storage, ClassRow);
		UE::Core::FVersePath Path;
		const TSharedPtr<FVerseCodeModelClass> Class = PathString.HasValue() && UE::Core::FVersePath::TryMake(Path, PathString.GetValue())
			? CodeModel.FindClass(Path).Pin()
			: nullptr;
		if (!Class)
		{
			SetDescription(Storage, Input, LOCTEXT("NotInCodeModel", "The Verse Class Editor doesn't know this class."));
			return {};
		}
		SetDescription(Storage, Input, LOCTEXT("OpenInClassEditor", "Open in the Verse Class Editor."));
		return Class->GetVersePath().ToString();
	}

	static bool Test(ICoreProvider& Storage, RowHandle Input)
	{
		return FindClassKey(Storage, Input).IsSet();
	}

	static TOptional<Operations::FResult> Apply(ICoreProvider& Storage, RowHandle Input)
	{
		const TOptional<FString> Key = FindClassKey(Storage, Input);
		if (!Key)
		{
			return {};
		}
		IA2UIEditorModule::Get().OpenSurface(SurfaceId, *Key);
		return Operations::FResult();
	}
}

void UVerseClassEditorOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::VerseClassEditor::Private;

	if (UOpenOperationSystem* System = DataStorage.FindFactory<UOpenOperationSystem>())
	{
		// Between opening the class's asset (DefaultPriority) and opening its .verse file (DefaultPriority - 2).
		OperationRow = System->AddOperation(OperationName, &Apply, &Test, &Probe, UOperationSystem::DefaultPriority - 1);
		if (DataStorage.IsRowAvailable(OperationRow))
		{
			DataStorage.AddColumn(OperationRow, Operations::FLabelColumn{ .Value = LOCTEXT("VerseClassEditorLabel", "Verse Class Editor") });
		}
	}
}

void UVerseClassEditorOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	if (DataStorage.IsRowAvailable(OperationRow))
	{
		DataStorage.RemoveRow(OperationRow);
	}
	OperationRow = UE::Editor::DataStorage::InvalidRowHandle;
}

#undef LOCTEXT_NAMESPACE
