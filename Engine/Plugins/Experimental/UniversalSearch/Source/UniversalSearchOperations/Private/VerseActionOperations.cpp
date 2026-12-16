// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseActionOperations.h"

#include "Editor.h"
#include "Elements/Columns/TypedElementTypeInfoColumns.h"
#include "Elements/Interfaces/TypedElementDataStorageInterface.h"
#include "IContentBrowserSingleton.h"
#include "ISolarisEditorModule.h"
#include "ISolarisIde.h"
#include "Misc/Paths.h"
#include "Modules/ModuleManager.h"
#include "SolarisLoadCompilerModule.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "TedsAssetDataColumns.h"
#include "Standard/StandardOperationSystems.h"
#include "TedsOperationColumns.h"
#include "TedsOperationInput.h"
#include "TedsVersePathRegistry.h"
#include "ULangUEUtils.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticFunction.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Toolchain/ProgramBuildManager.h"
#include "VerseContentBrowser.h"

#include UE_INLINE_GENERATED_CPP_BY_NAME(VerseActionOperations)

#define LOCTEXT_NAMESPACE "VerseActionOperations"

namespace UE::UniversalSearch::VerseOperations::Private
{
	using namespace UE::Editor::DataStorage;

	/** The Verse path rows the Verse content source shows as assets */
	static bool IsVerseAssetKind(const ICoreProvider& Storage, RowHandle Row)
	{
		switch (GetVersePathKind(Storage, Row).GetValueOr(EVersePathKind::Undetermined))
		{
		case EVersePathKind::Class:
		case EVersePathKind::Interface:
		case EVersePathKind::Field:
			return true;
		default:
			return false;
		}
	}

	static void SetDescription(ICoreProvider& Storage, RowHandle Input, FText Text)
	{
		if (FText* Description = Operations::Utilities::GetDescriptionPtr(Storage, Input))
		{
			*Description = MoveTemp(Text);
		}
	}

	static bool IsVerseFunction(const ICoreProvider& Storage, RowHandle Row)
	{
		return GetVersePathKind(Storage, Row).GetValueOr(EVersePathKind::Undetermined) == EVersePathKind::Function;
	}

	static bool ProbeVerseAsset(const ICoreProvider& Storage, RowHandle Input)
	{
		return IsVerseAssetKind(Storage, Operations::Utilities::GetSourceRow(Storage, Input));
	}

	/** Functions browse to the class or module they're in, as the Verse Content Browser doesn't show functions. */
	static bool ProbeBrowse(const ICoreProvider& Storage, RowHandle Input)
	{
		const RowHandle Source = Operations::Utilities::GetSourceRow(Storage, Input);
		return IsVerseAssetKind(Storage, Source) || IsVerseFunction(Storage, Source);
	}

	/** The definition's path as the Verse compiler spells it, with '/' before a class's member where the registry's string has '.'. */
	static FString GetCompilerVersePath(ICoreProvider& Storage, RowHandle Definition)
	{
		FString Path = GetVersePathStringForRow(Storage, Definition).GetValueOr(FString());
		// Skips the domain, such as /example.com, which has a '.' of its own.
		const int32 DomainEnd = Path.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
		for (int32 Index = DomainEnd == INDEX_NONE ? Path.Len() : DomainEnd; Index < Path.Len(); ++Index)
		{
			if (Path[Index] == TEXT('.'))
			{
				Path[Index] = TEXT('/');
			}
		}
		return Path;
	}

	/** The file and 0-based position of the declaration of the Verse function or class at VersePath, from the editor's last Verse build. */
	static bool FindVerseDefinitionLocation(const FString& VersePath, FString& OutPath, int32& OutRow, int32& OutColumn)
	{
		AutoRTFM::UnreachableIfClosed();
		const TSharedPtr<ISolarisIde> Ide = ISolarisLoadCompilerModule::Get().GetEditorIde();
		const uLang::TSPtr<uLang::CProgramBuildManager> BuildManager = Ide ? Ide->GetBuildManager() : uLang::TSPtr<uLang::CProgramBuildManager>();
		const uLang::TSPtr<uLang::CSemanticProgram> Program = BuildManager ? BuildManager->GetProgramContext()._Program : uLang::TSPtr<uLang::CSemanticProgram>();
		if (!Program)
		{
			return false;
		}
		// The registry lowercases domains, which Verse treats as case-insensitive; the program keeps them as declared.
		FString ProgramPath = VersePath;
		const int32 DomainEnd = VersePath.Find(TEXT("/"), ESearchCase::CaseSensitive, ESearchDir::FromStart, 1);
		if (VersePath.StartsWith(TEXT("/")) && DomainEnd != INDEX_NONE)
		{
			const FStringView Domain = FStringView(VersePath).Mid(1, DomainEnd - 1);
			for (const uLang::TSRef<uLang::CDefinition>& Definition : Program->GetDefinitions())
			{
				const FString Name = FULangConversionUtils::ULangStrToFString(Definition->AsNameStringView());
				if (Domain.Equals(Name, ESearchCase::IgnoreCase))
				{
					ProgramPath = TEXT("/") + Name + VersePath.RightChop(DomainEnd);
					break;
				}
			}
		}
		const uLang::CUTF8String ULangPath = FULangConversionUtils::FStringToULangStr(ProgramPath);
		const uLang::CDefinition* Definition = Program->FindDefinitionByVersePath<uLang::CFunction>(ULangPath);
		Definition = Definition ? Definition : Program->FindDefinitionByVersePath<uLang::CClass>(ULangPath);
		const uLang::CExpressionBase* AstNode = Definition ? Definition->GetAstNode() : nullptr;
		const Verse::Vst::Node* VstNode = AstNode ? AstNode->GetMappedVstNode() : nullptr;
		if (!VstNode || !VstNode->GetSnippetPath().IsFilled())
		{
			return false;
		}
		OutPath = FULangConversionUtils::ULangStrToFString(VstNode->GetSnippetPath());
		OutRow = static_cast<int32>(VstNode->Whence().BeginRow());
		OutColumn = static_cast<int32>(VstNode->Whence().BeginColumn());
		return FPaths::FileExists(OutPath);
	}

	/** The row of the Verse definition's asset; Verse definitions are reached through their asset */
	static RowHandle GetVerseAssetRow(const ICoreProvider& Storage, RowHandle Input)
	{
		return VerseContentBrowser::FindVerseAssetRow(Storage, Operations::Utilities::GetSourceRow(Storage, Input));
	}

	static bool TestOpen(ICoreProvider& Storage, RowHandle Input)
	{
		if (!Storage.IsRowAvailable(GetVerseAssetRow(Storage, Input)))
		{
			SetDescription(Storage, Input, LOCTEXT("NoVerseAsset", "This Verse definition has no asset."));
			return false;
		}
		if (!GEditor || !GEditor->GetEditorSubsystem<UAssetEditorSubsystem>())
		{
			SetDescription(Storage, Input, LOCTEXT("NoAssetEditors", "Asset editors aren't available."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("OpenVerseAsset", "Open the Verse asset."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyOpen(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestOpen(Storage, Input))
		{
			return {};
		}
		const FAssetDataColumn_Experimental* AssetData = Storage.GetColumn<FAssetDataColumn_Experimental>(GetVerseAssetRow(Storage, Input));
		UObject* Asset = AssetData ? AssetData->AssetData.GetAsset() : nullptr;
		if (!Asset || !GEditor->GetEditorSubsystem<UAssetEditorSubsystem>()->OpenEditorForAsset(Asset))
		{
			SetDescription(Storage, Input, LOCTEXT("OpenVerseAssetFailed", "The Verse asset could not be opened."));
			return {};
		}
		return Operations::FResult();
	}

	/** The row to show: the definition, or a function's class or module. */
	static RowHandle GetBrowseRow(ICoreProvider& Storage, RowHandle Input)
	{
		const RowHandle Source = Operations::Utilities::GetSourceRow(Storage, Input);
		return IsVerseFunction(Storage, Source) ? RowHandle(GetVersePathParentRow(Storage, Source).GetValueOr(FTedsRowHandle{})) : Source;
	}

	static bool TestBrowse(ICoreProvider& Storage, RowHandle Input)
	{
		if (!FModuleManager::Get().IsModuleLoaded("ContentBrowser"))
		{
			SetDescription(Storage, Input, LOCTEXT("NoContentBrowser", "The Content Browser isn't available."));
			return false;
		}
		if (!Storage.IsRowAvailable(GetBrowseRow(Storage, Input)))
		{
			SetDescription(Storage, Input, LOCTEXT("NoBrowseRow", "The Verse definition this function is in isn't available."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("BrowseVerse", "Show in the Verse Content Browser."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyBrowse(ICoreProvider& Storage, RowHandle Input)
	{
		const RowHandle Source = GetBrowseRow(Storage, Input);
		if (!TestBrowse(Storage, Input)
			|| !IContentBrowserSingleton::Get().SyncBrowserToContentSourceRows(VerseContentBrowser::GetContentSourceName(), { Source }))
		{
			SetDescription(Storage, Input, LOCTEXT("BrowseVerseFailed", "No Content Browser shows Verse content."));
			return {};
		}
		return Operations::FResult();
	}

	static bool ProbeVerseSource(const ICoreProvider& Storage, RowHandle Input)
	{
		const EVersePathKind Kind = GetVersePathKind(Storage, Operations::Utilities::GetSourceRow(Storage, Input)).GetValueOr(EVersePathKind::Undetermined);
		return Kind == EVersePathKind::Class || Kind == EVersePathKind::Interface || Kind == EVersePathKind::Function;
	}

	/** The loaded class of a Verse class or interface row, through its type info row */
	static const UClass* GetVerseClass(const ICoreProvider& Storage, RowHandle VersePathRow)
	{
		const RowHandle TypeInfoRow = GetVersePathTypeInfoRow(Storage, VersePathRow).GetValueOr(FTedsRowHandle{});
		const FTypedElementClassTypeInfoColumn* TypeInfo = Storage.IsRowAvailable(TypeInfoRow)
			? Storage.GetColumn<FTypedElementClassTypeInfoColumn>(TypeInfoRow)
			: nullptr;
		return TypeInfo ? TypeInfo->TypeInfo.Get() : nullptr;
	}

	static bool CanOpenSource(ICoreProvider& Storage, RowHandle Source)
	{
		if (!ISolarisEditorModule::IsModuleLoaded())
		{
			return false;
		}
		// A class with no loaded UClass, such as a state, is found by its path as functions are.
		const UClass* Class = IsVerseFunction(Storage, Source) ? nullptr : GetVerseClass(Storage, Source);
		FString Path;
		int32 Row = 0;
		int32 Column = 0;
		return (Class && ISolarisEditorModule::Get().CanOpenVerseClassInCurrentProject(Class))
			|| FindVerseDefinitionLocation(GetCompilerVersePath(Storage, Source), Path, Row, Column);
	}

	static bool TestOpenSource(ICoreProvider& Storage, RowHandle Input)
	{
		if (!CanOpenSource(Storage, Operations::Utilities::GetSourceRow(Storage, Input)))
		{
			SetDescription(Storage, Input, LOCTEXT("NoVerseSource", "The Verse source of this definition can't be found in the project."));
			return false;
		}
		SetDescription(Storage, Input, LOCTEXT("OpenVerseSource", "Open the Verse source."));
		return true;
	}

	static TOptional<Operations::FResult> ApplyOpenSource(ICoreProvider& Storage, RowHandle Input)
	{
		if (!TestOpenSource(Storage, Input))
		{
			return {};
		}
		const RowHandle Source = Operations::Utilities::GetSourceRow(Storage, Input);
		const UClass* Class = IsVerseFunction(Storage, Source) ? nullptr : GetVerseClass(Storage, Source);
		if (Class && ISolarisEditorModule::Get().CanOpenVerseClassInCurrentProject(Class))
		{
			ISolarisEditorModule::Get().OpenVerseClassInCurrentProject(Class);
			return Operations::FResult();
		}
		FString Path;
		int32 Row = 0;
		int32 Column = 0;
		// Locations are 0-based, file lines 1-based.
		if (!FindVerseDefinitionLocation(GetCompilerVersePath(Storage, Source), Path, Row, Column)
			|| !ISolarisEditorModule::Get().EditVerseFile(Path, Row + 1, Column + 1))
		{
			SetDescription(Storage, Input, LOCTEXT("OpenVerseSourceFailed", "The Verse source could not be opened."));
			return {};
		}
		return Operations::FResult();
	}
}

namespace UE::UniversalSearch::VerseOperations
{
	bool CanOpenVerseDefinition(const FString& VersePath)
	{
		FString Path;
		int32 Row = 0;
		int32 Column = 0;
		return Private::FindVerseDefinitionLocation(VersePath, Path, Row, Column);
	}
}

void UVerseActionOperationsFactory::PostRegister(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	using namespace UE::Editor::DataStorage;
	using namespace UE::UniversalSearch::VerseOperations::Private;

	UOpenOperationSystem* Open = DataStorage.FindFactory<UOpenOperationSystem>();
	UBrowseOperationSystem* Browse = DataStorage.FindFactory<UBrowseOperationSystem>();
	if (!Open || !Browse)
	{
		return;
	}
	auto AddLabel = [&DataStorage](RowHandle Row, FText Label)
		{
			if (DataStorage.IsRowAvailable(Row))
			{
				DataStorage.AddColumn(Row, Operations::FLabelColumn{ .Value = MoveTemp(Label) });
			}
			return Row;
		};

	OperationRows.Add(AddLabel(Open->AddOperation(TEXT("OpenVerseAsset"), &ApplyOpen, &TestOpen, &ProbeVerseAsset),
		LOCTEXT("AssetEditorLabel", "Asset Editor")));
	OperationRows.Add(AddLabel(Browse->AddOperation(TEXT("BrowseVersePath"), &ApplyBrowse, &TestBrowse, &ProbeBrowse),
		LOCTEXT("ContentBrowserLabel", "Content Browser")));
	// Verse classes with no asset, and functions, open their source instead. Last: an editor for the class, such as the Verse Class
	// Editor at DefaultPriority - 1, goes before it.
	OperationRows.Add(AddLabel(Open->AddOperation(TEXT("OpenVerseSource"), &ApplyOpenSource, &TestOpenSource, &ProbeVerseSource,
		UOperationSystem::DefaultPriority - 2), LOCTEXT("CodeEditorLabel", "Code Editor")));
}

void UVerseActionOperationsFactory::PreShutdown(UE::Editor::DataStorage::ICoreProvider& DataStorage)
{
	for (UE::Editor::DataStorage::RowHandle Row : OperationRows)
	{
		if (DataStorage.IsRowAvailable(Row))
		{
			DataStorage.RemoveRow(Row);
		}
	}
	OperationRows.Reset();
}

#undef LOCTEXT_NAMESPACE
