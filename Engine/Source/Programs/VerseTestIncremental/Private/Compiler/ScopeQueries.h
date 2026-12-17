// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DesugarQueries.h"
#include "Compiler/ModuleQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As CScope::EKind of the legacy compiler: the kinds there are so far
enum class EScopeKind : uint8
{
	Program,
	ModulePart,
	Snippet,
	Function,

	// A class, a struct or an interface: one CClass
	Class,

	Enumeration,
	Union,

	// The root of the modules of the packages of a compat constraint role: as CCompatConstraintRoot
	CompatConstraintRoot,
};
NESS_REFLECT_ENUM(, EScopeKind, Program, ModulePart, Snippet, Function, Class, Enumeration, Union, CompatConstraintRoot);

struct FDefinition;

// The modules the program uses, so that each scope sees their members
struct FRootUsing
{
	static constexpr bool bUsesPackedSerializer = true;

	// Verse paths
	TOffsetArray<FOffsetString> ModulePaths;
};
NESS_REFLECT_STRUCT(, FRootUsing, void, ModulePaths);

// The modules a scope uses, as CScope::_UsingScopes of the legacy compiler
struct FUsingScopes
{
	static constexpr bool bUsesPackedSerializer = true;

	// In the order of the scope's `using`s, each module once
	TOffsetArray<TQueryHandle<FModuleParts>> Modules;

	// A `using` of the scope is not handled, so that no lookup that comes through the scope is
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FUsingScopes, void, Modules, bNotHandled);

// What a lookup reads of a scope, as CScope of the legacy compiler. Its handle is the scope's identity. It has no definitions.
struct FScope
{
	static constexpr bool bUsesPackedSerializer = true;

	EScopeKind Kind = EScopeKind::Program;

	// Of the program and of a compat constraint root: the project, whose first modules of each Verse path are its names
	TQueryHandle<FDesugaredProject> Project;

	// Of a compat constraint root: its role. Source of the program.
	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	// As _Parent: the scope a lookup goes on to. Null of the program and of a compat constraint root.
	TQueryHandle<FScope> Parent;

	// As GetPackage finds it. Null of the program and of a compat constraint root.
	TQueryHandle<FDesugaredPackage> Package;

	// Of a part: its module, which all packages of the program share. It is the part's logical scope (CModulePart::AsLogicalScopeNullable).
	TQueryHandle<FModuleParts> Module;

	// Of the part of a `module{..}` definition: the definition, as CModulePart::GetAstNode
	SAstNodeRef Definition;

	// Of a function: its definition. The function is its own logical scope: its parameters and type variables.
	TQueryHandle<FDefinition> Function;

	// Of a class, an enumeration or a union: its definition, of the class of a parametric type the function's. Its own logical scope.
	TQueryHandle<FDefinition> Type;

	// Of a snippet: the snippet, whose top-level members are the scope's
	TQueryHandle<FDesugaredSnippet> Snippet;

	// As _UsingScopes: of the program, a compat constraint root, a snippet and the part of a `module{..}`, else null.
	// ScopeQuery does not open it.
	TQueryHandle<FUsingScopes> UsingScopes;
};
NESS_REFLECT_STRUCT(, FScope, void, Kind, Project, Root, Parent, Package, Module, Definition, Function, Type, Snippet, UsingScopes);

// What identifies a scope. Made by the function of the scope's kind alone, so that a scope has one key.
struct FScopeKey
{
	static constexpr bool bUsesPackedSerializer = true;

	EScopeKind Kind = EScopeKind::Program;

	TQueryHandle<FDesugaredProject> Project;

	// Of a compat constraint root: its role
	VerseLegacy::EPackageRole Root = VerseLegacy::EPackageRole::Source;

	// Of a part, and of a snippet for the part of the directory it is in: the package, and the Verse path of the module
	TQueryHandle<FDesugaredPackage> Package;
	FOffsetString ModulePath;

	// Of a snippet
	TQueryHandle<FDesugaredSnippet> Snippet;

	// Of the part of a `module{..}` definition, which has nothing else: the definition and the scope it is written in
	SAstNodeRef Definition;
	TQueryHandle<FScope> Parent;

	// Of a function, which has nothing else: its definition, which has the scope it is written in
	TQueryHandle<FDefinition> Function;

	// Of a class, an enumeration or a union, which has nothing else: its definition, of the class of a parametric type the function's
	TQueryHandle<FDefinition> Type;

	// Of a scope as a place in it sees it, which has nothing else: the scope, and the member of it that the place is or is in
	TQueryHandle<FScope> Scope;
	SAstNodeRef Place;
};
NESS_REFLECT_STRUCT(, FScopeKey, void, Kind, Project, Root, Package, ModulePath, Snippet, Definition, Parent, Function, Type, Scope, Place);

// The program: as CSemanticProgram
FScopeKey MakeProgramScopeKey(const TQueryHandle<FDesugaredProject>& Project);

// The compat constraint root of Role: as CCompatConstraintRoot. A lookup that comes to it goes on to the program's names.
FScopeKey MakeCompatConstraintRootScopeKey(const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Role);

// As GetRootScope of the legacy compiler: the program, or the compat constraint root of the root role Root
FScopeKey MakeRootScopeKey(const TQueryHandle<FDesugaredProject>& Project, VerseLegacy::EPackageRole Root);

// The part Package gives the module at ModulePath, a module on its Verse path or a directory module of it: as CModulePart
FScopeKey MakeModulePartScopeKey(const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& ModulePath);

// Snippet, a snippet of the directory that Package gives the module at ModulePath: as CSnippet. Its parent is that part.
FScopeKey MakeSnippetScopeKey(const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDesugaredPackage>& Package, const uLang::CUTF8String& ModulePath, const TQueryHandle<FDesugaredSnippet>& Snippet);

// The part that Definition, a `module{..}` definition written in the scope Parent, gives the module it names: as the CModulePart
// AnalyzeMacroCall_Module makes. Parent is a snippet or another such part.
FScopeKey MakeModuleDefinitionScopeKey(const SAstNodeRef& Definition, const TQueryHandle<FScope>& Parent);

// The scope of the signature of Function, a function definition or the function of a `type{..}`: as CFunction.
// Its parent is the scope the function is written in.
FScopeKey MakeFunctionScopeKey(const TQueryHandle<FDefinition>& Function);

// The scope of the class, struct or interface Definition defines: as CClass. Its parent is the scope the definition is written
// in. Of the class of a parametric type, `c(t:type) := class{}`, Definition is the function's, and the parent the function's scope.
FScopeKey MakeClassScopeKey(const TQueryHandle<FDefinition>& Definition);

// The scope of the enumeration Definition defines: as CEnumeration. Its parent is the scope the definition is written in.
FScopeKey MakeEnumerationScopeKey(const TQueryHandle<FDefinition>& Definition);

// The scope of the union Definition defines: as CUnion. Its parent is the scope the definition is written in.
FScopeKey MakeUnionScopeKey(const TQueryHandle<FDefinition>& Definition);

// Scope, a snippet or the part of a `module{..}` definition, as the operand of a `using` or of a named `scoped{..}` sees it:
// with the `using`s written before Place alone, in a scope around it that is seen from Place in the same way. Place is the
// member of Scope that is the `using` or the definition. As the scopes are when the legacy compiler resolves such an operand:
// each `using` adds its module after its own operand is resolved, in the order of the source (LSA:7790-7855).
// Every other lookup is from Scope itself, which has every `using`.
FScopeKey MakeScopeSeenFromKey(const TQueryHandle<FScope>& Scope, const SAstNodeRef& Place);

// The scope of Key. Its content changes only when what a lookup reads of that one scope does.
void ScopeQuery(IQueryContext& Context, TOutputHandle<FScope> OutHandle, FScopeKey Key);

// The modules the scope of Key uses: of the program and of a compat constraint root the Verse module, of a snippet or the part of a `module{..}` definition
// what UsingQuery says of each `using` among its members, and for a scope seen from a place of those before the place.
void UsingScopesQuery(IQueryContext& Context, TOutputHandle<FUsingScopes> OutHandle, FScopeKey Key);

// As CScope::AsLogicalScopeNullable is not null: the program, a compat constraint root, a part for its module, a function, a
// class, an enumeration and a union
bool IsLogicalScope(const FScope& Scope);

// The program or a compat constraint root: a scope with no parent, whose names are the first modules of Verse paths
bool IsRootScope(const FScope& Scope);

// As CScope::IsModuleOrSnippet: where a module or a type can be defined
bool IsModuleOrSnippet(const FScope& Scope);

// As CScope::GetLogicalScope: the first scope from Scope outwards that is a logical scope. Opens the scopes on the way.
TQueryHandle<FScope> GetLogicalScope(const TQueryHandle<FScope>& Scope);

// As CScope::GetProgram: the project of the program Scope is in. Opens the scopes on the way.
TQueryHandle<FDesugaredProject> GetProject(const TQueryHandle<FScope>& Scope);


// As GetRootScope of the legacy compiler for a name written in Scope: the root its package's modules are under
VerseLegacy::EPackageRole GetRootRole(const FScope& Scope);

// As _Context._Package->_UploadedAtFNVersion of the legacy compiler, for what is analyzed in Scope
uint32 GetUploadedAtFNVersion(const FScope& Scope);
