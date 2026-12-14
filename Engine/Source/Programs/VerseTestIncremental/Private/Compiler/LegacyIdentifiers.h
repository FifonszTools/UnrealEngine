// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/IdentifierLine.h"
#include "Compiler/Legacy/CompilerPasses/VerseDialect.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"

#include "uLang/Common/Text/UTF8String.h"

namespace VerseLegacy
{
class CAstPackage;
class CDefinition;
class CSemanticProgram;
namespace Verse::Vst
{
struct Package;
struct Project;
} // namespace Verse::Vst
} // namespace VerseLegacy

// Where an attribute is in its snippet, rows and columns from 1, the end after its last character
struct FLegacyDroppedAttribute
{
	int32 BeginRow = 0;
	int32 BeginColumn = 0;
	int32 EndRow = 0;
	int32 EndColumn = 0;
};

// The identifier lines of one snippet of a program the Legacy compiler analyzed
struct FLegacySnippetIdentifiers
{
	uLang::CUTF8String Path;

	// In the order of the walk, not of the source
	TArray<FIdentifierLine> Lines;

	// The attributes with arguments that the analyzer analyzed and kept no node of: the places in them have no lines
	TArray<FLegacyDroppedAttribute> Dropped;

	// False of a snippet the analyzer did not come to, which has no lines
	bool bAnalyzed = true;
};

// The places of the identifier dump of package PackageName, from a Legacy desugar of a copy of its Vst.
// BuildDialect: the dialect of the build VstProject is of.
void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Project& VstProject, const uLang::CUTF8String& PackageName, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets);

// The same of VstPackage, a package of a project, which need not be the first of its name
void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Package& VstPackage, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets);

// The Legacy side of IdentifierDumpQuery: at each of Places what the analyzed identifier means, and of an expression the analyzed
// nodes at the place; `unresolved` if Program has none, or the analyzer analyzed none of them
void ListLegacyIdentifiers(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAstPackage& Package, TConstArrayView<FLegacySnippetIdentifiers> Places, TArray<FLegacySnippetIdentifiers>& OutSnippets);

// A definition as a line of the dump says it: "class (/p:)c@File.verse:3:1"
uLang::CUTF8String GetLegacyDefinitionText(const VerseLegacy::CDefinition& Definition);
