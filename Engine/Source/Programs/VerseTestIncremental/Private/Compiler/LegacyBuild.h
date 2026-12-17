// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuildQueries.h"
#include "Compiler/LegacyIdentifiers.h"

#include "Containers/Array.h"
#include "Templates/UniquePtr.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"

namespace VerseLegacy
{
class CFlowType;
class CTypeBase;
} // namespace VerseLegacy

// One thing analysis found of a snippet, in the text `sema` prints it
struct FSemaFact
{
	uLang::CUTF8String Path;

	// Where in the snippet, 1-based. Zero for a built-in definition, whose path is its module's Verse path.
	int32 Row = 0;
	int32 Column = 0;

	uLang::CUTF8String Text;

	// Of a signature of the legacy side: the return type of its negative type is a flow type, which the text has as its child
	bool bFlowNegativeReturnType = false;
};

// One relation between the types of two adjacent definitions of a snippet, at the first of the two
struct FTypeRelationFact
{
	uLang::CUTF8String Path;
	int32 Row = 0;
	int32 Column = 0;

	// "subtype (/p:)Next": the relation and the qualified name of the second definition
	uLang::CUTF8String Relation;

	// "yes" or "no", of `join` and `meet` the dump of the type, and from the queries also "not handled: <what>"
	uLang::CUTF8String Answer;

	// The positive types of the two definitions differ, and only where each has an instance of one parametric type
	bool bSameButInstances = false;
};

// A glitch as a fact: at where it starts, its reference code, where it ends and its text
FSemaFact MakeGlitchFact(const FGlitchRecord& Glitch);

// The state of one dump of a type of the Legacy compiler
struct FTypeDump
{
	TArray<const VerseLegacy::CFlowType*> VisitedFlowTypes;

	// A flow type is dumped as its child alone: the queries have the child where the legacy compiler has the flow type
	bool bFlowTypesAsChild = false;

	// Of a join or meet: a flow type is dumped as its child only if its constraints are the child's
	bool bUnconstrainedFlowTypesAsChild = false;

	// The named elements of a tuple are dumped in the order of their names: those of a join or meet are in that of their symbols
	bool bSortNamedElements = false;

	// An instantiated type is dumped as the type it stands for: the queries hold the type the legacy compiler makes on demand
	bool bInstantiatedTypesAsNormal = false;

	// Out: one was dumped so
	bool bHasInstantiatedType = false;
};

// The structure of a type as stored, in the text DumpType of the queries prints the same type in
void AppendTypeDump(uLang::CUTF8StringBuilder& Text, const VerseLegacy::CTypeBase* Type, FTypeDump& Dump);

// The Legacy compiler copy on a whole project, front end only: what the queries are compared with.
// It reads the project from disk itself. No query runs, and the host's overlay is not seen.
class FLegacyBuild
{
public:
	FLegacyBuild();
	~FLegacyBuild();

	// Semantic analysis of the project at ProjectPath. The analyzed program is kept until the next call.
	FBuildRecord Build(const uLang::CUTF8String& ProjectPath, const FBuildSettings& Settings);

	// Drops the last build
	void Reset();

	// Whether a build left an analyzed program
	bool HasProgram() const;

	// Whether the last build reported an error
	bool HasErrors() const;

	// The packages of the last build
	TArray<uLang::CUTF8String> GetPackageNames() const;

	// The Ast the analyzer left of one package of the last build. False if it has no such package.
	bool PrintAst(const uLang::CUTF8String& PackageName, uLang::CUTF8String& OutText) const;

	// What the analyzer found of each top-level data definition of one package of the last build, as the facts `sema` has of it,
	// each glitch the build reported in a snippet of the package, and what the compiler itself defines in each module
	// the package has a part of (PopulateCoreAPI). False if it has no such package.
	bool ListFacts(const uLang::CUTF8String& PackageName, TArray<FSemaFact>& OutFacts) const;

	// The relations between the types of adjacent data definitions, and of adjacent functions, of each snippet of one package of
	// the last build, as SemanticTypeUtils says them at the end of the compile. False if it has no such package.
	bool ListTypeRelations(const uLang::CUTF8String& PackageName, TArray<FTypeRelationFact>& OutRelations) const;

	// The identifier dump of one package of the last build, as ListLegacyIdentifiers. False if it has no such package.
	bool ListIdentifiers(const uLang::CUTF8String& PackageName, TArray<FLegacySnippetIdentifiers>& OutSnippets) const;

	// The unfiltered digest of one package of the last build, as DigestGenerator::Generate prints it, and what it reported.
	// The generator adds symbols and types to the program: list the facts and identifiers of a build before its digest.
	// False if it has no such package, or the build has an error: the generator asserts on what analysis left unanalyzed.
	bool PrintDigest(const uLang::CUTF8String& PackageName, uLang::CUTF8String& OutText, TArray<FGlitchRecord>& OutGlitches);

private:
	struct FImpl;
	TUniquePtr<FImpl> Impl;
};
