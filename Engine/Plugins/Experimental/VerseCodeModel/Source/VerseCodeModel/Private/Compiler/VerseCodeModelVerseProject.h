// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/Map.h"
#include "Containers/UnrealString.h"
#include "Misc/Optional.h"
#include "Templates/SharedPointer.h"

#include "uLang/Common/Containers/SharedPointer.h"

class ISolIdeSourceProject;

namespace uLang
{
class CDiagnostics;
class CSourceFileProject;
}

namespace UE::VerseCodeModel
{

/**
 * Where a package of the editor's project has its source, as plain values that any thread may read: the folder of a
 * package on disk, or the text of a package held in memory.
 */
struct FPackageSource
{
	struct FSnippet
	{
		/** The names of the modules the file is in, from the package's root module down. */
		TArray<FString> ModulePath;

		FString Path;

		FString Text;
	};

	/** On disk, the package's folder; in memory, where Solaris would save it. */
	FString DirPath;

	/** On disk, set when the package names its files rather than taking every file of its folder. */
	TOptional<TArray<FString>> FilePaths;

	bool bInMemory = false;

	/** In memory, every file of the package. */
	TArray<FSnippet> Snippets;
};

/** By package name. */
using FPackageSources = TMap<FString, FPackageSource>;

/**
 * The source of each package of EditorProject that a local compile compiles from source, taken on the game thread when
 * the editor's Verse build is over. A package that was loaded already compiled has none, and is left out.
 */
TSharedRef<const FPackageSources> MakePackageSources(const ISolIdeSourceProject& EditorProject);

/**
 * The project a local compile builds, loaded from the .vproject at ProjectFilePath on the calling thread, over a file
 * system of its own, so that it shares no object with any other. What the file leaves out or gives differently from the
 * editor's project is put back: the packages whose folder does not exist, and, compiled from PackageSources, the
 * packages the file gives only as digests. What loading reports goes to Diagnostics.
 */
uLang::TSRef<uLang::CSourceFileProject> LoadVerseProject(const FString& ProjectFilePath, const FPackageSources& PackageSources, const uLang::TSRef<uLang::CDiagnostics>& Diagnostics);

} // namespace UE::VerseCodeModel
