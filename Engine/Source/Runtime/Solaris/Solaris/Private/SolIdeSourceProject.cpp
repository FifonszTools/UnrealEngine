// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#if WITH_VERSE_COMPILER

#include "SolIdeSourceProject.h"
#include "SolPImplUtils.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "ULangUEUtils.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMPackageTypes.h"

#define LOCTEXT_NAMESPACE "SolIdeSourceProject"

DEFINE_LOG_CATEGORY_STATIC(LogSolIdeSourceProject, Log, All);

TSharedRef<FSolIdeSourceProject> Solaris_Private::ResolveIdeSourceProject(const TSharedRef<ISolIdeSourceProject>& SourceProject)
{
	FSolIdeSourceProject& AsFSolIdeDataSource = static_cast<FSolIdeSourceProject&>(SourceProject.Get());
	return AsFSolIdeDataSource.AsShared();
}

TSharedRef<ISolIdeSourceProject> FSolIdeSourceProject::MakeShallowCopy() const
{
	return TSharedRef<ISolIdeSourceProject>(MakeShared<FSolIdeSourceProject>(uLang::TSRef<uLang::CSourceProject>::New(*Project)));
}

FString FSolIdeSourceProject::GetProjectName() const
{
	return FULangConversionUtils::ULangStrToFString(Project->GetName());
}

TArray<FString> FSolIdeSourceProject::HackGetAllVModuleFiles() const
{
	TArray<FString> Result;
	for (const uLang::CSourceProject::SPackage& Package : Project->_Packages)
	{
		Package._Package->_RootModule->VisitAll([&Result](const uLang::CSourceModule& Module)
			{
				if (uLang::CSourceFileProject::IsModuleFile(Module.GetFilePath()))
				{
					Result.Add(FULangConversionUtils::ULangStrToFString(Module.GetFilePath()));
				}

				return true;
			});
	}

	return Result;
}

void FSolIdeSourceProject::Filter(uint32 PackageTypeFlags)
{
	int32 PackageIndex = 0;

	while (PackageIndex < Project->_Packages.Num())
	{
		const uLang::CSourceProject::SPackage& Package = Project->_Packages[PackageIndex];
		const EVersePackageType PackageType = Verse::FPackageName::GetPackageType(UTF8_TO_TCHAR(*Package._Package->GetName()));

		if ((PackageTypeFlags & (1 << static_cast<std::underlying_type<EVersePackageType>::type>(PackageType))) == 0)
		{
			Project->_Packages.RemoveAt(PackageIndex);
		}
		else
		{
			PackageIndex++;
		}
	}
}

bool FSolIdeSourceProject::RequiresInternalAPI() const
{
	return Project->_Packages.ContainsByPredicate([](const uLang::CSourceProject::SPackage& Package)
		{ 
			return Verse::FPackageName::PackageRequiresInternalAPI(Package._Package->GetName().AsCString(), static_cast<EVersePackageScope>(Package._Package->GetSettings()._VerseScope));
		});
}

#undef LOCTEXT_NAMESPACE
#endif // WITH_VERSE_COMPILER
