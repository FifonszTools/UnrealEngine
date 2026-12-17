// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/GlitchRecord.h"
#include "Compiler/ULangNessBindings.h"
#include "NessCtti.h"
#include "QueryEngine/NessCoreBindings.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"
#include "Compiler/Legacy/SourceProject/SourceProject.h"
#include "Compiler/Legacy/SourceProject/SourceProjectWriter.h"

// A package as its project file describes it
struct FPackageSettings
{
	uLang::CUTF8String Name;
	uLang::CUTF8String PublicName;

	// Absolute
	uLang::CUTF8String DirPath;

	VerseLegacy::CSourcePackage::SSettings Settings;
	bool bReadOnly = false;
};
NESS_REFLECT_STRUCT(, FPackageSettings, void, Name, PublicName, DirPath, Settings, bReadOnly);

// The files a package can be made of
struct FPackageFiles
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FOffsetString> FilePaths;
};
NESS_REFLECT_STRUCT(, FPackageFiles, void, FilePaths);

// A package's dialect by its own settings and those of the packages it depends on. A BPVerse build overrides it.
struct FPackageDialect
{
	static constexpr bool bUsesPackedSerializer = true;

	VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;
};
NESS_REFLECT_STRUCT(, FPackageDialect, void, Dialect);

// One package of a project, without its source text. Each part is behind its own handle, as each changes for its own reason.
struct FProjectPackage
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FPackageSettings> Settings;

	TQueryHandle<FPackageFiles> Files;

	TQueryHandle<FPackageDialect> Dialect;
};
NESS_REFLECT_STRUCT(, FProjectPackage, void, Settings, Files, Dialect);

struct FProjectLayout
{
	static constexpr bool bUsesPackedSerializer = true;

	// The packages to build, in the order of the project file
	TOffsetArray<FProjectPackage> Packages;

	// What reading the project file reported
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FProjectLayout, void, Packages, Glitches);

// One module of a package
struct FModuleLayout
{
	static constexpr bool bUsesPackedSerializer = true;

	// Empty for the root module
	FOffsetString Name;

	// The module's .vmodule file, or its directory with a slash at the end
	FOffsetString FilePath;

	// In member order
	TOffsetArray<FOffsetString> SnippetPaths;

	// In member order. A module's snippets come before its submodules.
	TOffsetArray<TQueryHandle<FModuleLayout>> Submodules;
};
NESS_REFLECT_STRUCT(, FModuleLayout, void, Name, FilePath, SnippetPaths, Submodules);

// The module tree of a package
struct FPackageModules
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FModuleLayout> RootModule;

	// The package's digest file, which is in no module. Empty if it has none.
	FOffsetString DigestPath;

	// What making the tree reported
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FPackageModules, void, RootModule, DigestPath, Glitches);

// The packages of the project file at ProjectPath
void ProjectLayoutQuery(IQueryContext& Context, TOutputHandle<FProjectLayout> OutHandle, uLang::CUTF8String ProjectPath);

// The files of a package under the absolute DirPath. None if the directory cannot be enumerated.
void PackageFilesQuery(IQueryContext& Context, TOutputHandle<FPackageFiles> OutHandle, uLang::CUTF8String DirPath);

// The legacy description of a package
VerseLegacy::SPackageDesc MakePackageDesc(const FPackageSettings& Settings, const FPackageFiles& Files);

// The modules of a package and the snippets in each, in the order the toolchain compiles them.
// Each module is behind its own handle, so that a change to one module is not a change to the others.
// UploadedAtFNVersion is the build's, which a package's own overrides.
void PackageModulesQuery(IQueryContext& Context, TOutputHandle<FPackageModules> OutHandle, TQueryHandle<FPackageSettings> Settings, TQueryHandle<FPackageFiles> Files, uint32 UploadedAtFNVersion);
