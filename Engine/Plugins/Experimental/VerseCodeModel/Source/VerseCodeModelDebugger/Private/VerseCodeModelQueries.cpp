// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelQueries.h"

#include "Api/VerseCodeModelHeld.h"
#include "Api/VerseCodeModelListing.h"
#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/Map.h"
#include "IVerseCodeModelDebuggerModule.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelScope.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"
#include "VerseCodeModel.h"
#include "VerseCodeModelDebuggerLog.h"

#define LOCTEXT_NAMESPACE "VerseCodeModelDebugger"

namespace UE::VerseCodeModelDebugger
{

int32 CountUnsavedScopes(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	// A path with no class any more, a removed state a view still shows, has nothing to save and nothing to ask about.
	// Trap: HasVersePath answers for classes only, so a module is asked for by its kind.
	const bool bIsModule = CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module;
	if (!bIsModule && !CodeModel.Query().HasVersePath(VersePath))
	{
		return 0;
	}

	// Beyond the class itself: an edit made from beside the details panel, such as a state added to a machine,
	// modifies other classes of the file, which the save of this one carries.
	TArray<UE::Core::FVersePath> SavedVersePaths;
	CodeModel.Query().GatherSavedWith(VersePath, SavedVersePaths);
	int32 Num = 0;
	for (const UE::Core::FVersePath& SavedVersePath : SavedVersePaths)
	{
		// Held, not found: a scope the model does not hold has no edit, and a Slate attribute asks this each frame.
		const TSharedPtr<const FVerseCodeModelScope> Scope = FindHeldScope(CodeModel, SavedVersePath);
		Num += Scope.IsValid() && Scope->IsModified() ? 1 : 0;
	}

	return Num;
}

bool HasUnsavedChanges(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	return CountUnsavedScopes(CodeModel, VersePath) > 0;
}

bool HasUnwrittenChanges(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	if (!HasUnsavedChanges(CodeModel, VersePath))
	{
		return false;
	}

	const FString FilePath = CodeModel.Source().GetClassSourceFilePath(VersePath);
	return FilePath.IsEmpty() || !IVerseCodeModelDebuggerModule::Get().IsSourceFileWrittenFromModelSinceEdit(FilePath);
}

void GatherModuleVersePaths(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& RootVersePath, TArray<UE::Core::FVersePath>& OutVersePaths)
{
	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(RootVersePath).Pin();
	if (!Module.IsValid())
	{
		UE_LOGF(LogVerseCodeModelDebugger, Log, "No module at '%ls' (its kind is '%ls'), so no module is listed under it.",
			*RootVersePath, *GetVersePathKindText(CodeModel.Query().GetVersePathKind(RootVersePath)).ToString());
		return;
	}

	OutVersePaths.Add(RootVersePath);
	for (const UE::Core::FVersePath& SubmoduleVersePath : Module->GetSubmoduleVersePaths())
	{
		GatherModuleVersePaths(CodeModel, SubmoduleVersePath, OutVersePaths);
	}
}

TSharedPtr<FVerseCodeModelScope> FindScope(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	if (CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module)
	{
		return CodeModel.FindModule(VersePath).Pin();
	}

	return CodeModel.FindClass(VersePath).Pin();
}

TSharedPtr<FVerseCodeModelScope> FindHeldScope(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	if (CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module)
	{
		return CodeModel.FindModule(VersePath).Pin();
	}

	return CodeModel.Held().FindClass(VersePath).Pin();
}

bool IsScopeEditable(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	if (CodeModel.Query().GetVersePathKind(VersePath) == EVersePathKind::Module)
	{
		// Not IsSourceTextEditable: it answers for one file, and a module is spread over several.
		const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(VersePath).Pin();
		return Module.IsValid() && Module->IsEditable();
	}

	return CodeModel.Source().IsSourceTextEditable(VersePath);
}

UE::Core::FVersePath FindModuleOfMember(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	const UE::Core::FVersePath ParentVersePath = GetVersePathParent(VersePath);
	if (!ParentVersePath.IsValid() || CodeModel.Query().GetVersePathKind(ParentVersePath) != EVersePathKind::Module)
	{
		return UE::Core::FVersePath();
	}

	const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ParentVersePath).Pin();
	if (!Module.IsValid() || Module->GetClassVersePaths().Contains(VersePath))
	{
		return UE::Core::FVersePath();
	}

	for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
	{
		if (Field->GetVersePath() == VersePath)
		{
			return ParentVersePath;
		}
	}
	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
	{
		if (Function->GetVersePath() == VersePath)
		{
			return ParentVersePath;
		}
	}

	return UE::Core::FVersePath();
}

UE::Core::FVersePath FindEnclosingModuleVersePath(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
{
	UE::Core::FVersePath Candidate = VersePath;
	while (Candidate.IsValid() && CodeModel.Query().GetVersePathKind(Candidate) != EVersePathKind::Module)
	{
		Candidate = GetVersePathParent(Candidate);
	}

	return Candidate;
}

bool IsVersePathAtOrUnder(const UE::Core::FVersePath& VersePath, const UE::Core::FVersePath& RootVersePath)
{
	if (!VersePath.IsValid() || !RootVersePath.IsValid())
	{
		return false;
	}

	const FString Key = VersePath.ToKeyString();
	const FString RootKey = RootVersePath.ToKeyString();
	return Key == RootKey || (Key.StartsWith(RootKey, ESearchCase::CaseSensitive) && Key[RootKey.Len()] == TEXT('/'));
}

void GatherModuleFilePaths(const FVerseCodeModel& CodeModel, const FVerseCodeModelVerseModule& Module, TArray<FString>& OutFilePaths)
{
	const auto AddFilePath = [&OutFilePaths](const FString& FilePath)
	{
		const bool bIsListed = OutFilePaths.ContainsByPredicate([&FilePath](const FString& Listed)
			{
				return FPaths::IsSamePath(Listed, FilePath);
			});
		if (!FilePath.IsEmpty() && !bIsListed)
		{
			OutFilePaths.Add(FilePath);
		}
	};

	for (const TSharedRef<const FVerseCodeModelField>& Field : Module.GetFields())
	{
		AddFilePath(CodeModel.Source().GetSourceFilePath(Field->GetVersePath()));
	}

	for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module.GetFunctions())
	{
		AddFilePath(CodeModel.Source().GetSourceFilePath(Function->GetVersePath(), Function->GetSignature()));
	}

	for (const UE::Core::FVersePath& ClassVersePath : Module.GetClassVersePaths())
	{
		AddFilePath(CodeModel.Source().GetClassSourceFilePath(ClassVersePath));
	}

	TMap<FString, FString> SavedTexts;
	CodeModel.Source().RegenerateModuleSourceTexts(Module.GetVersePath(), SavedTexts);
	for (const TPair<FString, FString>& SavedText : SavedTexts)
	{
		AddFilePath(SavedText.Key);
	}
}

void GatherModuleFilePathsWithSubmodules(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& RootVersePath, TArray<FString>& OutFilePaths)
{
	TArray<UE::Core::FVersePath> ModuleVersePaths;
	GatherModuleVersePaths(CodeModel, RootVersePath, ModuleVersePaths);
	for (const UE::Core::FVersePath& ModuleVersePath : ModuleVersePaths)
	{
		if (const TSharedPtr<const FVerseCodeModelVerseModule> Module = CodeModel.FindModule(ModuleVersePath).Pin())
		{
			GatherModuleFilePaths(CodeModel, *Module, OutFilePaths);
		}
	}
}

FText GetVersePathKindText(EVersePathKind Kind)
{
	switch (Kind)
	{
	case EVersePathKind::Unknown:
		return LOCTEXT("KindUnknown", "unknown");
	case EVersePathKind::Class:
		return LOCTEXT("KindClass", "class");
	case EVersePathKind::Interface:
		return LOCTEXT("KindInterface", "interface");
	case EVersePathKind::Struct:
		return LOCTEXT("KindStruct", "struct");
	case EVersePathKind::Data:
		return LOCTEXT("KindData", "data");
	case EVersePathKind::Enumeration:
		return LOCTEXT("KindEnumeration", "enum");
	case EVersePathKind::Enumerator:
		return LOCTEXT("KindEnumerator", "enumerator");
	case EVersePathKind::Function:
		return LOCTEXT("KindFunction", "function");
	case EVersePathKind::Module:
		return LOCTEXT("KindModule", "module");
	case EVersePathKind::ModuleAlias:
		return LOCTEXT("KindModuleAlias", "module alias");
	case EVersePathKind::TypeAlias:
		return LOCTEXT("KindTypeAlias", "type alias");
	case EVersePathKind::TypeVariable:
		return LOCTEXT("KindTypeVariable", "type variable");
	case EVersePathKind::Union:
		return LOCTEXT("KindUnion", "union");
	case EVersePathKind::UnionVariant:
		return LOCTEXT("KindUnionVariant", "union variant");
	}

	checkf(false, TEXT("Unhandled EVersePathKind %d"), static_cast<int32>(Kind));
	return FText::GetEmpty();
}

FText GetListingProgressText(const FVerseCodeModelListing& Listing)
{
	if (Listing.GetState() == EVerseCodeModelListingState::Ready)
	{
		return FText::GetEmpty();
	}

	const FVerseCodeModelListingProgress Progress = Listing.GetProgress();
	if (Progress.TotalNum == 0)
	{
		return LOCTEXT("ListingProgressStarting", "Reading...");
	}

	if (Progress.ReadNum == Progress.TotalNum)
	{
		return FText::Format(LOCTEXT("ListingProgressSorting", "{0} paths read, sorting..."), FText::AsNumber(Progress.TotalNum));
	}

	return FText::Format(LOCTEXT("ListingProgressReading", "{0} / {1} paths read"), FText::AsNumber(Progress.ReadNum), FText::AsNumber(Progress.TotalNum));
}

TOptional<float> GetListingProgressFraction(const FVerseCodeModelListing& Listing)
{
	const FVerseCodeModelListingProgress Progress = Listing.GetProgress();
	if (Progress.TotalNum == 0 || Progress.ReadNum == Progress.TotalNum)
	{
		return TOptional<float>();
	}

	return static_cast<float>(Progress.ReadNum) / static_cast<float>(Progress.TotalNum);
}

} // namespace UE::VerseCodeModelDebugger

#undef LOCTEXT_NAMESPACE
