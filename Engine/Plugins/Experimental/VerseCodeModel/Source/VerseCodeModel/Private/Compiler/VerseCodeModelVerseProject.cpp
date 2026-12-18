// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/VerseCodeModelVerseProject.h"

#include "Compiler/VerseCodeModelFileSystem.h"
#include "Containers/Set.h"
#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "Misc/AssertionMacros.h"
#include "ProfilingDebugging/CpuProfilerTrace.h"
#include "ULangUEUtils.h"

#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/SourceProject/PackageRole.h"
#include "uLang/SourceProject/SourceDataProject.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "uLang/SourceProject/SourceProject.h"
#include "uLang/SourceProject/SourceProjectWriter.h"

namespace UE::VerseCodeModel
{

namespace Private
{
	static void GatherSnippets(const uLang::CSourceModule& Module, TArray<FString>& ModulePath, TArray<FPackageSource::FSnippet>& OutSnippets)
	{
		for (const uLang::TSRef<uLang::ISourceSnippet>& Snippet : Module._SourceSnippets)
		{
			const uLang::TOptional<uLang::CUTF8String> Text = Snippet->GetText();
			OutSnippets.Add({ ModulePath, FULangConversionUtils::ULangStrToFString(Snippet->GetPath()), Text.IsSet() ? FULangConversionUtils::ULangStrToFString(*Text) : FString() });
		}

		for (const uLang::TSRef<uLang::CSourceModule>& Submodule : Module._Submodules)
		{
			ModulePath.Add(FULangConversionUtils::ULangStrToFString(Submodule->GetName()));
			GatherSnippets(*Submodule, ModulePath, OutSnippets);
			ModulePath.Pop();
		}
	}

	/**
	 * Puts back, in their place, the packages of the .vproject that CSourceFileProject leaves out because their folder does
	 * not exist: a plugin with no Content folder still has a package, which Solaris's project holds with no file and other
	 * packages depend on. Without it, each of those reports a missing dependency.
	 */
	static void AddPackagesWithoutFolder(uLang::CSourceFileProject& Project, const uLang::CUTF8String& ProjectFilePath, const uLang::TSRef<uLang::IFileSystem>& FileSystem, const uLang::TSRef<uLang::CDiagnostics>& Diagnostics)
	{
		uLang::CUTF8StringBuilder Contents;
		const bool bRead = FileSystem->FileRead(ProjectFilePath.AsCString(), [&Contents](size_t ByteSize)
			{
				return static_cast<void*>(Contents.AppendBuffer(ByteSize));
			});
		uLang::SProjectDesc ProjectDesc;
		if (!bRead || !uLang::CSourceFileProject::ParseProjectDesc(Contents.ToStringView(), ProjectDesc))
		{
			return;
		}

		// The loaded packages are the built ones in the file's order, less those without a folder, so the two lists merge in order.
		const uLang::CUTF8String ProjectDirPath = uLang::FilePathUtils::GetDirectory(ProjectFilePath);
		uLang::TArray<uLang::CSourceProject::SPackage> Packages;
		Packages.Reserve(ProjectDesc._Packages.Num());
		int32 NextLoaded = 0;
		int32 NumAdded = 0;
		for (const uLang::SPackageRef& PackageRef : ProjectDesc._Packages)
		{
			if (!PackageRef._Build)
			{
				continue;
			}

			if (PackageRef._Desc.IsSet())
			{
				// Resolved as CSourceFileProject resolves it.
				uLang::SPackageDesc FullDesc = *PackageRef._Desc;
				FullDesc._DirPath = uLang::FilePathUtils::NormalizePath(uLang::FilePathUtils::ConvertRelativePathToFull(FullDesc._DirPath, ProjectDirPath));
				if (!FileSystem->DoesDirectoryExist(FullDesc._DirPath.AsCString()))
				{
					if (FullDesc._Settings._VniDestDir.IsSet())
					{
						FullDesc._Settings._VniDestDir = uLang::FilePathUtils::NormalizePath(uLang::FilePathUtils::ConvertRelativePathToFull(*FullDesc._Settings._VniDestDir, ProjectDirPath));
					}
					Packages.Add({ uLang::TSRef<uLang::CSourceFilePackage>::New(FullDesc, FileSystem, Diagnostics), PackageRef._ReadOnly });
					++NumAdded;
					continue;
				}
			}

			if (!ensureMsgf(Project._Packages.IsValidIndex(NextLoaded), TEXT("The .vproject's packages and the loaded ones do not match; the packages without a folder are left out.")))
			{
				return;
			}
			Packages.Add(Project._Packages[NextLoaded++]);
		}

		if (NumAdded > 0 && ensureMsgf(NextLoaded == Project._Packages.Num(), TEXT("The .vproject's packages and the loaded ones do not match; the packages without a folder are left out.")))
		{
			Project._Packages = MoveTemp(Packages);
		}
	}

	static uLang::TSRef<uLang::CSourcePackage> MakeInMemoryPackage(const uLang::CSourcePackage& DigestPackage, const FPackageSource& Source, uLang::CSourcePackage::SSettings Settings)
	{
		const uLang::TSRef<uLang::CSourceDataPackage> Package = uLang::TSRef<uLang::CSourceDataPackage>::New(
			DigestPackage.GetName(), FULangConversionUtils::FStringToULangStr(Source.DirPath), Settings);
		for (const FPackageSource::FSnippet& Snippet : Source.Snippets)
		{
			uLang::TSRef<uLang::CSourceModule> Module = Package->_RootModule;
			for (const FString& ModuleName : Snippet.ModulePath)
			{
				const uLang::CUTF8String Name = FULangConversionUtils::FStringToULangStr(ModuleName);
				const uLang::TOptional<uLang::TSRef<uLang::CSourceModule>> Submodule = Module->_Submodules.FindByKey(Name);
				if (Submodule.IsSet())
				{
					Module = *Submodule;
				}
				else
				{
					const uLang::TSRef<uLang::CSourceModule> NewModule = uLang::TSRef<uLang::CSourceModule>::New(Name);
					Module->_Submodules.Add(NewModule);
					Module = NewModule;
				}
			}
			Module->AddSnippet(uLang::TSRef<uLang::CSourceDataSnippet>::New(FULangConversionUtils::FStringToULangStr(Snippet.Path), FULangConversionUtils::FStringToULangStr(Snippet.Text)));
		}
		return Package;
	}

	/**
	 * Compiles from their source the packages the .vproject gives as digests, as the editor's build and a local compile
	 * over its project do: the file shows the packages a user does not write only as digests, even when their source is at
	 * hand. A package with no source in PackageSources stays a digest.
	 */
	static void SwitchDigestPackagesToSource(uLang::CSourceFileProject& Project, const FPackageSources& PackageSources, const uLang::TSRef<uLang::IFileSystem>& FileSystem, const uLang::TSRef<uLang::CDiagnostics>& Diagnostics)
	{
		for (uLang::CSourceProject::SPackage& Entry : Project._Packages)
		{
			if (!Entry._Package.IsValid() || Entry._Package->GetSettings()._Role != uLang::EPackageRole::External)
			{
				continue;
			}

			const FPackageSource* Source = PackageSources.Find(FULangConversionUtils::ULangStrToFString(Entry._Package->GetName()));
			if (Source == nullptr)
			{
				continue;
			}

			uLang::CSourcePackage::SSettings Settings = Entry._Package->GetSettings();
			Settings._Role = uLang::EPackageRole::Source;
			if (Source->bInMemory)
			{
				Entry._Package = MakeInMemoryPackage(*Entry._Package, *Source, Settings);
				continue;
			}

			if (!FileSystem->DoesDirectoryExist(TCHAR_TO_UTF8(*Source->DirPath)))
			{
				continue;
			}

			uLang::SPackageDesc Desc;
			Desc._Name = Entry._Package->GetName();
			Desc._PublicName = Entry._Package->GetPublicName();
			Desc._DirPath = FULangConversionUtils::FStringToULangStr(Source->DirPath);
			if (Source->FilePaths.IsSet())
			{
				uLang::TArray<uLang::CUTF8String> FilePaths;
				for (const FString& FilePath : *Source->FilePaths)
				{
					FilePaths.Add(FULangConversionUtils::FStringToULangStr(FilePath));
				}
				Desc._FilePaths = MoveTemp(FilePaths);
			}
			Desc._Settings = MoveTemp(Settings);
			Entry._Package = uLang::TSRef<uLang::CSourceFilePackage>::New(Desc, FileSystem, Diagnostics);
		}
	}
}

TSharedRef<const FPackageSources> MakePackageSources(const ISolIdeSourceProject& EditorProject)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(MakePackageSources);

	const TSharedRef<ISolarisRuntime> Runtime = ISolarisModule::Get().GetRuntime();
	const uLang::TSRef<uLang::CSourceProject>& Project = EditorProject.GetProject();

	// The folders and files as the project file of the project names them.
	TMap<FString, const uLang::SPackageDesc*> Descs;
	const uLang::SProjectDesc ProjectDesc = uLang::CSourceProjectWriter::GetProjectDesc(*Project);
	for (const uLang::SPackageRef& PackageRef : ProjectDesc._Packages)
	{
		if (PackageRef._Desc.IsSet())
		{
			Descs.Add(FULangConversionUtils::ULangStrToFString(PackageRef._Desc->_Name), &*PackageRef._Desc);
		}
	}

	const TSharedRef<FPackageSources> Sources = MakeShared<FPackageSources>();
	for (const uLang::CSourceProject::SPackage& Entry : Project->_Packages)
	{
		// A package loaded already compiled has no source to compile, as FProjectSourceAccess::MakeFromEditorBuild has it.
		if (!Entry._Package.IsValid()
			|| Runtime->IsCompiled(FULangConversionUtils::ULangStrToFName(Entry._Package->GetName())) == Verse::EVersePackageCompiled::Loaded)
		{
			continue;
		}

		const FString Name = FULangConversionUtils::ULangStrToFString(Entry._Package->GetName());
		FPackageSource& Source = Sources->Add(Name);
		Source.DirPath = FULangConversionUtils::ULangStrToFString(Entry._Package->GetDirPath());
		if (Entry._Package->GetOrigin() == uLang::CSourcePackage::EOrigin::Memory)
		{
			Source.bInMemory = true;
			TArray<FString> ModulePath;
			Private::GatherSnippets(*Entry._Package->_RootModule, ModulePath, Source.Snippets);
		}
		else if (const uLang::SPackageDesc* const* Desc = Descs.Find(Name))
		{
			Source.DirPath = FULangConversionUtils::ULangStrToFString((*Desc)->_DirPath);
			if ((*Desc)->_FilePaths.IsSet())
			{
				TArray<FString>& FilePaths = Source.FilePaths.Emplace();
				for (const uLang::CUTF8String& FilePath : *(*Desc)->_FilePaths)
				{
					FilePaths.Add(FULangConversionUtils::ULangStrToFString(FilePath));
				}
			}
		}
	}
	return Sources;
}

uLang::TSRef<uLang::CSourceFileProject> LoadVerseProject(const FString& ProjectFilePath, const FPackageSources& PackageSources, const uLang::TSRef<uLang::CDiagnostics>& Diagnostics)
{
	TRACE_CPUPROFILER_EVENT_SCOPE(LoadVerseProject);

	const uLang::TSRef<uLang::IFileSystem> FileSystem = uLang::TSRef<FFileSystem>::New();
	const uLang::CUTF8String FilePath = FULangConversionUtils::FStringToULangStr(ProjectFilePath);
	const uLang::TSRef<uLang::CSourceFileProject> Project = uLang::TSRef<uLang::CSourceFileProject>::New(FilePath, FileSystem, Diagnostics);
	Private::AddPackagesWithoutFolder(*Project, FilePath, FileSystem, Diagnostics);
	Private::SwitchDigestPackagesToSource(*Project, PackageSources, FileSystem, Diagnostics);
	return Project;
}

} // namespace UE::VerseCodeModel
