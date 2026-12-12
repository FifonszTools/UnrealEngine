// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/BuildQueries.h"
#include "Compiler/LegacyIdentifiers.h"

#include "Containers/Array.h"
#include "Templates/UniquePtr.h"

#include "uLang/Common/Text/UTF8String.h"

// One thing analysis found of a snippet, in the text `sema` prints it
struct FSemaFact
{
	uLang::CUTF8String Path;

	// Where in the snippet, 1-based. Zero for a built-in definition, whose path is its module's Verse path.
	int32 Row = 0;
	int32 Column = 0;

	uLang::CUTF8String Text;
};

// A glitch as a fact: at where it starts, its reference code, where it ends and its text
FSemaFact MakeGlitchFact(const FGlitchRecord& Glitch);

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

	// The identifier dump of one package of the last build, as ListLegacyIdentifiers. False if it has no such package.
	bool ListIdentifiers(const uLang::CUTF8String& PackageName, TArray<FLegacySnippetIdentifiers>& OutSnippets) const;

private:
	struct FImpl;
	TUniquePtr<FImpl> Impl;
};
