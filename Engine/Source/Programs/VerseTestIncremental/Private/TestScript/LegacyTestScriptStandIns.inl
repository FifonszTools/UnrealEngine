// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// Included by LegacyVerseTestScriptCmd.cpp while VERSE_TEST_SCRIPT_RUNTIME is 0: what stands in for the engine.

#include "Compiler/Legacy/CompilerPasses/ApiLayerInjections.h"
#include "Compiler/Legacy/CompilerPasses/IPostIrFilter.h"
#include "Compiler/Legacy/HostServices/FileSystem.h"
#include "Compiler/Legacy/Parser/ParserPass.h"
#include "Compiler/Legacy/SemanticAnalyzer/IRGeneratorPass.h"
#include "Compiler/Legacy/SourceProject/SourceFileProject.h"
#include "Compiler/LegacyIdentifiers.h"
#include "TestScript/LegacyVerseTestScriptCmd.h"
#include "TestScript/TestScriptResult.h"

#include "Containers/Array.h"
#include "Containers/StringConv.h"
#include "Containers/UnrealString.h"
#include "Misc/FileHelper.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"
#include "UObject/NameTypes.h"

// Stand-ins for the engine names the code below uses.
struct FULangConversionUtils
{
    static FString ULangStrToFString(const uLang::CUTF8StringView& String)
    {
        return FString(FUTF8ToTCHAR(reinterpret_cast<const ANSICHAR*>(String._Begin), String.ByteLen()));
    }
    static uLang::CUTF8String FStringToULangStr(const FString& String)
    {
        const FTCHARToUTF8 Utf8(*String, String.Len());
        return uLang::CUTF8String(uLang::CUTF8StringView(Utf8.Get(), size_t(Utf8.Length())));
    }
    static FName ULangStrToFName(const uLang::CUTF8StringView& String) { return FName(*ULangStrToFString(String)); }
};

struct ISolIdeDataSource
{
    static constexpr const char* DefaultDataSourceName = "SolIdeDataSources";
};

namespace UE::VerseTestScript {
// What the program that hosts the mainline runner passes to it. This host passes the defaults.
struct FOptions
{
    TArray<FString> FrameworkModules;
    TFunction<FString()> GetDefaultTestsPath;
    bool bUseAllHostPackages = false;
    bool bSupportsLargeAllocations = true;
};
} // namespace UE::VerseTestScript

namespace VerseLegacy {
using uLang::ELogVerbosity;
}

namespace VerseLegacy::Verse {
// A runtime diagnostic is known by name only.
using ERuntimeDiagnostic = uLang::CUTF8String;

namespace Names {
template <typename CharType> const CharType* GetAssetsSubPathForPackageName()
{
    return reinterpret_cast<const CharType*>("Assets");
}
} // namespace Names
} // namespace VerseLegacy::Verse

namespace VerseLegacy {
namespace {
// The limiters are named, not applied.
struct SAssertOption
{
    const char* Name;
};

constexpr SAssertOption GAssertOptions[] = {
    {"AllComputationLimits"},
    {"LoopIterationLimit"},
    {"RecursionLimit"},
    {"HangTimeLimit"},
    {"UObjectLimit"},
};

// Any name that is not a limiter is taken as a runtime diagnostic's, unchecked.
::TOptional<Verse::ERuntimeDiagnostic> FindRuntimeDiagnosticByName(const CUTF8String& Name)
{
    for (const SAssertOption& KnownOption : GAssertOptions)
    {
        if (Name == CUTF8StringView(KnownOption.Name))
        {
            return {};
        }
    }
    return Name;
}

// A run that stops after parsing: only the asserts the parser alone decides are run.
bool GParseOnly = false;

// Gets what each assert of the script being run did, if set.
FTestScriptResult* GScriptResult = nullptr;

// The places of the identifier dump of a package of the body of the assert being analyzed
struct SBodyPackagePlaces
{
    const Verse::Vst::Package* Package = nullptr;
    ::TArray<FLegacySnippetIdentifiers> Places;
};
::TArray<SBodyPackagePlaces> GBodyIdentifierPlaces;

// The identifier dump of the body the last assert analyzed, until the assert is recorded
::TArray<FIdentifierLine> GBodyIdentifiers;
bool bGBodyHasErrors = false;
bool bGHasBodyIdentifiers = false;

bool IsParserAssertMacroName(const CUTF8String& MacroName)
{
    return MacroName == "assert_valid_syntax" || MacroName == "assert_syntax_error" || MacroName == "assert_roundtrip";
}

void RecordAssert(const STextRange& AssertLocus,
                  const char* MacroName,
                  bool bPassed,
                  const TSRefArray<SGlitch>& Glitches,
                  const CUTF8String& Printed = CUTF8String())
{
    if (GScriptResult == nullptr)
    {
        return;
    }

    FTestAssertResult& Assert = GScriptResult->Asserts.AddDefaulted_GetRef();
    Assert.Macro = CUTF8String("%s", MacroName);
    Assert.Row = AssertLocus.BeginRow();
    Assert.Column = AssertLocus.BeginColumn();
    Assert.bPassed = bPassed;
    for (const TSRef<SGlitch>& Glitch : Glitches)
    {
        Assert.Glitches.Add(MakeGlitchRecord(*Glitch));
    }
    Assert.Printed = Printed;

    // The body was analyzed just before, in AnalyzeAssertValidOrInvalid
    const bool bHasBody = Assert.Macro == "assert_valid" || Assert.Macro == "assert_semantic_error";
    if (bGHasBodyIdentifiers && bHasBody)
    {
        FTestBodyIdentifiers& Identifiers = GScriptResult->Bodies.AddDefaulted_GetRef();
        Identifiers.Macro = Assert.Macro;
        Identifiers.Row = Assert.Row;
        Identifiers.Column = Assert.Column;
        Identifiers.Lines = ::MoveTemp(GBodyIdentifiers);
        Identifiers.bHasErrors = bGBodyHasErrors;
    }
    GBodyIdentifiers.Reset();
    bGHasBodyIdentifiers = false;
}

// One kind of use of the assert_valid recorded last, which built: whether its build tracked one, and the error
// ProcessAssertValid reports where its arguments expect otherwise
void RecordExpectedUse(const STextRange& AssertLocus, const TOptional<bool>& Expected, bool bActual, const char* MetadataName)
{
    if (GScriptResult == nullptr)
    {
        return;
    }

    FTestAssertResult& Assert = GScriptResult->Asserts.Last();
    check(Assert.Row == AssertLocus.BeginRow() && Assert.Column == AssertLocus.BeginColumn());
    if (bActual)
    {
        Assert.Uses.Add(CUTF8String("%s", MetadataName));
    }
    if (Expected.IsSet() && Expected.GetValue() != bActual)
    {
        Assert.bPassed = false;
        Assert.Errors.Add(CUTF8String("assert_valid successfully compiled, but with unexpected %s metadata. Expected: %s, Actual: %s",
                                      MetadataName,
                                      Expected.GetValue() ? "true" : "false",
                                      bActual ? "true" : "false"));
    }
}

} // namespace
} // namespace VerseLegacy
