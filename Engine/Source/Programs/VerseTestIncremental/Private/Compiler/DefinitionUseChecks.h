// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/DeclarationQueries.h"
#include "Compiler/DesugarQueries.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ScopeQueries.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"

#include "uLang/Common/Text/UTF8String.h"

namespace VerseInc
{
class CExpressionBase;
}

class FQueryRegistration;
struct FType;

// What the legacy analyzer checks at one use of a name that means one definition (ResolveIdentifierToDefinition,
// LSA:13763-13769, and each place that calls the same functions): one function per rule, which every kind of use calls.
// A rule reports into the list of the query that calls it, and makes no query of its own. It reads the access levels,
// the attributes and the override links: a query that an access level, an attribute or a link reads calls none
// (UseValidationQueries.h).
// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// One use of a name
struct FDefinitionUse
{
	IQueryContext& Context;
	TQueryHandle<FDesugaredProject> Project;

	// As _Context._Scope: where the name is used from. A control scope of a body is the scope its root is analyzed in.
	TQueryHandle<FScope> Scope;

	// Where a rule reports. Null: it reports nothing.
	FGlitchList* Glitches = nullptr;

	// The use is in a control scope of a body
	bool bControlScope = false;

	// As those of _Context._EnclosingDefinitions that no scope of Scope is: the definition and each local the use is written in
	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> EnclosingDefinitions;
};

// A query that calls one of the rules registers with this, with AddIdentifierLookup and with AddAccessLevelAnalysis
void AddDefinitionUseChecks(FQueryRegistration& Registration);

// As CScope::KindToCString and GetScopePath of Scope.GetLogicalScope(), for a message. bControlScope: the use is in a
// control scope of a body whose root is analyzed in Scope, a logical scope with the path of what it is in.
void GetLogicalScopeDescription(const TQueryHandle<FScope>& Scope, bool bControlScope, const char*& OutKind, uLang::CUTF8String& OutPath);

// As RequirePackageDependencyIsDeclared (LSA:1863-2005) of a use of Definition, reported on Node. False if not handled.
[[nodiscard]] bool RequirePackageDependencyIsDeclared(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Definition);

// As RequireAccessible (LSA:2035-2084) of a use of Definition, reported on Node, with RequirePackageDependencyIsDeclared
// as it calls it. False if not handled. bOutAccessible: what it returns, whether Definition is accessible.
[[nodiscard]] bool RequireAccessible(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Definition, bool* bOutAccessible = nullptr);

// As ValidateDefinitionUseOrOverride (LSA:13320-13479) of a use of Definition, reported on Node: the warnings and the
// error of a deprecated, discontinued or experimental definition. OverridingDefinition: the definition that overrides
// Definition where the use is that override, else null. False if not handled.
[[nodiscard]] bool ValidateDefinitionUseOrOverride(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Definition,
	const TQueryHandle<FDefinition>& OverridingDefinition = TQueryHandle<FDefinition>());

// As the Function case of ResolveIdentifierToDefinition where the result is used as no attribute (LSA:13863-13876):
// a function whose return type is an attribute class, reported on Node. ReturnType: the function's, normal as the caller
// reads a type, which in a body is through the table of its analysis. False if not handled.
[[nodiscard]] bool RequireNoAttributeFunction(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Function, const TQueryHandle<FType>& ReturnType);

// As the Class case of ResolveIdentifierToDefinition where the result is used as no type, attribute or macro
// (LSA:13777-13792): a class of the source below `attribute`, reported on Node. False if not handled.
[[nodiscard]] bool RequireNoAttributeClass(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Class);

// RequireAccessible and ValidateDefinitionUseOrOverride of a use of Definition, as ResolveIdentifierToDefinition makes
// both of every identifier (LSA:13763-13769). False if one is not handled.
[[nodiscard]] bool RequireUsable(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Node, const TQueryHandle<FDefinition>& Definition);

// RequireUsable of each name of Expression, a qualifier or what is on the left of a dot, which the legacy analyzer
// analyzes as an expression (LSA:14470-14476) and LookupIdentifier analyzes here with none of the checks. A path is no
// use of a definition. False if one is not handled, as an expression that is neither.
[[nodiscard]] bool RequireUsableNames(const FDefinitionUse& Use, const VerseInc::CExpressionBase& Expression);
