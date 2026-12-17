// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FDefinition;

// What one package gives a module: a directory, a segment of its Verse path, or a `module{..}` definition. As CModulePart.
struct FModulePart
{
	static constexpr bool bUsesPackedSerializer = true;

	// Null for the part of the legacy compiler's own package, which no source has (`$BuiltIn` of PopulateCoreAPI)
	TQueryHandle<FDesugaredPackage> Package;

	// The directory, or the root of a package with its digest. Null for every other part: built-in, Verse path, `module{..}`.
	TQueryHandle<FDesugaredModule> Module;

	// The `module{..}` definition that makes the part, null for every other part
	TQueryHandle<FDefinition> Definition;

	// As CModulePart::_bExplicitDefinition: built-in, or a `module{..}` with an attribute or in a package of explicit modules
	bool bExplicitDefinition = false;
};
NESS_REFLECT_STRUCT(, FModulePart, void, Package, Module, Definition, bExplicitDefinition);

// A module of the program: every package directory with its Verse path, every module a package's Verse path implies, the
// modules of the built-in definitions, and what `module{..}` definitions name
struct FModuleParts
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FDesugaredProject> Project;

	// The root the module is under, as GetRootScope: Source of the program, else the compat constraint root of the role
	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	// Verse path, as "/Verse.org/Verse"
	FOffsetString Path;

	// As CModule::_Parts, in the order the legacy compiler makes them: the built-in part, the part of a Verse path or of a
	// directory of each package in compilation unit order, then the parts of `module{..}` definitions in the order it
	// analyzes them: package by package, and of one package the snippets of a module before those of the directories in it
	TOffsetArray<FModulePart> Parts;

	// Names of the next module of a Verse path and of directory modules in it, sorted. Not those of `module{..}` definitions.
	TOffsetArray<FOffsetString> Submodules;

	// False where the order of the parts of `module{..}` definitions is not known to be the legacy compiler's
	bool bDefinitionOrderKnown = true;
};
NESS_REFLECT_STRUCT(, FModuleParts, void, Project, Root, Path, Parts, Submodules, bDefinitionOrderKnown);

// Whether Part, a part of Module, is of a directory that is not its package's root: what AnalyzeFileModule makes
bool IsDirectoryPart(const FModuleParts& Module, const FModulePart& Part);

// As Module->GetAstNode() of a module that `module{..}` definitions give parts (LSA:5200-5204): the part of its first
// explicit definition, with none that of its last definition, and null with no definition. False, not handled, where the
// order of the definitions is not known.
bool GetModuleNodePart(const FModuleParts& Module, const FModulePart*& OutPart);

struct FProjectModules
{
	static constexpr bool bUsesPackedSerializer = true;

	// Sorted by root, then by path. Without the parts and the modules of `module{..}` definitions.
	TOffsetArray<FModuleParts> Modules;

	// The packages that have modules, in the order of the project's compilation units
	TOffsetArray<TQueryHandle<FDesugaredPackage>> Packages;
};
NESS_REFLECT_STRUCT(, FProjectModules, void, Modules, Packages);

// As GetRootScope of the legacy compiler (LSA:7435-7451): the root the modules of a package of Role are under. Source is the
// program, and a compat constraint role its compat constraint root.
VerseLegacy::EPackageRole GetRootRole(VerseLegacy::EPackageRole Role);
VerseLegacy::EPackageRole GetRootRole(const FDesugaredPackage& Package);


// Every module of Project that no snippet makes, as the legacy compiler makes them: the modules of the built-in definitions
// (PopulateCoreAPI), then those of each package under the root of its role (FindOrCreateModuleByPath, AnalyzeFileModule).
// Reads package settings and module trees, and no snippet.
void ProjectModulesQuery(IQueryContext& Context, TOutputHandle<FProjectModules> OutHandle, TQueryHandle<FDesugaredProject> Project);

// The module of Project at Path under Root, with no parts if there is none.
// Its handle is the module's identity: it changes only when what makes up that one module does.
// A `module{..}` definition of the module's name, in the module it is in (ModuleMemberQuery), gives it a part where
// AnalyzeMacroCall_Module of the legacy compiler makes one. No snippet is read but those that module has.
void ModulePartsQuery(IQueryContext& Context, TOutputHandle<FModuleParts> OutHandle, TQueryHandle<FDesugaredProject> Project, VerseLegacy::EPackageRole Root, uLang::CUTF8String Path);

// The names of the packages every other package depends on, as SBuildContext::_BuiltInPackageNames of the legacy compiler
struct FBuiltInPackageNames
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FOffsetString> Names;
};
NESS_REFLECT_STRUCT(, FBuiltInPackageNames, void, Names);

struct FPackageList
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<TQueryHandle<FDesugaredPackage>> Packages;
};
NESS_REFLECT_STRUCT(, FPackageList, void, Packages);

// The built-in packages of Project, in the order of their names: of each name the first package of the compilation units,
// as CAstProject::FindPackageByName of the legacy compiler finds it
void BuiltInPackagesQuery(IQueryContext& Context, TOutputHandle<FPackageList> OutHandle, TQueryHandle<FDesugaredProject> Project);

// What Package of Project depends on, as CAstPackage::_Dependencies of the legacy compiler: the packages of its dependency
// list, then, unless it is a built-in package, the built-in packages of the project that are not among them
// (AnalyzeCompilationUnit, LSA:4158-4168)
void PackageDependenciesQuery(IQueryContext& Context, TOutputHandle<FPackageList> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredPackage> Package);

// As TryAnalyzePath of the legacy compiler: the path starts with a `/` and has no empty segment
bool IsValidVersePath(const uLang::CUTF8String& Path);

// The path of the module that Path is a submodule of, empty if it is not one
uLang::CUTF8String GetParentModulePath(const uLang::CUTF8String& Path);

// The path of the module named Name in the module at ParentPath
uLang::CUTF8String GetSubmodulePath(const uLang::CUTF8String& ParentPath, const uLang::CUTF8String& Name);

// Whether the module of Package at Path, or one around it, has a submodule before one of its snippets, as a body of a test
// script can (FDesugaredModule::SubmodulePlaces). The legacy compiler comes to a module's snippets and submodules as written.
bool HasSubmoduleBeforeSnippet(const FDesugaredPackage& Package, const uLang::CUTF8String& Path);
