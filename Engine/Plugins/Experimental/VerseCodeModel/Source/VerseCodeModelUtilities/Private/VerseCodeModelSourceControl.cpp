// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCodeModelSourceControl.h"

#include "Api/VerseCodeModelQuery.h"
#include "Api/VerseCodeModelSource.h"
#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "SourceControlHelpers.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "Types/VerseCodeModelPath.h"
#include "VerseCodeModel.h"

namespace UE::VerseCodeModel
{
	bool SaveThroughSourceControl(const FVerseCodeModel& CodeModel, const UE::Core::FVersePath& VersePath)
	{
		if (!USourceControlHelpers::IsEnabled())
		{
			return CodeModel.Save(VersePath);
		}

		TArray<UE::Core::FVersePath> SavedVersePaths;
		CodeModel.Query().GatherSavedWith(VersePath, SavedVersePaths);

		// A class has one file; a module's modified members each have their own, which no class path names.
		TArray<FString> SavedFilePaths;
		for (const UE::Core::FVersePath& SavedVersePath : SavedVersePaths)
		{
			if (CodeModel.Query().GetVersePathKind(SavedVersePath) != EVersePathKind::Module)
			{
				SavedFilePaths.AddUnique(CodeModel.Source().GetClassSourceFilePath(SavedVersePath));
				continue;
			}

			const TSharedPtr<FVerseCodeModelVerseModule> Module = CodeModel.FindModule(SavedVersePath).Pin();
			if (!Module.IsValid())
			{
				continue;
			}

			// A module no build has seen is declared, with its members, by one file.
			if (Module->IsDeclarationAdded())
			{
				SavedFilePaths.AddUnique(CodeModel.Source().GetSourceFilePath(SavedVersePath));
				continue;
			}

			for (const TSharedRef<const FVerseCodeModelField>& Field : Module->GetFields())
			{
				if (Field->IsModified())
				{
					SavedFilePaths.AddUnique(CodeModel.Source().GetSourceFilePath(Field->GetVersePath()));
				}
			}

			for (const TSharedRef<const FVerseCodeModelFunction>& Function : Module->GetFunctions())
			{
				if (Function->IsModified())
				{
					SavedFilePaths.AddUnique(CodeModel.Source().GetSourceFilePath(Function->GetVersePath(), Function->GetSignature()));
				}
			}
		}

		TArray<FString> NewFilePaths;
		for (const FString& SavedFilePath : SavedFilePaths)
		{
			if (SavedFilePath.IsEmpty())
			{
				continue;
			}

			// Full rather than as the model spells it: a relative path makes the source control call fail silently.
			FString FilePath = FPaths::ConvertRelativePathToFull(SavedFilePath);
			if (!IFileManager::Get().FileExists(*FilePath))
			{
				NewFilePaths.AddUnique(MoveTemp(FilePath));
			}
			else if (IFileManager::Get().IsReadOnly(*FilePath))
			{
				// Failure is left for the save to report: it refuses a read-only file with the reason in the log.
				USourceControlHelpers::CheckOutOrAddFile(FilePath);
			}
		}

		const bool bSaved = CodeModel.Save(VersePath);

		// Whether or not the save succeeded: a failure past the first file leaves new files on disk that still need adding.
		for (const FString& NewFilePath : NewFilePaths)
		{
			if (IFileManager::Get().FileExists(*NewFilePath))
			{
				USourceControlHelpers::CheckOutOrAddFile(NewFilePath);
			}
		}

		return bSaved;
	}
}
