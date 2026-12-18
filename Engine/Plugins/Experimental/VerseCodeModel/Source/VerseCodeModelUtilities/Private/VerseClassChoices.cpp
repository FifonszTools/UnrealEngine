// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseClassChoices.h"

#include "Api/VerseCodeModelText.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

TArray<FVerseClassChoice> FVerseClassChoices::List(
	const FVerseCodeModel& CodeModel,
	const UE::Core::FVersePath& BaseClassVersePath,
	const UE::Core::FVersePath& SpellingScopeVersePath,
	const FVerseClassChoiceOptions& Options)
{
	const UE::Core::FVersePath LocalModule = Options.LocalModuleVersePath.IsValid() ? Options.LocalModuleVersePath : GetVersePathParent(SpellingScopeVersePath);
	const FString ModulePrefix = LocalModule.ToString() + TEXT("/");

	TArray<UE::Core::FVersePath> VersePaths;
	CodeModel.Query().GatherImplementors(BaseClassVersePath, VersePaths);
	VersePaths.Remove(BaseClassVersePath);
	if (Options.bIncludeBaseClass)
	{
		VersePaths.Add(BaseClassVersePath);
	}

	TArray<FVerseClassChoice> Choices;
	for (const UE::Core::FVersePath& VersePath : VersePaths)
	{
		FVerseClassChoice& Choice = Choices.AddDefaulted_GetRef();
		Choice.VersePath = VersePath;
		Choice.bIsModuleLocal = VersePath.ToString().StartsWith(ModulePrefix, ESearchCase::CaseSensitive);

		// The scope's own spelling where it has one; a module-local class is reached by name whatever the scope says.
		const TOptional<FString> Spelling = CodeModel.Text().SpellReference(VersePath, SpellingScopeVersePath);
		Choice.SpellingText = Spelling.IsSet() ? *Spelling : GetVersePathLeaf(VersePath);
	}

	Choices.Sort([&BaseClassVersePath](const FVerseClassChoice& A, const FVerseClassChoice& B)
	{
		if ((A.VersePath == BaseClassVersePath) != (B.VersePath == BaseClassVersePath))
		{
			return B.VersePath == BaseClassVersePath;
		}
		if (A.bIsModuleLocal != B.bIsModuleLocal)
		{
			return A.bIsModuleLocal;
		}
		return GetVersePathLeaf(A.VersePath) < GetVersePathLeaf(B.VersePath);
	});
	return Choices;
}
