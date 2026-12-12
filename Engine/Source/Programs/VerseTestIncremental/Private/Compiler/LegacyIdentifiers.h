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
class CSemanticProgram;
namespace Verse::Vst
{
struct Project;
} // namespace Verse::Vst
} // namespace VerseLegacy

// The identifier lines of one snippet of a program the Legacy compiler analyzed
struct FLegacySnippetIdentifiers
{
	uLang::CUTF8String Path;

	// In the order of the walk, not of the source
	TArray<FIdentifierLine> Lines;
};

// The places of the identifier dump (DUMP-SPEC.md) of package PackageName, from a Legacy desugar of a copy of its Vst.
// BuildDialect: the dialect of the build VstProject is of.
void ListLegacyIdentifierPlaces(const VerseLegacy::Verse::Vst::Project& VstProject, const uLang::CUTF8String& PackageName, VerseLegacy::EVerseDialect BuildDialect, TArray<FLegacySnippetIdentifiers>& OutSnippets);

// The Legacy side of IdentifierDumpQuery: at each of Places what the analyzed identifier means, `unresolved` if Program has none
void ListLegacyIdentifiers(const VerseLegacy::CSemanticProgram& Program, const VerseLegacy::CAstPackage& Package, TConstArrayView<FLegacySnippetIdentifiers> Places, TArray<FLegacySnippetIdentifiers>& OutSnippets);
