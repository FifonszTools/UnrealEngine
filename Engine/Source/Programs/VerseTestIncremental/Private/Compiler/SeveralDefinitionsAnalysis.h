// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class IQueryContext;
enum class EDefinitionKind : uint8;
struct FDefinition;
struct FDesugaredProject;
struct FScope;
struct FType;

// A name that means several definitions: what ResolveIdentifierToDefinitions of the legacy analyzer (LSA:12951-13187) does
// of them in an expression of a body and in a type expression of a declaration alike.

// As DefinitionAsType (LSA:4809-4828): whether a definition of the kind is a type
bool IsTypeDefinitionKind(EDefinitionKind Kind);

// The kind of each of Definitions, what a name of a type expression means that means several. False where one is a local,
// a parameter or a type variable of a function, and where a kind is not stated (GetDefinitionKind). bTypeVariables: a type
// variable of a `where` has its kind. A query that calls it registers with AddTypeDeclarationWords.
[[nodiscard]] bool GetSeveralDefinitionKinds(IQueryContext& Context, TConstArrayView<TQueryHandle<FDefinition>> Definitions, TArray<EDefinitionKind>& OutKinds,
	bool bTypeVariables = false);

// Whether RemoveAliasesOfSameType may remove one of definitions of Kinds, so that the types of those that are types are
// read: two or more are types, and one of them is an alias. Each type that is no alias is a type of its own.
bool HasAliasAmongTypes(TConstArrayView<EDefinitionKind> Kinds);

// Of a name of a type expression that means definitions of Kinds, two or more: those whose type the expression reads to
// know what the name means, and the one it then means. With an alias among types each type; else the one type among
// functions; else the one that is no module among modules. The rings of types have them as what the expression names.
TArray<int32> GetTypeNameCandidates(TConstArrayView<EDefinitionKind> Kinds);

// As RemoveAliasesOfSameType and DefinitionToResolveForSameType (LSA:12913-12949): of the definitions that name one type
// the definition of the type itself stays, otherwise the first alias. Kinds: the kind of each. NormalTypes: the normal
// type of each that is a type. False if not handled.
[[nodiscard]] bool RemoveAliasesOfSameType(IQueryContext& Context, TArray<TQueryHandle<FDefinition>>& Definitions, TArray<EDefinitionKind>& Kinds,
	TConstArrayView<TQueryHandle<FType>> NormalTypes);

// As FormatDefinitionPairs (LSA:12731-12748)
uLang::CUTF8String FormatDefinitionPairs(TConstArrayView<TQueryHandle<FDefinition>> Definitions, const char* Conjunction);

// As the task of ResolveIdentifierToDefinitions of a name that is used as a type and means Type, a type of the kind Kind,
// among functions (LSA:13022-13043): OutMessage is what it reports where one of the others of Definitions is accessible
// from Scope, and empty where none is. False if not handled. A query that calls it registers with AddAccessibility and
// AddTypeDeclarationWords.
[[nodiscard]] bool GetTypeAmongFunctionsMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope,
	TConstArrayView<TQueryHandle<FDefinition>> Definitions, const TQueryHandle<FDefinition>& Type, EDefinitionKind Kind, uLang::CUTF8String& OutMessage);
