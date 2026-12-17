// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/ContainerAllocationPolicies.h"
#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;

enum class EDefinitionAccessLevelKind : uint8
{
	// A form that is not analyzed yet, or one that is an error. Nothing is reported for either.
	NotHandled,

	HasLevel,
};
NESS_REFLECT_ENUM(, EDefinitionAccessLevelKind, NotHandled, HasLevel);

// Who can access a definition
struct FDefinitionAccessLevel
{
	static constexpr bool bUsesPackedSerializer = true;

	EDefinitionAccessLevelKind Kind = EDefinitionAccessLevelKind::NotHandled;

	// As CDefinition::DerivedAccessLevel of the legacy compiler
	EAccessLevel Level = EAccessLevel::Internal;

	// An attribute of the definition says the level. If not, it is the default of the scope the definition is in.
	bool bStated = false;

	/** Modules a scoped level allows, each once, in the order written */
	TOffsetArray<TQueryHandle<FModuleParts>> Scopes;

	// As SAccessLevel::_UnresolvedScopePaths: paths of a scoped level that name no module of the program, each once, as written
	TOffsetArray<FOffsetString> UnresolvedScopePaths;
};
NESS_REFLECT_STRUCT(, FDefinitionAccessLevel, void, Kind, Level, bStated, Scopes, UnresolvedScopePaths);

// As SAccessLevel::AsCode (LegacyAccessLevel.cpp:11-36): the level as a message has it, a scoped level with its modules
uLang::CUTF8String GetLevelCode(const FDefinitionAccessLevel& Level);

// As CScopedAccessLevelDefinition::AsCodeRecursive (LegacyScopedAccessLevelType.cpp:51-69): `scoped{..}` with its modules
uLang::CUTF8String GetScopedLevelCode(TConstArrayView<TQueryHandle<FModuleParts>> Scopes, TConstArrayView<FOffsetString> UnresolvedScopePaths);

// The access level of Definition, a definition a lookup in Project gives: a member of a snippet or of the body of a `module{..}`,
// a member of a class, struct or interface, an enumerator, a parameter or type variable of a function, a built-in definition,
// or a module.
// An attribute that says a level is a built-in access level, `scoped{..}` with module paths or submodule names, or a definition
// of a scoped level. A path of `scoped{..}` that names no module is kept as written, which is no error: the module may be of
// a package the program does not have.
// A member of a class that overrides one has the level of the first definition of its chain (GetAccessibilityRoot), and is
// stated where its own attributes say a level.
// Not handled where an attribute is none of these and may say one, and where what the member overrides is not handled.
// Its glitch list has what GetAccessLevelFromAttributes and ResolveScopedModulePaths of the legacy compiler report of the
// definition's own attributes. The name of a built-in access class is that class, with no lookup.
void DefinitionAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

struct FScopedAccessLevelDefinition
{
	static constexpr bool bUsesPackedSerializer = true;

	/** Modules it allows, each once, in the order written */
	TOffsetArray<TQueryHandle<FModuleParts>> Scopes;

	// As _UnresolvedScopePaths of the legacy compiler: paths that name no module of the program, each once, as written
	TOffsetArray<FOffsetString> UnresolvedScopePaths;

	// The value of the definition is `scoped{..}` and its modules are not handled
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FScopedAccessLevelDefinition, void, Scopes, UnresolvedScopePaths, bNotHandled);

// The modules of Definition, a definition of Project whose value is `scoped{..}`, as `z_scope := scoped{..}`, or a function
// whose body is one, as `F():void = scoped{..}`: the class of the function is then that level.
// No modules and no paths if not handled, which it then says, or for any other definition. A handled `scoped{..}` has at least one of the two:
// a name in it that is no module is an error, also where the legacy compiler has a level with neither (GetScopedModule).
// Its glitch list has the errors of the macro and of its entries.
void ScopedAccessLevelDefinitionQuery(IQueryContext& Context, TOutputHandle<FScopedAccessLevelDefinition> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// Whether Declaration is a definition of a scoped level, as `z_scope := scoped{..}`: as CScopedAccessLevelDefinition.
// A query that calls it registers with AddAccessLevelAnalysis and AddTypeDeclarationWords.
bool IsScopedLevelDefinition(IQueryContext& Context, const FDefinition& Declaration);

// The built-in access class Expression names by itself: the name of one, with no qualifier and no context, or a macro of that
// name. The compiler says what these names mean, so one is not looked up: a definition of the source that has the name is an
// error of its own. Null if Expression names none.
const TQueryHandle<FBuiltInDefinition>* FindAccessSpecifierClass(const FBuiltInTable& Table, const VerseInc::CExpressionBase& Expression);

// Whether the class FindAccessSpecifierClass says Expression is, is also what its name means where it is used: looked up from
// Scope with LookupNameFunction, the name is that one definition. It is not where the source has a definition of the name in
// reach, where the class is not in reach, as `available` with no `using` of its module, and of `scoped`, which is the macro.
// What reports on the attribute asks this too: the legacy compiler analyzes the name as any use (LSA:11016-11067).
// A query that calls it registers with AddIdentifierLookup.
bool MeansAccessSpecifierClass(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Expression, FLookupNameFunction LookupNameFunction);

// As AnalyzeAttributes (LSA:10890-10941): where the names of an attribute of a definition analyzed in Scope are looked up from
TQueryHandle<FScope> GetAttributeScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope);

namespace VerseInc
{
class CExprIdentifierUnresolved;
class CExprMacroCall;
class CExpressionBase;
struct SAttribute;
}
struct FGlitchList;

// The attributes of a definition that DefinitionAccessLevelQuery reads
struct FAccessAttributes
{
	// The name's, then the definition's: those SeparateAccessAttributes takes
	TArray<const VerseInc::SAttribute*> Attributes;

	// Data: its other attributes, those not known to be access attributes among them. Their names are looked up from the
	// same scope the same way.
	TArray<const VerseInc::SAttribute*> OtherAttributes;

	// Where their names are looked up from, as AnalyzeAttributes: of a member of a class the scope the class is in
	TQueryHandle<FScope> Scope;

	// How their names are looked up: as any use for data, and with no access filter for any other kind
	FLookupNameFunction LookupNameFunction = nullptr;

	// Whether an attribute is one of them is not handled: there may be more
	bool bNotHandled = false;

	// Those attributes
	TArray<const VerseInc::SAttribute*> NotHandledAttributes;

	// The nodes whose attributes were read: the name, and the definition. Null where none are read.
	const VerseInc::CExpressionBase* Name = nullptr;
	const VerseInc::CExpressionBase* Definition = nullptr;
};

// The access attributes of Definition, a member of the source. None of a parameter or type variable, whose attributes are
// never analyzed, of an enumerator, whose level no attribute sets, and of a `module{..}` definition that is not the first
// explicit one of its module. With bNoLookup an attribute that is one only by a lookup is not handled.
// A query that calls it registers with AddAccessLevelAnalysis and AddIdentifierLookup.
FAccessAttributes GetAccessAttributes(IQueryContext& Context, const TQueryHandle<FDefinition>& Definition, bool bNoLookup = false);
void AddAccessLevelAnalysis(FQueryRegistration& Registration);

// Whether Identifier is a name AnalyzeIdentifier of the legacy compiler takes before any lookup (LSA:14556-14775), in a
// package of whatever version: a built-in macro, `true`, `false`, `Self`, `super` and `local`, with no context. A query that
// calls it registers with AddAccessLevelAnalysis.
bool IsNameTakenBeforeLookup(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& Identifier);

// Whether Identifier is the name of an operator that no use may have, which AnalyzeIdentifier of the legacy compiler
// reports before anything else (LSA:14442-14450). A query that calls it registers with AddAccessLevelAnalysis.
bool IsReservedOperatorName(IQueryContext& Context, const VerseInc::CExprIdentifierUnresolved& Identifier);

// Reports to Glitches each entry of MacroCall, a `scoped{..}`, that is a name nothing is found of, as AnalyzeIdentifier of
// the legacy compiler (LSA:14959-15019). Scope and LookupNameFunction: where and how the macro's place looks a name up. The
// message reads the modules of the program, so no query a lookup waits for calls it. False if a report is not handled. A
// query that calls it registers as for ReportUnknownName.
[[nodiscard]] bool ReportUnknownScopedModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction,
	const VerseInc::CExprMacroCall& MacroCall, FGlitchList& Glitches);

// ReportUnknownScopedModules of the macro of Declaration, a definition of a scoped level, looked up as
// ScopedAccessLevelDefinitionQuery looks its entries up
[[nodiscard]] bool ReportUnknownScopedLevelModules(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FDefinition& Declaration, FGlitchList& Glitches);

// An entry of a `scoped{..}` that is a name of one definition
struct FScopedModuleName
{
	const VerseInc::CExprIdentifierUnresolved* Identifier = nullptr;
	TQueryHandle<FDefinition> Definition;
};

// The entries of MacroCall, a `scoped{..}`, that are names of one definition, a module or not. Scope and
// LookupNameFunction: where and how the macro's place looks a name up. A query that calls it registers as for
// ReportUnknownName.
void GetScopedModuleNames(IQueryContext& Context, const TQueryHandle<FScope>& Scope, FLookupNameFunction LookupNameFunction, const VerseInc::CExprMacroCall& MacroCall,
	TArray<FScopedModuleName>& OutNames);

// The macro of Declaration, a definition of a scoped level, and the scope its entries are looked up in, as
// ScopedAccessLevelDefinitionQuery looks them up with LookupNameWithNoAccessFilter. Null: it has no macro.
const VerseInc::CExprMacroCall* GetScopedLevelMacroCall(IQueryContext& Context, const FDefinition& Declaration, TQueryHandle<FScope>& OutScope);

// Of Definition, a `module{..}` definition after the first explicit one of its module: the level the access attributes of
// its name say is the one the module has of that first definition, or neither says one. If not, reports on both.
// False if not handled.
bool RequireModuleLevelOfFirstDefinition(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FGlitchList& Glitches);

// Whether DefinitionAccessLevelQuery looks no name up for Definition and for each definition it is in: each has the default of
// its scope, or what specifiers that are names of built-in access classes say. False where a level takes a lookup, as
// `scoped{..}` and a level of the source do, or is not handled. IsAccessibleFrom of such a definition reads no `using`.
// A query that calls it registers with AddAccessLevelAnalysis and AddIdentifierLookup.
bool HasAccessLevelWithNoLookup(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition);

// One attribute of a definition, as SAttribute of the legacy compiler once AnalyzeAttributes has analyzed it
struct FDefinitionAttribute
{
	static constexpr bool bUsesPackedSerializer = true;

	// The attribute's expression, in the definition's top-level member
	VerseInc::SAstNodeId Node;

	// As _Type
	VerseInc::SAttribute::EType Type = VerseInc::SAttribute::EType::Specifier;

	// It is a name that was looked up, and what the lookup gave: what the identifier dump prints of it
	bool bName = false;
	EIdentifierLookupKind LookupKind = EIdentifierLookupKind::Scope;
	FResolvedIdentifier Resolved;

	// The class it is, as IsAttributeClassImpl tells it. Null of `scoped{..}` and where bNotHandled.
	TQueryHandle<FDefinition> Class;

	// Named through a type alias, as CExprIdentifierTypeAlias: a reader by name sees none (IsIdentifierHack)
	bool bAlias = false;

	// `scoped{..}`, with its modules as written
	bool bScoped = false;
	TOffsetArray<TQueryHandle<FModuleParts>> Scopes;

	// Of `scoped{..}`: its paths that name no module of the program, each once, as written
	TOffsetArray<FOffsetString> UnresolvedScopePaths;

	// Which class it is is not handled, or it is none
	bool bNotHandled = false;

	// Of a call that is not handled, `@f(..)`: the class the one function `f` names returns, as its definition says. Null if not known.
	TQueryHandle<FDefinition> CalleeReturnClass;
};
NESS_REFLECT_STRUCT(, FDefinitionAttribute, void, Node, Type, bName, LookupKind, Resolved, Class, bAlias, bScoped, Scopes, UnresolvedScopePaths, bNotHandled, CalleeReturnClass);

// Attribute, an attribute of what is no definition, as a `using`, as AnalyzeAttributes of the legacy compiler analyzes it:
// written under Root, with its names looked up from Scope as any use. Glitches: what a `scoped{..}` reports.
// A query that calls it registers with AddAttributeAnalysis and AddIdentifierLookup.
FDefinitionAttribute AnalyzeUseAttribute(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const SAstNodeRef& Root, const TQueryHandle<FScope>& Scope,
	const VerseInc::SAttribute& Attribute, FGlitchList& Glitches);

// Registers a query that analyzes attributes itself or checks those DefinitionAttributesQuery has. It adds AddAccessLevelAnalysis.
void AddAttributeAnalysis(FQueryRegistration& Registration);

// As IsAttributeClassImpl of the legacy compiler with EFindAttributeMode::Exact: the class the attribute is, is Class
bool IsAttributeClass(const FDefinitionAttribute& Attribute, const TQueryHandle<FBuiltInDefinition>& Class);

// The attributes of a definition, each with the class it is
struct FDefinitionAttributes
{
	static constexpr bool bUsesPackedSerializer = true;

	// As CDefinition::GetAttributes: those of the name, then those of the definition
	TOffsetArray<FDefinitionAttribute> Attributes;

	// As _EffectAttributable of a class, struct, interface, enumeration or union: those of the macro's name
	TOffsetArray<FDefinitionAttribute> MacroAttributes;

	// Those of the `var` of a data definition
	TOffsetArray<FDefinitionAttribute> VarAttributes;

	// Of the function of a parametric type: its first `native` and `predicts_compatible`, which its class gets. Attributes has no `native`.
	TOffsetArray<FDefinitionAttribute> MovedAttributes;

	// A definition of a form whose attributes no query reads: the lists are empty
	bool bNotHandled = false;
};
NESS_REFLECT_STRUCT(, FDefinitionAttributes, void, Attributes, MacroAttributes, VarAttributes, MovedAttributes, bNotHandled);

// The attributes of Definition, a member of the source of Project, as AnalyzeAttributes of the legacy compiler leaves them:
// which class each is. A name is looked up from the scope the definition is in, of a member of a class from the scope the
// class is in: an access attribute as DefinitionAccessLevelQuery looks it up, any other as any use. The class is the class the
// name means, or the class a type alias it means names. None of a parameter, a type variable or a variant of a union, whose
// attributes are never analyzed, and of a `module{..}` definition that is not the first explicit one of its module.
// Not handled: an attribute that is a call or an archetype, as `@f(..)` and `@c{..}`, but `available{..}`.
// It does not ask the access level of Definition, and DefinitionAccessLevelQuery does not ask it.
// Its glitch list has the errors of a `scoped{..}` among the attributes whose level no other query reads: of an
// enumerator, of the macro's name and of the `var`.
void DefinitionAttributesQuery(IQueryContext& Context, TOutputHandle<FDefinitionAttributes> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// The level the attributes of Attributes that are access levels by their class say, as GetAccessLevelFromAttributes of the
// legacy compiler of analyzed attributes. Scope is the scope the definition is in. bClassConstructor: of the macro of a
// class, where `protected` says who can construct it. Not stated where none says a level: the caller knows the default.
// With Glitches and ErrorNode, what GetAccessLevelFromAttributes reports is added to Glitches, on ErrorNode.
// A query that calls it registers with AddAccessLevelAnalysis and AddTypeDeclarationWords.
FDefinitionAccessLevel GetAttributesAccessLevel(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, TConstArrayView<FDefinitionAttribute> Attributes, const FScope& Scope,
	bool bClassConstructor, FGlitchList* Glitches = nullptr, const VerseInc::CExpressionBase* ErrorNode = nullptr);

// Who can write Definition, a `var` data definition of the source of Project, of a module or a member of a class, struct or
// interface: as CDataDefinition::DerivedVarAccessLevel of the legacy compiler. Stated where an attribute of the `var` says a
// level, as `var<private>`; with none it is `public`.
// A `var` that overrides one has the level of the first definition of its chain (GetAccessibilityRoot), and is stated where
// its own `var` says a level.
// Not handled: data that is no `var`, an attribute of the `var` that is not handled, and a member where what it overrides
// is not handled or the first definition of its chain is no `var`.
// Its glitch list has what GetAccessLevelFromAttributes of the legacy compiler reports of the attributes of the `var`.
void DefinitionVarAccessLevelQuery(IQueryContext& Context, TOutputHandle<FDefinitionAccessLevel> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition);

// Whether a definition can be used from a scope
enum class EAccessible : uint8
{
	No,
	Yes,

	// The level is not handled, or is one a `scoped{..}` may grant outside the definition's module
	NotHandled,
};

// Whether Definition, a definition of Project, is accessible from Scope: by its access level, and by that of each definition it
// is in. As CDefinition::IsAccessibleFrom and CScope::CanAccess of the legacy compiler: of a member of a class that overrides
// one, the first definition of its chain is what is tested (GetAccessibilityRoot): by the override candidates, which read no
// type of a member, and by the links from a member whose candidate needs types. A definition another one is in is tested by
// the candidates alone, and is not handled where its candidate needs types.
// OutNotHandled: where it is not handled, why (EAccessNotHandled, LookupQueries.h).
// A query that calls it registers with AddAccessibility.
EAccessible IsAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope,
	EAccessNotHandled* OutNotHandled = nullptr);

// As IsAccessibleFrom with no override link read, for what a link is made from: not handled where a candidate of the chain
// needs types.
EAccessible IsAccessibleFromWithNoLink(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope);

// Whether Definition, a `var` data definition of Project, can be written from Scope: as CDataDefinition::IsVarWritableFrom
// of the legacy compiler, by the level of DefinitionVarAccessLevelQuery. A query that calls it registers with AddAccessibility.
EAccessible IsVarWritableFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const TQueryHandle<FScope>& Scope);

// Whether the constructor of Class, a class or interface of the source of Project or the function of a parametric type, can
// be used from Scope: as CClass::IsConstructorAccessibleFrom of the legacy compiler, by the level ClassSpecifiersQuery has
// of the constructor. The class is its own scope, and the class of a parametric type is in its function.
// Instance: of a parametric type the instance that is asked, as a super type has it (FSuperType::PositiveType), else null.
// A protected constructor of an instance can be used from a class that has the instance among its own super types.
// Not handled: a level that is not; a protected constructor of an instance from the class of the parametric type itself,
// and from a class that inherits from the parametric type and has not that instance among its own super types.
// A query that calls it registers with AddAccessibility and AddTypeRelations.
EAccessible IsConstructorAccessibleFrom(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, const TQueryHandle<FType>& Instance,
	const TQueryHandle<FScope>& Scope);

// As CScope::CanAccessEpicInternal of the legacy compiler: Scope is of a package whose Verse scope is InternalUser, or of a
// module Epic authors. A query that calls it registers with AddAccessibility.
bool CanAccessEpicInternal(IQueryContext& Context, const TQueryHandle<FScope>& Scope);

// As CScope::CanAccessEpicInternal of the root module of Package. A query that calls it registers with AddAccessibility.
bool CanRootModuleAccessEpicInternal(IQueryContext& Context, const TQueryHandle<FDesugaredPackage>& Package);

// As CScope::IsAuthoredByEpic of the legacy compiler: Scope is of a module Epic authors, by its Verse path. A query that
// calls it registers with AddAccessibility.
bool IsAuthoredByEpic(IQueryContext& Context, const TQueryHandle<FScope>& Scope);
void AddAccessibility(FQueryRegistration& Registration);

// One scope of an FAccessibilityScope: a module, or the scope a `private` level constrains in, a class, a function or a
// snippet. One of the two is set.
struct FAccessibilityScopeEntry
{
	TQueryHandle<FModuleParts> Module;
	TQueryHandle<FScope> Scope;

	bool operator==(const FAccessibilityScopeEntry& Other) const
	{
		return Module == Other.Module && Scope == Other.Scope;
	}
};

// Where a definition can be accessed from, as SAccessibilityScope of the legacy compiler. No output of a query has one.
struct FAccessibilityScope
{
	enum class EKind : uint8
	{
		Universal,
		EpicInternal,
		Scope,
	};

	EKind Kind = EKind::Universal;

	// As _Scopes
	TArray<FAccessibilityScopeEntry, TInlineAllocator<4>> Scopes;

	// As _SuperType: the class or the module a `protected` level constrains in. Null if there is none.
	TQueryHandle<FType> SuperType;

	// As IsVisibleInDigest of a digest scope that is not internal
	bool IsVisibleInDigest(bool bEpicInternal) const
	{
		return Kind == EKind::Universal || (Kind == EKind::EpicInternal && bEpicInternal);
	}
};

// As GetAccessibilityScope of the legacy compiler: by InitialAccessLevel in EnclosingScope first, then by the access level of
// Definition and of each definition it is in (GetAccessibilityRoot). EnclosingScope is as Definition._EnclosingScope, the
// function's of the class of a parametric type. False where it is not handled.
// A query that calls it registers with AddAccessibility.
bool GetAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const FDefinitionAccessLevel& InitialAccessLevel,
	const TQueryHandle<FScope>& EnclosingScope, FAccessibilityScope& OutScope);

// With a public initial level, which constrains nothing
bool GetAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, FAccessibilityScope& OutScope);

// As GetConstructorAccessibilityScope of the legacy compiler: who can construct Class, a class, struct or interface of Project
// or the function of a parametric type. GetAccessibilityScope of it, with the level ClassSpecifiersQuery has of its
// constructor as the initial one, in the scope the class is written in.
bool GetConstructorAccessibilityScope(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Class, FAccessibilityScope& OutScope);

// As SAccessibilityScope::IsSubsetOf: whether every place Scope gives access from is one Other does. NotHandled where the
// relation of the two classes of `protected` definitions is not.
// A query that calls it registers with AddAccessibility and AddTypeRelations.
EAccessible IsSubsetOf(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FAccessibilityScope& Scope, const FAccessibilityScope& Other, uint32 UploadedAtFNVersion);

// As SAccessibilityScope::Describe: "from subpaths of /p, /q". False where the code of the class of a `protected` definition
// is not handled.
bool DescribeAccessibilityScope(IQueryContext& Context, const FAccessibilityScope& Scope, uLang::CUTF8String& OutText);

struct FPackageGlitches
{
	static constexpr bool bUsesPackedSerializer = true;

	// Each with no place, where the legacy compiler reports them on the package, or the place of a directory
	TOffsetArray<FGlitchRecord> Glitches;
};
NESS_REFLECT_STRUCT(, FPackageGlitches, void, Glitches);

// The glitches the legacy compiler reports on Package of Project where it scopes the package's root module: a scope of its
// settings that is no Verse path or names no module, and scopes that differ from those of a package with the same root module
// (ApplyRootModuleScopes, ValidateRootModuleAccessConflict), and what the definitions under the compat constraint roots
// report of a module of the package that no `module{..}` definition gives a part (CompatConstraintValidationQuery), and what
// the conflict check reports of a module whose first directory is the package's (DefinitionConflictsQuery)
void PackageGlitchesQuery(IQueryContext& Context, TOutputHandle<FPackageGlitches> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDesugaredPackage> Package);
