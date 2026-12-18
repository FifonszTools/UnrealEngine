// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Api/VerseCodeModelSource.h"

#include "Api/VerseCodeModelQuery.h"
#include "Compiler/VerseCodeModelCompiler.h"
#include "Compiler/VerseCodeModelProgramReader.h"
#include "Containers/ArrayView.h"
#include "Containers/Map.h"
#include "CoreGlobals.h"
#include "Nodes/VerseCodeModelBuilder.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "VerseCodeModel.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModelAdoptedFiles.h"
#include "VerseCodeModelInternal.h"
#include "VerseCodeModelLog.h"
#include "VerseCodeModelRenames.h"

FString FVerseCodeModelSource::GetSourceText(const UE::Core::FVersePath& VersePath) const
{
	// The file as it is, never what the model would make of it, which is RegenerateClassSourceText: an added class has no
	// file yet.
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance != nullptr && UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance->Get()))
	{
		return FString();
	}

	// A class only an adopted text declares has no declaration in the program; its file, as built, does.
	if (Instance != nullptr && CodeModel.IsClassOfAdoptedFile(Instance->Get()) && !CodeModel.Program().HasVersePath((*Instance)->GetSourceVersePath()))
	{
		TArray<UE::Core::FVersePath> FileVersePaths;
		CodeModel.Reader->GatherClassVersePathsInFile(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Instance->Get()), FileVersePaths);
		return FileVersePaths.IsEmpty() ? FString() : CodeModel.Reader->GetSourceText(FileVersePaths[0]);
	}

	return CodeModel.Reader->GetSourceText(CodeModel.Renames->ToProgramVersePath(VersePath));
}

bool FVerseCodeModelSource::IsSourceTextEditable(const UE::Core::FVersePath& VersePath) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance != nullptr && UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance->Get()))
	{
		// As GetSourceText reads: a file still to be made.
		return true;
	}

	// Declared by the text of a file someone holds to edit, which is the only kind adopted.
	if (Instance != nullptr && CodeModel.IsClassOfAdoptedFile(Instance->Get()) && !CodeModel.Program().HasVersePath((*Instance)->GetSourceVersePath()))
	{
		return true;
	}

	return CodeModel.Reader->IsSourceTextEditable(CodeModel.Renames->ToProgramVersePath(VersePath));
}

FString FVerseCodeModelSource::GetClassSourceFilePath(const UE::Core::FVersePath& VersePath) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance != nullptr)
	{
		return CodeModel.GetClassSourceFilePath(Instance->Get());
	}

	return CodeModel.Reader->GetClassSourceFilePath(CodeModel.Renames->ToProgramVersePath(VersePath));
}

FString FVerseCodeModelSource::GetSourceFilePath(const UE::Core::FVersePath& VersePath, const FString& Signature) const
{
	if (const TSharedRef<FVerseCodeModelVerseModule>* AddedModule = CodeModel.ModuleInstances.Find(VersePath); AddedModule != nullptr && (*AddedModule)->IsDeclarationAdded())
	{
		return UE::VerseCodeModel::FModelBuilder::GetModuleNewMemberFilePath(AddedModule->Get());
	}

	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	if (ParentVersePath.IsValid() && CodeModel.Query().GetVersePathKind(ParentVersePath) == EVersePathKind::Module)
	{
		if (const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ParentVersePath).Pin())
		{
			const FName MemberName(*GetVersePathLeaf(VersePath));
			if (const TSharedPtr<const FVerseCodeModelFunction> Function = Module->GetFunction(MemberName, Signature).Pin())
			{
				return UE::VerseCodeModel::FModelBuilder::GetMemberSourceFilePath(*Function);
			}
			if (const TSharedPtr<const FVerseCodeModelField> Field = Module->GetField(MemberName).Pin())
			{
				return UE::VerseCodeModel::FModelBuilder::GetMemberSourceFilePath(*Field);
			}
		}
	}

	FString ClassFilePath = GetClassSourceFilePath(VersePath);
	if (!ClassFilePath.IsEmpty() || !ParentVersePath.IsValid())
	{
		return ClassFilePath;
	}

	if (const TSharedPtr<FVerseCodeModelClass> Class = CodeModel.FindClass(ParentVersePath).Pin())
	{
		const FName MemberName(*GetVersePathLeaf(VersePath));
		if (Class->GetFunction(MemberName, Signature).IsValid() || Class->GetField(MemberName).IsValid())
		{
			return CodeModel.GetClassSourceFilePath(*Class);
		}
	}

	return FString();
}

bool FVerseCodeModelSource::FindClassDeclarationRange(const UE::Core::FVersePath& VersePath, FVerseCodeModelTextRange& OutRange) const
{
	// A class added in the model has no parsed declaration yet, whatever file it will be written to.
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance != nullptr && UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance->Get()))
	{
		return false;
	}

	return CodeModel.Reader->FindDeclarationRange(CodeModel.Renames->ToProgramVersePath(VersePath), OutRange);
}

bool FVerseCodeModelSource::RegenerateClassSourceText(const UE::Core::FVersePath& VersePath, FString& OutSourceText) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return false;
	}

	if (CodeModel.IsClassOfAdoptedFile(Instance->Get()))
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is in an adopted file, whose text the model does not hold: it is regenerated over the model it was adopted from.", *VersePath);
		return false;
	}

	TArray<const FVerseCodeModelClass*> Companions;
	CodeModel.GatherSharedFileCompanions(Instance->Get(), Companions);
	TArray<const FVerseCodeModelVerseModule*> ModuleCompanions;
	if (!UE::VerseCodeModel::FModelBuilder::IsClassAdded(Instance->Get()))
	{
		CodeModel.GatherFileModuleCompanions(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(Instance->Get()), ModuleCompanions);
	}
	return CodeModel.Reader->RegenerateClassSourceText(Instance->Get(), OutSourceText, Companions, ModuleCompanions);
}

bool FVerseCodeModelSource::RegenerateModuleSourceTexts(const UE::Core::FVersePath& VersePath, TMap<FString, FString>& OutSourceTexts) const
{
	using UE::VerseCodeModel::FModelBuilder;

	const TSharedRef<FVerseCodeModelVerseModule>* Instance = CodeModel.ModuleInstances.Find(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No module held at '%ls'.", *VersePath);
		return false;
	}

	if ((*Instance)->IsDeclarationAdded())
	{
		FString SourceText;
		if (!CodeModel.Reader->RegenerateAddedModuleSourceText(Instance->Get(), SourceText))
		{
			return false;
		}
		OutSourceTexts.Add(FModelBuilder::GetModuleNewMemberFilePath(Instance->Get()), MoveTemp(SourceText));
		return true;
	}

	TArray<FString> FilePaths;
	CodeModel.GatherModuleModifiedFiles(Instance->Get(), FilePaths);
	for (const FString& FilePath : FilePaths)
	{
		TArray<const FVerseCodeModelClass*> Classes;
		for (const TPair<UE::Core::FVersePath, TSharedRef<FVerseCodeModelClass>>& Class : CodeModel.ClassInstances)
		{
			if (Class.Value->IsModified() && !FModelBuilder::IsClassAdded(Class.Value.Get()) && !FModelBuilder::IsClassGenerated(Class.Value.Get())
				&& FPaths::IsSamePath(UE::VerseCodeModel::FModelBuilder::GetClassSourceFilePath(*Class.Value), FilePath))
			{
				Classes.Add(&Class.Value.Get());
			}
		}

		TArray<const FVerseCodeModelVerseModule*> Modules;
		CodeModel.GatherFileModuleCompanions(FilePath, Modules);
		FString SourceText;
		if (!CodeModel.Reader->RegenerateFileSourceText(FilePath, Classes, Modules, SourceText))
		{
			return false;
		}
		OutSourceTexts.Add(FilePath, MoveTemp(SourceText));
	}

	return true;
}

bool FVerseCodeModelSource::RegenerateClassSourceTextOver(const FVerseCodeModel& Base, const UE::Core::FVersePath& VersePath, FString& OutSourceText) const
{
	const TSharedRef<FVerseCodeModelClass>* Instance = CodeModel.FindClassInstance(VersePath);
	if (Instance == nullptr)
	{
		UE_LOGF(LogVerseCodeModel, Log, "No open class at '%ls'.", *VersePath);
		return false;
	}

	TArray<const FVerseCodeModelClass*> Companions;
	CodeModel.GatherSharedFileCompanions(Instance->Get(), Companions);
	return Base.Reader->RegenerateClassSourceText(Instance->Get(), OutSourceText, Companions);
}

TOptional<FVerseCodeModelBuildInputs> FVerseCodeModelSource::DescribeInputsWithOverride(const FVerseCodeModelSourceOverride& Override) const
{
	return DescribeInputsWithOverrides(MakeArrayView(&Override, 1));
}

TOptional<FVerseCodeModelBuildInputs> FVerseCodeModelSource::DescribeInputsWithOverrides(TConstArrayView<FVerseCodeModelSourceOverride> Overrides) const
{
	const FVerseCodeModelCompiler& Compiler = CodeModel.Reader->GetCompiler();
	if (!Compiler.GetProgram().IsValid())
	{
		UE_LOGF(LogVerseCodeModel, Log, "The Verse compiler holds no program yet, or is compiling one: no variant of it is described.");
		return TOptional<FVerseCodeModelBuildInputs>();
	}

	FVerseCodeModelBuildInputs Inputs = Compiler.DescribeInputs();
	for (const FVerseCodeModelSourceOverride& Override : Overrides)
	{
		// GetClassSourceFilePath hands out full paths, while a snippet keeps the path it was given, which may be
		// relative: the override takes the path the compile knows, compared as the file system does. An existing
		// override is matched case-sensitively, as the compile names its files.
		FVerseCodeModelSourceOverride CompiledOverride = Override;
		if (const FVerseCodeModelSourceSnippet* Snippet = Inputs.Snippets.FindByPredicate(
			[&Override](const FVerseCodeModelSourceSnippet& Candidate)
			{
				return FVerseCodeModelAdoptedFiles::IsSameFile(Candidate.Path, Override.Path);
			}))
		{
			CompiledOverride.Path = Snippet->Path;
		}

		Inputs.Overrides.RemoveAll(
			[&CompiledOverride](const FVerseCodeModelSourceOverride& Existing)
			{
				return Existing.Path.Equals(CompiledOverride.Path, ESearchCase::CaseSensitive);
			});
		Inputs.Overrides.Add(MoveTemp(CompiledOverride));
	}

	return Inputs;
}

bool FVerseCodeModelSource::AdoptFileFrom(const FVerseCodeModel& Other, const FString& FilePath)
{
	check(IsInGameThread());

	// Classes are read against the program Other varies: while that one is being replaced or failed, there is nothing
	// whole to read them into; and a failed variant has no classes to give.
	if (CodeModel.GetState() != EVerseCodeModelState::Available || Other.GetState() != EVerseCodeModelState::Available)
	{
		UE_LOGF(LogVerseCodeModel, Log, "'%ls' is not adopted while the code model is %ls and the one adopted from is %ls.",
			*FilePath, LexToString(CodeModel.GetState()), LexToString(Other.GetState()));
		return false;
	}

	CodeModel.AdoptFile(Other, FilePath);
	return true;
}

bool FVerseCodeModelSource::IsFileAdopted(const FString& FilePath) const
{
	return CodeModel.AdoptedFiles->Contains(FilePath);
}

void FVerseCodeModelSource::ReleaseAdoptedFile(const FString& FilePath)
{
	CodeModel.ReleaseAdoptedFile(FilePath);
}

void FVerseCodeModelSource::MarkFileAdopted(const FString& FilePath, bool bIsAdopted)
{
	check(IsInGameThread());

	if (bIsAdopted)
	{
		CodeModel.AdoptedFiles->Add(FilePath);
	}
	else
	{
		CodeModel.AdoptedFiles->Remove(FilePath);
	}
}

FVerseCodeModelSource::FSaveAdoptedClass& FVerseCodeModelSource::OnSaveAdoptedClass()
{
	return CodeModel.SaveAdoptedClassDelegate;
}

bool FVerseCodeModelSource::SaveSourceText(const FString& FilePath, const FString& Text)
{
	check(IsInGameThread());

	return CodeModel.Reader->GetCompiler().SaveSourceText(FilePath, Text);
}
