// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ScopeQueries.h"
#include "NessCtti.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

class FQueryRegistration;

enum class EModuleReferenceKind : uint8
{
	// No query says yet what is named, which is no answer that it is no module
	NotHandled,

	// No module: what the legacy compiler makes an error of
	Nothing,

	Module,
};
NESS_REFLECT_ENUM(, EModuleReferenceKind, NotHandled, Nothing, Module);

// The module that a `using`, a module alias or a path names
struct FModuleReference
{
	static constexpr bool bUsesPackedSerializer = true;

	EModuleReferenceKind Kind = EModuleReferenceKind::NotHandled;

	// Null unless the kind is Module
	TQueryHandle<FModuleParts> Module;
};
NESS_REFLECT_STRUCT(, FModuleReference, void, Kind, Module);

// The logical scope a path names
struct FPathReference
{
	// No query says yet what is named
	bool bNotHandled = false;

	// The definition of the module, class, enumeration or parametric type. Null if the path names none.
	TQueryHandle<FDefinition> Definition;

	// What Definition is: Module, Class, Enumeration, or Function for a parametric type
	EDefinitionKind DefinitionKind = EDefinitionKind::Module;
};

namespace VerseInc
{
class CExpressionBase;
class CExprIdentifierUnresolved;
class CExprMacroCall;
} // namespace VerseInc

// Where the glitches of a path are reported, by a caller that reports them
struct FPathGlitches
{
	FGlitchList& List;

	// The path literal
	const VerseInc::CExpressionBase& Node;
};

// The logical scope at Path for what is written in Scope. As ResolvePathToLogicalScope of the legacy compiler: from the root,
// segment by segment, with no qualifier, `using`, package filter or access filter. With Glitches it reports a segment that
// names no logical scope (3587) or more than one (3612); a path of `scoped{..}` has neither (TryResolvePathToModule).
// A query that calls it registers with AddModulePathResolution and AddTypeDeclarationWords.
FPathReference ResolvePathToLogicalScope(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path, const FPathGlitches* Glitches = nullptr);

// The module at Path for what is written in Scope. As ResolvePathToModule of the legacy compiler: Nothing if the path names
// no module, which is reported with Glitches (3587). Registered as ResolvePathToLogicalScope.
FModuleReference ResolvePathToModule(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Path, const FPathGlitches* Glitches = nullptr);
void AddModulePathResolution(FQueryRegistration& Registration);

// The module that Alias, a module alias `X := import(/path)`, is of. As the Deferred_Import task of AnalyzeImport of the
// legacy compiler. Its glitches are those of the path, and of an `import` that is given no single path (3509).
// Registered with AddTypeDeclarationWords.
void ModuleAliasQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FDefinition> Alias);

// What Using uses, a `using{..}` that is a member of a snippet or of the body of a `module{..}`. Scope is the scope it is
// written in as its operand sees it (MakeScopeSeenFromKey with the `using` as the place).
// As the Deferred_ModuleReferences task of AnalyzeMacroCall_Using of the legacy compiler. Its glitches are those of the form
// of the macro (3544, 3559), of a path (3587, 3612) and of an operand that is no module (3614).
void UsingQuery(IQueryContext& Context, TOutputHandle<FModuleReference> OutHandle, TQueryHandle<FScope> Scope, SAstNodeRef Using);

// Whether Node, the operand of a `using` of a module or snippet or a part of it, is made of literals, of tuples, of
// `type{..}`, of `option{..}` and of the operators of arithmetic and comparison alone, each operator a name that means
// built-in functions only in Scope, the scope as the operand sees it. Its type is no module. A query that calls it registers with AddUsingAnalysis and
// AddIdentifierLookup.
bool IsUsingOperandMadeOfLiterals(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExpressionBase& Node);

// Whether Operand, the operand of a `using` of a module or snippet, is an expression UsingQuery answers nothing of from its
// form: no path, no name, no literal, no macro whose name is no macro and no function. The legacy compiler analyzes it as
// any expression (LSA:7928-7952). A query that calls it registers with AddUsingAnalysis and AddDeclarationWords.
bool IsUsingOperandExpression(IQueryContext& Context, const VerseInc::CExpressionBase& Operand);

// The operand of Using, a member DefinitionQuery says is a `using`, if it is one whose operand AnalyzeMacroCall_Using
// analyzes. Null if not, and OutKind then says what the `using` uses: Nothing where the legacy compiler makes an error of it.
const VerseInc::CExpressionBase* GetUsingOperand(const VerseInc::CExprMacroCall& Using, EModuleReferenceKind& OutKind);

// What an identifier of the operand of a `using` means
struct FUsingOperandName
{
	// The name is one the legacy compiler takes before any lookup, as `true` or `class`
	bool bReserved = false;

	// The name is `true` or `false` with no qualifier: a logic literal (CExprLogic)
	bool bLogic = false;

	// As LookupIdentifier says it: Scope if the name is looked up, from the scope or in the module on the left of its dot
	EIdentifierLookupKind Lookup = EIdentifierLookupKind::Scope;

	// What the lookup found, if the name is looked up
	EResolvedKind Resolved = EResolvedKind::Nothing;

	// Null unless one definition is found
	TQueryHandle<FDefinition> Definition;

	// Of more than one that the legacy compiler reports as ambiguous and makes an error of: the definitions
	TArray<TQueryHandle<FDefinition>> Ambiguous;

	// The legacy compiler makes an error of the identifier: the definition is a class or an alias, say, and not data
	bool bRejected = false;

	// What a `using` of the identifier uses
	FModuleReference Use;
};

// What Identifier means: the operand of a `using`, or what is on the left of a dot of it. Scope is the scope as the operand
// sees it. As AnalyzeIdentifier of the legacy compiler where a `using` calls it, a dotted result, but with the access filter
// of any use (LookupUsingOperandName in the .cpp). The one way UsingQuery and the identifier dump ask. A query that calls it
// registers with AddUsingAnalysis, AddIdentifierLookup and AddAccessLevelAnalysis.
FUsingOperandName AnalyzeUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const VerseInc::CExprIdentifierUnresolved& Identifier);
// How AnalyzeUsingOperandName looks a name up
FIdentifierLookup LookupUsingOperandName(IQueryContext& Context, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name, const FQualifier& Qualifier);
void AddUsingAnalysis(FQueryRegistration& Registration);
