// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "SourceControlToolPathPermissions.h"

#include "Containers/StringView.h"
#include "CoreGlobals.h"
#include "HAL/Platform.h"
#include "ISourceControlModule.h"
#include "Misc/AssertionMacros.h"
#include "Misc/Char.h"
#include "Misc/NamePermissionList.h"
#include "Misc/PackageName.h"
#include "Misc/PathViews.h"
#include "Misc/Paths.h"
#include "Misc/StringBuilder.h"
#include "String/Find.h"
#include "Templates/UnrealTemplate.h"

namespace UE::SourceControl::Private::ToolPathPermissions
{
	namespace Internal
	{
		static FScopedTestOverride* GTestOverride = nullptr;

		struct FFolderLists
		{
			TSharedPtr<FPathPermissionList> Visible;
			TSharedPtr<FPathPermissionList> Writable;
		};

		enum class EPathTarget : uint8
		{
			File,
			// A repository argument, which names a directory.
			Directory,
		};

		enum class EPathKind : uint8
		{
			Other,
			PackageFile,
			// A package file outside every mount, or whose package name maps back to another file, as in a content
			// directory nested in another mount.
			UntrustedPackageFile,
		};

		FFolderLists GetFolderLists()
		{
			if (GTestOverride)
			{
				return { GTestOverride->Visible, GTestOverride->Writable };
			}

			const FSourceControlFolderPermissionListDelegate& Delegate = GetSourceControlFolderPermissionListDelegate();
			if (!Delegate.IsBound())
			{
				return {};
			}
			return { Delegate.Execute(ESourceControlFolderPermission::Visible), Delegate.Execute(ESourceControlFolderPermission::Writable) };
		}

		// Restrictive editors grant folders through allow entries. Every editor also has deny-only entries from the
		// AssetTools config, and those keep nothing out of reach that a project needs.
		bool IsRestrictive(const TSharedPtr<FPathPermissionList>& List)
		{
			return List.IsValid() && (List->HasAllowListEntries() || List->IsDenyListAll());
		}

		bool HasRestrictiveList(const FFolderLists& Lists)
		{
			return IsRestrictive(Lists.Visible) || IsRestrictive(Lists.Writable);
		}

		FString ToAbsolutePath(const FString& Path)
		{
			FString AbsolutePath = FPaths::ConvertRelativePathToFull(Path);
			// A drive or file system root keeps its separator.
			if (FPathViews::HasRedundantTerminatingSeparator(AbsolutePath))
			{
				AbsolutePath.LeftChopInline(1);
			}
			return AbsolutePath;
		}

		TArray<FString> GetProjectDirectories()
		{
			TArray<FString> Directories;
			if (GTestOverride && GTestOverride->ProjectDirectories.IsSet())
			{
				Directories = GTestOverride->ProjectDirectories.GetValue();
			}
			else
			{
				for (const FSourceControlProjectInfo& Project : ISourceControlModule::Get().GetCustomProjects())
				{
					Directories.Add(Project.ProjectDirectory);
					Directories.Append(Project.ContentDirectories);
				}
			}

			TArray<FString> AbsoluteDirectories;
			AbsoluteDirectories.Reserve(Directories.Num());
			for (const FString& Directory : Directories)
			{
				// An empty directory would resolve to the process's base directory.
				if (!Directory.IsEmpty())
				{
					AbsoluteDirectories.Add(ToAbsolutePath(Directory));
				}
			}
			return AbsoluteDirectories;
		}

		bool IsDeviceName(FStringView Component)
		{
			int32 DotIndex = INDEX_NONE;
			const FStringView BaseName = (Component.FindChar(TEXT('.'), DotIndex) ? Component.Left(DotIndex) : Component).TrimEnd();
			for (const FStringView DeviceName : { TEXTVIEW("CON"), TEXTVIEW("PRN"), TEXTVIEW("AUX"), TEXTVIEW("NUL") })
			{
				if (BaseName.Equals(DeviceName, ESearchCase::IgnoreCase))
				{
					return true;
				}
			}
			return BaseName.Len() == 4 && FChar::IsDigit(BaseName[3]) && BaseName[3] != TEXT('0')
				&& (BaseName.StartsWith(TEXTVIEW("COM"), ESearchCase::IgnoreCase) || BaseName.StartsWith(TEXTVIEW("LPT"), ESearchCase::IgnoreCase));
		}

		// Below the root, only the part under the project directory is checked, so a project may live under any directory name.
		bool HasAllowedShape(const FString& Path, TConstArrayView<FString> ProjectDirectories)
		{
#if PLATFORM_WINDOWS
			// Only drive letter paths: UNC, device and drive-relative forms would not match a project directory reliably.
			if (Path.Len() < 3 || !FChar::IsAlpha(Path[0]) || Path[1] != TEXT(':') || Path[2] != TEXT('/'))
			{
				return false;
			}
			FStringView RelativePath = FStringView(Path).RightChop(3);
#else
			if (!Path.StartsWith(TEXT("/")) || Path.StartsWith(TEXT("//")))
			{
				return false;
			}
			FStringView RelativePath = FStringView(Path).RightChop(1);
#endif
			for (const FString& Directory : ProjectDirectories)
			{
				if (FPaths::IsUnderDirectory(Path, Directory))
				{
					const int32 SeparatorLength = (Directory.EndsWith(TEXT("/")) || Path.Len() == Directory.Len()) ? 0 : 1;
					RelativePath = FStringView(Path).RightChop(Directory.Len() + SeparatorLength);
					break;
				}
			}

			// Providers expand wildcards and revision specifiers, a colon names an alternate data stream, and Windows reserves the rest.
			if (UE::String::FindFirstOfAnyChar(RelativePath, { TEXT('*'), TEXT('?'), TEXT('@'), TEXT('#'), TEXT('%'), TEXT(':'), TEXT('<'), TEXT('>'), TEXT('"'), TEXT('|') }) != INDEX_NONE
				|| RelativePath.Contains(TEXTVIEW("...")))
			{
				return false;
			}
			if (RelativePath.IsEmpty())
			{
				return true;
			}

			// Windows drops trailing dots and spaces, so such a component can name its parent directory, and it opens a
			// device for a reserved name whatever its extension.
			bool bHasAllowedComponents = true;
			FPathViews::IterateComponents(RelativePath, [&bHasAllowedComponents](FStringView Component)
			{
				if (Component.IsEmpty() || Component.EndsWith(TEXT('.')) || Component.EndsWith(TEXT(' ')) || IsDeviceName(Component))
				{
					bHasAllowedComponents = false;
				}
			});
			return bHasAllowedComponents;
		}

		// Lore treats a path without an extension as a directory, and resets or deletes everything under it.
		bool CanChange(const FString& Path)
		{
			const FStringView Extension = FPathViews::GetExtension(Path);
			if (Extension.IsEmpty()
				|| Extension.Equals(TEXTVIEW("uefnproject"), ESearchCase::IgnoreCase)
				|| Extension.Equals(TEXTVIEW("vkproject"), ESearchCase::IgnoreCase)
				|| Extension.Equals(TEXTVIEW("uproject"), ESearchCase::IgnoreCase)
				|| Extension.Equals(TEXTVIEW("uplugin"), ESearchCase::IgnoreCase)
				|| FPathViews::GetCleanFilename(Path).Equals(TEXTVIEW(".loreignore"), ESearchCase::IgnoreCase)
				|| FPathViews::GetCleanFilename(Path).Equals(TEXTVIEW(".urcignore"), ESearchCase::IgnoreCase))
			{
				return false;
			}

			bool bIsRepositoryMetadata = false;
			FPathViews::IterateComponents(Path, [&bIsRepositoryMetadata](FStringView Component)
			{
				if (Component.Equals(TEXTVIEW(".lore"), ESearchCase::IgnoreCase) || Component.Equals(TEXTVIEW(".urc"), ESearchCase::IgnoreCase))
				{
					bIsRepositoryMetadata = true;
				}
			});
			return !bIsRepositoryMetadata;
		}

		EPathKind ClassifyPath(const FString& Path, FString& OutPackageName)
		{
			const FString Extension = FPaths::GetExtension(Path, /*bIncludeDot=*/true);
			if (!FPackageName::IsPackageExtension(*Extension) && !FPackageName::IsTextPackageExtension(*Extension))
			{
				return EPathKind::Other;
			}

			// A package file outside every mount has no folder to check. A rooted package-shaped string such as
			// "/Plugin/Asset.uasset" also converts, but names a file elsewhere on disk.
			FPackageName::EFlexNameType NameType = FPackageName::EFlexNameType::Invalid;
			if (!FPackageName::TryConvertToMountedPath(Path, nullptr, &OutPackageName, nullptr, nullptr, nullptr, &NameType)
				|| NameType != FPackageName::EFlexNameType::LocalPath)
			{
				return EPathKind::UntrustedPackageFile;
			}

			FString PackageFile;
			if (!FPackageName::TryConvertLongPackageNameToFilename(OutPackageName, PackageFile, Extension)
				|| !ToAbsolutePath(PackageFile).Equals(Path, ESearchCase::IgnoreCase))
			{
				return EPathKind::UntrustedPackageFile;
			}
			return EPathKind::PackageFile;
		}

		// The folder of a path under a mounted content directory, as the folder lists name it, which is how the Content
		// Browser checks an asset. Empty outside every mount.
		FString GetContentFolder(const FString& Path, EPathTarget Target)
		{
			// Unlike a package path, a directory name keeps everything after a dot.
			const FString Directory = (Target == EPathTarget::Directory ? Path : FPaths::GetPath(Path)) / FString();
			TStringBuilder<256> MountPackageName;
			TStringBuilder<256> MountFilePath;
			TStringBuilder<256> RelativePath;
			FPackageName::EFlexNameType NameType = FPackageName::EFlexNameType::Invalid;
			if (!FPackageName::TryGetMountPointForPath(Directory, MountPackageName, MountFilePath, RelativePath, &NameType)
				|| NameType != FPackageName::EFlexNameType::LocalPath)
			{
				return FString();
			}

			FString Folder(MountPackageName.ToView());
			Folder.Append(RelativePath.ToView());
			while (Folder.Len() > 1 && Folder.EndsWith(TEXT("/")))
			{
				Folder.LeftChopInline(1);
			}
			return Folder;
		}

		// Deny entries always apply. A list without allow entries grants nothing, so the path must then be in a project.
		bool PassesFolderList(const TSharedPtr<FPathPermissionList>& List, const FString& Folder, bool& bInOutMustBeInProject)
		{
			if (List.IsValid() && List->HasFiltering() && !List->PassesStartsWithFilter(FStringView(Folder)))
			{
				return false;
			}
			if (!IsRestrictive(List))
			{
				bInOutMustBeInProject = true;
			}
			return true;
		}

		// A directory-shaped path still has its trailing separator, which the canonical Path has lost.
		bool IsAllowed(const FString& Path, EPathTarget Target, bool bIsDirectoryShaped, EPathAccess Access, const FFolderLists& Lists, TConstArrayView<FString> ProjectDirectories)
		{
			if (!HasAllowedShape(Path, ProjectDirectories))
			{
				return false;
			}

			EPathKind Kind = EPathKind::Other;
			if (Target == EPathTarget::File)
			{
				// Providers query or change everything under a directory.
				FString PackageName;
				Kind = ClassifyPath(Path, PackageName);
				if (bIsDirectoryShaped || FPaths::DirectoryExists(Path)
					|| Kind == EPathKind::UntrustedPackageFile
					|| (Access == EPathAccess::Write && !CanChange(Path)))
				{
					return false;
				}
			}

			// Folder lists only grant packages: a repository is used as a whole, and other files must be in a project.
			const FString Folder = GetContentFolder(Path, Target);
			bool bMustBeInProject = Folder.IsEmpty() || Kind != EPathKind::PackageFile;
			if (!Folder.IsEmpty())
			{
				if (!PassesFolderList(Lists.Visible, Folder, bMustBeInProject)
					|| (Access == EPathAccess::Write && !PassesFolderList(Lists.Writable, Folder, bMustBeInProject)))
				{
					return false;
				}
			}

			return !bMustBeInProject || ProjectDirectories.ContainsByPredicate([&Path](const FString& Directory)
			{
				return FPaths::IsUnderDirectory(Path, Directory);
			});
		}

		FString DescribeRefusal(TConstArrayView<FString> RefusedPaths, EPathAccess Access, TConstArrayView<FString> ProjectDirectories)
		{
			const FString Paths = FString::Join(RefusedPaths, TEXT(", "));
			const TCHAR* const Verb = Access == EPathAccess::Write ? TEXT("change") : TEXT("read");
			if (ProjectDirectories.IsEmpty())
			{
				return FString::Printf(TEXT("no project under revision control is open, so this editor does not let source control tools %s: %s"), Verb, *Paths);
			}
			if (Access == EPathAccess::Write)
			{
				return FString::Printf(TEXT("this editor only lets source control tools change files of the open project in %s that it allows editing, ")
					TEXT("and not directories, project or plugin descriptors or repository metadata; refused: %s"), *ProjectDirectories[0], *Paths);
			}
			return FString::Printf(TEXT("this editor only lets source control tools read files of the open project in %s and content it shows, not directories; refused: %s"),
				*ProjectDirectories[0], *Paths);
		}
	}

	bool IsActive()
	{
		return IsInGameThread() && Internal::HasRestrictiveList(Internal::GetFolderLists());
	}

	TValueOrError<void, FString> CheckFiles(TConstArrayView<FString> AbsoluteFiles, EPathAccess Access, TConstArrayView<FString> RequestedFiles)
	{
		if (!ensure(IsInGameThread()))
		{
			return MakeError(FString(TEXT("source control tools only run on the game thread")));
		}

		const Internal::FFolderLists Lists = Internal::GetFolderLists();
		if (!Internal::HasRestrictiveList(Lists))
		{
			return MakeValue();
		}

		const TArray<FString> ProjectDirectories = Internal::GetProjectDirectories();
		// The requested strings are named, not the resolved paths: resolution depends on which files exist.
		TArray<FString> RefusedFiles;
		for (int32 Index = 0; Index < AbsoluteFiles.Num(); ++Index)
		{
			const FString& File = AbsoluteFiles[Index];
			const bool bIsDirectoryShaped = File.EndsWith(TEXT("/")) || File.EndsWith(TEXT("\\"));
			if (!Internal::IsAllowed(Internal::ToAbsolutePath(File), Internal::EPathTarget::File, bIsDirectoryShaped, Access, Lists, ProjectDirectories))
			{
				RefusedFiles.Add(RequestedFiles.IsValidIndex(Index) ? RequestedFiles[Index] : File);
			}
		}
		if (!RefusedFiles.IsEmpty())
		{
			return MakeError(Internal::DescribeRefusal(RefusedFiles, Access, ProjectDirectories));
		}
		return MakeValue();
	}

	bool CanReadPackage(const FString& PackageName)
	{
		if (!ensure(IsInGameThread()))
		{
			return false;
		}

		const Internal::FFolderLists Lists = Internal::GetFolderLists();
		if (!Internal::HasRestrictiveList(Lists))
		{
			return true;
		}

		FString Filename;
		if (!FPackageName::DoesPackageExist(PackageName, &Filename))
		{
			return false;
		}

		const FString Path = Internal::ToAbsolutePath(Filename);
		FString FilePackageName;
		return Internal::ClassifyPath(Path, FilePackageName) == Internal::EPathKind::PackageFile
			&& FilePackageName.Equals(PackageName, ESearchCase::IgnoreCase)
			&& Internal::IsAllowed(Path, Internal::EPathTarget::File, /*bIsDirectoryShaped=*/false, EPathAccess::Read, Lists, Internal::GetProjectDirectories());
	}

	TValueOrError<FString, FString> ResolveRepository(const FString& AbsoluteRepository, EPathAccess Access)
	{
		if (!ensure(IsInGameThread()))
		{
			return MakeError(FString(TEXT("source control tools only run on the game thread")));
		}

		const Internal::FFolderLists Lists = Internal::GetFolderLists();
		if (!Internal::HasRestrictiveList(Lists))
		{
			return MakeValue(AbsoluteRepository);
		}

		const TArray<FString> ProjectDirectories = Internal::GetProjectDirectories();
		if (AbsoluteRepository.IsEmpty())
		{
			if (!ProjectDirectories.IsEmpty())
			{
				return MakeValue(ProjectDirectories[0]);
			}
			// Without a project under revision control, the provider's own status is still what the user sees in the
			// editor; changing every repository of the workspace is not.
			if (Access == EPathAccess::Write)
			{
				return MakeError(FString(TEXT("no project under revision control is open, so this editor does not let source control tools change a repository")));
			}
			return MakeValue(FString());
		}

		FString Repository = Internal::ToAbsolutePath(AbsoluteRepository);
		if (!Internal::IsAllowed(Repository, Internal::EPathTarget::Directory, /*bIsDirectoryShaped=*/true, EPathAccess::Read, Lists, ProjectDirectories))
		{
			const TCHAR* const Verb = Access == EPathAccess::Write ? TEXT("change") : TEXT("read");
			if (ProjectDirectories.IsEmpty())
			{
				return MakeError(FString::Printf(TEXT("no project under revision control is open, so this editor does not let source control tools %s the repository %s"),
					Verb, *AbsoluteRepository));
			}
			return MakeError(FString::Printf(TEXT("this editor only lets source control tools %s repositories in the open project %s; refused: %s"),
				Verb, *ProjectDirectories[0], *AbsoluteRepository));
		}
		return MakeValue(MoveTemp(Repository));
	}

	FScopedTestOverride::FScopedTestOverride(TSharedPtr<FPathPermissionList> InVisible, TSharedPtr<FPathPermissionList> InWritable, TOptional<TArray<FString>> InProjectDirectories)
		: Visible(MoveTemp(InVisible))
		, Writable(MoveTemp(InWritable))
		, ProjectDirectories(MoveTemp(InProjectDirectories))
		, Previous(Internal::GTestOverride)
	{
		Internal::GTestOverride = this;
	}

	FScopedTestOverride::~FScopedTestOverride()
	{
		check(Internal::GTestOverride == this);
		Internal::GTestOverride = Previous;
	}
}
