// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

#include "Containers/ArrayView.h"
#include "HAL/Platform.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

class FQueryRegistration;
class IQueryContext;
struct FDefinition;
struct FDesugaredProject;
struct FExpressionAnalysis;
struct FIdentifierUse;
struct FQualifier;
struct FScope;

// A name that nothing is found of: as the end of AnalyzeIdentifier of the legacy analyzer, and the hint
// CreateGlitchForMissingUsing adds to a message.

// Whether a package of Project uploaded before a definition in the default of a data member was the default's own
// (ScopeDefinitionsToDefaultInitializers, LSA:21950) writes a definition of Name in the value of a data definition: one in
// a default is a member of the scope of the data member to the legacy analyzer, which no lookup finds. A query that calls
// it registers with AddUnknownIdentifierAnalysis.
bool MayBeDefinedInDefaultInitializer(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const uLang::CUTF8String& Name);

// As the message of AnalyzeIdentifier where the lookup of Name, a name with no context, finds nothing (LSA:14960-15012),
// for a use in Scope by a package of UploadedAtFNVersion: with the names the definitions of Name that some module has
// could be written with and the `using`s that would find them, or with the version that has them. ContextString is what
// CreateContextString says of where the use is. False if not handled.
[[nodiscard]] bool GetUnknownIdentifierMessage(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, uint32 UploadedAtFNVersion,
	const uLang::CUTF8String& Name, const uLang::CUTF8String& ContextString, uLang::CUTF8String& OutMessage);

// As what CreateGlitchForMissingUsing puts after the message of a name with a context that is called and that neither the
// context nor the scope has (LSA:14667-14691): the `using` of the module that has the extension methods of Name with
// Qualifier, for a use in Scope. Empty where no module has one. False if not handled.
[[nodiscard]] bool GetMissingExtensionMethodHint(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name,
	const FQualifier& Qualifier, uLang::CUTF8String& OutHint);

// As what CreateGlitchForMissingUsing puts after the message of a call that none of the functions its callee means
// matches (LSA:16237-16288): the names Functions, functions of other modules that match, could be written with from Scope,
// and the `using`s that would find them. Name: the name of the callee. DefinedName: the name the functions are defined
// with, that of the extension methods of Name where they are some. False if not handled.
[[nodiscard]] bool GetMissingUsingHint(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FScope>& Scope, const uLang::CUTF8String& Name,
	const uLang::CUTF8String& DefinedName, TConstArrayView<TQueryHandle<FDefinition>> Functions, uLang::CUTF8String& OutHint);

// As AnalyzeIdentifier where the lookup of a name with no context finds nothing (LSA:14960-15020): reports the unknown
// identifier, and OutNode is the error of the unknown type that takes the place of Identifier. False if not handled.
[[nodiscard]] bool AnalyzeUnknownIdentifier(FExpressionAnalysis& Analysis, const FIdentifierUse& Identifier, int32& OutNode);

// The data of GetUnknownIdentifierMessage and of MayBeDefinedInDefaultInitializer. AddTypeExpressionAnalysis adds it.
void AddUnknownIdentifierAnalysis(FQueryRegistration& Registration);
