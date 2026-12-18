// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "CoreTypes.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"
#include "Templates/ValueOrError.h"

class FPathPermissionList;

/**
 * Checks the paths that the AICallable source control tools receive, in editors that restrict which folders tools may
 * reach, such as UEFN. Package files must pass the editor's visible folder list, and its writable list for changes.
 * Every other path must be inside one of the open projects. Nothing is checked in an editor without folder allow lists.
 */
namespace UE::SourceControl::Private::ToolPathPermissions
{
	enum class EPathAccess : uint8
	{
		Read,
		Write,
	};

	/**
	 * Whether the editor restricts which folders tools may reach, so the tools check their paths.
	 * False off the game thread, where the folder lists cannot be read safely, so the path tools are hidden there.
	 */
	bool IsActive();

	/**
	 * Refuses the files a restricted editor does not let the tools read or change, and directories.
	 * Changes are also refused for extension-less paths, project and plugin descriptors and repository metadata.
	 *
	 * @param AbsoluteFiles Absolute local file paths with forward slashes.
	 * @param RequestedFiles The paths as the caller gave them, one per file, named in the refusal. Empty names the absolute paths.
	 * @return The refusal, naming the refused files and the open project.
	 */
	TValueOrError<void, FString> CheckFiles(TConstArrayView<FString> AbsoluteFiles, EPathAccess Access, TConstArrayView<FString> RequestedFiles = {});

	/** Whether the tools may read a package: always when the checks are off; otherwise only an existing package the editor shows. */
	bool CanReadPackage(const FString& PackageName);

	/**
	 * Checks a repository directory argument.
	 *
	 * @param AbsoluteRepository Absolute directory with forward slashes, or empty for the provider's default repository.
	 * @param Access Whether the tool changes the repository; without an open project only reads keep the provider's default.
	 * @return The directory to use: unchanged when the checks are off; otherwise the main project directory for an empty one.
	 */
	TValueOrError<FString, FString> ResolveRepository(const FString& AbsoluteRepository, EPathAccess Access);

	/** Replaces the folder lists and project directories the checks read, for tests. Scopes nest in LIFO order. */
	class FScopedTestOverride
	{
	public:
		/**
		 * @param InVisible Replaces the editor's visible folder list; null for none.
		 * @param InWritable Replaces the editor's writable folder list; null for none.
		 * @param InProjectDirectories Replaces the open projects' directories; the first is the main project. Unset keeps the real ones.
		 */
		FScopedTestOverride(TSharedPtr<FPathPermissionList> InVisible, TSharedPtr<FPathPermissionList> InWritable, TOptional<TArray<FString>> InProjectDirectories = {});
		~FScopedTestOverride();

		FScopedTestOverride(const FScopedTestOverride&) = delete;
		FScopedTestOverride& operator=(const FScopedTestOverride&) = delete;

		TSharedPtr<FPathPermissionList> Visible;
		TSharedPtr<FPathPermissionList> Writable;
		TOptional<TArray<FString>> ProjectDirectories;

	private:
		FScopedTestOverride* Previous = nullptr;
	};
}
