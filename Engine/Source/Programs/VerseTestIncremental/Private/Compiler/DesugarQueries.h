// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/Ast/AstName.h"
#include "Compiler/AstSerializer.h"
#include "Compiler/FilterQueries.h"
#include "Compiler/GlitchRecord.h"
#include "Compiler/ParseQueries.h"
#include "Compiler/ProjectQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/TextRange.h"
#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// The Ast of a top-level member of a snippet
struct FDesugaredMember
{
	VerseInc::SAstTree Ast;

	// The names the Ast's nodes refer to
	TQueryHandle<VerseInc::CAstNameList> Names;
};
NESS_REFLECT_STRUCT(, FDesugaredMember, void, Ast, Names);

// What desugaring a member reported. It is the metadata of the member's handle, which has none if nothing was reported.
struct FDesugarGlitches
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FDesugarGlitches, void, Glitches);

// The Ast of the top-level node Vst, which is not a comment and not a script snippet. Settings are those of the snippet's package.
void DesugarMemberQuery(IQueryContext& Context, TOutputHandle<FDesugaredMember> OutHandle, TQueryHandle<FParsedMember> Vst, FParseSettings Settings);

// A snippet's top-level members and what was reported while producing them
struct FDesugaredSnippet
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Path;

	// False if the Vst has errors
	bool bDesugared = false;

	// In the order of the snippet. One that is still in the snippet after an edit keeps its handle.
	TOffsetArray<TQueryHandle<FDesugaredMember>> Members;

	// Those of the Vst, then what desugaring a script snippet reported. Not those of the members.
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FDesugaredSnippet, void, Path, bDesugared, Members, Glitches);

// A node of a top-level member of a snippet. Null if Member is null.
struct SAstNodeRef
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDesugaredMember> Member;

	// 0 is the member itself
	VerseInc::SAstNodeId Id;

	// Opens Member
	const VerseInc::CExpressionBase* Get() const;
};
NESS_REFLECT_STRUCT(, SAstNodeRef, void, Member, Id);

// The ref of Node, a node under Ancestor
SAstNodeRef MakeAstNodeRef(const SAstNodeRef& Ancestor, const VerseInc::CExpressionBase& Node);

// The Ast of one snippet: the output of DesugarMemberQuery for each top-level node that is not a comment.
// Vst is the parse or filter output, and Settings are those of the snippet's package.
// A Vst with errors is not desugared. A script snippet is desugared here, and its members share a name list.
void DesugarSnippetQuery(IQueryContext& Context, TOutputHandle<FDesugaredSnippet> OutHandle, TQueryHandle<FParsedSnippet> Vst, FParseSettings Settings);

// A module of a package and what is in it. Its members are its snippets, then its submodules.
struct FDesugaredModule
{
	static constexpr bool bUsesPackedSerializer = true;

	// Empty for the root module of a package
	FOffsetString Name;

	// The module has a .vmodule file, which makes it public
	bool bLegacyPublic = false;

	TOffsetArray<TQueryHandle<FDesugaredSnippet>> Snippets;
	TOffsetArray<TQueryHandle<FDesugaredModule>> Submodules;

	// How many of the snippets are before each submodule in a body of a test script. Empty of a directory: all of them.
	TOffsetArray<int32> SubmodulePlaces;

	// Where the legacy compiler reports a glitch of the module: its .vmodule file, or its directory with a slash at the end.
	// In a body of a test script `Name.vmodule`, and the place of the macro that makes it, as a uLang::STextRange.
	FOffsetString FilePath;
	uint32 BeginRow = 0;
	uint32 BeginColumn = 0;
	uint32 EndRow = 0;
	uint32 EndColumn = 0;
};
NESS_REFLECT_STRUCT(, FDesugaredModule, void, Name, bLegacyPublic, Snippets, Submodules, SubmodulePlaces, FilePath, BeginRow, BeginColumn, EndRow, EndColumn);

// The module Layout describes.
// The settings are those of the module's package: its snippets are filtered if bFilter, as FilterSnippetQuery says.
void DesugarModuleQuery(IQueryContext& Context, TOutputHandle<FDesugaredModule> OutHandle, TQueryHandle<FModuleLayout> Layout, FParseSettings ParseSettings, bool bFilter, FVstFilterSettings FilterSettings);

// A package and what is in it. Its members are those of its root module.
struct FDesugaredPackage
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FPackageSettings> Settings;

	// The package's own, or BPVerse in a BPVerse build.
	TQueryHandle<FPackageDialect> Dialect;

	uint32 EffectiveVerseVersion = 0;

	// The package's own, or else the build's
	uint32 UploadedAtFNVersion = 0;

	// Of a package that is compiled from its digest, a module with the digest as its one snippet
	TQueryHandle<FDesugaredModule> RootModule;

	// Those of the module tree, then the desugarer's. Not those of the snippets.
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FDesugaredPackage, void, Settings, Dialect, EffectiveVerseVersion, UploadedAtFNVersion, RootModule, Glitches);

// Whether the package is compiled from its digest and not from its source files, as CToolchain::FillInVst decides
bool IsCompiledFromDigest(const FPackageSettings& Settings, const FPackageModules& Modules);

// The package of the three handles, which are those of one FProjectPackage.
// UploadedAtFNVersion is the build's. An external package that has a digest is compiled from it, as the toolchain does:
// the digest is the one snippet of its root module, as CToolchain::FillInVst gives it to the package's node.
void DesugarPackageQuery(IQueryContext& Context, TOutputHandle<FDesugaredPackage> OutHandle, TQueryHandle<FPackageSettings> Settings, TQueryHandle<FPackageFiles> Files, TQueryHandle<FPackageDialect> Dialect, uint32 UploadedAtFNVersion, FVstFilterSettings FilterSettings);

// A package of a compilation unit
struct FCompilationUnitPackage
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDesugaredPackage> Package;

	// The packages of the project it depends on, in the order of its dependency list
	TOffsetArray<TQueryHandle<FDesugaredPackage>> Dependencies;
};
NESS_REFLECT_STRUCT(, FCompilationUnitPackage, void, Package, Dependencies);

// Packages that are compiled together: one package, or several that depend on each other
struct FCompilationUnit
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FCompilationUnitPackage> Packages;
};
NESS_REFLECT_STRUCT(, FCompilationUnit, void, Packages);

// Sets the versions the snippets of a package with Settings are desugared with, as DesugarPackage of the legacy desugarer:
// the Verse version it states or the default, and the upload version it states or DefaultUploadedAtFNVersion.
void SetPackageVersions(FDesugaredPackage& Package, const VerseLegacy::CSourcePackage::SSettings& Settings, uint32 DefaultUploadedAtFNVersion);

// Sets the dependencies of each of Packages, as DesugarProject of the legacy desugarer resolves them: the first package of
// the name, those of EarlierPackages first, which are in units of their own. Returns, for each package, the indices in
// Packages of those it depends on. A name no package has is a glitch, at the package's place in Whences if given, unless the
// package is a constraint.
TArray<TArray<int32>> ResolvePackageDependencies(TArray<FCompilationUnitPackage>& Packages, TConstArrayView<TQueryHandle<FDesugaredPackage>> EarlierPackages,
	TConstArrayView<uLang::STextRange> Whences, TOffsetArray<FGlitchRecord>& OutGlitches);

// The compilation units of Packages, as DesugarProject of the legacy desugarer makes them: a unit comes after the units it
// depends on. Dependencies has, for each package, the indices in Packages of those it depends on. Packages of one unit that
// have different roles, or of which one allows native definitions, are glitches, at the place in Whences of the unit's first
// package if given.
TArray<TQueryHandle<FCompilationUnit>> MakeCompilationUnits(IQueryContext& Context, TArray<FCompilationUnitPackage>&& Packages, const TArray<TArray<int32>>& Dependencies,
	TConstArrayView<uLang::STextRange> Whences, TOffsetArray<FGlitchRecord>& OutGlitches);

struct FDesugaredProject
{
	static constexpr bool bUsesPackedSerializer = true;

	FOffsetString Name;

	// A unit comes after the units it depends on
	TOffsetArray<TQueryHandle<FCompilationUnit>> CompilationUnits;

	// Those of the project file, then the desugarer's. Not those of the packages.
	TOffsetArray<FGlitchRecord> Glitches;

	// As SBuildParams::_CurrentFNVersion: the release a use of a deprecated definition is tracked against
	uint32 CurrentFNVersion = VerseLegacy::VerseFN::UploadedAtFNVersion::Latest;

	// As SBuildParams::_MaxNumPersistentVars: how many persistent `var`s a package may have
	int32 MaxNumPersistentVars = 0;
};
NESS_REFLECT_STRUCT(, FDesugaredProject, void, Name, CompilationUnits, Glitches, CurrentFNVersion, MaxNumPersistentVars);

// The project of the project file at ProjectPath, with the settings of BuildSettingsQuery.
// If the build's dialect is BPVerse every package is BPVerse.
void DesugarProjectQuery(IQueryContext& Context, TOutputHandle<FDesugaredProject> OutHandle, uLang::CUTF8String ProjectPath);
