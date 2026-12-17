// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

// VerseTestScriptCore.cpp on the Legacy compiler copy, driven by this host. Written by Scripts/GenerateLegacyTestScript.py:
// change that script or the two .inl files next to this file, not this file.
// 0 while the host has no code generation or Verse runtime: the parts that need them are switched off.
#define VERSE_TEST_SCRIPT_RUNTIME 0

#include "TestScript/LegacyVerseTestScriptCmd.h"

#if VERSE_TEST_SCRIPT_RUNTIME
#include "VerseTestScriptCore.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME

#if VERSE_TEST_SCRIPT_RUNTIME
#include "Assets.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#include "AutoRTFM.h"
#if VERSE_TEST_SCRIPT_RUNTIME
#include "AutoRTFM/AutoRTFMTestingUE.h"
#include "AutoRTFM/AutoRTFMUE.h"
#include "AutoRTFM/Testing.h"
#include "Blueprint/BlueprintExceptionInfo.h"
#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "ISolarisRuntime.h"
#include "IVerseAssetUsageGraph.h"
#include "IVerseModule.h"
#include "Injections.h"
#include "Internationalization/LocKeyFuncs.h"
#include "Misc/FileHelper.h" // for FFileHelper
#include "Misc/ScopeExit.h"  //for ON_SCOPE_EXIT
#include "Persistence.h"
#include "SolBuildDiagnostic.h"
#include "SolFileSystemBroker.h"
#include "SolarisCVars.h"
#include "Templates/Function.h"
#include "TestIrisDefaultState.h"
#include "TestSerialization.h"
#include "TestUtils/PlaceholderObjectForContentScope.h"
#include "TestUtils/TickQueue.h"
#include "TestUtils/VerseErrorLogs.h"
#include "ULangUEUtils.h" // for FULangConversionUtils
#include "UObject/Script.h"
#include "VVMULangNames.h"
#include "VerseComputationLimitControl.h"
#include "VerseContentScope.h"
#include "VerseExportMetadataInjection.h"
#include "VersePredicts.h"
#include "VersePredictsContext.h"
#include "VerseProfilingLibrary.h" // for event delegates
#include "VerseRuntimeType.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#include "Compiler/Legacy/Syntax/VstPrint.h"
#if VERSE_TEST_SCRIPT_RUNTIME
#include "VerseStm.h"
#include "VerseTask.h"
#include "VerseVM/VVMDiagnostic.h"
#include "VerseVM/VVMExecutionBlock.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMNativeFunction.h"
#include "VerseVM/VVMPackage.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMRuntimeError.h"
#include "test_vni.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME

#include "Math/FloatControlRegister.h"
#include "Math/FloatStateSaveRestore.h"
#include "uLang/Common/Common.h"
#include "uLang/Common/Containers/Set.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/Unicode.h"
#include "Compiler/Legacy/CompilerPasses/IPostSemanticAnalysisFilter.h"
#include "Compiler/Legacy/CompilerPasses/IPostVstFilter.h"
#include "Compiler/Legacy/SemanticAnalyzer/DigestGenerator.h"
#include "Compiler/Legacy/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "Compiler/Legacy/Semantics/AstPrinter.h"
#include "Compiler/Legacy/Semantics/DeprecatedUsageTelemetryInjection.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/QualifierUtils.h"
#include "Compiler/Legacy/SourceProject/SourceDataProject.h"
#include "Compiler/Legacy/SourceProject/SourceProjectWriter.h"
#include "Compiler/Legacy/SourceProject/VerseVersion.h"
#include "Compiler/Legacy/Syntax/VstNode.h"
#include "Compiler/Legacy/Syntax/vsyntax_types.h"
#include "Compiler/Legacy/Toolchain/CommandLine.h"
#include "Compiler/Legacy/Toolchain/ModularFeatureManager.h"
#include "Compiler/Legacy/Toolchain/ProgramBuildManager.h"
#include "Compiler/Legacy/Toolchain/Toolchain.h"

#if VERSE_TEST_SCRIPT_RUNTIME
#include "Assets.h" // VerseTestScriptCore.gen.ipp marshals verse::font_face_desc by value
#include "CoroUtils.h"
#include "VerseFunctionReport.h"
#include "VerseNativeCVars.h"
#include "VerseTestScriptCore.ProfUtils.gen.h"
#include "VerseTestScriptCore.gen.h"
#include "VerseTestScriptCore.gen.ipp"
#include "VerseTestScriptCmd.serialization_version.gen.h"
#if WITH_VERSE_BPVM
#include "ScriptDisassembler.h"
#include "Verse/VersePathRegistry.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMVerseFunction.h"
#include "UObject/UObjectIterator.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#else // !WITH_VERSE_BPVM
#include "ProfilingDebugging/TraceAuxiliary.h"
#include "TestSamplingProfiler.h"
#include "VerseVM/VVMBytecodePrinting.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMDebugger.h"
#include "VerseVM/VVMFunction.h"
#include "VerseVM/VVMGlobalHeapPtr.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMSamplingProfiler.h"
#include "VerseVM/VVMSamplingProfilerSettings.h"
#include "VerseVM/VVMSocketDebugger.h"
#include "VerseVM/VVMValue.h"
#endif // WITH_VERSE_BPVM
#include "VerseVM/VVMCVars.h"

#include "IVersePrintModule.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME

#include <errno.h>  // for errno
#include <stdio.h>  // for vsprintf(), FILENAME_MAX
#include <string.h> // for strerror()

ULANG_THIRD_PARTY_INCLUDES_START
#include "HAL/Event.h"
#include "HAL/ExceptionHandling.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/ThreadHeartBeat.h"
#include "Misc/AssertionMacros.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/ScopedTimers.h"
#include "Templates/UnrealTemplate.h"
#if VERSE_TEST_SCRIPT_RUNTIME
#include "Tests/CaptureWarningContext.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#if VERSE_TEST_SCRIPT_RUNTIME
#include "Tests/EnsureScope.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#if VERSE_TEST_SCRIPT_RUNTIME
#include "UObject/Script.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#if VERSE_TEST_SCRIPT_RUNTIME
#include "UObject/Stack.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
#if VERSE_TEST_SCRIPT_RUNTIME
#include "rapidjson/document.h"
#endif // VERSE_TEST_SCRIPT_RUNTIME
ULANG_THIRD_PARTY_INCLUDES_END

#if !VERSE_TEST_SCRIPT_RUNTIME
#include "TestScript/LegacyTestScriptStandIns.inl"
#endif // !VERSE_TEST_SCRIPT_RUNTIME

namespace VerseLegacy {
namespace {

enum class EAssertType
{
    Assert,
    AssertRuntimeError,
    AssertSuccessOrRuntimeError,
    AssertBytecode
};

struct SAssert
{
    VerseLegacy::TArray<VerseLegacy::CUTF8String> _AssertOptions;

    // The diagnostic the runtime error must match, from the name in the option clause. Unset means any
    // runtime error satisfies the assert.
    ::TOptional<Verse::ERuntimeDiagnostic> _ExpectedRuntimeError;

    EAssertType _AssertType;
    Verse::SLocus _Locus;

    VerseLegacy::CUTF8String PackageName;
    VerseLegacy::CUTF8String PackageVersePath;
    VerseLegacy::CUTF8String ModuleName;
    VerseLegacy::CUTF8String AssertFunctionName;

    // `# CHECK:` directives parsed from the source text of an `assert_bytecode` block.
    VerseLegacy::TArray<VerseLegacy::CUTF8String> BytecodeChecks;
};

constexpr bool bGenerateAutoRTFMBytecode = UE_AUTORTFM;
#if !WITH_VERSE_BPVM
static bool GAutoRTFMTriggerFallbackOnAssert = false;
#endif

#if VERSE_TEST_SCRIPT_RUNTIME
struct SRuntimeErrorInfo
{
    Verse::ERuntimeDiagnostic Diagnostic;
    FString Message;
};

// Resolves the diagnostic name an assert may name to its `ERuntimeDiagnostic` value. Names are written
// without the `ErrRuntime_` prefix most enumerators carry; `ErrorRequested` prefix is spelled in full.
::TOptional<Verse::ERuntimeDiagnostic> FindRuntimeDiagnosticByName(const VerseLegacy::CUTF8String& Name)
{
    const VerseLegacy::CUTF8StringView Prefix("ErrRuntime_");
    for (uint16_t Index = 0; Index < uint16_t(Verse::ERuntimeDiagnostic::DiagnosticCount); ++Index)
    {
        VerseLegacy::CUTF8StringView DiagnosticName(Verse::GetRuntimeDiagnosticInfo(Verse::ERuntimeDiagnostic(Index)).Name);
        if (DiagnosticName.StartsWith(Prefix))
        {
            DiagnosticName = DiagnosticName.SubViewTrimBegin(Prefix.ByteLen());
        }
        if (Name == DiagnosticName)
        {
            return Verse::ERuntimeDiagnostic(Index);
        }
    }
    return NullOpt;
}

// The limiters an assert may switch on for the duration of its body, named alongside its expected
// diagnostics in the same option clause.
struct SAssertOption
{
    const char* Name;
    void (*Apply)(bool bState);
};

constexpr SAssertOption GAssertOptions[] = {
    {"AllComputationLimits", &VerseComputationLimitControl::SetComputationLimits},
    {"LoopIterationLimit", &VerseComputationLimitControl::SetLoopIterationLimit},
    {"RecursionLimit", &VerseComputationLimitControl::SetRecursionLimit},
    {"HangTimeLimit", &VerseComputationLimitControl::SetHangTimeLimit},
    {"UObjectLimit", &VerseComputationLimitControl::SetUObjectLimit},
};
#endif // VERSE_TEST_SCRIPT_RUNTIME

struct AUTORTFM_DISABLE SState
{
    // The numbers of different types of commands that were executed.
    size_t NumAssertCommands{0};
    size_t NumAssertValidCommands{0};
    size_t NumAssertValidSyntaxCommands{0};
    size_t NumAssertRuntimeErrorCommands{0};
    size_t NumAssertSyntaxErrorCommands{0};
    size_t NumAssertSemanticErrorCommands{0};
    size_t NumAssertIrErrorCommands{0};
    size_t NumAssertLinkErrorCommands{0};
    size_t NumAssertLinkValidCommands{0};
    size_t NumAssertRoundtripCommands{0};
    size_t NumAssertDigestGeneratedCommands{0};
    size_t NumAssertUsedAssetsCommands{0};
    size_t NumAssertPersistenceSnapshotCommands{0};
    size_t NumIncrementalCompilationCommands{0};
    size_t NumAssertFingerprintDeterminismCommands{0};
    size_t NumAssertBytecodeCommands{0};
    size_t NumAssertOrRuntimeError{0};
    size_t NumAssertExportedMetadata{0};
    size_t NumAmalgamated{0};
#if !VERSE_TEST_SCRIPT_RUNTIME
    // Commands that need code generation or the runtime, so were not run.
    size_t NumNotRunCommands{0};
#endif

    // A literal rather than `VerseLegacy::MaxNumPersistentVarsDefault`: `weak_map.versetest` is written
    // against 4. Overridable with `--max-num-persistent-vars=N`, which `Dev.py test persistent-var-limits` uses.
    int32_t MaxNumPersistentVars{4};

    // The number of errors that occurred.
    size_t NumErrors{0};
    size_t NumAstNodesWithoutType{0};

    // The path to the current script file.
    VerseLegacy::CUTF8String CurrentSourceFilePath;

    // Map from path to source file, will be modified by the compiler if the source code is modified before compiled,
    // e.g., due to auto qualification.
    VerseLegacy::TMap<VerseLegacy::CUTF8String, VerseLegacy::CUTF8String> PathToSource;

    // The current Solaris VST package
    VerseLegacy::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>> FloatingVSTPackages;

    // Packages declared by the current test script's top-level `vpackage` macros. Later scripts reuse their names, so they
    // are released together when the script ends.
    ::TArray<FName> ScriptPackageNames;

    // The source code locations for the 'assert' commands in the script that is currently being processed.
    TArray<SAssert> Asserts;

    // The locus of the currently executing assert.
    VerseLegacy::TOptional<SAssert> CurrentAssert;

    // Whether to expect a runtime error in the currently executing code.
    bool bExpectRuntimeError{false};

    // The last runtime error diagnostic that occurred, if any. Does not persist across asserts.
#if VERSE_TEST_SCRIPT_RUNTIME
    ::TOptional<SRuntimeErrorInfo> LastRuntimeError;
#endif // VERSE_TEST_SCRIPT_RUNTIME

    // The formatted runtime error text delivered with the last runtime error. Persists across asserts.
    FString LastRuntimeErrorText;

    // The loaded source project
#if VERSE_TEST_SCRIPT_RUNTIME
    ::TOptional<TSharedRef<ISolIdeSourceProject>> MaybeSourceProject;
#endif // VERSE_TEST_SCRIPT_RUNTIME

    // Whether to print the tests that are about to run to aid debugging when a debugger isn't available.
    bool bTraceTests;

    // Whether or not to amalgamate the digests in the source project before running the tests.
    bool bAmalgamateDigests;
    bool bStopAfterSemanticAnalysis;

    // Whether the framework packages should be part of the test environment.
    bool bIncludeFramework{false};

    // Whether or not to auto-qualify all possible identifiers in the source project before running the tests.
    bool bQualifyIdentifiers;
    // Whether or not to print the auto qualified code.
    bool bPrintQualifiedCode;

    // Whether `assert_persistence_snapshot` also prints the current JSON encoding of its `expected`,
    // for verse_persistence_tests.py to scrape.
    bool bPrintPersistenceSnapshot{false};

    // Whether to update the localization reference files based on the output from this run.
    bool bUpdateLocalizationReferenceFiles{false};

    // Whether to ignore the localization reference files.
    bool bIgnoreLocalizationReferenceFiles{false};

    // Whether to print anything on a successful run.
    bool bVerbose;

    // The Verse dialect every build performed by the tests is compiled with
    VerseLegacy::EVerseDialect Dialect = VerseLegacy::EVerseDialect::Standard;

    // Whether Verse sampling was requested (via `-sample`, `-sample=<path>`, or `-test-profiler`).
    bool bSampleEnabled = false;

    // Destination for a kept `.utrace` when `-sample=<path>` is passed; empty means collect-only.
    FString SampleTraceFile;

    // True when we opened our own file trace (vs. enabling the Verse channel on an existing live session).
    bool bSampleTraceToFile = false;

    // A queue of refcounted Verse calls, pending execution on a future tick.
#if VERSE_TEST_SCRIPT_RUNTIME
    FTickQueue TickQueue = {};
#endif // VERSE_TEST_SCRIPT_RUNTIME
    enum class ENextTickGC
    {
        None,
        Incremental,
        Full
    };
    ENextTickGC NextTickGC{ENextTickGC::None};
};
// Never destroyed: tearing down the compiled project and test state at exit costs every run several milliseconds, and the
// process is about to release it all anyway.
SState& GState = *new SState;

constexpr const char* DefaultVersePath = "/Verse.org/VerseTests";
constexpr VerseLegacy::EVerseScope DefaultVerseScope = VerseLegacy::EVerseScope::InternalAPI;
constexpr bool bDefaultAllowExperimental = true;

const UE::VerseTestScript::FOptions* GOptions = nullptr;

template <typename... ArgsType> void AlwaysLog(VerseLegacy::ELogVerbosity Verbosity, ArgsType&&... Args)
{
    ULANG_LOGF(Verbosity, VerseLegacy::ForwardArg<ArgsType>(Args)...);
}

template <typename... ArgsType> void AlwaysLog(ArgsType&&... Args)
{
    AlwaysLog(VerseLegacy::ELogVerbosity::Display, VerseLegacy::ForwardArg<ArgsType>(Args)...);
}

template <typename... ArgsType> void VerboseLog(ArgsType&&... Args)
{
    if (GState.bVerbose)
    {
        AlwaysLog(VerseLegacy::ForwardArg<ArgsType>(Args)...);
    }
}

template <typename... ArgsType> void TraceLog(ArgsType&&... Args)
{
    if (GState.bTraceTests)
    {
        AlwaysLog(VerseLegacy::ELogVerbosity::Display, VerseLegacy::ForwardArg<ArgsType>(Args)...);
    }
}

#if VERSE_TEST_SCRIPT_RUNTIME
struct FTestPrintHandler : IVersePrintHandler
{
    void Print(verse::string const& Message, TOptional<double> const&, TOptional<verse::color> const&) override
    {
        verse::CoroUtils::LogEvent(Message);
    }

    void Print(TNonNullPtr<verse::message>,
               TOptional<double> const&,
               TOptional<verse::color> const&,
               const UObject*) override
    {
        unimplemented();
    }
};
static FTestPrintHandler GTestPrintHandler;
#endif // VERSE_TEST_SCRIPT_RUNTIME

TOptional<uint8> CharToNibble(VerseLegacy::UTF8Char Char)
{
    if (Char >= '0' && Char <= '9')
    {
        return static_cast<uint8>(Char - '0');
    }
    if (Char >= 'A' && Char <= 'F')
    {
        return static_cast<uint8>(Char - 'A' + 10);
    }
    if (Char >= 'a' && Char <= 'f')
    {
        return static_cast<uint8>(Char - 'a' + 10);
    }
    return {};
}

// Unlike `UE::String::HexToBytes`, fails rather than asserting on a character that isn't a hex digit, and fails on an
// odd number of digits rather than padding.
TOptional<TArray<uint8>> HexToBytes(const VerseLegacy::CUTF8String& Hex)
{
    if (Hex.ByteLen() % 2 != 0)
    {
        return {};
    }
    TArray<uint8> Result;
    Result.Reserve(Hex.ByteLen() / 2);
    for (int32 Index = 0; Index != Hex.ByteLen(); Index += 2)
    {
        TOptional<uint8> High = CharToNibble(Hex[Index]);
        if (!High)
        {
            return {};
        }
        TOptional<uint8> Low = CharToNibble(Hex[Index + 1]);
        if (!Low)
        {
            return {};
        }
        Result.Add(static_cast<uint8>(*High << 4 | *Low));
    }
    return Result;
}

} // namespace
} // namespace VerseLegacy

#if VERSE_TEST_SCRIPT_RUNTIME
FSolIdeConfig GetDefaultIdeConfig(ESolIdeFlags AdditionalFlags = ESolIdeFlags::None)
{
    const FSolIdeConfig Config{.Flags = ESolIdeFlags::WithPackageUsage | AdditionalFlags,
                               .VersePath = DefaultVersePath,
                               .VerseScope = DefaultVerseScope,
                               .VerseVersion = Verse::Version::LatestUnstable,
                               .bAllowExperimental = bDefaultAllowExperimental};
    return Config;
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

#if WITH_VERSE_BPVM
// Registers payloads the way a cooked client loads them. The registry keeps standalone instances and registration for the
// compiler, loaders and tests, so it befriends this.
class FVerseTestScriptCookedRegistry
{
public:
    // Registers each payload's builder, stripped as a cook strips it, into a fresh registry. Returns whether Path is then
    // registered and, if it is, sets whether it has epic_internal capability.
    [[nodiscard]] static bool TryGetEpicInternalScope(
        TConstArrayView<const UE::VersePathRegistry::UVersePathRegistryPayload*> Payloads,
        const UE::Core::FWeakVersePath Path,
        bool& bOutEpicInternalScope)
    {
        using namespace UE::VersePathRegistry;

        FVersePathRegistry CookedRegistry;
        for (const UVersePathRegistryPayload* Payload : Payloads)
        {
            FRegistryBuilder SavedBuilder = Payload->Builder;
            ::TArray<uint8> Buffer;
            FCustomVersionContainer WrittenVersions;
            {
                FMemoryWriter Writer(Buffer);
                SavedBuilder.Serialize(Writer, ESerializeStripMode::StripData);
                WrittenVersions = Writer.GetCustomVersions();
            }
            FRegistryBuilder LoadedBuilder;
            FMemoryReader Reader(Buffer);
            Reader.SetCustomVersions(WrittenVersions);
            Reader << LoadedBuilder;
            CookedRegistry.RegisterPackagePaths(LoadedBuilder);
        }

        FPathData PathData;
        if (!CookedRegistry.TryGetPathData(Path, PathData))
        {
            return false;
        }
        bOutEpicInternalScope = PathData.IsEpicInternalScope();
        return true;
    }
};
#endif // WITH_VERSE_BPVM

namespace VerseLegacy {
#if VERSE_TEST_SCRIPT_RUNTIME
AUTORTFM_DISABLE ::TOptional<TSharedRef<ISolIdeSourceProject>>
CreateSourceProject(const TCHAR* ProjectName,
                    ISolarisModule::EBuildMode BuildMode,
                    const FVerseProjectContainer* AdditionalPackages = nullptr,
                    bool bIncrementalizeHostPackages = true);
#endif // VERSE_TEST_SCRIPT_RUNTIME

// Filter to convert the Verse dialect of VerseTestScriptCmd to Verse that can be compiled
class AUTORTFM_DISABLE CTestScriptVstFilter : public IPostVstFilter
{
public:
    CTestScriptVstFilter(bool bPrintVst) : _bPrintVst(bPrintVst) {}

    //~ Begin IPostVstFilter interface
    virtual void Filter(Verse::Vst::TNodeRef<Verse::Vst::Snippet>& VstSnippet,
                        const SBuildContext& BuildContext) override;
    //~ End IPostVstFilter interface

    //~ Begin IModuleFeature interface
    virtual int32_t GetPriority() const override
    {
        // Ensure this filter is evaluated *after* the CValidateLociVstFilter.
        return 0;
    }
    //~ End IModuleFeature interface

private:
    const bool _bPrintVst;
};

// Filter to validate that all VST nodes have valid loci
class AUTORTFM_DISABLE CValidateLociVstFilter : public IPostVstFilter
{
public:
    //~ Begin IPostVstFilter interface
    virtual void Filter(Verse::Vst::TNodeRef<Verse::Vst::Snippet>& VstSnippet,
                        const SBuildContext& BuildContext) override;
    //~ End IPostVstFilter interface

    //~ Begin IModuleFeature interface
    AUTORTFM_OPEN virtual int32_t GetPriority() const override
    {
        // Ensure this filter is evaluated *before* the CTestScriptVstFilter.
        return 1;
    }
    //~ End IModuleFeature interface
};

// Filter to validate that all AST expressions have valid types.
class AUTORTFM_DISABLE CValidateExpressionTypesFilter : public IPostSemanticAnalysisFilter
{
public:
    //~ Begin IPostSemanticAnalysisFilter interface
    virtual void FilterAst(const TSRef<CSemanticProgram>& SemanticResult,
                           const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject,
                           const SBuildContext& BuildContext,
                           const SProgramContext& ProgramContext) override;
    //~ End IPostVstFilter interface
};

// Filter to print the AST.
class AUTORTFM_DISABLE CPrintAstFilter : public IPostSemanticAnalysisFilter
{
public:
    CPrintAstFilter(bool bPrintAst) : _bPrintAst(bPrintAst) {}

    //~ Begin IPostSemanticAnalysisFilter interface
    virtual void FilterAst(const TSRef<CSemanticProgram>& SemanticResult,
                           const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject,
                           const SBuildContext& BuildContext,
                           const SProgramContext& ProgramContext) override;
    //~ End IPostVstFilter interface
private:
    const bool _bPrintAst;
};

class AUTORTFM_DISABLE CStopAfterSemanticAnalysis : public VerseLegacy::IPostSemAnalysisInjection
{
public:
    virtual bool Ingest(const VerseLegacy::TSRef<VerseLegacy::CSemanticProgram>&,
                        const VerseLegacy::SProgramContext&,
                        const VerseLegacy::SBuildContext&) override
    {
        return GState.bStopAfterSemanticAnalysis;
    }
};

// Filter to print the AST.
class AUTORTFM_DISABLE CPrintIrFilter : public IPostIrFilter
{
public:
    CPrintIrFilter(bool bPrintIr) : _bPrintIr(bPrintIr) {}

    //~ Begin IPostIrFilter interface
    virtual void FilterIr(const TSRef<CSemanticProgram>& IrResult,
                          const SBuildContext& BuildContext,
                          const SProgramContext& ProgramContext) override;
    //~ End IPostVstFilter interface
private:
    const bool _bPrintIr;
};

AUTORTFM_DISABLE void ReportCommon(const char* Message,
                                   const CUTF8String& SnippetPath,
                                   const STextRange& Range,
                                   EDiagnosticSeverity Severity = EDiagnosticSeverity::Error,
                                   EDiagnostic Diagnostic = EDiagnostic::Ok)
{
    CUTF8String FormattedMsg = SGlitch::FormattedString(Message, SnippetPath.AsCString(), Range, Severity, Diagnostic);

    ELogVerbosity Verbosity = ELogVerbosity::Display;

    switch (Severity)
    {
    case EDiagnosticSeverity::Warning:
        Verbosity = ELogVerbosity::Warning;
        break;
    case EDiagnosticSeverity::Error:
        Verbosity = ELogVerbosity::Error;
        break;
    case EDiagnosticSeverity::Info:
    case EDiagnosticSeverity::Ok:
        Verbosity = ELogVerbosity::Display;
        break;

    default:
        ULANG_ERRORF("Encountered an unexpected severity level!");
    };

    AlwaysLog(Verbosity, "%s", FormattedMsg.AsCString());
}

AUTORTFM_DISABLE void ReportError(const STextRange& Range, const char* Message)
{
    ReportCommon(Message, GState.CurrentSourceFilePath, Range);
}

AUTORTFM_DISABLE void ReportGlitch(const TSRef<SGlitch>& Glitch)
{
    ReportCommon(Glitch->_Result._Message.AsCString(),
                 Glitch->_Locus._SnippetPath,
                 Glitch->_Locus._Range,
                 Glitch->_Result.GetInfo().Severity,
                 Glitch->_Result._Id);
}

#if VERSE_TEST_SCRIPT_RUNTIME
AUTORTFM_DISABLE void ReportSolDiagnostic(const FSolDiagnostic& Diagnostic)
{
    // FDiagnosticLocus is 1-based; STextRange is 0-based and SGlitch::FormattedString re-adds +1.
    STextRange Range(FMath::Max(0, Diagnostic.Location.RowSpan.X - 1),
                     FMath::Max(0, Diagnostic.Location.ColSpan.X - 1),
                     FMath::Max(0, Diagnostic.Location.RowSpan.Y - 1),
                     FMath::Max(0, Diagnostic.Location.ColSpan.Y - 1));

    EDiagnosticSeverity Severity = EDiagnosticSeverity::Ok;

    PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS;
    switch (Diagnostic.Info.Severity)
    {
    case ::ELogVerbosity::Error:
        Severity = EDiagnosticSeverity::Error;
        break;
    case ::ELogVerbosity::Warning:
        Severity = EDiagnosticSeverity::Warning;
        break;
    case ::ELogVerbosity::Display:
        Severity = EDiagnosticSeverity::Info;
        break;
    default:
        ULANG_ERRORF("Encountered an unexpected glitch severity level!");
    };
    PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS;

    ReportCommon(TCHAR_TO_UTF8(*Diagnostic.Info.Message),
                 FULangConversionUtils::FStringToULangStr(Diagnostic.Location.FilePath),
                 Range,
                 Severity,
                 GetDiagnosticFromReferenceCode(Diagnostic.Info.ReferenceCode));
}

bool IsPredictsContextForTest()
{
    if (!verse::GetTLSPredictsClientContextNodeID().IsClient())
    {
        return false;
    }

    return true;
}

void OnScriptException(const UObject* ActiveObject, const FFrame& StackFrame, const FBlueprintExceptionInfo& Info)
{
    if (Info.GetType() == EBlueprintExceptionType::Tracepoint)
    {
        return;
    }

    // Don't report error if it occurred while executing an assert_runtime_error
    if (GState.bExpectRuntimeError ||
        (GState.CurrentAssert && GState.CurrentAssert->_AssertType ==
                                     Cases<EAssertType::AssertRuntimeError, EAssertType::AssertSuccessOrRuntimeError>))
    {
        return;
    }

    if ((Info.GetType() == EBlueprintExceptionType::AccessViolation ||
         Info.GetType() == EBlueprintExceptionType::InfiniteLoop ||
         Info.GetType() == EBlueprintExceptionType::AbortExecution) &&
        IsPredictsContextForTest())
    {
        return;
    }

    ++GState.NumErrors;

    // Don't produce our own error message if the exception occurred while not executing an assertion.
    if (GState.CurrentAssert)
    {
        const STextRange Locus = GState.CurrentAssert->_Locus;
        if (AutoRTFM::IsClosed())
        {
            // Script exceptions can be raised from inside a transaction, which a runtime error usually
            // aborts. Reporting goes through the AutoRTFM-disabled compiler diagnostics, so it is deferred
            // until the transaction completes, and runs whether it commits or aborts.
            AutoRTFM::OnComplete([Locus] { ReportError(Locus, "Unexpected runtime exception"); });
        }
        else
        {
            ReportError(Locus, "Unexpected runtime exception");
        }
    }
}

void HandleVerseRuntimeError(const Verse::ERuntimeDiagnostic Diagnostic,
                             const FText& Message,
                             const FString& RuntimeErrorText)
{
    GState.LastRuntimeError = SRuntimeErrorInfo{Diagnostic, Message.ToString()};
    GState.LastRuntimeErrorText = RuntimeErrorText;

    const ::TArray<::TPair<FString, FString>> AdditionalGameDataProperties = {
        {Verse::GenericCrashContextProjectIdTag, TEXT("d7a5c656-4d78-3a59-3eab-87909b03cf46")}, // dummy ID
        {Verse::GenericCrashContextLinkCodeTag, TEXT("0000-0000-0000")},                        // dummy code
    };

    TStringBuilder<128> ModulesString;
    ModulesString.Append(TEXT("Modules" LINE_TERMINATOR));
    ModulesString.Append(TEXT("d49de184-4430-9c1a-3e72-48bd9ff3ff70 v613" LINE_TERMINATOR)); // dummy ID and version
    const ::TArray<::TPair<FString, FString>> AdditionalGameDataSections = {
        {Verse::GenericCrashContextModulesTag, FString(ModulesString)}};

    const bool bSuccess = ISolarisModule::Get().ReportVerseRuntimeErrorToCrashReporter(
        Diagnostic, Message, {}, {}, AdditionalGameDataProperties, AdditionalGameDataSections, RuntimeErrorText);
    if (!bSuccess)
    {
        AlwaysLog(VerseLegacy::ELogVerbosity::Error, "Failed to send Verse runtime error report!");
    }
}

AUTORTFM_OPEN
void ReportVerseProfileEvents(const char* UserTag, double TimeInMs, const FProfileLocus& Locus)
{
    if (UserTag && UserTag[0] != '\0')
    {
        ULANG_LOGF(Display,
                   "%s(%ld,%ld, %ld,%ld): Profile: %s %lf ms",
                   *Locus.SnippetPath,
                   Locus.BeginRow,
                   Locus.BeginColumn,
                   Locus.EndRow,
                   Locus.EndColumn,
                   UserTag,
                   TimeInMs);
    }
    else
    {
        ULANG_LOGF(Display,
                   "%s(%ld,%ld, %ld,%ld): Profile: %lf ms",
                   *Locus.SnippetPath,
                   Locus.BeginRow,
                   Locus.BeginColumn,
                   Locus.EndRow,
                   Locus.EndColumn,
                   TimeInMs);
    }
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

template <typename IntType>
bool ParseIntLiteral(const CUTF8String& String,
                     IntType& OutValue,
                     IntType MinValue = std::numeric_limits<IntType>::min(),
                     IntType MaxValue = std::numeric_limits<IntType>::max())
{
    char* End = nullptr;
    const long long ValueAsLongLong = ::strtoll(String.AsCString(), &End, 0);
    if (ValueAsLongLong < static_cast<long long>(MinValue) || ValueAsLongLong > static_cast<long long>(MaxValue) ||
        End - String.AsCString() != String.ByteLen())
    {
        return false;
    }

    OutValue = static_cast<IntType>(ValueAsLongLong);
    return true;
}

// The parenthesized clause of an error assert: the codes of the glitches the snippet must get, in order, or `_` for
// any glitches.
struct SExpectedErrorCodes
{
    // Set by `(_)`: the snippet must get at least one glitch, whatever the codes. An absent list is a harness error
    // rather than this, and so is an empty one, because an empty list means "no glitches" on assert_link_valid.
    bool bAnyGlitches{false};
    TArray<uint16_t> Codes;
};

AUTORTFM_DISABLE bool IsCodesWildcard(const Verse::Vst::TNodeRef<Verse::Vst::Node>& ErrorNode)
{
    if (!ErrorNode->IsA<Verse::Vst::Identifier>())
    {
        return false;
    }
    const Verse::Vst::Identifier& Identifier = ErrorNode->As<Verse::Vst::Identifier>();
    return !Identifier.IsQualified() && Identifier.GetSourceText() == "_";
}

AUTORTFM_DISABLE bool ParseExpectedErrorCodes(const Verse::Vst::Macro& MacroNode,
                                              const CUTF8String& MacroName,
                                              const VerseLegacy::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& ErrorNodes,
                                              SExpectedErrorCodes& OutExpectedErrorCodes,
                                              const SBuildContext& BuildContext)
{
    // Require that there's at least one literal integer error code, or `_`.
    if (ErrorNodes.IsEmpty())
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(
                EDiagnostic::ErrSemantic_Internal,
                CUTF8String("%s's parentheses must contain at least 1 error code, or `_`.", MacroName.AsCString())),
            SGlitchLocus(&MacroNode));
        return false;
    }

    if (ErrorNodes.Num() == 1 && IsCodesWildcard(ErrorNodes[0]))
    {
        OutExpectedErrorCodes.bAnyGlitches = true;
        return true;
    }

    bool bResult = true;
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& ErrorNode : ErrorNodes)
    {
        if (IsCodesWildcard(ErrorNode))
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                              CUTF8String("%s's `_` stands for the whole code list and cannot appear beside codes.",
                                          MacroName.AsCString())),
                SGlitchLocus(&*ErrorNode));
            bResult = false;
        }
        else if (!ErrorNode->IsA<Verse::Vst::IntLiteral>())
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSemantic_Internal, "expected integer literal"),
                SGlitchLocus(&*ErrorNode));
            bResult = false;
        }
        else
        {
            // Parse the expected error code.
            Verse::Vst::IntLiteral& ExpectedErrorNode = ErrorNode->As<Verse::Vst::IntLiteral>();
            uint16_t ExpectedErrorCode = 0;
            if (!ParseIntLiteral(ExpectedErrorNode.GetStringValue(), ExpectedErrorCode))
            {
                // Require that the error code is in the right range for EDiagnostic.
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  CUTF8String("%s error code must be an integer in the range %i..%i",
                                              MacroName.AsCString(),
                                              0,
                                              UINT16_MAX)),
                    SGlitchLocus(&MacroNode));
                bResult = false;
            }
            OutExpectedErrorCodes.Codes.Add(ExpectedErrorCode);
        }
    }

    return bResult;
}

bool ParseBoolLiteral(const CUTF8String& String, bool& OutValue)
{
    static const CUTF8StringView TrueString("true"), FalseString("false");
    if (String == TrueString)
    {
        OutValue = true;
        return true;
    }
    if (String == FalseString)
    {
        OutValue = false;
        return true;
    }
    return false;
}

AUTORTFM_DISABLE void ProcessPackageOrModuleChildren(Verse::Vst::Macro& MacroNode,
                                                     Verse::Vst::Node& PackageOrModule,
                                                     const SBuildContext& BuildContext);

struct AUTORTFM_DISABLE SNamedArgument
{
    Verse::Vst::TNodeRef<Verse::Vst::Identifier> _Name;
    Verse::Vst::TNodeRef<Verse::Vst::Node> _Value;
};

AUTORTFM_DISABLE TOptional<SNamedArgument> ProcessNamedArgument(const Verse::Vst::TNodeRef<Verse::Vst::Node>& ArgNode,
                                                                const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    auto ReportMalformedArg = [&]() {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          "Malformed argument: expected named argument of the form '?Name:=Value'."),
            SGlitchLocus(ArgNode));
    };

    if (!ArgNode->IsA<Definition>())
    {
        ReportMalformedArg();
        return {};
    }

    const TNodeRef<Definition> ArgDefinition = ArgNode.As<Definition>();
    if (ArgDefinition->GetChildCount() != 2 || !ArgDefinition->GetChildren()[0]->IsA<PrePostCall>())
    {
        ReportMalformedArg();
        return {};
    }

    const TNodeRef<PrePostCall> ArgNamePrePostCall = ArgDefinition->GetChildren()[0].As<PrePostCall>();
    if (ArgNamePrePostCall->GetChildCount() != 2 ||
        ArgNamePrePostCall->GetChildren()[0]->GetTag<PrePostCall::Op>() != PrePostCall::Op::Option ||
        ArgNamePrePostCall->GetChildren()[1]->GetTag<PrePostCall::Op>() != PrePostCall::Op::Expression ||
        !ArgNamePrePostCall->GetChildren()[0]->IsA<Clause>() ||
        !ArgNamePrePostCall->GetChildren()[1]->IsA<Identifier>())
    {
        ReportMalformedArg();
        return {};
    }

    const TNodeRef<Identifier> ArgNameIdentifier = ArgNamePrePostCall->GetChildren()[1].As<Identifier>();
    if (ArgNameIdentifier->IsQualified())
    {
        ReportMalformedArg();
        return {};
    }

    if (!ArgDefinition->GetChildren()[1]->IsA<Clause>())
    {
        ReportMalformedArg();
        return {};
    }

    const TNodeRef<Clause> ArgValueClause = ArgDefinition->GetChildren()[1].As<Clause>();
    if (ArgValueClause->GetChildCount() != 1)
    {
        ReportMalformedArg();
        return {};
    }
    const TNodeRef<Node>& ArgValueNode = ArgValueClause->GetChildren()[0];

    return TOptional<SNamedArgument>{SNamedArgument{ArgNameIdentifier, ArgValueNode}};
}

// `GetClause(N)` is an unchecked index into the child array, so every caller that indexes a
// `vpackage` or `vmodule` macro must check its arity first or a malformed one aborts the process.
AUTORTFM_DISABLE bool IsWellFormedPackageMacro(const Verse::Vst::Macro& MacroNode)
{
    using namespace Verse::Vst;

    return MacroNode.GetChildCount() == 3 && MacroNode.GetClause(0)->GetChildCount() >= 2 &&
           MacroNode.GetClause(0)->GetChildren()[0]->IsA<Identifier>() &&
           (MacroNode.GetClause(0)->GetChildren()[1]->IsA<PathLiteral>() ||
            MacroNode.GetClause(0)->GetChildren()[1]->IsA<StringLiteral>());
}

AUTORTFM_DISABLE bool IsWellFormedModuleMacro(const Verse::Vst::Macro& MacroNode)
{
    using namespace Verse::Vst;

    return MacroNode.GetChildCount() == 3 && MacroNode.GetClause(0)->GetChildCount() == 1 &&
           MacroNode.GetClause(0)->GetChildren()[0]->IsA<Identifier>();
}

AUTORTFM_DISABLE void
ProcessPackageMacro(Verse::Vst::Macro& MacroNode, Verse::Vst::Project& ProjectNode, const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    if (!IsWellFormedPackageMacro(MacroNode))
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' macro."), SGlitchLocus(&MacroNode));
    }
    else
    {
        Clause& SettingsClause = *MacroNode.GetClause(0);

        // Handle the optional parameters.
        // Examples:
        // vpackage(P, /Verse.org/VerseTests/Module, ?Scope:=InternalAPI) {...}
        // vpackage(P, /Verse.org/VerseTests/Module, ?Role:=GeneralCompatConstraint, ?Scope:=InternalAPI) {...}
        // vpackage(P, /Verse.org/VerseTests/Module, ?VerseVersion:=1) {...}
        TOptional<EPackageRole> MaybeRole;
        TOptional<EVerseScope> MaybeVerseScope;
        TOptional<TArray<VerseLegacy::CUTF8String>> MaybeDependencies;
        TOptional<TArray<VerseLegacy::CUTF8String>> MaybeRootModuleScopes;
        TOptional<uint32_t> MaybeVerseVersion;
        TOptional<uint32_t> MaybeUploadedAtFNVersion;
        TOptional<bool> MaybeAllowExperimental;
        TOptional<bool> MaybeEnableAssetRedirectorReflection;
        TOptional<EAssetAccessSpecifier> MaybeAssetAccessSpecifier;
        TOptional<TArray<VerseLegacy::CUTF8String>> MaybeAdditionalScopedAccessPaths;
        TOptional<bool> MaybeAllowNative;
        TOptional<EVersePackageType> MaybePackageType;
        for (int ArgIndex = 2; ArgIndex < SettingsClause.GetChildCount(); ++ArgIndex)
        {
            TOptional<SNamedArgument> NamedArgument =
                ProcessNamedArgument(SettingsClause.GetChildren()[ArgIndex], BuildContext);
            if (!NamedArgument)
            {
                return;
            }
            const TNodeRef<Identifier>& ArgNameIdentifier = NamedArgument->_Name;
            const TNodeRef<Node>& ArgValueNode = NamedArgument->_Value;

            if (ArgNameIdentifier->GetSourceText() == "Dependencies")
            {
                // Handle ?Dependencies:=(Id0, Id1, ..., IdN)
                if (ArgValueNode->IsA<Parens>())
                {
                    TArray<VerseLegacy::CUTF8String> Dependencies;
                    for (const TNodeRef<Node>& DependencyNameNode : ArgValueNode->As<Parens>().GetChildren())
                    {
                        if (DependencyNameNode->IsA<Identifier>())
                        {
                            Dependencies.Add(DependencyNameNode->As<Identifier>().GetSourceText());
                        }
                        else if (DependencyNameNode->IsA<StringLiteral>())
                        {
                            Dependencies.Add(DependencyNameNode->As<StringLiteral>().GetSourceText());
                        }
                        else
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                              "Malformed 'vpackage' dependency name."),
                                SGlitchLocus(DependencyNameNode));
                        }
                    }
                    MaybeDependencies = Move(Dependencies);
                }
                if (!MaybeDependencies.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' dependencies field."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "RootModuleScopes")
            {
                // Handle ?RootModuleScopes:=(/Path/One, /Path/Two, ..., "/Path/N")
                if (ArgValueNode->IsA<Parens>())
                {
                    TArray<VerseLegacy::CUTF8String> RootModuleScopes;
                    for (const TNodeRef<Node>& RootModuleScopeNode : ArgValueNode->As<Parens>().GetChildren())
                    {
                        if (RootModuleScopeNode->IsA<PathLiteral>())
                        {
                            RootModuleScopes.Add(RootModuleScopeNode->As<PathLiteral>().GetSourceText());
                        }
                        else if (RootModuleScopeNode->IsA<StringLiteral>())
                        {
                            RootModuleScopes.Add(RootModuleScopeNode->As<StringLiteral>().GetSourceText());
                        }
                        else
                        {
                            // Ignoring a malformed path could silently widen access, so reject the whole package.
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' root module scope path."),
                                SGlitchLocus(RootModuleScopeNode));
                            return;
                        }
                    }
                    MaybeRootModuleScopes = Move(RootModuleScopes);
                }
                if (!MaybeRootModuleScopes.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' RootModuleScopes field."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "Role")
            {
                // Handle ?Role:=Identifier
                if (ArgValueNode->IsA<Identifier>())
                {
                    MaybeRole = ToPackageRole(ArgValueNode->As<Identifier>().GetSourceText());
                }
                if (!MaybeRole.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' role value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "Scope")
            {
                // Handle ?Scope:=Identifier
                if (ArgValueNode->IsA<Identifier>())
                {
                    MaybeVerseScope = ToVerseScope(ArgValueNode->As<Identifier>().GetSourceText());
                }
                if (!MaybeVerseScope.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' scope value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "VerseVersion")
            {
                // Handle ?VerseVersion:=Integer
                if (const IntLiteral* ArgValueIntLiteral = ArgValueNode->AsNullable<IntLiteral>())
                {
                    uint32_t VerseVersion = 0;
                    if (ParseIntLiteral(ArgValueIntLiteral->GetStringValue(),
                                        VerseVersion,
                                        Verse::Version::Minimum,
                                        Verse::Version::Maximum))
                    {
                        MaybeVerseVersion = VerseVersion;
                    }
                    else
                    {
                        // Require that the version is in the right range.
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSystem_InvalidVerseVersion,
                                          CUTF8String("VerseVersion must be an integer in the range %u..%u",
                                                      Verse::Version::Minimum,
                                                      Verse::Version::Maximum)),
                            SGlitchLocus(ArgValueNode));
                    }
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(SGlitchResult(EDiagnostic::ErrSystem_InvalidVerseVersion,
                                                                          "Malformed 'vpackage' version value."),
                                                            SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "UploadedAtFNVersion")
            {
                // Handle ?UploadedAtFNVersion:=<uint32_t>
                if (ArgValueNode->IsA<IntLiteral>())
                {
                    const CUTF8String& VersionAsText = ArgValueNode->As<IntLiteral>().GetSourceText();
                    if (VersionAsText.IsFilled())
                    {
                        MaybeUploadedAtFNVersion.Emplace(
                            FCString::Atoi(*FULangConversionUtils::ULangStrToFString(VersionAsText)));
                    }
                }
                if (!MaybeUploadedAtFNVersion.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(
                            EDiagnostic::ErrSemantic_Internal,
                            "Malformed 'vpackage' UploadedAtFNVersion value. Expected an integer representing the "
                            "Fortnite release version (without the dot separator for the major/minor version)."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "AllowExperimental")
            {
                // Handle ?AllowExperimental:=(true|false)
                bool bAllowExperimental = bDefaultAllowExperimental;
                if (ArgValueNode->IsA<Identifier>() &&
                    ParseBoolLiteral(ArgValueNode->As<Identifier>().GetSourceText(), bAllowExperimental))
                {
                    MaybeAllowExperimental = bAllowExperimental;
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "Malformed 'vpackage' AllowExperimental value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "EnableAssetRedirectorReflection")
            {
                // Handle ?EnableAssetRedirectorReflection:=(true|false)
                bool bEnableAssetRedirectorReflection = false;
                if (ArgValueNode->IsA<Identifier>() &&
                    ParseBoolLiteral(ArgValueNode->As<Identifier>().GetSourceText(), bEnableAssetRedirectorReflection))
                {
                    MaybeEnableAssetRedirectorReflection = bEnableAssetRedirectorReflection;
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "Malformed 'vpackage' EnableAssetRedirectorReflection value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "DefaultAssetAccessSpecifier")
            {
                // Handle ?DefaultAssetAccessSpecifier:=Private|EpicInternal
                if (ArgValueNode->IsA<Identifier>())
                {
                    MaybeAssetAccessSpecifier = ToAssetAccessSpecifier(ArgValueNode->As<Identifier>().GetSourceText());
                }
                if (!MaybeAssetAccessSpecifier.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "Malformed 'vpackage' asset access specifier value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "AdditionalScopedAccessPaths")
            {
                // Handle ?AdditionalScopedAccessPaths:=(/Path/One, /Path/Two, ..., "/Path/N")
                if (ArgValueNode->IsA<Parens>())
                {
                    TArray<VerseLegacy::CUTF8String> ScopedAccessPaths;
                    for (const TNodeRef<Node>& ScopedAccessPathNode : ArgValueNode->As<Parens>().GetChildren())
                    {
                        if (ScopedAccessPathNode->IsA<PathLiteral>())
                        {
                            ScopedAccessPaths.Add(ScopedAccessPathNode->As<PathLiteral>().GetSourceText());
                        }
                        else if (ScopedAccessPathNode->IsA<StringLiteral>())
                        {
                            ScopedAccessPaths.Add(ScopedAccessPathNode->As<StringLiteral>().GetSourceText());
                        }
                        else
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                              "Malformed 'vpackage' additional scoped access path."),
                                SGlitchLocus(ScopedAccessPathNode));
                        }
                    }
                    MaybeAdditionalScopedAccessPaths = Move(ScopedAccessPaths);
                }
                if (!MaybeAdditionalScopedAccessPaths.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "Malformed 'vpackage' AdditionalScopedAccessPaths field."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "AllowNative")
            {
                // Handle ?AllowNative:=(true|false)
                bool bAllowNative = false;
                if (ArgValueNode->IsA<Identifier>() &&
                    ParseBoolLiteral(ArgValueNode->As<Identifier>().GetSourceText(), bAllowNative))
                {
                    MaybeAllowNative = bAllowNative;
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' AllowNative value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else if (ArgNameIdentifier->GetSourceText() == "PackageType")
            {
                // Handle ?PackageType:=Identifier
                if (ArgValueNode->IsA<Identifier>())
                {
                    ::TOptional<EVersePackageType> MaybeUEPackageType = ToVersePackageType(
                        FULangConversionUtils::ULangStrToFString(ArgValueNode->As<Identifier>().GetSourceText()));
                    if (MaybeUEPackageType)
                    {
                        MaybePackageType = MaybeUEPackageType.GetValue();
                    }
                }
                if (!MaybePackageType.IsSet())
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vpackage' package type value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(
                        EDiagnostic::ErrSemantic_Internal,
                        CUTF8String(
                            "Unknown 'vpackage' named argument '%s'. Known named arguments: "
                            "AdditionalScopedAccessPaths, AllowExperimental, AllowNative, DefaultAssetAccessSpecifier, "
                            "Dependencies, EnableAssetRedirectorReflection, PackageType, Role, RootModuleScopes, Scope, "
                            "UploadedAtFNVersion, and VerseVersion.",
                            ArgNameIdentifier->GetSourceText().AsCString())),
                    SGlitchLocus(ArgNameIdentifier));
                return;
            }
        }

        // Create new package node
        CUTF8String PackageName = SettingsClause.GetChildren()[0]->As<Identifier>().GetSourceText();
        if (MaybePackageType.Get(EVersePackageType::Content) == EVersePackageType::Assets)
        {
            PackageName =
                CUTF8String("%s/%s", PackageName.AsCString(), Verse::Names::GetAssetsSubPathForPackageName<UTF8CHAR>());
        }
        TNodeRef<Package> NewPackage = TNodeRef<Package>::New(PackageName);
        NewPackage->SetWhence(MacroNode.Whence());

        if (SettingsClause.GetChildren()[1]->IsA<PathLiteral>())
        {
            NewPackage->_VersePath = SettingsClause.GetChildren()[1]->As<PathLiteral>().GetSourceText();
        }
        else if (SettingsClause.GetChildren()[1]->IsA<StringLiteral>())
        {
            NewPackage->_VersePath = SettingsClause.GetChildren()[1]->As<StringLiteral>().GetSourceText();
        }
        else
        {
            // Shouldn't be reachable due to the checks at the beginning of the function.
            ULANG_UNREACHABLE();
        }

        if (MaybeRole)
        {
            NewPackage->_Role = *MaybeRole;
        }

        if (MaybeVerseScope)
        {
            NewPackage->_VerseScope = *MaybeVerseScope;
        }

        if (MaybeDependencies)
        {
            NewPackage->_DependencyPackages = *MaybeDependencies;
        }

        if (MaybeRootModuleScopes)
        {
            NewPackage->_RootModuleScopes = *MaybeRootModuleScopes;
        }

        if (MaybeUploadedAtFNVersion)
        {
            NewPackage->_UploadedAtFNVersion = *MaybeUploadedAtFNVersion;
        }

        if (MaybePackageType.Get(EVersePackageType::Content) == EVersePackageType::Assets)
        {
            NewPackage->_bTreatModulesAsImplicit = true;
        }

        if (MaybeAllowExperimental)
        {
            NewPackage->_bAllowExperimental = *MaybeAllowExperimental;
        }

        if (MaybeEnableAssetRedirectorReflection)
        {
            NewPackage->_bEnableAssetRedirectorReflection = *MaybeEnableAssetRedirectorReflection;
        }

        if (MaybeAssetAccessSpecifier)
        {
            NewPackage->_DefaultAssetAccessSpecifier = *MaybeAssetAccessSpecifier;
        }

        if (MaybeAdditionalScopedAccessPaths)
        {
            NewPackage->_AdditionalScopedAccessPaths = *MaybeAdditionalScopedAccessPaths;
        }

        if (MaybeAllowNative && *MaybeAllowNative)
        {
            // Set a fake VNI destination directory to indicate that this package allows native bindings
            NewPackage->_VniDestDir = "Dummy";
        }

        NewPackage->_VerseVersion = MaybeVerseVersion;

        ProjectNode.AppendChild(NewPackage);

        // Process the package children.
        ProcessPackageOrModuleChildren(MacroNode, *NewPackage, BuildContext);
    }
}

AUTORTFM_DISABLE void
ProcessModuleMacro(Verse::Vst::Macro& MacroNode, Verse::Vst::Node& ParentNode, const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    if (!IsWellFormedModuleMacro(MacroNode))
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'vmodule' macro."), SGlitchLocus(&MacroNode));
    }
    else
    {
        // Create new module node
        const CUTF8String ModuleName = MacroNode.GetClause(0)->GetChildren()[0]->As<Identifier>().GetSourceText();
        TNodeRef<Module> NewModule = TNodeRef<Module>::New(ModuleName);
        NewModule->SetWhence(MacroNode.Whence());
        // Mark as a vmodule file so the module is public
        NewModule->_FilePath = CUTF8String("%s.vmodule", ModuleName.AsCString());
        ParentNode.AppendChild(NewModule);

        // Process the module children.
        ProcessPackageOrModuleChildren(MacroNode, *NewModule, BuildContext);
    }
}

AUTORTFM_DISABLE void ParseAssertOptions(Verse::Vst::Macro& MacroNode,
                                         const CUTF8String& MacroName,
                                         TArray<CUTF8String>& OutAssertOptions,
                                         ::TOptional<Verse::ERuntimeDiagnostic>& OutExpectedRuntimeError,
                                         const SBuildContext& BuildContext);

// Scan the source text of an `assert_bytecode` block for `CHECK:` directives written in Verse line comments,
// e.g. `# CHECK: [[DST:r[0-9]+]] = Add(...)`. The text following `CHECK:` (trimmed of surrounding whitespace,
// but otherwise kept verbatim) is appended to OutChecks in source order.
void ParseBytecodeCheckDirectives(const CUTF8StringView& BlockSource, TArray<CUTF8String>& OutChecks)
{
    static const CUTF8StringView Marker("CHECK:");
    const auto IsWhitespace = [](UTF8Char Char) { return Char == ' ' || Char == '\t' || Char == '\r' || Char == '\n'; };

    CUTF8StringView Remaining = BlockSource;
    while (!Remaining.IsEmpty())
    {
        // Find the end of the current line.
        int32_t LineEnd = 0;
        while (LineEnd < Remaining.ByteLen() && Remaining[LineEnd] != '\n')
        {
            ++LineEnd;
        }
        const CUTF8StringView Line = Remaining.SubView(0, LineEnd);

        // A `CHECK:` directive may appear anywhere in the line (it lives inside a `#` comment); take the text
        // following the marker as the pattern, trimming surrounding whitespace.
        const int32_t MarkerPos = Line.Find(Marker);
        if (MarkerPos != IndexNone)
        {
            int32_t Start = MarkerPos + static_cast<int32_t>(Marker.ByteLen());
            int32_t End = Line.ByteLen();
            while (Start < End && IsWhitespace(Line[Start]))
            {
                ++Start;
            }
            while (End > Start && IsWhitespace(Line[End - 1]))
            {
                --End;
            }
            if (End > Start)
            {
                OutChecks.Add(CUTF8String(Line.SubView(Start, End - Start)));
            }
        }

        // Advance past this line (and the trailing newline, if any).
        const int32_t Advance = LineEnd < Remaining.ByteLen() ? LineEnd + 1 : LineEnd;
        Remaining = Remaining.SubView(Advance, Remaining.ByteLen() - Advance);
    }
}

// A minimal pattern matcher for bytecode `# CHECK:` directives. ICU is disabled for this target (so UE's
// FRegexMatcher is a no-op stub), and we only need a tiny feature set, so each CHECK pattern is compiled into
// a list of atoms and matched with a small backtracking matcher of our own.
//
// Inside `{{...}}` and `[[NAME:...]]` the supported mini-regex syntax is:
//   .            matches any single character
//   [abc] [a-z]  character class (literal members and ranges; a leading ^ negates)
//   * +          greedy quantifier on the preceding `.`, literal, or class
//   <other>      matches that literal character
// In the surrounding pattern text, runs of whitespace match one-or-more whitespace, `[[NAME:re]]` captures the
// matched text into NAME, `[[NAME]]` substitutes a previously-captured value, and all else matches literally.
#if VERSE_TEST_SCRIPT_RUNTIME
struct FCheckAtom
{
    enum class EKind : uint8
    {
        Literal,       // matches Ch
        AnyChar,       // matches any character
        CharClass,     // matches a character covered by Ranges (negated if bNegated)
        WhitespaceRun, // matches one or more whitespace characters
        CaptureBegin,  // zero-width: records the capture start for CaptureIndex
        CaptureEnd,    // zero-width: records the capture end for CaptureIndex
    };
    enum class EQuant : uint8
    {
        One,
        Star,
        Plus
    };

    EKind Kind = EKind::Literal;
    EQuant Quant = EQuant::One;
    TCHAR Ch = 0;
    bool bNegated = false;
    int32 CaptureIndex = INDEX_NONE;
    ::TArray<TPair<TCHAR, TCHAR>> Ranges;
};

bool CheckAtomMatchesChar(const FCheckAtom& Atom, TCHAR Char)
{
    switch (Atom.Kind)
    {
    case FCheckAtom::EKind::Literal:
        return Char == Atom.Ch;
    case FCheckAtom::EKind::AnyChar:
        return true;
    case FCheckAtom::EKind::CharClass: {
        bool bInSet = false;
        for (const TPair<TCHAR, TCHAR>& Range : Atom.Ranges)
        {
            if (Char >= Range.Key && Char <= Range.Value)
            {
                bInSet = true;
                break;
            }
        }
        return Atom.bNegated ? !bInSet : bInSet;
    }
    default:
        return false;
    }
}

// Recursive backtracking match of Atoms[AtomIndex..] against Input starting at Pos.
bool MatchCheckAtoms(const ::TArray<FCheckAtom>& Atoms,
                     int32 AtomIndex,
                     const FString& Input,
                     int32 Pos,
                     ::TArray<int32>& CaptureStart,
                     ::TArray<int32>& CaptureEnd)
{
    if (AtomIndex == Atoms.Num())
    {
        return true;
    }

    const FCheckAtom& Atom = Atoms[AtomIndex];
    const int32 Len = Input.Len();

    switch (Atom.Kind)
    {
    case FCheckAtom::EKind::CaptureBegin:
        CaptureStart[Atom.CaptureIndex] = Pos;
        return MatchCheckAtoms(Atoms, AtomIndex + 1, Input, Pos, CaptureStart, CaptureEnd);
    case FCheckAtom::EKind::CaptureEnd:
        CaptureEnd[Atom.CaptureIndex] = Pos;
        return MatchCheckAtoms(Atoms, AtomIndex + 1, Input, Pos, CaptureStart, CaptureEnd);
    case FCheckAtom::EKind::WhitespaceRun: {
        int32 MaxRun = 0;
        while (Pos + MaxRun < Len && FChar::IsWhitespace(Input[Pos + MaxRun]))
        {
            ++MaxRun;
        }
        for (int32 Run = MaxRun; Run >= 1; --Run) // one-or-more, greedy with backtracking
        {
            if (MatchCheckAtoms(Atoms, AtomIndex + 1, Input, Pos + Run, CaptureStart, CaptureEnd))
            {
                return true;
            }
        }
        return false;
    }
    default: {
        int32 MaxRun = 0;
        while (Pos + MaxRun < Len && CheckAtomMatchesChar(Atom, Input[Pos + MaxRun]))
        {
            ++MaxRun;
        }
        if (Atom.Quant == FCheckAtom::EQuant::One)
        {
            return MaxRun >= 1 && MatchCheckAtoms(Atoms, AtomIndex + 1, Input, Pos + 1, CaptureStart, CaptureEnd);
        }
        const int32 MinRun = (Atom.Quant == FCheckAtom::EQuant::Plus) ? 1 : 0;
        for (int32 Run = MaxRun; Run >= MinRun; --Run) // greedy with backtracking
        {
            if (MatchCheckAtoms(Atoms, AtomIndex + 1, Input, Pos + Run, CaptureStart, CaptureEnd))
            {
                return true;
            }
        }
        return false;
    }
    }
}

// Search for Atoms anywhere within Line. On a match, fills OutCaptureValues with the captured text for each of
// NumCaptures capture groups.
bool SearchCheckAtoms(const ::TArray<FCheckAtom>& Atoms,
                      int32 NumCaptures,
                      const FString& Line,
                      ::TArray<FString>& OutCaptureValues)
{
    for (int32 Start = 0; Start <= Line.Len(); ++Start)
    {
        ::TArray<int32> CaptureStart;
        ::TArray<int32> CaptureEnd;
        CaptureStart.Init(INDEX_NONE, NumCaptures);
        CaptureEnd.Init(INDEX_NONE, NumCaptures);
        if (MatchCheckAtoms(Atoms, 0, Line, Start, CaptureStart, CaptureEnd))
        {
            OutCaptureValues.Reset();
            for (int32 Index = 0; Index < NumCaptures; ++Index)
            {
                const int32 CapBegin = CaptureStart[Index];
                const int32 CapStop = CaptureEnd[Index];
                OutCaptureValues.Add((CapBegin != INDEX_NONE && CapStop >= CapBegin)
                                         ? Line.Mid(CapBegin, CapStop - CapBegin)
                                         : FString());
            }
            return true;
        }
    }
    return false;
}

// Compile the mini-regex in Pattern[Begin, End) into atoms appended to Out. Returns false on malformed input.
bool CompileCheckRegex(const FString& Pattern, int32 Begin, int32 End, ::TArray<FCheckAtom>& Out, FString& OutError)
{
    int32 Index = Begin;
    while (Index < End)
    {
        FCheckAtom Atom;
        const TCHAR Char = Pattern[Index];
        if (Char == TEXT('.'))
        {
            Atom.Kind = FCheckAtom::EKind::AnyChar;
            ++Index;
        }
        else if (Char == TEXT('['))
        {
            Atom.Kind = FCheckAtom::EKind::CharClass;
            ++Index;
            if (Index < End && Pattern[Index] == TEXT('^'))
            {
                Atom.bNegated = true;
                ++Index;
            }
            bool bClosed = false;
            while (Index < End)
            {
                if (Pattern[Index] == TEXT(']'))
                {
                    bClosed = true;
                    ++Index;
                    break;
                }
                const TCHAR Lo = Pattern[Index];
                if (Index + 2 < End && Pattern[Index + 1] == TEXT('-') && Pattern[Index + 2] != TEXT(']'))
                {
                    Atom.Ranges.Emplace(Lo, Pattern[Index + 2]);
                    Index += 3;
                }
                else
                {
                    Atom.Ranges.Emplace(Lo, Lo);
                    ++Index;
                }
            }
            if (!bClosed)
            {
                OutError = TEXT("unterminated '[' character class in CHECK pattern");
                return false;
            }
        }
        else
        {
            Atom.Kind = FCheckAtom::EKind::Literal;
            Atom.Ch = Char;
            ++Index;
        }

        if (Index < End && (Pattern[Index] == TEXT('*') || Pattern[Index] == TEXT('+')))
        {
            Atom.Quant = (Pattern[Index] == TEXT('*')) ? FCheckAtom::EQuant::Star : FCheckAtom::EQuant::Plus;
            ++Index;
        }
        Out.Add(MoveTemp(Atom));
    }
    return true;
}

// Compile a full CHECK pattern (literal text, whitespace runs, `{{...}}`, `[[NAME:...]]`, `[[NAME]]`) into atoms.
// OutCaptureNames lists the variables defined by this pattern, in capture-index order. Returns false (with
// OutError populated) if the pattern is malformed or uses an undefined variable.
bool CompileCheckPattern(const FString& Pattern,
                         const ::TMap<FString, FString>& BoundVars,
                         ::TArray<FCheckAtom>& Out,
                         ::TArray<FString>& OutCaptureNames,
                         FString& OutError)
{
    const int32 Len = Pattern.Len();
    int32 Index = 0;
    while (Index < Len)
    {
        const TCHAR Char = Pattern[Index];
        if (Char == TEXT('{') && Index + 1 < Len && Pattern[Index + 1] == TEXT('{'))
        {
            const int32 Close = Pattern.Find(TEXT("}}"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 2);
            if (Close == INDEX_NONE)
            {
                OutError = TEXT("unterminated '{{' in CHECK pattern");
                return false;
            }
            if (!CompileCheckRegex(Pattern, Index + 2, Close, Out, OutError))
            {
                return false;
            }
            Index = Close + 2;
        }
        else if (Char == TEXT('[') && Index + 1 < Len && Pattern[Index + 1] == TEXT('['))
        {
            const int32 Close = Pattern.Find(TEXT("]]"), ESearchCase::CaseSensitive, ESearchDir::FromStart, Index + 2);
            if (Close == INDEX_NONE)
            {
                OutError = TEXT("unterminated '[[' in CHECK pattern");
                return false;
            }
            const FString Inner = Pattern.Mid(Index + 2, Close - (Index + 2));
            int32 ColonPos = INDEX_NONE;
            if (Inner.FindChar(TEXT(':'), ColonPos))
            {
                // [[NAME:re]] - capture the matched text of `re` into NAME.
                const int32 CaptureIndex = OutCaptureNames.Num();
                OutCaptureNames.Add(Inner.Left(ColonPos));

                FCheckAtom BeginAtom;
                BeginAtom.Kind = FCheckAtom::EKind::CaptureBegin;
                BeginAtom.CaptureIndex = CaptureIndex;
                Out.Add(BeginAtom);

                if (!CompileCheckRegex(Pattern, Index + 2 + ColonPos + 1, Close, Out, OutError))
                {
                    return false;
                }

                FCheckAtom EndAtom;
                EndAtom.Kind = FCheckAtom::EKind::CaptureEnd;
                EndAtom.CaptureIndex = CaptureIndex;
                Out.Add(EndAtom);
            }
            else
            {
                // [[NAME]] - substitute a previously-bound value as literal text.
                const FString* Value = BoundVars.Find(Inner);
                if (!Value)
                {
                    OutError = FString::Printf(TEXT("CHECK pattern uses undefined variable '[[%s]]'"), *Inner);
                    return false;
                }
                for (const TCHAR ValueChar : *Value)
                {
                    FCheckAtom Atom;
                    Atom.Kind = FCheckAtom::EKind::Literal;
                    Atom.Ch = ValueChar;
                    Out.Add(Atom);
                }
            }
            Index = Close + 2;
        }
        else if (FChar::IsWhitespace(Char))
        {
            FCheckAtom Atom;
            Atom.Kind = FCheckAtom::EKind::WhitespaceRun;
            Out.Add(Atom);
            while (Index < Len && FChar::IsWhitespace(Pattern[Index]))
            {
                ++Index;
            }
        }
        else
        {
            FCheckAtom Atom;
            Atom.Kind = FCheckAtom::EKind::Literal;
            Atom.Ch = Char;
            Out.Add(Atom);
            ++Index;
        }
    }
    return true;
}

// Verify that each `CHECK` pattern matches, in order, on distinct lines of the disassembled bytecode. A pattern
// matches a line if it is found anywhere within that line. Variables persist across the CHECK directives of a
// single `assert_bytecode`, so a register captured on one line can be matched against on a later line. Returns
// true on success; on failure, OutError describes the first directive that failed.
bool RunBytecodeChecks(const FString& Disassembly, const TArray<CUTF8String>& Checks, CUTF8String& OutError)
{
    if (Checks.IsEmpty())
    {
        OutError = "`assert_bytecode` block contains no `# CHECK:` directives.";
        return false;
    }

    const CUTF8String DisassemblyUtf8 = FULangConversionUtils::FStringToULangStr(Disassembly);

    ::TArray<FString> Lines;
    Disassembly.ParseIntoArrayLines(Lines, /*InCullEmpty*/ false);

    ::TMap<FString, FString> BoundVars;
    int32 LineIndex = 0;
    for (const CUTF8String& Check : Checks)
    {
        const FString Pattern = FULangConversionUtils::ULangStrToFString(Check);

        ::TArray<FCheckAtom> Atoms;
        ::TArray<FString> CaptureNames;
        FString CompileError;
        if (!CompileCheckPattern(Pattern, BoundVars, Atoms, CaptureNames, CompileError))
        {
            OutError = CUTF8String("Invalid CHECK pattern:\n  CHECK: %s\n%s",
                                   Check.AsCString(),
                                   *FULangConversionUtils::FStringToULangStr(CompileError));
            return false;
        }

        bool bFound = false;
        for (; LineIndex < Lines.Num(); ++LineIndex)
        {
            ::TArray<FString> CaptureValues;
            if (SearchCheckAtoms(Atoms, CaptureNames.Num(), Lines[LineIndex], CaptureValues))
            {
                // Bind any variables this pattern defined.
                for (int32 Index = 0; Index < CaptureNames.Num(); ++Index)
                {
                    BoundVars.Add(CaptureNames[Index], CaptureValues[Index]);
                }
                bFound = true;
                ++LineIndex; // CHECK directives must match in order, on distinct lines.
                break;
            }
        }
        if (!bFound)
        {
            OutError =
                CUTF8String("CHECK: pattern not found in remaining bytecode:\n  CHECK: %s\nFull disassembly:\n%s",
                            Check.AsCString(),
                            DisassemblyUtf8.AsCString());
            return false;
        }
    }

    return true;
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

// Builds the `<decides>` thunk function for an evaluation assert macro, appends it to NewParent, and returns
// the SAssert record needed to execute it later. Returns unset on a malformed macro (a glitch is reported).
AUTORTFM_DISABLE VerseLegacy::TOptional<SAssert> MakeEvaluationAssert(Verse::Vst::TNodeRef<Verse::Vst::Node> NewParent,
                                                                const CUTF8String& MacroName,
                                                                Verse::Vst::Macro& MacroNode,
                                                                const CUTF8String& AssertFunctionName,
                                                                const CUTF8String& ParentModuleName,
                                                                const CUTF8String& ParentPackageName,
                                                                const CUTF8String& ParentPackageVersePath,
                                                                const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    // Validate the macro has a single clause containing 1+ children.
    TArray<VerseLegacy::CUTF8String> AssertOptions;
    ::TOptional<Verse::ERuntimeDiagnostic> ExpectedRuntimeError;
    if (MacroNode.GetChildCount() == 3)
    {
        ParseAssertOptions(MacroNode, MacroName, AssertOptions, ExpectedRuntimeError, BuildContext);
    }
    else if (MacroNode.GetChildCount() != 2)
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal, "'assert' macro must have exactly 1 clause."),
            SGlitchLocus(&MacroNode));
        return {};
    }

    const TNodeRef<Clause> AssertThunkBody =
        MacroNode.GetChildCount() == 3 ? MacroNode.TakeClause(1) : MacroNode.TakeClause(0);
    if (AssertThunkBody->GetChildCount() == 0)
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          "'assert' macro clause must contain at least one expression."),
            SGlitchLocus(AssertThunkBody));
    }
    else if (AssertThunkBody->GetTag<vsyntax::res_t>() != vsyntax::res_none)
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          "'assert' macro clause must not be preceded by a keyword."),
            SGlitchLocus(AssertThunkBody));
    }
    else
    {
        // Move the assert condition to an if expression that converts false|any to false|true.
        // if(<condition>) {return true } else {return false}

        const auto AssertThunkCall = TNodeRef<PrePostCall>::New(
            TNodeRef<Identifier>::New(AssertFunctionName, MacroNode.Whence()), MacroNode.Whence());
        AssertThunkCall->AppendCallArgs(false,
                                        TNodeRef<Clause>::New(MacroNode.Whence(), Clause::EForm::NoSemicolonOrNewline));
        AssertThunkCall->AppendAux(
            TNodeRef<Clause>::New(TNodeRef<Identifier>::New("decides", MacroNode.Whence()).As<Node>(),
                                  MacroNode.Whence(),
                                  Clause::EForm::IsAppendAttributeHolder));
        TNodeRef<Definition> AssertThunkDef = TNodeRef<Definition>::New(
            MacroNode.Whence(),
            TNodeRef<TypeSpec>::New(
                MacroNode.Whence(), AssertThunkCall, TNodeRef<Identifier>::New("void", MacroNode.Whence())),
            AssertThunkBody);

        EAssertType AssertType;
        TArray<CUTF8String> BytecodeChecks;
        if (MacroName == "assert")
        {
            AssertType = EAssertType::Assert;
        }
        else if (MacroName == "assert_runtime_error")
        {
            AssertType = EAssertType::AssertRuntimeError;
        }
        else if (MacroName == "assert_bytecode")
        {
            AssertType = EAssertType::AssertBytecode;

            // Collect the `# CHECK:` directives from the raw source text of the block. The comments are
            // stripped from the compiled code, but remain in the original source which we scan here.
            if (const CUTF8String* FileSource = GState.PathToSource.Find(GState.CurrentSourceFilePath))
            {
                const CUTF8StringView BlockSource =
                    TextRangeToStringView(FileSource->ToStringView(), AssertThunkBody->Whence());
                ParseBytecodeCheckDirectives(BlockSource, BytecodeChecks);
            }

            if (BytecodeChecks.IsEmpty())
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  "'assert_bytecode' block must contain at least one `# CHECK:` directive."),
                    SGlitchLocus(AssertThunkBody));
            }
        }
        else
        {
            ULANG_ASSERT(MacroName == "assert_success_or_runtime_error");
            AssertType = EAssertType::AssertSuccessOrRuntimeError;
        }
        NewParent->AppendChild(AssertThunkDef);
        return SAssert{AssertOptions,
                       ExpectedRuntimeError,
                       AssertType,
                       MacroNode.Whence(),
                       ParentPackageName,
                       ParentPackageVersePath,
                       ParentModuleName,
                       AssertFunctionName,
                       Move(BytecodeChecks)};
    }
    return {};
}

AUTORTFM_DISABLE void ProcessEvaluationAssertMacro(Verse::Vst::TNodeRef<Verse::Vst::Node> NewParent,
                                                   const CUTF8String& MacroName,
                                                   Verse::Vst::Macro& MacroNode,
                                                   const CUTF8String& ParentModuleName,
                                                   const CUTF8String& ParentPackageName,
                                                   const CUTF8String& ParentPackageVersePath,
                                                   const SBuildContext& BuildContext)
{
    const CUTF8String AssertFunctionName("assert%d", GState.Asserts.Num());
    if (VerseLegacy::TOptional<SAssert> Assert = MakeEvaluationAssert(NewParent,
                                                                MacroName,
                                                                MacroNode,
                                                                AssertFunctionName,
                                                                ParentModuleName,
                                                                ParentPackageName,
                                                                ParentPackageVersePath,
                                                                BuildContext))
    {
        GState.Asserts.Add(Move(*Assert));
    }
}

bool IsEvaluationAssertMacroName(const CUTF8String& MacroName)
{
    return MacroName == "assert" || MacroName == "assert_runtime_error" ||
           MacroName == "assert_success_or_runtime_error" || MacroName == "assert_bytecode";
}

bool IsAssertMacroName(const CUTF8String& MacroName)
{
    return IsEvaluationAssertMacroName(MacroName) || MacroName == "assert_valid" ||
           MacroName == "assert_auto_qualification" || MacroName == "assert_valid_syntax" ||
           MacroName == "assert_syntax_error" || MacroName == "assert_semantic_error" ||
           MacroName == "assert_ir_error" || MacroName == "assert_link_error" || MacroName == "assert_link_valid" ||
           MacroName == "assert_roundtrip" || MacroName == "assert_digest_generated" ||
           MacroName == "assert_used_assets" || MacroName == "assert_persistence_snapshot" ||
           MacroName == "assert_exported_metadata" || MacroName == "incremental_compilation" ||
           MacroName == "assert_fingerprint_determinism";
}

AUTORTFM_DISABLE void
ProcessSnippetMacro(Verse::Vst::Macro& OuterMacroNode, Verse::Vst::Node& ParentNode, const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    const bool bHasSettingsClause = OuterMacroNode.GetChildCount() == 3;
    if (OuterMacroNode.GetChildCount() != 2 && !bHasSettingsClause)
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'snippet' macro."),
            SGlitchLocus(&OuterMacroNode));
        return;
    }

    CUTF8String MaybeSnippetName;
    if (bHasSettingsClause)
    {
        Clause& SettingsClause = *OuterMacroNode.GetClause(0);
        for (int ArgIndex = 0; ArgIndex < SettingsClause.GetChildCount(); ++ArgIndex)
        {
            TOptional<SNamedArgument> NamedArgument =
                ProcessNamedArgument(SettingsClause.GetChildren()[ArgIndex], BuildContext);
            if (!NamedArgument)
            {
                return;
            }
            const TNodeRef<Identifier>& ArgNameIdentifier = NamedArgument->_Name;
            const TNodeRef<Node>& ArgValueNode = NamedArgument->_Value;

            if (ArgNameIdentifier->GetSourceText() == "Name")
            {
                if (const StringLiteral* SnippetNameLiteral = ArgValueNode->AsNullable<StringLiteral>())
                {
                    MaybeSnippetName = SnippetNameLiteral->GetSourceText();
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Malformed 'snippet' name value."),
                        SGlitchLocus(ArgValueNode));
                    return;
                }
            }
            else
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  CUTF8String("Unknown 'snippet' argument '%s'.", ArgNameIdentifier->GetSourceCStr())),
                    SGlitchLocus(ArgNameIdentifier));
                return;
            }
        }
    }

    // Create new snippet node and transfer children over
    static int32_t SnippetId = 0;
    TNodeRef<Snippet> NewSnippet =
        TNodeRef<Snippet>::New(!MaybeSnippetName.IsEmpty() ? *MaybeSnippetName : CUTF8String("Snippet%d", ++SnippetId));
    NewSnippet->SetWhence(OuterMacroNode.Whence());
    ParentNode.AppendChild(NewSnippet);
    Node::TransferChildren(OuterMacroNode.GetClause(bHasSettingsClause ? 1 : 0), NewSnippet);

    for (int ChildIndex = 0; ChildIndex < NewSnippet->GetChildCount(); ++ChildIndex)
    {
        TNodeRef<Node> ChildNode = NewSnippet->GetChildren()[ChildIndex];
        if (Macro* MacroNode = ChildNode->AsNullable<Macro>())
        {
            if (const Identifier* MacroIdentifier = MacroNode->GetName()->AsNullable<Identifier>())
            {
                const CUTF8String MacroName = MacroIdentifier->GetSourceText();
                if (!IsEvaluationAssertMacroName(MacroName))
                {
                    continue;
                }

                const Module* ParentModule = ParentNode.AsNullable<Module>();
                if (!ParentModule)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "runtime `assert`s should either appear at the top level, "
                                      "or inside a `vpackage { vmodule { snippet { ... } } }`."),
                        SGlitchLocus(&ParentNode));
                    continue;
                }

                const Package* ParentPackage = ParentModule->GetParent()->AsNullable<Package>();
                if (!ParentPackage)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "runtime `assert`s should either appear at the top level, "
                                      "or inside a `vpackage { vmodule { snippet { ... } } }`."),
                        SGlitchLocus(ParentModule->GetParent()));
                    continue;
                }

                ChildNode->RemoveFromParent(ChildIndex--);
                ProcessEvaluationAssertMacro(NewSnippet,
                                             MacroName,
                                             *MacroNode,
                                             ParentModule->_Name,
                                             ParentPackage->_Name,
                                             ParentPackage->_VersePath,
                                             BuildContext);
            }
        }
    }
}

// `script(<parameters>): <body>` becomes a script snippet, compiled as VerseCmd compiles a script file.
AUTORTFM_DISABLE void
ProcessScriptMacro(Verse::Vst::Macro& OuterMacroNode, Verse::Vst::Node& ParentNode, const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    if (OuterMacroNode.GetChildCount() != 3)
    {
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          "Malformed 'script' macro. Expected a parameter clause and a body clause."),
            SGlitchLocus(&OuterMacroNode));
        return;
    }

    static int32_t ScriptId = 0;
    TNodeRef<Snippet> NewSnippet = TNodeRef<Snippet>::New(CUTF8String("Script%d", ++ScriptId));
    NewSnippet->SetWhence(OuterMacroNode.Whence());
    NewSnippet->_bScript = true;
    ParentNode.AppendChild(NewSnippet);
    NewSnippet->AppendChild(OuterMacroNode.TakeClause(0));
    Node::TransferChildren(OuterMacroNode.GetClause(0), NewSnippet);
}

AUTORTFM_DISABLE void ProcessPackageOrModuleChildren(Verse::Vst::Macro& MacroNode,
                                                     Verse::Vst::Node& PackageOrModule,
                                                     const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    // Filter children of package macro for nested submodules and snippets
    for (int32_t PackageChildIndex = 0; PackageChildIndex < MacroNode.GetClause(1)->GetChildCount();
         ++PackageChildIndex)
    {
        TNodeRef<Node> ChildNode = MacroNode.GetClause(1)->GetChildren()[PackageChildIndex];
        ChildNode->RemoveFromParent(PackageChildIndex--);
        if (ChildNode->IsA<Macro>())
        {
            Macro& ChildMacroNode = ChildNode->As<Macro>();
            if (ChildMacroNode.GetName()->IsA<Identifier>())
            {
                const Identifier& ChildMacroIdentifier = ChildMacroNode.GetName()->As<Identifier>();
                const CUTF8String& ChildMacroName = ChildMacroIdentifier.GetSourceText();
                // Nested submodule?
                if (ChildMacroName == "vmodule")
                {
                    ProcessModuleMacro(ChildMacroNode, PackageOrModule, BuildContext);
                    continue;
                }
                // Snippet?
                if (ChildMacroName == "snippet")
                {
                    ProcessSnippetMacro(ChildMacroNode, PackageOrModule, BuildContext);
                    continue;
                }
                // Script?
                if (ChildMacroName == "script")
                {
                    ProcessScriptMacro(ChildMacroNode, PackageOrModule, BuildContext);
                    continue;
                }
            }
        }

        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          CUTF8String("'%s' macros may only contain other modules, snippets, and scripts.",
                                      MacroNode.GetName()->As<Identifier>().GetSourceCStr())),
            SGlitchLocus(ChildNode.Get()));
    }
}

AUTORTFM_DISABLE void ProcessTopLevelModules(Verse::Vst::Snippet& VstSnippet, const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    // Find and process top-level module macros
    for (int32_t TopLevelChildIndex = 0; TopLevelChildIndex < VstSnippet.GetChildCount(); ++TopLevelChildIndex)
    {
        TNodeRef<Node> TopLevelNode = VstSnippet.GetChildren()[TopLevelChildIndex];
        if (TopLevelNode->IsA<Macro>())
        {
            Macro& MacroNode = TopLevelNode->As<Macro>();
            if (MacroNode.GetName()->IsA<Identifier>())
            {
                const Identifier& MacroIdentifier = MacroNode.GetName()->As<Identifier>();
                const CUTF8String& MacroName = MacroIdentifier.GetSourceText();
                if (MacroName == "vpackage")
                {
                    TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                    ProcessPackageMacro(
                        MacroNode, *const_cast<Project*>(VstSnippet.GetParentOfType<Project>()), BuildContext);
                }
                else if (MacroName == "vmodule")
                {
                    TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                    ProcessModuleMacro(
                        MacroNode, *const_cast<Package*>(VstSnippet.GetParentOfType<Package>()), BuildContext);
                }
                else if (MacroName == "snippet")
                {
                    TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                    ProcessSnippetMacro(
                        MacroNode, *const_cast<Package*>(VstSnippet.GetParentOfType<Package>()), BuildContext);
                }
                else if (MacroName == "script")
                {
                    TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                    ProcessScriptMacro(
                        MacroNode, *const_cast<Package*>(VstSnippet.GetParentOfType<Package>()), BuildContext);
                }
            }
        }
    }
}

AUTORTFM_DISABLE void ProcessValidBuildError(const Verse::SLocus& AssertLocus,
                                             const char* MacroName,
                                             bool bSucceeded,
                                             const TSRefArray<SGlitch>& Glitches)
{
    // Process the semantic analyzer results.
    const char* SuccessCStr = "";
    int32_t GlitchNum = Glitches.Num();
#if !VERSE_TEST_SCRIPT_RUNTIME
    RecordAssert(AssertLocus, MacroName, bSucceeded && GlitchNum == 0, Glitches);
#endif

    if (!bSucceeded)
    {
        SuccessCStr = "failed";
        ++GState.NumErrors;
    }
    else if (GlitchNum)
    {
        SuccessCStr = "passed";
        ++GState.NumErrors;
    }
    else
    {
        // passed with no glitches
        return;
    }

    if (GlitchNum)
    {
        ReportError(AssertLocus,
                    CUTF8String("%s %s, but produced %i glitch%s:",
                                MacroName,
                                SuccessCStr,
                                Glitches.Num(),
                                Glitches.Num() == 1 ? "" : "es")
                        .AsCString());

        for (const TSRef<SGlitch>& Glitch : Glitches)
        {
            ReportGlitch(Glitch);
        }

        AlwaysLog("  ----------");
    }
    else
    {
        ReportError(AssertLocus, CUTF8String("%s failed - though no glitches were registered!", MacroName).AsCString());
    }
}

AUTORTFM_DISABLE bool IsCompilerResultSuccess(ECompilerResult CompilerResult)
{
    return (CompilerResult & ECompilerResult::CompileMask_Failure) == ECompilerResult::Compile_NoOp;
}

enum class EAssertValidOrInvalidStage
{
    SemanticAnalysis,
    Ir,
    Link
};

struct SAssertValidOrInvalidAttributes
{
    bool bDependsOnLibrary{false};
};

AUTORTFM_DISABLE SAssertValidOrInvalidAttributes
AnalyzeAssertValidOrInvalidAttributes(const Verse::Vst::TNodePtr<Verse::Vst::Clause>& MacroNameAux)
{
    SAssertValidOrInvalidAttributes Result;
    if (MacroNameAux)
    {
        for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : MacroNameAux->GetChildren())
        {
            const Verse::Vst::Clause& ChildClause = Child->As<Verse::Vst::Clause>();

            if (ChildClause.GetChildCount() != 1)
            {
                ReportError(ChildClause.Whence(),
                            "Expected clause containing a single identifier in test macro attribute.");
            }
            else if (const Verse::Vst::Identifier* Identifier =
                         ChildClause.GetChildren()[0]->AsNullable<Verse::Vst::Identifier>())
            {
                if (Identifier->GetSourceText() == "depends_on_library")
                {
                    Result.bDependsOnLibrary = true;
                }
                else
                {
                    ReportError(
                        Identifier->Whence(),
                        CUTF8String("Unknown test macro attribute '%s'.", Identifier->GetSourceText().AsCString())
                            .AsCString());
                }
            }
            else
            {
                ReportError(ChildClause.Whence(),
                            "Expected clause containing a single identifier in test macro attribute.");
            }
        }
    }
    return Result;
}

AUTORTFM_DISABLE void FillInProjectAndPackage(Verse::Vst::TNodeRef<Verse::Vst::Project>& AssertProject,
                                              Verse::Vst::TNodeRef<Verse::Vst::Package>& AssertPackage,
                                              const Verse::SLocus& AssertLocus,
                                              const SAssertValidOrInvalidAttributes& Attributes,
                                              const SBuildContext& BuildContext,
                                              const EAssertValidOrInvalidStage Stage)
{
    using namespace Verse::Vst;

    AssertProject->SetWhence(AssertLocus);

    // Create an Vst Module, and Snippet containing the children of the clause.
    AssertPackage->SetWhence(AssertLocus);
    AssertPackage->_VersePath = DefaultVersePath;
    AssertPackage->_VerseScope = DefaultVerseScope;
    AssertPackage->_VerseVersion = Verse::Version::LatestUnstable;
    if (Stage != EAssertValidOrInvalidStage::Link)
    {
        AssertPackage->_VniDestDir =
            "AssertCppModule"; // Specify fake cpp module name so that we can use the <@native> attribute
    }

    // Add the floating packages to the generated project for the assert. Note that the order is significant as the VST
    // packages are assumed to be sorted in topological order according to their dependencies.
    for (const TNodeRef<Node>& FloatingPackageNode : GState.FloatingVSTPackages)
    {
        const Package& FloatingPackage = FloatingPackageNode->As<Package>();
        if (Attributes.bDependsOnLibrary || BuildContext._BuiltInPackageNames.Contains(FloatingPackage._Name))
        {
            AssertProject->AppendChildAt(FloatingPackageNode, 0);
            AssertPackage->_DependencyPackages.Add(FloatingPackage._Name);
        }
    }

    AssertPackage->_bAllowExperimental = bDefaultAllowExperimental;

    // Append the assert package after the other packages that it depends on.
    AssertProject->AppendChild(AssertPackage);
}

AUTORTFM_DISABLE bool AnalyzeAssertValidOrInvalid(const Verse::SLocus& AssertLocus,
                                                  const SAssertValidOrInvalidAttributes& Attributes,
                                                  const Verse::Vst::TNodeRef<Verse::Vst::Clause>& Clause,
                                                  const char* PrefixString,
                                                  SBuildContext& BuildContext,
                                                  EAssertValidOrInvalidStage Stage)
{
    using namespace Verse::Vst;

    TraceLog("TRACE: %s(%d,%d, %d,%d): Executing assert",
             GState.CurrentSourceFilePath.AsCString(),
             AssertLocus.BeginRow() + 1,
             AssertLocus.BeginColumn() + 1,
             AssertLocus.EndRow() + 1,
             AssertLocus.EndColumn() + 1);

    SBuildManagerParams BuildManagerParams;
    TSRef<CProgramBuildManager> PBM = TSRef<CProgramBuildManager>::New(BuildManagerParams);

    TNodeRef<Project> AssertProject = TNodeRef<Project>::New(CUTF8String("%sProject", PrefixString));
    TNodeRef<Package> AssertPackage = TNodeRef<Package>::New(CUTF8String("%sPackage", PrefixString));
    FillInProjectAndPackage(AssertProject, AssertPackage, AssertLocus, Attributes, BuildContext, Stage);

    const TNodeRef<Snippet> AssertSnippet = TNodeRef<Snippet>::New(GState.CurrentSourceFilePath);
    AssertSnippet->SetWhence(AssertLocus);
    Node::TransferChildren(Clause, AssertSnippet);
    AssertPackage->AppendChild(AssertSnippet);

    // Run the semantic analyzer on the package.
    TOptional<TSRef<CSemanticProgram>> Program;
    const int32 UserCodeStart = AssertProject->GetChildCount();
    ProcessTopLevelModules(*AssertSnippet, BuildContext);
    ECompilerResult CompilerResult = PBM->SemanticAnalyzeVst(Program, AssertProject, BuildContext);
    if (!IsCompilerResultSuccess(CompilerResult))
    {
        return false;
    }
    ULANG_ASSERTF(
        Program.IsSet(),
        "SemanticAnalyzeVst did not return an error code, but did not initialize the output CSemanticProgram.");

    if (Stage != EAssertValidOrInvalidStage::SemanticAnalysis)
    {
        CompilerResult = PBM->IrGenerateProgram(*Program, BuildContext);
    }

    if (!IsCompilerResultSuccess(CompilerResult))
    {
        return false;
    }

#if VERSE_TEST_SCRIPT_RUNTIME
    if (Stage == EAssertValidOrInvalidStage::Link)
    {
        CompilerResult = PBM->AssembleProgram(*Program, BuildContext);

        ELinkerResult LinkerResult = ELinkerResult::Link_Skipped;
        if (IsCompilerResultSuccess(CompilerResult))
        {
            LinkerResult = PBM->Link(BuildContext);
        }

        // Release any packages created by this assert so incremental compilation cannot re-use them
        // The children before `UserCodeStart` are shared built-in packages and must stay registered
        TSharedRef<ISolarisRuntime> Runtime = ISolarisModule::Get().GetRuntime();
        ::TArray<FName> AssertPackageNames{FULangConversionUtils::ULangStrToFName(AssertPackage->_Name)};
        for (int32 Index = UserCodeStart; Index < AssertProject->GetChildCount(); ++Index)
        {
            AssertPackageNames.Add(
                FULangConversionUtils::ULangStrToFName(AssertProject->GetChildren()[Index].As<Package>()->_Name));
        }
        Runtime->ReleasePackage(AssertPackageNames);
        if (LinkerResult > ELinkerResult::Link_Success)
        {
            Runtime->DeleteAllLinkTasks();
        }

        // Make sure the Unreal objects created by assembling/linking the program are cleaned up.
        TraceLog("TRACE: Calling CollectGarbage with non-incremental purge.");
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);

        return IsCompilerResultSuccess(CompilerResult) && LinkerResult <= ELinkerResult::Link_Success;
    }
#endif // VERSE_TEST_SCRIPT_RUNTIME

    return true;
}

AUTORTFM_DISABLE void ProcessAssertValid(const Verse::SLocus& AssertLocus,
                                         const SAssertValidOrInvalidAttributes& Attributes,
                                         const Verse::Vst::TNodePtr<Verse::Vst::Clause>& ArgClause,
                                         const Verse::Vst::TNodeRef<Verse::Vst::Clause>& BodyClause,
                                         const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    TOptional<bool> MaybeExpectUseOfExperimentalDefinition;
    TOptional<bool> MaybeExpectUseOfDeprecatedDefinition;
    TOptional<bool> MaybeExpectUseOfDiscontinuedDefinition;
    TOptional<uint32_t> MaybeCurrentFNVersion;

    // Parses an `?ExpectUseOf*Definition:=false|true` named argument. Returns true if the value
    // was a recognized boolean identifier, false otherwise (and reports a glitch).
    auto ParseBoolNamedArg = [&](const TNodeRef<Node>& Value, const char* ArgName, TOptional<bool>& Out) -> bool {
        if (Value->IsA<Identifier>())
        {
            CUTF8StringView ValueString = Value->As<Identifier>().GetSourceText();
            if (ValueString == "true")
            {
                Out = true;
                return true;
            }
            if (ValueString == "false")
            {
                Out = false;
                return true;
            }
        }
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          CUTF8String("Malformed %s value: expected 'true' or 'false'.", ArgName)),
            SGlitchLocus(Value));
        return false;
    };

    if (ArgClause)
    {
        for (const TNodeRef<Node>& ArgNode : ArgClause->GetChildren())
        {
            TOptional<SNamedArgument> NamedArgument = ProcessNamedArgument(ArgNode, BuildContext);
            if (!NamedArgument)
            {
                return;
            }
            const TNodeRef<Identifier>& ArgNameIdentifier = NamedArgument->_Name;
            const TNodeRef<Node>& ArgValueNode = NamedArgument->_Value;

            if (ArgNameIdentifier->GetSourceText() == "ExpectUseOfExperimentalDefinition")
            {
                ParseBoolNamedArg(
                    ArgValueNode, "ExpectUseOfExperimentalDefinition", MaybeExpectUseOfExperimentalDefinition);
            }
            else if (ArgNameIdentifier->GetSourceText() == "ExpectUseOfDeprecatedDefinition")
            {
                ParseBoolNamedArg(
                    ArgValueNode, "ExpectUseOfDeprecatedDefinition", MaybeExpectUseOfDeprecatedDefinition);
            }
            else if (ArgNameIdentifier->GetSourceText() == "ExpectUseOfDiscontinuedDefinition")
            {
                ParseBoolNamedArg(
                    ArgValueNode, "ExpectUseOfDiscontinuedDefinition", MaybeExpectUseOfDiscontinuedDefinition);
            }
            else if (ArgNameIdentifier->GetSourceText() == "CurrentFNVersion")
            {
                uint32_t CurrentFNVersion = 0;
                if (const IntLiteral* ArgValueIntLiteral = ArgValueNode->AsNullable<IntLiteral>();
                    ArgValueIntLiteral &&
                    ParseIntLiteral(ArgValueIntLiteral->GetStringValue(), CurrentFNVersion, 0u, UINT32_MAX))
                {
                    MaybeCurrentFNVersion = CurrentFNVersion;
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(
                            EDiagnostic::ErrSystem_InvalidVerseVersion,
                            "Malformed 'assert_valid' CurrentFNVersion value. Expected an integer representing the "
                            "Fortnite release version (without the dot separator for the major/minor version)."),
                        SGlitchLocus(ArgValueNode));
                }
            }
            else
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  CUTF8String("Unknown 'assert_valid' named argument '%s'. Known named arguments: "
                                              "CurrentFNVersion, "
                                              "ExpectUseOfExperimentalDefinition, "
                                              "ExpectUseOfDeprecatedDefinition, "
                                              "ExpectUseOfDiscontinuedDefinition.",
                                              ArgNameIdentifier->GetSourceText().AsCString())),
                    SGlitchLocus(ArgNameIdentifier));
            }
        }
    }

    // TODO: this should go all the way through linking instead of just IR generation, but doing so causes subsequent
    // compilations to fail to link against task.
    SBuildContext NestedBuildContext;
    NestedBuildContext._Params._MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
    NestedBuildContext._Params._Dialect = GState.Dialect;
    if (MaybeCurrentFNVersion.IsSet())
    {
        NestedBuildContext._Params._CurrentFNVersion = MaybeCurrentFNVersion.GetValue();
    }
    const bool bSucceeded = AnalyzeAssertValidOrInvalid(
        AssertLocus, Attributes, BodyClause, "Valid", NestedBuildContext, EAssertValidOrInvalidStage::Ir);

    ProcessValidBuildError(AssertLocus, "assert_valid", bSucceeded, NestedBuildContext._Diagnostics->GetGlitches());

    if (bSucceeded)
    {
        auto CheckExpectedUse = [&](const TOptional<bool>& Maybe, bool bActual, const char* MetadataName) {
#if !VERSE_TEST_SCRIPT_RUNTIME
            RecordExpectedUse(AssertLocus, Maybe, bActual, MetadataName);
#endif
            if (Maybe.IsSet() && Maybe.GetValue() != bActual)
            {
                ReportError(AssertLocus,
                            CUTF8String("assert_valid successfully compiled, but with unexpected %s metadata. "
                                        "Expected: %s, Actual: %s",
                                        MetadataName,
                                        Maybe.GetValue() ? "true" : "false",
                                        bActual ? "true" : "false")
                                .AsCString());
            }
        };
        CheckExpectedUse(MaybeExpectUseOfExperimentalDefinition,
                         NestedBuildContext._Diagnostics->HasUseOfExperimentalDefinition(),
                         "use-of-experimental-definitions");
        CheckExpectedUse(MaybeExpectUseOfDeprecatedDefinition,
                         NestedBuildContext._Diagnostics->HasUseOfDeprecatedDefinition(),
                         "use-of-deprecated-definitions");
        CheckExpectedUse(MaybeExpectUseOfDiscontinuedDefinition,
                         NestedBuildContext._Diagnostics->HasUseOfDiscontinuedDefinition(),
                         "use-of-discontinued-definitions");
    }
}

CUTF8StringView Trim(CUTF8StringView StringView)
{
    int Begin = 0;
    int End = StringView.ByteLen();
    while (Begin < End && StringView[Begin] == Cases<' ', '\n', '\r', '\t'>)
    {
        ++Begin;
    }
    while (End > Begin && StringView[End - 1] == Cases<' ', '\n', '\r', '\t'>)
    {
        --End;
    }
    return StringView.SubView(Begin, End - Begin);
}

AUTORTFM_DISABLE bool CompileWithAutoQualification(const Verse::SLocus& AssertLocus,
                                                   const SAssertValidOrInvalidAttributes& Attributes,
                                                   const CUTF8String& ExpectedString,
                                                   const Verse::Vst::TNodeRef<Verse::Vst::Clause>& Clause,
                                                   SBuildContext& BuildContext,
                                                   EAssertValidOrInvalidStage Stage)
{
    using namespace Verse::Vst;

    TraceLog("TRACE: %s(%d,%d, %d,%d): Executing assert",
             GState.CurrentSourceFilePath.AsCString(),
             AssertLocus.BeginRow() + 1,
             AssertLocus.BeginColumn() + 1,
             AssertLocus.EndRow() + 1,
             AssertLocus.EndColumn() + 1);

    SBuildManagerParams BuildManagerParams;
    TSRef<CProgramBuildManager> PBM = TSRef<CProgramBuildManager>::New(BuildManagerParams);

    TNodeRef<Project> AssertProject = TNodeRef<Project>::New("AutoQualificationProject");
    TNodeRef<Package> AssertPackage = TNodeRef<Package>::New("AutoQualificationPackage");
    FillInProjectAndPackage(AssertProject, AssertPackage, AssertLocus, Attributes, BuildContext, Stage);

    TNodeRef<Snippet> AssertSnippet = TNodeRef<Snippet>::New(GState.CurrentSourceFilePath);
    AssertSnippet->SetWhence(AssertLocus);
    Node::TransferChildren(Clause, AssertSnippet);
    AssertPackage->AppendChild(AssertSnippet);

    // Run the semantic analyzer on the package.
    TOptional<TSRef<CSemanticProgram>> Program;
    int UserCodeStart = AssertProject->GetChildCount();
    ProcessTopLevelModules(*AssertSnippet, BuildContext);
    // Verify that exactly one child was added
    if (UserCodeStart + 1 != AssertProject->GetChildCount())
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            VerseLegacy::SGlitchResult(
                VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
                VerseLegacy::CUTF8String(
                    "The assert_auto_qualification %s contain one top level expression, most often a 'vpackage'.",
                    UserCodeStart + 1 < AssertProject->GetChildCount() ? "can only" : "must")),
            VerseLegacy::SGlitchLocus(Clause));
        return false;
    }

    ECompilerResult CompilerResult = PBM->SemanticAnalyzeVst(Program, AssertProject, BuildContext);
    if (!IsCompilerResultSuccess(CompilerResult))
    {
        ++GState.NumErrors;
        return false;
    }

    ULANG_ASSERTF(
        Program.IsSet(),
        "SemanticAnalyzeVst did not return an error code, but did not initialize the output CSemanticProgram.");

    for (int Index = UserCodeStart; Index < AssertProject->GetChildCount(); ++Index)
    {
        Verse::Vst::TNodeRef<Verse::Vst::Node>& Child = AssertProject->AccessChildren()[Index];
        const TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>> FailedIdentification =
            QualifyAllAnalyzedIdentifiers(BuildContext._Params._bVerbose, *Program, Child);

        if (FailedIdentification.Num() != 0 && BuildContext._Params._bVerbose)
        {
            VerboseLog("Could not qualify %d identifiers", FailedIdentification.Num());
            // TODO: list the failed identifications
        }

        const CUTF8String AutoQualifiedCode = FULangConversionUtils::FStringToULangStr(
            FULangConversionUtils::ULangStrToFString(Verse::PrintVst(Child)).Replace(TEXT("\r\n"), TEXT("\n")));

        if (Trim(AutoQualifiedCode) != Trim(ExpectedString))
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                VerseLegacy::SGlitchResult(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
                                     VerseLegacy::CUTF8String("Expected\n%s\ngot:\n%s\n",
                                                        ExpectedString.AsCString(),
                                                        AutoQualifiedCode.AsCString())),
                VerseLegacy::SGlitchLocus(Clause));
            return false;
        }
    }
    return true;
}

AUTORTFM_DISABLE void ProcessAssertAutoQualification(const Verse::SLocus& AssertLocus,
                                                     const SAssertValidOrInvalidAttributes& Attributes,
                                                     const CUTF8String& ExpectedString,
                                                     const Verse::Vst::TNodeRef<Verse::Vst::Clause>& BodyClause,
                                                     const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;
    SBuildContext NestedBuildContext;
    NestedBuildContext._Params._MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
    NestedBuildContext._Params._Dialect = GState.Dialect;
    const bool bSucceeded = CompileWithAutoQualification(
        AssertLocus, Attributes, ExpectedString, BodyClause, NestedBuildContext, EAssertValidOrInvalidStage::Ir);

    // There should be no glitches in this assert
    for (const TSRef<SGlitch>& Glitch : NestedBuildContext._Diagnostics->GetGlitches())
    {
        ReportGlitch(Glitch);
    }
}

AUTORTFM_DISABLE void ProcessAssertValidSyntax(const Verse::Vst::Macro& MacroNode, const CUTF8String& ValidSource)
{
    SBuildManagerParams BuildManagerParams;
    TSRef<CProgramBuildManager> PBM = TSRef<CProgramBuildManager>::New(BuildManagerParams);

    const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet =
        Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(MacroNode.GetSnippetPath());
    Snippet->SetWhence(MacroNode.Whence()); // So we can find this snippet in the debugger

    // Run the parser on the valid source code.
    SBuildContext BuildContext;
    const ECompilerResult CompilerResult = PBM->ParseSnippet(Snippet, ValidSource, BuildContext);
    const bool bSucceeded = IsCompilerResultSuccess(CompilerResult);

    ProcessValidBuildError(
        MacroNode.Whence(), "assert_valid_syntax", bSucceeded, BuildContext._Diagnostics->GetGlitches());
}

AUTORTFM_DISABLE CUTF8String CodesToString(const TArray<uint16_t>& Codes)
{
    CUTF8StringBuilder Builder;
    for (int32_t Index = 0; Index < Codes.Num(); ++Index)
    {
        if (Index != 0)
        {
            Builder.Append(", ");
        }
        Builder.AppendFormat("%u", Codes[Index]);
    }
    return Builder.MoveToString();
}

// Checks the glitches of an error assert against its code list: the same codes in the same order, or for `_`, at least
// one glitch.
AUTORTFM_DISABLE void ProcessAssertBuildError(const Verse::SLocus& AssertLocus,
                                              const char* MacroName,
                                              const SExpectedErrorCodes& Expected,
                                              const TSRefArray<SGlitch>& Glitches)
{
    TArray<uint16_t> ActualCodes;
    for (const TSRef<SGlitch>& Glitch : Glitches)
    {
        ActualCodes.Add(Glitch->_Result.GetInfo().ReferenceCode);
    }

#if !VERSE_TEST_SCRIPT_RUNTIME
    RecordAssert(AssertLocus, MacroName, Expected.bAnyGlitches ? !Glitches.IsEmpty() : ActualCodes == Expected.Codes, Glitches);
#endif
    if (Expected.bAnyGlitches ? !Glitches.IsEmpty() : ActualCodes == Expected.Codes)
    {
        return;
    }

    // A failure reads "<macro> expected <Expectation>, but <Outcome>", followed by the glitches it got.
    CUTF8String Expectation;
    if (Expected.bAnyGlitches)
    {
        Expectation = CUTF8String("at least one glitch");
    }
    else if (Expected.Codes.IsEmpty())
    {
        Expectation = CUTF8String("no glitches");
    }
    else
    {
        Expectation = CUTF8String(
            "glitch%s (%s)", Expected.Codes.Num() == 1 ? "" : "es", CodesToString(Expected.Codes).AsCString());
    }

    CUTF8String Outcome;
    if (Glitches.IsEmpty())
    {
        Outcome = CUTF8String("no glitches were found.");
    }
    else
    {
        Outcome = CUTF8String("got %i glitch%s (%s):",
                              Glitches.Num(),
                              Glitches.Num() == 1 ? "" : "es",
                              CodesToString(ActualCodes).AsCString());
    }

    ReportError(AssertLocus,
                CUTF8String("%s%s expected %s, but %s",
                            MacroName,
                            Expected.bAnyGlitches ? "(_)" : "",
                            Expectation.AsCString(),
                            Outcome.AsCString())
                    .AsCString());
    for (const TSRef<SGlitch>& Glitch : Glitches)
    {
        ReportGlitch(Glitch);
    }
    if (!Glitches.IsEmpty())
    {
        AlwaysLog("  ----------");
    }
    ++GState.NumErrors;
}

AUTORTFM_DISABLE void ProcessAssertSyntaxError(const Verse::Vst::Macro& MacroNode,
                                               const SExpectedErrorCodes& ExpectedErrorCodes,
                                               const CUTF8String& MalformedSource)
{
    SBuildManagerParams BuildManagerParams;
    TSRef<CProgramBuildManager> PBM = TSRef<CProgramBuildManager>::New(BuildManagerParams);

    const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet =
        Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(MacroNode.GetSnippetPath());
    Snippet->SetWhence(MacroNode.Whence()); // So we can find this snippet in the debugger

    // Run the parser on the invalid source code.
    SBuildContext BuildContext;
    PBM->ParseSnippet(Snippet, MalformedSource, BuildContext);

    // Process the parser results.
    ProcessAssertBuildError(
        MacroNode.Whence(), "assert_syntax_error", ExpectedErrorCodes, BuildContext._Diagnostics->GetGlitches());
}

AUTORTFM_DISABLE void ProcessAssertSemanticError(const Verse::SLocus& AssertLocus,
                                                 const SExpectedErrorCodes& ExpectedErrorCodes,
                                                 const SAssertValidOrInvalidAttributes& Attributes,
                                                 const Verse::Vst::TNodeRef<Verse::Vst::Clause>& InvalidClause)
{
    SBuildContext BuildContext;
    BuildContext._Params._MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
    BuildContext._Params._Dialect = GState.Dialect;
    AnalyzeAssertValidOrInvalid(
        AssertLocus, Attributes, InvalidClause, "Invalid", BuildContext, EAssertValidOrInvalidStage::SemanticAnalysis);

    ProcessAssertBuildError(
        AssertLocus, "assert_semantic_error", ExpectedErrorCodes, BuildContext._Diagnostics->GetGlitches());
}

AUTORTFM_DISABLE void ProcessAssertIrError(const Verse::SLocus& AssertLocus,
                                           const SExpectedErrorCodes& ExpectedErrorCodes,
                                           const SAssertValidOrInvalidAttributes& Attributes,
                                           const Verse::Vst::TNodeRef<Verse::Vst::Clause>& InvalidClause)
{
    SBuildContext BuildContext;
    BuildContext._Params._Dialect = GState.Dialect;
    AnalyzeAssertValidOrInvalid(
        AssertLocus, Attributes, InvalidClause, "Invalid", BuildContext, EAssertValidOrInvalidStage::Ir);

    ProcessAssertBuildError(
        AssertLocus, "assert_ir_error", ExpectedErrorCodes, BuildContext._Diagnostics->GetGlitches());
}

#if VERSE_TEST_SCRIPT_RUNTIME
AUTORTFM_DISABLE void ProcessAssertLink(const Verse::SLocus& AssertLocus,
                                        const char* MacroName,
                                        const SExpectedErrorCodes& ExpectedErrorCodes,
                                        const SAssertValidOrInvalidAttributes& Attributes,
                                        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& InvalidClause)
{
    SBuildContext BuildContext;
    BuildContext._Params._Dialect = GState.Dialect;
    // `_` admits a runtime error while evaluating a global, as a list naming ErrAssembler_RuntimeError does.
    const bool bExpectRuntimeError =
        ExpectedErrorCodes.bAnyGlitches ||
        ExpectedErrorCodes.Codes.Contains(GetDiagnosticInfo(EDiagnostic::ErrAssembler_RuntimeError).ReferenceCode);
    TGuardValue<bool> ExpectRuntimeErrorScope(GState.bExpectRuntimeError, bExpectRuntimeError);

#if !NO_LOGGING
    if (bExpectRuntimeError)
    {
        FVerseErrorLogs::Suppress();
    }
#endif

    AnalyzeAssertValidOrInvalid(
        AssertLocus, Attributes, InvalidClause, "Invalid", BuildContext, EAssertValidOrInvalidStage::Link);

    ProcessAssertBuildError(AssertLocus, MacroName, ExpectedErrorCodes, BuildContext._Diagnostics->GetGlitches());

#if !NO_LOGGING
    if (bExpectRuntimeError)
    {
        FVerseErrorLogs::Unsuppress();
    }
#endif
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

/** Given a 'Source' program text and a 'Clause' that was parsed from 'Source', return a StringView that corresponds  */
struct SClauseToStringResult
{
    CUTF8StringView Text;
    bool bBracedClause;
};
AUTORTFM_DISABLE SClauseToStringResult ClauseToStringView(CUTF8StringView const& Source,
                                                          Verse::Vst::Clause const& Clause)
{
    VerseLegacy::STextRange const ClauseLocus = Clause.Whence();
    CUTF8StringView SourceText = TextRangeToStringView(Source, ClauseLocus);

    // A clause that uses braces will start and end with braces.
    // Otherwise the clause uses significant whitespace; it will start with a newline and end with a newline or EOF.
    const bool bBracedClause = SourceText.StartsWith("{") && SourceText.EndsWith("}");
    if (bBracedClause)
    {
        // Strip out the leading '{' and trailing '}'.
        SourceText = SourceText.SubView(1, SourceText.ByteLen() - 2);
    }
    else if (SourceText.StartsWith(":"))
    {
        // If this is a non-braced clause, then strip out the leading colon as well that demarcates that, if any.
        SourceText = SourceText.SubViewTrimBegin(1);
    }

    // Strip out the leading newlines, because for formatting purposes we start the roundtrip syntax with a
    // leading newline.  However; we do not strip out the trailing newline, because the full VST (i.e. the one that
    // includes the `assert_roundtrip` macros, etc.) is already built at this point and that contains the trailing
    // newline information that we _do_ want to compare against.
    // This shouldn't be required, but not every type of syntax has the leading newline captured during pretty-print
    // roundtripping at the moment because of the HACK in the VST generator to transfer the first leading newline of
    // some clauses's first member in order to accomodate the pretty-printer to help it understand when vertical forms
    // are desired.
    if (SourceText.StartsWith("\r\n"))
    {
        SourceText = SourceText.SubViewTrimBegin(2);
    }
    else if (SourceText.StartsWith("\n"))
    {
        SourceText = SourceText.SubViewTrimBegin(1);
    }

    return {SourceText, bBracedClause};
}

AUTORTFM_DISABLE void ParseAssertOptions(Verse::Vst::Macro& MacroNode,
                                         const CUTF8String& MacroName,
                                         TArray<CUTF8String>& OutAssertOptions,
                                         ::TOptional<Verse::ERuntimeDiagnostic>& OutExpectedRuntimeError,
                                         const SBuildContext& BuildContext)
{
    using Verse::SLocus;
    using namespace Verse::Vst;
    for (const TNodeRef<Node>& Option : MacroNode.GetClause(0)->GetChildren())
    {
        if (!Option->IsA<StringLiteral>())
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                              "assert 'option' clause must only contain literal strings."),
                SGlitchLocus(&MacroNode));
            continue;
        }

        const CUTF8String OptionName = Option->As<StringLiteral>().GetStringValue();

        if (const ::TOptional<Verse::ERuntimeDiagnostic> Diagnostic = FindRuntimeDiagnosticByName(OptionName))
        {
            if (OutExpectedRuntimeError.IsSet())
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(
                        EDiagnostic::ErrSemantic_Internal,
                        CUTF8String("%s may name at most one expected runtime diagnostic.", MacroName.AsCString())),
                    SGlitchLocus(&*Option));
            }
            OutExpectedRuntimeError = Diagnostic;
            continue;
        }

        bool bFoundOption = false;
        for (const SAssertOption& KnownOption : GAssertOptions)
        {
            if (OptionName == CUTF8StringView(KnownOption.Name))
            {
                bFoundOption = true;
                break;
            }
        }

        if (bFoundOption)
        {
            OutAssertOptions.Add(OptionName);
            continue;
        }

        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          CUTF8String("'%s' is not a known %s option or runtime diagnostic name.",
                                      OptionName.AsCString(),
                                      MacroName.AsCString())),
            SGlitchLocus(&*Option));
    }
}

AUTORTFM_DISABLE void ReportErrorAndDetailCorrectUsage(CUTF8String&& UsageMessage,
                                                       const VerseLegacy::SBuildContext& BuildContext,
                                                       const Verse::Vst::Node& Node)
{
    ++GState.NumErrors;
    BuildContext._Diagnostics->AppendGlitch(
        SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression, MoveTemp(UsageMessage)), SGlitchLocus(&Node));
}

AUTORTFM_DISABLE bool IsMacroIdentifier(const Verse::Vst::Node& MacroNode, const CUTF8StringView Identifier)
{
    // A dotted invocation like `Foo.bar:` gets a Macro whose name is an expression, not an Identifier.
    const Verse::Vst::Macro* Macro = MacroNode.AsNullable<Verse::Vst::Macro>();
    const Verse::Vst::Identifier* Name = Macro ? Macro->GetName()->AsNullable<Verse::Vst::Identifier>() : nullptr;
    return Name && Name->GetSourceText() == Identifier;
}

AUTORTFM_DISABLE bool ValidateDefinition(const Verse::Vst::Node& IdentifierNode, const CUTF8StringView Identifier)
{
    return IdentifierNode.IsA<Verse::Vst::Definition>() &&
           IdentifierNode.As<Verse::Vst::Definition>().GetOperandLeft().As<Verse::Vst::Identifier>()->GetSourceText() ==
               Identifier;
}

// Delimiters around the JSON that `--print-persistence-snapshot` emits. Parsed by
// `parse_captured_snapshots` in Sandbox/SolarisTestbed/Build/BatchFiles/lib/verse_persistence_tests.py;
// change them in both places or capture stops finding its payload.
constexpr const char* SnapshotCaptureBeginMarker = "@@PERSISTENCE_SNAPSHOT_BEGIN";
constexpr const char* SnapshotCaptureEndMarker = "@@PERSISTENCE_SNAPSHOT_END";

// An `Equal` overload's left side nests differently per form, so this scans the whole subtree. A
// field named `Equal` is a false positive; that breaks the compile but cannot weaken the check,
// because the lowering compares JSON either way.
AUTORTFM_DISABLE bool ContainsIdentifier(const Verse::Vst::Node& NodeToScan, const CUTF8StringView Identifier)
{
    if (NodeToScan.IsA<Verse::Vst::Identifier>() &&
        NodeToScan.As<Verse::Vst::Identifier>().GetSourceText() == Identifier)
    {
        return true;
    }
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : NodeToScan.GetChildren())
    {
        if (Child && ContainsIdentifier(*Child, Identifier))
        {
            return true;
        }
    }
    return false;
}

#if VERSE_TEST_SCRIPT_RUNTIME
struct SExpectedDigestArguments
{
    VerseLegacy::CUTF8String PackageName;
    VerseLegacy::TOptional<VerseLegacy::CUTF8String> Scope;
};

AUTORTFM_DISABLE SExpectedDigestArguments ParseExpectedDigestArguments(
    const Verse::Vst::TNodeRef<Verse::Vst::Clause> ExpectedDigestArguments, const VerseLegacy::SBuildContext& BuildContext)
{
    SExpectedDigestArguments Result = {};

    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : ExpectedDigestArguments->GetChildren())
    {
        if (Child->IsA<Verse::Vst::Definition>())
        {
            const Verse::Vst::TNodeRef<Verse::Vst::Node> LeftOperand =
                Child->As<Verse::Vst::Definition>().GetOperandLeft();
            if (LeftOperand->IsA<Verse::Vst::Identifier>())
            {
                const VerseLegacy::CUTF8String ArgumentName = LeftOperand->As<Verse::Vst::Identifier>().GetSourceText();
                if (ArgumentName == "Package")
                {
                    const Verse::Vst::TNodeRef<Verse::Vst::Node> RightOperand =
                        Child->As<Verse::Vst::Definition>().GetOperandRight();
                    if (!RightOperand->IsA<Verse::Vst::Clause>() || RightOperand->GetChildCount() != 1)
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression,
                                          CUTF8String("Unsupported expression for package name: %s. Only literals "
                                                      "should be specified.")),
                            SGlitchLocus(ExpectedDigestArguments));
                        continue;
                    }
                    const Verse::Vst::Clause& PackageClause = RightOperand->As<Verse::Vst::Clause>();
                    if (const Verse::Vst::Identifier* PackageIdentifier =
                            PackageClause.GetChildren()[0]->AsNullable<Verse::Vst::Identifier>();
                        PackageIdentifier)
                    {
                        Result.PackageName = PackageIdentifier->GetSourceText();
                    }
                    else
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression,
                                          CUTF8String("Unsupported expression for package name: %s. Only literals "
                                                      "should be specified.")),
                            SGlitchLocus(ExpectedDigestArguments));
                        continue;
                    }
                }
                else if (ArgumentName == "Scope")
                {
                    const Verse::Vst::TNodeRef<Verse::Vst::Node> RightOperand =
                        Child->As<Verse::Vst::Definition>().GetOperandRight();
                    const Verse::Vst::Node* ScopeNode =
                        RightOperand->IsA<Verse::Vst::Clause>() && RightOperand->GetChildCount() == 1
                            ? RightOperand->GetChildren()[0].Get()
                            : nullptr;
                    const Verse::Vst::PathLiteral* ScopePath = ScopeNode ? ScopeNode->AsNullable<Verse::Vst::PathLiteral>() : nullptr;
                    const Verse::Vst::StringLiteral* BlankScope = ScopeNode ? ScopeNode->AsNullable<Verse::Vst::StringLiteral>() : nullptr;
                    if (!ScopePath && !(BlankScope && BlankScope->GetSourceText().IsEmpty()))
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression,
                                          CUTF8String("Unsupported expression for the digest scope. Only Verse path "
                                                      "literals or \"\" (a blank Verse path) should be specified.")),
                            SGlitchLocus(ExpectedDigestArguments));
                        continue;
                    }
                    Result.Scope = ScopePath ? CUTF8String(ScopePath->GetSourceText()) : CUTF8String();
                }
                else
                {
                    ++GState.NumErrors;
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression,
                                      CUTF8String("Unsupported argument `%s`. Acceptable arguments are: "
                                                  "`Package`/`Scope`.",
                                                  ArgumentName.AsCString())),
                        SGlitchLocus(ExpectedDigestArguments));
                    continue;
                }
            }
            else
            {
                ++GState.NumErrors;
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression, "Unsupported argument."),
                    SGlitchLocus(ExpectedDigestArguments));
                continue;
            }
        }
        else
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSyntax_ExpectedExpression, "Unsupported argument."),
                SGlitchLocus(ExpectedDigestArguments));
            continue;
        }
    }

    return Result;
}

AUTORTFM_DISABLE bool CheckCompileResultAndReportDiagnostics(const ECompilerResult CompileResult,
                                                             const SBuildContext& BuildContext)
{
    for (const TSRef<SGlitch>& Glitch : BuildContext._Diagnostics->GetGlitches())
    {
        ReportGlitch(Glitch);
    }

    return IsCompilerResultSuccess(CompileResult);
}

AUTORTFM_DISABLE FVersePackageContainer MakeVersePackageContainer(const Verse::Vst::Package& Package)
{
    FVersePackageContainer PackageContainer;
    PackageContainer.Name = FULangConversionUtils::ULangStrToFString(Package._Name);
    PackageContainer.DirPath = TEXT("/generated_in_memory/");
    PackageContainer.PackageType = Verse::FPackageName::GetPackageType(*PackageContainer.Name);
    PackageContainer.Settings.VerseScope = (EVersePackageScope)Package._VerseScope;
    PackageContainer.Settings.bAllowExperimental = Package._bAllowExperimental;
    PackageContainer.Settings.bEnableAssetRedirectorReflection = Package._bEnableAssetRedirectorReflection;
    PackageContainer.Settings.DefaultAssetAccessSpecifier =
        (EVersePackageAssetAccessSpecifier)Package._DefaultAssetAccessSpecifier;
    PackageContainer.Settings.VersePath = FULangConversionUtils::ULangStrToFString(Package._VersePath);
    if (Package._VerseVersion)
    {
        PackageContainer.Settings.VerseVersion = *Package._VerseVersion;
    }
    if (Package._VniDestDir)
    {
        PackageContainer.Settings.VniDestDir = FULangConversionUtils::ULangStrToFString(*Package._VniDestDir);
    }
    for (const CUTF8String& DependentPackage : Package._DependencyPackages)
    {
        PackageContainer.Settings.DependencyPackages.Add(FULangConversionUtils::ULangStrToFString(DependentPackage));
    }
    for (const CUTF8String& ScopedAccessPath : Package._AdditionalScopedAccessPaths)
    {
        PackageContainer.Settings.AdditionalScopedAccessPaths.Add(
            FULangConversionUtils::ULangStrToFString(ScopedAccessPath));
    }
    for (const CUTF8String& RootModuleScope : Package._RootModuleScopes)
    {
        PackageContainer.Settings.VerseRootModuleScopes.Add(FULangConversionUtils::ULangStrToFString(RootModuleScope));
    }
    CUTF8StringBuilder CodeBuilder;
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& PackageChild : Package.GetChildren())
    {
        const Verse::Vst::TNodeRef<Verse::Vst::Snippet> Snippet = PackageChild.As<Verse::Vst::Snippet>();
        FVerseSourceFile SourceFile;
        SourceFile.Filename = PackageContainer.DirPath + FULangConversionUtils::ULangStrToFString(Snippet->_Path);
        CodeBuilder.Reset();
        Verse::VstAsCodeSourceAppend(Snippet, CodeBuilder);
        SourceFile.SetSourceCode({(uint8*)CodeBuilder.AsCString(), CodeBuilder.ByteLen()});
        PackageContainer.SourceFiles.Add(MoveTemp(SourceFile));
    }
    return PackageContainer;
}

// Adds/replaces packages declared by each vpackage(...) VST node in CumulativePackages, keyed by
// package name. A package re-declared in a later phase replaces its prior entry; packages not mentioned
// this phase keep their carried-forward source, and newly-seen packages are appended.
AUTORTFM_DISABLE void OverlayVPackages(const ::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& VPackageNodes,
                                       ::TArray<FVersePackageContainer>& CumulativePackages)
{
    for (Verse::Vst::TNodeRef<Verse::Vst::Node> VPackageNode : VPackageNodes)
    {
        VerseLegacy::SBuildContext TempContext = {};
        Verse::Vst::TNodeRef<Verse::Vst::Project> VstProject =
            Verse::Vst::TNodeRef<Verse::Vst::Project>::New("IncrementalOverlayProject");
        ProcessPackageMacro(VPackageNode->As<Verse::Vst::Macro>(), *VstProject, TempContext);

        for (Verse::Vst::TNodeRef<Verse::Vst::Node> ProjectChild : VstProject->GetChildren())
        {
            FVersePackageContainer PkgContainer = MakeVersePackageContainer(*ProjectChild.As<Verse::Vst::Package>());

            int32 ExistingIdx = INDEX_NONE;
            for (int32 Index = 0; Index < CumulativePackages.Num(); ++Index)
            {
                if (CumulativePackages[Index].Name == PkgContainer.Name)
                {
                    ExistingIdx = Index;
                    break;
                }
            }

            if (ExistingIdx == INDEX_NONE)
            {
                CumulativePackages.Add(MoveTemp(PkgContainer));
            }
            else
            {
                CumulativePackages[ExistingIdx] = MoveTemp(PkgContainer);
            }
        }
    }
}

AUTORTFM_DISABLE bool CompileAssertProject(FVerseProjectContainer& ProjectContainer,
                                           const ESolIdeFlags Feature,
                                           const TCHAR* ProjectName,
                                           const bool bTestAgainstIncrementalCompiles,
                                           TFunctionRef<void(ISolarisIde&)> OnBuilt)
{
// Due to the reliance on the Compiled Package Registry, incremental fingerprints and asset usage testing can currently
// only run when using the BPVM.
#if WITH_VERSE_BPVM
    ISolarisModule& SolarisModule = ISolarisModule::Get();

    // Release any packages created by this assert so incremental compilation cannot re-use them
    ON_SCOPE_EXIT
    {
        ::TArray<FName> PackageNames;
        for (const FVersePackageContainer& Package : ProjectContainer.Packages)
        {
            PackageNames.Emplace(Package.Name);
        }
        SolarisModule.GetRuntime()->ReleasePackage(PackageNames);

        TraceLog("TRACE: Calling CollectGarbage with non-incremental purge.");
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    };

    TSharedRef<ISolarisIde> SolarisIde = SolarisModule.MakeDevEnvironment(GetDefaultIdeConfig(Feature));
    TSharedRef<ISolIdeSourceProject> NewSourceProject =
        *CreateSourceProject(ProjectName, ISolarisModule::EBuildMode::Incremental, &ProjectContainer);
    SolarisIde->SetSourceProject(NewSourceProject);
    FSolIdeBuildSettings Settings;
    Settings.bQualifyIdentifiers = GState.bQualifyIdentifiers;
    Settings.bPrintQualifiedCode = GState.bPrintQualifiedCode;
    Settings.bVerbose = GState.bVerbose;
    Settings.LinkSettings = SBuildParams::ELinkParam::RequireComplete;
    Settings.MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
    Settings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
    Settings.Dialect = GState.Dialect;
    const VerseLegacy::SBuildParams BuildParams{._Dialect = Settings.Dialect,
                                          ._bGenerateDigests = true,
                                          ._bGenerateCode = true,
                                          ._bGenerateAutoRTFMBytecode = Settings.bGenerateAutoRTFMBytecode};
    // Run incrementalize at least once to ensure any packages that have not changed are set to `External`.
    uint32 NumIncrementalCompiles = bTestAgainstIncrementalCompiles ? 2 : 1;
    for (; NumIncrementalCompiles > 0; --NumIncrementalCompiles)
    {
        SolarisModule.IncrementalizeProjectSource(NewSourceProject, BuildParams);
        if (!SolarisIde->BuildAll(Settings, MakeDefaultLoggingIdeDiagnostics()))
        {
            ++GState.NumErrors;
            return false;
        }
        OnBuilt(*SolarisIde);
    }
    return true;
#else
    (void)ProjectContainer;
    (void)Feature;
    (void)ProjectName;
    (void)OnBuilt;
    (void)bTestAgainstIncrementalCompiles;
    return false;
#endif // WITH_VERSE_BPVM
}

// ---------------------------------------------------------------------------------------------------------------------
// Incremental-compilation test harness (drives the incremental_compilation macro).
// ---------------------------------------------------------------------------------------------------------------------

// Options parsed from the build_packages(...) macro.
struct FBuildPackagesOptions
{
    // Simulates a cold process boot before this build dropping in-memory incremental state
    bool bSimulateProcessRestart = false;

    /// Overrides `Verse.UploadedAtFNVersion` for this build, so packages without their own version compile at it
    TOptional<int32> UploadedAtFNVersion;
};

// Reads strings from an array{"a", "b", ...} macro node's string-literal elements (order preserved)
AUTORTFM_DISABLE bool ParseStringLiteralArray(const Verse::Vst::Node& MaybeArrayMacro,
                                              const char* FieldDesc,
                                              const VerseLegacy::SBuildContext& BuildContext,
                                              const Verse::Vst::Node& ErrorLocus,
                                              ::TArray<FString>& OutStrings)
{
    const Verse::Vst::Node* Cursor = &MaybeArrayMacro;
    while (Cursor && !IsMacroIdentifier(*Cursor, "array") && Cursor->GetChildCount() == 1)
    {
        Cursor = &*Cursor->GetChildren()[0];
    }
    if (!Cursor || !IsMacroIdentifier(*Cursor, "array"))
    {
        ReportErrorAndDetailCorrectUsage(
            VerseLegacy::CUTF8String("`%s` must be an `array{\"...\", ...}` of string literals.", FieldDesc),
            BuildContext,
            ErrorLocus);
        return false;
    }
    const Verse::Vst::Macro& ArrayMacro = Cursor->As<Verse::Vst::Macro>();
    // A well-formed array{...} is name + one clause; the clause children are the elements (array{} is empty).
    if (ArrayMacro.GetChildCount() >= 2)
    {
        for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Elem : ArrayMacro.GetChildren()[1]->GetChildren())
        {
            const Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> Lit = Elem.As<Verse::Vst::StringLiteral>();
            if (!Lit)
            {
                ReportErrorAndDetailCorrectUsage(
                    VerseLegacy::CUTF8String("`%s` entries must be string literals.", FieldDesc), BuildContext, *Elem);
                return false;
            }
            OutStrings.Add(FULangConversionUtils::ULangStrToFString(Lit->GetSourceText()));
        }
    }
    return true;
}

// ---- test_package support ----------------------------------------------------------------------
// A `test_package` is an ordinary cumulative package (built by `build_packages{}`) that houses `assert:`
// blocks. Each assert becomes a synthesized `<decides>` function inside the package, compiled through the
// normal package pipeline, and run after each build that recompiled anything.

struct FRegisteredTestPackage
{
    VerseLegacy::CUTF8String Name;
    ::TArray<SAssert> Asserts; // one per assert block; run after each build (see RunTestPackages)
};

struct FPendingTestPackage
{
    FVersePackageContainer Container; // overlaid onto the cumulative packages at the next build
    ::TArray<SAssert> Asserts;        // registered on the scope so they run after each build
};

// Builds the FVersePackageContainer for a test_package by assembling a `Package { Snippet { ... } }` VST --
// the author's definitions plus a synthesized `__tests := module:` of `<decides>` assert thunks -- and
// handing it to MakeVersePackageContainer.
// Fills OutAsserts with the SAssert run after each build. Reports a glitch and returns unset if the
// body has no asserts or uses an unsupported `assert_bytecode`.
AUTORTFM_DISABLE TOptional<FVersePackageContainer> MakeTestPackage(const Verse::Vst::Clause& Body,
                                                                   const VerseLegacy::CUTF8String& PackageName,
                                                                   const VerseLegacy::CUTF8String& PackageVersePath,
                                                                   VerseLegacy::EVerseScope Scope,
                                                                   const ::TArray<VerseLegacy::CUTF8String>& Dependencies,
                                                                   const VerseLegacy::SBuildContext& BuildContext,
                                                                   const Verse::Vst::Node& ErrorLocus,
                                                                   ::TArray<SAssert>& OutAsserts)
{
    using namespace Verse::Vst;
    ::TArray<TNodeRef<Node>> Usings;
    ::TArray<TNodeRef<Node>> Asserts;
    ::TArray<TNodeRef<Node>> OtherDefs;
    for (const TNodeRef<Node>& Child : Body.GetChildren())
    {
        if (Child->IsA<Comment>())
        {
            continue;
        }
        if (IsMacroIdentifier(*Child, "using"))
        {
            Usings.Add(Child);
            continue;
        }
        if (const Macro* ChildMacro = Child->AsNullable<Macro>())
        {
            const Identifier* MacroId = ChildMacro->GetName()->AsNullable<Identifier>();
            if (MacroId && IsEvaluationAssertMacroName(MacroId->GetSourceText()))
            {
                if (MacroId->GetSourceText() == "assert_bytecode")
                {
                    ReportErrorAndDetailCorrectUsage(
                        "`assert_bytecode` is not supported inside `test_package`; bytecode checks require the Verse "
                        "VM while `incremental_compilation` requires the BPVM.",
                        BuildContext,
                        ErrorLocus);
                    return {};
                }
                Asserts.Add(Child);
                continue;
            }
        }
        OtherDefs.Add(Child);
    }

    if (Asserts.IsEmpty())
    {
        ReportErrorAndDetailCorrectUsage("`test_package` must contain at least one `assert` (or "
                                         "`assert_runtime_error` / `assert_success_or_runtime_error`).",
                                         BuildContext,
                                         ErrorLocus);
        return {};
    }

    // Build `__tests := module:` holding one `<decides>` thunk per assert, mirroring how the test script
    // itself assembles `__TestScript` (see CTestScriptVstFilter::Filter).
    const Verse::SLocus Whence = Body.Whence();
    TNodeRef<Clause> TestsModuleBody = TNodeRef<Clause>::New(Whence, Clause::EForm::HasSemicolonOrNewline);
    for (int32 Index = 0; Index < Asserts.Num(); ++Index)
    {
        Macro& AssertMacro = Asserts[Index]->As<Macro>();
        const CUTF8String MacroName = AssertMacro.GetName()->As<Identifier>().GetSourceText();
        if (VerseLegacy::TOptional<SAssert> Assert = MakeEvaluationAssert(TestsModuleBody,
                                                                    MacroName,
                                                                    AssertMacro,
                                                                    CUTF8String("__assert%d", Index),
                                                                    "__tests",
                                                                    PackageName,
                                                                    PackageVersePath,
                                                                    BuildContext))
        {
            OutAsserts.Add(MoveTemp(*Assert));
        }
    }
    TNodeRef<Macro> TestsModule =
        TNodeRef<Macro>::New(Whence, TNodeRef<Identifier>::New("module", Whence), ClauseArray{TestsModuleBody});
    TNodeRef<Definition> TestsModuleDef =
        TNodeRef<Definition>::New(Whence, TNodeRef<Identifier>::New("__tests", Whence), TestsModule);

    // Assemble a `Package { Snippet { <author defs> __tests } }` VST
    // then let MakeVersePackageContainer do container construction
    TNodeRef<Package> TestPackage = TNodeRef<Package>::New(PackageName);
    TestPackage->SetWhence(Whence);
    TestPackage->_VersePath = PackageVersePath;
    TestPackage->_VerseScope = Scope;
    for (const CUTF8String& Dependency : Dependencies)
    {
        TestPackage->_DependencyPackages.Add(Dependency);
    }

    TNodeRef<Snippet> TestSnippet = TNodeRef<Snippet>::New(CUTF8String("%s.verse", PackageName.AsCString()));
    TestSnippet->SetWhence(Whence);
    for (const TNodeRef<Node>& Using : Usings)
    {
        Using->RemoveFromParent();
        TestSnippet->AppendChild(Using);
    }
    for (const TNodeRef<Node>& Def : OtherDefs)
    {
        Def->RemoveFromParent();
        TestSnippet->AppendChild(Def);
    }
    TestSnippet->AppendChild(TestsModuleDef);
    TestPackage->AppendChild(TestSnippet);

    return MakeVersePackageContainer(*TestPackage);
}

#if WITH_VERSE_BPVM
const char* IncrementalOutcomeName(ISolarisModule::EPackageIncrementalOutcome Outcome)
{
    switch (Outcome)
    {
    case ISolarisModule::EPackageIncrementalOutcome::WillBeCompiled:
        return "WillBeCompiled";
    case ISolarisModule::EPackageIncrementalOutcome::WillBeSkippedExternal:
        return "WillBeSkippedExternal";
    case ISolarisModule::EPackageIncrementalOutcome::WillBeSkippedLoaded:
        return "WillBeSkippedLoaded";
    case ISolarisModule::EPackageIncrementalOutcome::Ignored:
        return "Ignored";
    }
    return "<unknown>";
}

struct FIncrementalStatistics
{
    uint32 NumFunctions = 0;
    uint32 NumClasses = 0;
    uint32 NumTopLevelDefinitions = 0;
    uint32 NumUsesOfExperimentalDefinitions = 0;
    uint32 NumUsesOfDeprecatedDefinitions = 0;
    uint32 NumUsesOfDiscontinuedDefinitions = 0;

    static const ::TArray<::TPair<const char*, uint32 FIncrementalStatistics::*>>& Fields()
    {
        static const ::TArray<::TPair<const char*, uint32 FIncrementalStatistics::*>> Names{
            {"functions", &FIncrementalStatistics::NumFunctions},
            {"classes", &FIncrementalStatistics::NumClasses},
            {"top_level_definitions", &FIncrementalStatistics::NumTopLevelDefinitions},
            {"experimental_uses", &FIncrementalStatistics::NumUsesOfExperimentalDefinitions},
            {"deprecated_uses", &FIncrementalStatistics::NumUsesOfDeprecatedDefinitions},
            {"discontinued_uses", &FIncrementalStatistics::NumUsesOfDiscontinuedDefinitions}};
        return Names;
    }

    void Accumulate(const VerseLegacy::SBuildEventInfo& EventInfo)
    {
        switch (EventInfo.Type)
        {
        case VerseLegacy::EBuildEvent::FunctionDefinition:
            NumFunctions += EventInfo.Int32;
            break;
        case VerseLegacy::EBuildEvent::ClassDefinition:
            NumClasses += EventInfo.Int32;
            break;
        case VerseLegacy::EBuildEvent::TopLevelDefinition:
            NumTopLevelDefinitions += EventInfo.Int32;
            break;
        case VerseLegacy::EBuildEvent::UseOfExperimentalDefinition:
            ++NumUsesOfExperimentalDefinitions;
            break;
        case VerseLegacy::EBuildEvent::UseOfDeprecatedDefinition:
            ++NumUsesOfDeprecatedDefinitions;
            break;
        case VerseLegacy::EBuildEvent::UseOfDiscontinuedDefinition:
            ++NumUsesOfDiscontinuedDefinitions;
            break;
        default:
            break;
        }
    }
};

// Persistent state for one incremental_compilation scope. build_packages() advances it via
// AdvanceIncrementalPhase(); the expected_* checks read it
struct FIncrementalScope
{
    // Cumulative source packages to compile. build_packages() overlays new packages onto this array
    ::TArray<FVersePackageContainer> CumulativePackages;

    // Persistent dev environment so the Compiled Package Registry survives between builds
    TSharedRef<ISolarisIde> Ide;

    // Package incremental build outcomes from when build_packages() was last called
    ::TMap<FName, ISolarisModule::EPackageIncrementalOutcome> LastOutcomes;
    FVerseProjectContainer LastProject;

    // Reference codes of every warning and error reported by the last build_packages(), freshly compiled
    // and replayed on behalf of skipped packages alike. Compared as sets: some build modes (notably
    // auto-qualification) compile a package's source more than once, so a count means nothing here.
    ::TArray<uint16> LastDiagnosticCodes;

    // Statistics reported by the last build_packages()
    FIncrementalStatistics LastStatistics;
    int32 BuildCount = 0;

    // Both weak-map lists of each package at the last record_persistent_weak_maps{}. Paths keep the registry's order.
    ::TMap<FString, ::TArray<FName>> RecordedWeakMaps;
    ::TMap<FString, ::TArray<FName>> RecordedExternalWriteWeakMaps;
    int32 RecordedAtBuild = 0;

    // Registered test_packages. Test packages run after any build_packages() that recompiled anything.
    // Redeclaring a test_package with the same name replaces its entry (like a redeclared vpackage).
    ::TArray<FRegisteredTestPackage> TestPackages;

    explicit FIncrementalScope(TSharedRef<ISolarisIde> InIde) : Ide(MoveTemp(InIde)) {}
};

AUTORTFM_DISABLE void ReleaseIncrementalScopePackages(const FIncrementalScope& Scope)
{
    ::TArray<FName> PackageNames;
    for (const FVersePackageContainer& Pkg : Scope.CumulativePackages)
    {
        PackageNames.Emplace(Pkg.Name);
    }
    ISolarisModule::Get().GetRuntime()->ReleasePackage(PackageNames);
}

// Runs the next phase for an incremental compilation test. Overlays PendingVPackages onto Scope.CumulativePackages and
// accumulates per-package outcomes in Scope.LastOutcomes and Scope.LastProject.
// Returns false on a hard build failure (the scope should stop).
AUTORTFM_DISABLE bool AdvanceIncrementalPhase(FIncrementalScope& Scope,
                                              const ::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& PendingVPackages,
                                              const FBuildPackagesOptions& Options,
                                              const VerseLegacy::SBuildContext& BuildContext,
                                              const Verse::Vst::Macro& MacroNode)
{
    ISolarisModule& SolarisModule = ISolarisModule::Get();

    TOptional<TGuardConsoleVariable<int32>> GuardUploadedAtFNVersion;
    if (Options.UploadedAtFNVersion)
    {
        GuardUploadedAtFNVersion.Emplace(TEXT("Verse.UploadedAtFNVersion"), *Options.UploadedAtFNVersion);
    }

    if (Options.bSimulateProcessRestart)
    {
        if (GOptions->bUseAllHostPackages)
        {
            ReleaseIncrementalScopePackages(Scope);
        }
        else
        {
            SolarisModule.ResetIncrementalState();
        }
    }

    OverlayVPackages(PendingVPackages, Scope.CumulativePackages);

    const int32 BuildNumber = Scope.BuildCount + 1;

    // Build a fresh project container from the cumulative source. On the cold build, release any previously-compiled
    // packages so the first build genuinely compiles everything.
    FVerseProjectContainer ProjectContainer;
    ::TArray<FName> PreviouslyCompiledPackageNames;
    for (const FVersePackageContainer& Pkg : Scope.CumulativePackages)
    {
        ProjectContainer.Packages.Add(Pkg);
        if (Scope.BuildCount == 0)
        {
            PreviouslyCompiledPackageNames.Emplace(Pkg.Name);
        }
    }
    SolarisModule.GetRuntime()->ReleasePackage(PreviouslyCompiledPackageNames);

    FSolIdeBuildSettings Settings;
    Settings.bQualifyIdentifiers = GState.bQualifyIdentifiers;
    Settings.bPrintQualifiedCode = GState.bPrintQualifiedCode;
    Settings.bVerbose = GState.bVerbose;
    Settings.LinkSettings = SBuildParams::ELinkParam::RequireComplete;
    Settings.MaxNumPersistentVars = GState.MaxNumPersistentVars;
    Settings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
    Settings.Dialect = GState.Dialect;
    const VerseLegacy::SBuildParams BuildParams{._Dialect = Settings.Dialect,
                                          ._bGenerateDigests = true,
                                          ._bGenerateCode = true,
                                          ._bGenerateAutoRTFMBytecode = Settings.bGenerateAutoRTFMBytecode};

    ::TMap<FName, ISolarisModule::EPackageIncrementalOutcome> IncrementalizeOutcomes;

    TSharedRef<ISolIdeSourceProject> SourceProject = *CreateSourceProject(TEXT("IncrementalCompilationProject"),
                                                                          ISolarisModule::EBuildMode::Incremental,
                                                                          &ProjectContainer,
                                                                          /*bIncrementalizeHostPackages =*/false);
    Scope.Ide->SetSourceProject(SourceProject);

    // Record what this phase reports, so a test can assert that a skipped package still surfaces its warnings.
    // Only warnings and errors are recorded; informational diagnostics are noise for that assertion.
    ::TArray<uint16> PhaseDiagnosticCodes;
    FIncrementalStatistics PhaseStatistics;
    const TSharedRef<ISolarisIdeDiagnostics> PhaseDiagnostics = MakeIdeDiagnostics(
        [&PhaseDiagnosticCodes, BuildNumber](const FSolDiagnostic& D) {
            if (D.Info.Severity <= ::ELogVerbosity::Warning)
            {
                PhaseDiagnosticCodes.Add(D.Info.ReferenceCode);
            }
            // Logged at Display rather than reported at its own severity: a phase's diagnostics are
            // expected test data asserted by `expected_diagnostics`, and reporting them would put them on
            // stderr, where the test runner reads them as the test misbehaving.
            AlwaysLog(VerseLegacy::ELogVerbosity::Display,
                      "build %d diagnostic V%u at %s(%d): %s",
                      BuildNumber,
                      static_cast<unsigned>(D.Info.ReferenceCode),
                      TCHAR_TO_UTF8(*D.Location.FilePath),
                      D.Location.RowSpan.X,
                      TCHAR_TO_UTF8(*D.Info.Message));
        },
        [&PhaseStatistics](const VerseLegacy::SBuildEventInfo& EventInfo) { PhaseStatistics.Accumulate(EventInfo); });

    // Mirrors the editor: the sink re-emits what skipped packages cached, so a phase reports the same
    // diagnostics and statistics whether or not it recompiled anything.
    ISolarisModule::FIncrementalizeOutcome IterOutcome;
    const int NumPackagesToCompile = SolarisModule.IncrementalizeProjectSource(SourceProject,
                                                                               BuildParams,
                                                                               ISolarisModule::EBuildMode::Incremental,
                                                                               &IterOutcome,
                                                                               &PhaseDiagnostics.Get(),
                                                                               /*bReplayCachedStatistics =*/true);

    for (const ::TPair<FName, ISolarisModule::EPackageIncrementalOutcome>& Pair : IterOutcome.PackageOutcomes)
    {
        const ISolarisModule::EPackageIncrementalOutcome* Prior = IncrementalizeOutcomes.Find(Pair.Key);
        if (Pair.Value == ISolarisModule::EPackageIncrementalOutcome::WillBeCompiled)
        {
            const bool bWasCompiledBefore =
                (Prior && *Prior == ISolarisModule::EPackageIncrementalOutcome::WillBeCompiled);
            IncrementalizeOutcomes.Add(Pair.Key, Pair.Value);
        }
        else if (!Prior)
        {
            IncrementalizeOutcomes.Add(Pair.Key, Pair.Value);
        }
    }

    if (NumPackagesToCompile > 0 && !Scope.Ide->BuildAll(Settings, PhaseDiagnostics))
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`incremental_compilation` build %d BuildAll failed.", BuildNumber)),
            SGlitchLocus(&MacroNode));
        return false;
    }

    for (const ::TPair<const char*, uint32 FIncrementalStatistics::*>& Field : FIncrementalStatistics::Fields())
    {
        AlwaysLog(VerseLegacy::ELogVerbosity::Display,
                  "build %d statistic %s=%u",
                  BuildNumber,
                  Field.Key,
                  PhaseStatistics.*(Field.Value));
    }

    Scope.LastDiagnosticCodes = MoveTemp(PhaseDiagnosticCodes);
    Scope.LastStatistics = PhaseStatistics;
    Scope.LastOutcomes = MoveTemp(IncrementalizeOutcomes);
    Scope.LastProject = MoveTemp(ProjectContainer);
    ++Scope.BuildCount;
    return true;
}

// Confirms which packages were compiled based on the Scope's LastOutcomes. Reports a diagnostic on mismatch.
AUTORTFM_DISABLE void CheckExpectedRebuildSet(const FIncrementalScope& Scope,
                                              const ::TArray<FString>& ExpectedNames,
                                              const VerseLegacy::SBuildContext& BuildContext,
                                              const Verse::Vst::Node& ErrorLocus)
{
    ::TSet<FName> ExpectedRebuildSet;
    for (const FString& ExpectedName : ExpectedNames)
    {
        ExpectedRebuildSet.Emplace(ExpectedName);
    }

    bool bMatched = true;
    CUTF8StringBuilder MismatchBuilder;
    for (const FVersePackageContainer& Pkg : Scope.LastProject.Packages)
    {
        const FName UEName(*Pkg.Name);
        const ISolarisModule::EPackageIncrementalOutcome* PkgOutcome = Scope.LastOutcomes.Find(UEName);
        const bool bExpectedRebuild = ExpectedRebuildSet.Contains(UEName);

        if (!PkgOutcome)
        {
            bMatched = false;
            MismatchBuilder.AppendFormat("\n  package `%s`: not in the build's outcome map",
                                         FULangConversionUtils::FStringToULangStr(Pkg.Name).AsCString());
            continue;
        }

        const bool bActualRebuild = (*PkgOutcome == ISolarisModule::EPackageIncrementalOutcome::WillBeCompiled);
        if (bActualRebuild != bExpectedRebuild)
        {
            bMatched = false;
            MismatchBuilder.AppendFormat("\n  package `%s`: expected %s, actual %s",
                                         FULangConversionUtils::FStringToULangStr(Pkg.Name).AsCString(),
                                         bExpectedRebuild ? "Compile" : "SkippedExternal",
                                         IncrementalOutcomeName(*PkgOutcome));
        }
    }

    if (!bMatched)
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`expected_rebuild_set` mismatch after build %d:%s",
                                             Scope.BuildCount,
                                             MismatchBuilder.AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

// Confirms the warning and error reference codes reported by the last build against the expected ones,
// whether they came from compiling a package or from the cache of one that was skipped. Compares sets:
// auto-qualification compiles a package's source twice, so a code can legitimately arrive more than once.
AUTORTFM_DISABLE void CheckExpectedDiagnostics(const FIncrementalScope& Scope,
                                               const ::TArray<FString>& ExpectedCodes,
                                               const VerseLegacy::SBuildContext& BuildContext,
                                               const Verse::Vst::Node& ErrorLocus)
{
    const char* const FieldName = "expected_diagnostics";
    auto SortedUnique = [](::TArray<uint16> Codes) -> ::TArray<uint16> {
        Codes.Sort();
        ::TArray<uint16> Unique;
        for (const uint16 Code : Codes)
        {
            if (Unique.IsEmpty() || Unique.Last() != Code)
            {
                Unique.Add(Code);
            }
        }
        return Unique;
    };

    auto FormatCodes = [](const ::TArray<uint16>& Codes) -> CUTF8String {
        if (Codes.IsEmpty())
        {
            return CUTF8String("<none>");
        }
        CUTF8StringBuilder Builder;
        for (int32 Index = 0; Index < Codes.Num(); ++Index)
        {
            Builder.AppendFormat(Index == 0 ? "%u" : ", %u", Codes[Index]);
        }
        return Builder.MoveToString();
    };

    ::TArray<uint16> Expected;
    Expected.Reserve(ExpectedCodes.Num());
    for (const FString& CodeString : ExpectedCodes)
    {
        // Digits only and in range: `IsNumeric` accepts signs and decimal points, and a value above
        // MAX_uint16 would silently wrap to a code the test author never wrote.
        const bool bIsDigits = !CodeString.IsEmpty() && CodeString.FindLastCharByPredicate([](TCHAR Char) {
            return !FChar::IsDigit(Char);
        }) == INDEX_NONE;
        const int64 CodeValue = bIsDigits ? FCString::Atoi64(*CodeString) : -1;
        if (!bIsDigits || CodeValue > MAX_uint16)
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                              VerseLegacy::CUTF8String("`%s` entries must be diagnostic reference codes in "
                                                 "0..%u, e.g. \"2009\"; got \"%ls\".",
                                                 FieldName,
                                                 static_cast<unsigned>(MAX_uint16),
                                                 *CodeString)),
                SGlitchLocus(&ErrorLocus));
            return;
        }
        Expected.Add(static_cast<uint16>(CodeValue));
    }

    const ::TArray<uint16> ExpectedSet = SortedUnique(MoveTemp(Expected));
    const ::TArray<uint16> ActualSet = SortedUnique(Scope.LastDiagnosticCodes);
    if (ExpectedSet != ActualSet)
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s` mismatch after build %d: expected %s, actual %s",
                                             FieldName,
                                             Scope.BuildCount,
                                             FormatCodes(ExpectedSet).AsCString(),
                                             FormatCodes(ActualSet).AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

// Confirms the last build's statistics against `"<name>=<count>"` entries. Only the named fields are asserted.
AUTORTFM_DISABLE void CheckExpectedStatistics(const FIncrementalScope& Scope,
                                              const ::TArray<FString>& ExpectedEntries,
                                              const VerseLegacy::SBuildContext& BuildContext,
                                              const Verse::Vst::Node& ErrorLocus)
{
    const char* const FieldName = "expected_statistics";

    auto ReportUsage = [&](const CUTF8String& Detail) {
        ++GState.NumErrors;
        CUTF8StringBuilder KnownFields;
        for (const ::TPair<const char*, uint32 FIncrementalStatistics::*>& Field : FIncrementalStatistics::Fields())
        {
            KnownFields.AppendFormat(KnownFields.IsEmpty() ? "%s" : ", %s", Field.Key);
        }
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s` %s Entries are \"<name>=<count>\", where <name> is one of: %s.",
                                             FieldName,
                                             Detail.AsCString(),
                                             KnownFields.AsCString())),
            SGlitchLocus(&ErrorLocus));
    };

    CUTF8StringBuilder MismatchBuilder;
    for (const FString& EntryString : ExpectedEntries)
    {
        FString FieldPart;
        FString CountPart;
        if (!EntryString.Split(TEXT("="), &FieldPart, &CountPart))
        {
            ReportUsage(VerseLegacy::CUTF8String("entry \"%s\" is missing its `=`.",
                                           FULangConversionUtils::FStringToULangStr(EntryString).AsCString()));
            return;
        }

        FieldPart.TrimStartAndEndInline();
        CountPart.TrimStartAndEndInline();

        uint32 FIncrementalStatistics::*Field = nullptr;
        for (const ::TPair<const char*, uint32 FIncrementalStatistics::*>& Candidate : FIncrementalStatistics::Fields())
        {
            if (FieldPart == UTF8_TO_TCHAR(Candidate.Key))
            {
                Field = Candidate.Value;
                break;
            }
        }
        if (!Field)
        {
            ReportUsage(VerseLegacy::CUTF8String("does not know the statistic \"%s\".",
                                           FULangConversionUtils::FStringToULangStr(FieldPart).AsCString()));
            return;
        }

        // Digits only: `IsNumeric` accepts signs and decimal points, which would silently become another count.
        const bool bIsDigits = !CountPart.IsEmpty() && CountPart.FindLastCharByPredicate([](TCHAR Char) {
            return !FChar::IsDigit(Char);
        }) == INDEX_NONE;
        const int64 ExpectedCount = bIsDigits ? FCString::Atoi64(*CountPart) : -1;
        if (!bIsDigits || ExpectedCount > MAX_uint32)
        {
            ReportUsage(VerseLegacy::CUTF8String("expects a count in 0..%llu, got \"%s\".",
                                           static_cast<unsigned long long>(MAX_uint32),
                                           FULangConversionUtils::FStringToULangStr(CountPart).AsCString()));
            return;
        }

        // Variant-independent on purpose: a mismatch in the --qualify-identifiers variant alone means its
        // pre-qualify pass has started recording statistics again.
        const uint32 ActualCount = Scope.LastStatistics.*Field;
        if (ActualCount != static_cast<uint32>(ExpectedCount))
        {
            MismatchBuilder.AppendFormat("\n  %s: expected %llu, actual %u",
                                         FULangConversionUtils::FStringToULangStr(FieldPart).AsCString(),
                                         static_cast<unsigned long long>(ExpectedCount),
                                         ActualCount);
        }
    }

    if (!MismatchBuilder.IsEmpty())
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                                              VerseLegacy::CUTF8String("`%s` mismatch after build %d:%s",
                                                                                 FieldName,
                                                                                 Scope.BuildCount,
                                                                                 MismatchBuilder.AsCString())),
                                                SGlitchLocus(&ErrorLocus));
    }
}

// Confirms the persistent weak maps of the named package(s) by full Verse path, in any order.
// With bExternalWrite set, it confirms only the externally writable ones.
// Queried through `ISolarisIde` rather than straight from the compiled package registry, so that the
// accessor the cook and analytics paths read through is covered too.
// A named package absent from that build is a test-authoring error. Reports on mismatch.
AUTORTFM_DISABLE void CheckExpectedPersistentWeakMaps(const FIncrementalScope& Scope,
                                                      const ::TArray<FString>& TargetPackages,
                                                      const ::TArray<FString>& ExpectedPaths,
                                                      const bool bExternalWrite,
                                                      const VerseLegacy::SBuildContext& BuildContext,
                                                      const Verse::Vst::Node& ErrorLocus)
{
    const char* const StatementName =
        bExternalWrite ? "expected_persistent_external_write_weak_maps" : "expected_persistent_weak_maps";

    auto CaseSensitiveLess = [](const FString& A, const FString& B) {
        return A.Compare(B, ESearchCase::CaseSensitive) < 0;
    };

    auto SortedPaths = [&CaseSensitiveLess](::TArray<FName> Paths) -> ::TArray<FString> {
        ::TArray<FString> Strings;
        Strings.Reserve(Paths.Num());
        for (const FName Path : Paths)
        {
            Strings.Add(Path.ToString());
        }
        Strings.Sort(CaseSensitiveLess);
        return Strings;
    };

    auto FormatPaths = [](const ::TArray<FString>& Paths) -> CUTF8String {
        if (Paths.IsEmpty())
        {
            return CUTF8String("<none>");
        }
        CUTF8StringBuilder Builder;
        for (int32 Index = 0; Index < Paths.Num(); ++Index)
        {
            Builder.AppendFormat(Index == 0 ? "`%s`" : ", `%s`",
                                 FULangConversionUtils::FStringToULangStr(Paths[Index]).AsCString());
        }
        return Builder.MoveToString();
    };

    ::TMap<FString, ::TArray<FName>> PackageWeakMapMap;
    ::TMap<FString, ::TArray<FName>> PackageExternalWriteWeakMapMap;
    if (!Scope.Ide->GetPersistentWeakMaps(PackageWeakMapMap, PackageExternalWriteWeakMapMap))
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s`: failed to query persistent weak maps.", StatementName)),
            SGlitchLocus(&ErrorLocus));
        return;
    }
    const ::TMap<FString, ::TArray<FName>>& SelectedMap =
        bExternalWrite ? PackageExternalWriteWeakMapMap : PackageWeakMapMap;

    ::TArray<FName> ActualWeakMaps;
    for (const FString& TargetName : TargetPackages)
    {
        const bool bInProject = Scope.LastProject.Packages.ContainsByPredicate(
            [&TargetName](const FVersePackageContainer& Pkg) { return Pkg.Name == TargetName; });
        if (!bInProject)
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(
                    EDiagnostic::ErrToolchain_Injection,
                    VerseLegacy::CUTF8String("`%s`: package `%ls` was not built in this scope.", StatementName, *TargetName)),
                SGlitchLocus(&ErrorLocus));
            return;
        }

        if (const ::TArray<FName>* PackageWeakMaps = SelectedMap.Find(TargetName))
        {
            ActualWeakMaps.Append(*PackageWeakMaps);
        }
    }

    // FString equality and sorting ignore case, but the cook writes these paths as JSON strings, where case counts.
    ::TArray<FString> Expected = ExpectedPaths;
    Expected.Sort(CaseSensitiveLess);
    ::TArray<FString> Actual = SortedPaths(MoveTemp(ActualWeakMaps));
    bool bSame = Expected.Num() == Actual.Num();
    for (int32 Index = 0; bSame && Index < Expected.Num(); ++Index)
    {
        bSame = Expected[Index].Equals(Actual[Index], ESearchCase::CaseSensitive);
    }
    if (!bSame)
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s` mismatch after build %d: expected %s, actual %s",
                                             StatementName,
                                             Scope.BuildCount,
                                             FormatPaths(Expected).AsCString(),
                                             FormatPaths(Actual).AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

AUTORTFM_DISABLE bool QueryLastBuildPersistentWeakMaps(const FIncrementalScope& Scope,
                                                       const char* StatementName,
                                                       ::TMap<FString, ::TArray<FName>>& OutWeakMaps,
                                                       ::TMap<FString, ::TArray<FName>>& OutExternalWriteWeakMaps,
                                                       const VerseLegacy::SBuildContext& BuildContext,
                                                       const Verse::Vst::Node& ErrorLocus)
{
    const char* Problem = nullptr;
    if (Scope.LastProject.Packages.IsEmpty())
    {
        Problem = "no package was built in this scope";
    }
    else if (!Scope.Ide->GetPersistentWeakMaps(OutWeakMaps, OutExternalWriteWeakMaps))
    {
        Problem = "failed to query persistent weak maps";
    }

    if (Problem)
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s`: %s.", StatementName, Problem)),
            SGlitchLocus(&ErrorLocus));
        return false;
    }
    return true;
}

// Records both weak-map lists of every package in the last build, including packages it skipped.
AUTORTFM_DISABLE void RecordPersistentWeakMaps(FIncrementalScope& Scope,
                                               const VerseLegacy::SBuildContext& BuildContext,
                                               const Verse::Vst::Node& ErrorLocus)
{
    ::TMap<FString, ::TArray<FName>> PackageWeakMapMap;
    ::TMap<FString, ::TArray<FName>> PackageExternalWriteWeakMapMap;
    if (!QueryLastBuildPersistentWeakMaps(Scope,
                                          "record_persistent_weak_maps",
                                          PackageWeakMapMap,
                                          PackageExternalWriteWeakMapMap,
                                          BuildContext,
                                          ErrorLocus))
    {
        return;
    }

    Scope.RecordedWeakMaps.Reset();
    Scope.RecordedExternalWriteWeakMaps.Reset();
    for (const FVersePackageContainer& Pkg : Scope.LastProject.Packages)
    {
        const ::TArray<FName>* WeakMaps = PackageWeakMapMap.Find(Pkg.Name);
        const ::TArray<FName>* ExternalWriteWeakMaps = PackageExternalWriteWeakMapMap.Find(Pkg.Name);
        Scope.RecordedWeakMaps.Add(Pkg.Name, WeakMaps ? *WeakMaps : ::TArray<FName>());
        Scope.RecordedExternalWriteWeakMaps.Add(Pkg.Name,
                                                ExternalWriteWeakMaps ? *ExternalWriteWeakMaps : ::TArray<FName>());
    }
    Scope.RecordedAtBuild = Scope.BuildCount;
}

// Confirms that every package's two weak-map lists match the last record_persistent_weak_maps{}: same packages,
// same paths, same order. Order counts because the cook writes these lists as JSON arrays in registry order.
AUTORTFM_DISABLE void CheckPersistentWeakMapsMatchRecord(const FIncrementalScope& Scope,
                                                         const VerseLegacy::SBuildContext& BuildContext,
                                                         const Verse::Vst::Node& ErrorLocus)
{
    ::TMap<FString, ::TArray<FName>> PackageWeakMapMap;
    ::TMap<FString, ::TArray<FName>> PackageExternalWriteWeakMapMap;
    if (!QueryLastBuildPersistentWeakMaps(Scope,
                                          "expected_persistent_weak_maps_match_record",
                                          PackageWeakMapMap,
                                          PackageExternalWriteWeakMapMap,
                                          BuildContext,
                                          ErrorLocus))
    {
        return;
    }

    auto DescribeList = [](const ::TArray<FName>* Paths) -> CUTF8String {
        if (!Paths)
        {
            return CUTF8String("<not recorded>");
        }
        if (Paths->IsEmpty())
        {
            return CUTF8String("<none>");
        }
        CUTF8StringBuilder Builder;
        for (int32 Index = 0; Index < Paths->Num(); ++Index)
        {
            Builder.AppendFormat(Index == 0 ? "`%s`" : ", `%s`",
                                 FULangConversionUtils::FStringToULangStr((*Paths)[Index].ToString()).AsCString());
        }
        return Builder.MoveToString();
    };

    // FName equality ignores case, and a path that only changes case is still a different JSON string.
    auto SamePaths = [](const ::TArray<FName>* A, const ::TArray<FName>* B) -> bool {
        if (!A || !B)
        {
            return A == B;
        }
        if (A->Num() != B->Num())
        {
            return false;
        }
        for (int32 Index = 0; Index < A->Num(); ++Index)
        {
            if (!(*A)[Index].ToString().Equals((*B)[Index].ToString(), ESearchCase::CaseSensitive))
            {
                return false;
            }
        }
        return true;
    };

    bool bMatched = true;
    CUTF8StringBuilder MismatchBuilder;
    for (const FVersePackageContainer& Pkg : Scope.LastProject.Packages)
    {
        const struct
        {
            const char* Label;
            const ::TArray<FName>* Recorded;
            const ::TArray<FName>* Actual;
        } Lists[] = {
            {"weak maps", Scope.RecordedWeakMaps.Find(Pkg.Name), PackageWeakMapMap.Find(Pkg.Name)},
            {"external-write weak maps",
             Scope.RecordedExternalWriteWeakMaps.Find(Pkg.Name),
             PackageExternalWriteWeakMapMap.Find(Pkg.Name)},
        };
        for (const auto& List : Lists)
        {
            if (!SamePaths(List.Recorded, List.Actual))
            {
                bMatched = false;
                MismatchBuilder.AppendFormat("\n  package `%s` %s: recorded %s, actual %s",
                                             FULangConversionUtils::FStringToULangStr(Pkg.Name).AsCString(),
                                             List.Label,
                                             DescribeList(List.Recorded).AsCString(),
                                             DescribeList(List.Actual).AsCString());
            }
        }
    }

    if (!bMatched)
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`expected_persistent_weak_maps_match_record` mismatch after build %d "
                                             "(recorded after build %d):%s",
                                             Scope.BuildCount,
                                             Scope.RecordedAtBuild,
                                             MismatchBuilder.AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

/**
 * Confirms whether the asset usage graph records the package's definition at the package-relative path ("scope.path")
 * as unlinkable from other packages.  A package absent from that build, or a path with no usage node, is a
 * test-authoring error.  Reports on mismatch.
 */
AUTORTFM_DISABLE void CheckPackagePrivate(const FIncrementalScope& Scope,
                                          const FString& PackageName,
                                          const FString& VersePath,
                                          bool bExpectPackagePrivate,
                                          const SBuildContext& BuildContext,
                                          const Verse::Vst::Node& ErrorLocus)
{
    using namespace UE::VersePackage;

    auto Report = [&BuildContext, &ErrorLocus](CUTF8String&& Message) {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(SGlitchResult(EDiagnostic::ErrToolchain_Injection, MoveTemp(Message)),
                                                SGlitchLocus(&ErrorLocus));
    };

    // TCHAR isn't wchar_t on every platform, so messages format UTF-8 with %s rather than TCHAR with %ls.
    const CUTF8String PackageNameUtf8 = FULangConversionUtils::FStringToULangStr(PackageName);
    const CUTF8String VersePathUtf8 = FULangConversionUtils::FStringToULangStr(VersePath);

    const bool bInProject = Scope.LastProject.Packages.ContainsByPredicate(
        [&PackageName](const FVersePackageContainer& Pkg) { return Pkg.Name == PackageName; });
    if (!bInProject)
    {
        Report(CUTF8String("`assert_package_private`: package `%s` was not built in this scope.",
                           PackageNameUtf8.AsCString()));
        return;
    }

    const TSharedPtr<const IAssetUsageGraph> AssetUsage =
        ISolarisModule::Get().GetRuntime()->GetPackageAssetUsage(FName(*PackageName));
    const FAssetUsageNodeIndex Node =
        AssetUsage ? AssetUsage->FindNode(VersePathUtf8) : FAssetUsageNodeIndex();
    if (!Node.IsValid())
    {
        Report(CUTF8String("`assert_package_private`: package `%s` has no usage node for `%s` after build %d.",
                           PackageNameUtf8.AsCString(),
                           VersePathUtf8.AsCString(),
                           Scope.BuildCount));
        return;
    }
    const bool bIsPackagePrivate = AssetUsage->IsPackagePrivate(Node);
    if (bIsPackagePrivate != bExpectPackagePrivate)
    {
        Report(CUTF8String("`assert_package_private`: `%s` is %spackage-private after build %d, expected otherwise.",
                           VersePathUtf8.AsCString(),
                           bIsPackagePrivate ? "" : "not ",
                           Scope.BuildCount));
    }
}

// Confirms the union of the used-asset dependencies of the named package(s) against the expected asset-path set.
// A named package absent from that build is a test-authoring error. Reports on mismatch.
AUTORTFM_DISABLE void CheckExpectedUsedAssets(const FIncrementalScope& Scope,
                                              const ::TArray<FString>& TargetPackages,
                                              const ::TArray<FString>& ExpectedAssetPaths,
                                              const VerseLegacy::SBuildContext& BuildContext,
                                              const Verse::Vst::Node& ErrorLocus)
{
    ::TMap<FString, ::TArray<FName>> PackageAssetMap;
    if (!Scope.Ide->GetUsedAssetDependencies(PackageAssetMap))
    {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`expected_used_assets`: failed to query used-asset dependencies.")),
            SGlitchLocus(&ErrorLocus));
        return;
    }

    ::TSet<FName> ActualUsedAssets;
    for (const FString& TargetName : TargetPackages)
    {
        const bool bInProject = Scope.LastProject.Packages.ContainsByPredicate(
            [&TargetName](const FVersePackageContainer& Pkg) { return Pkg.Name == TargetName; });
        if (!bInProject)
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                              VerseLegacy::CUTF8String("`expected_used_assets`: package `%ls` was not built in this scope.",
                                                 *TargetName)),
                SGlitchLocus(&ErrorLocus));
            return;
        }
        if (const ::TArray<FName>* Used = PackageAssetMap.Find(TargetName))
        {
            for (const FName AssetPath : *Used)
            {
                ActualUsedAssets.Add(AssetPath);
            }
        }
    }

    ::TSet<FName> ExpectedSet;
    for (const FString& ExpectedAssetPath : ExpectedAssetPaths)
    {
        ExpectedSet.Emplace(ExpectedAssetPath);
    }
    bool bMatched = (ActualUsedAssets.Num() == ExpectedSet.Num());
    if (bMatched)
    {
        for (const FName AssetPath : ActualUsedAssets)
        {
            if (!ExpectedSet.Contains(AssetPath))
            {
                bMatched = false;
                break;
            }
        }
    }

    if (!bMatched)
    {
        CUTF8StringBuilder ErrorBuilder;
        auto PrintContainer = [](const auto& Container, CUTF8StringBuilder& Builder) {
            Builder.Append("[");
            for (const FName AssetPath : Container)
            {
                Builder.AppendFormat("%s, ", FULangConversionUtils::FNameToULangStr(AssetPath).AsCString());
            }
            if (!Container.IsEmpty())
            {
                Builder.TrimEnd(' ');
                Builder.TrimEnd(',');
            }
            Builder.Append("]");
        };
        ErrorBuilder.Append("\n\tExpected: ");
        PrintContainer(ExpectedSet, ErrorBuilder);
        ErrorBuilder.Append("\n\tActual: ");
        PrintContainer(ActualUsedAssets, ErrorBuilder);
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`expected_used_assets` mismatch after build %d:%s",
                                             Scope.BuildCount,
                                             ErrorBuilder.AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

// NOTE: (yiliang.siew) Tests the `<localizes>` exported information
AUTORTFM_DISABLE void CheckExpectedLocalizationInfo(const FIncrementalScope& Scope,
                                                    const ::TArray<FString>& TargetPackages,
                                                    const ::TArray<FString>& ExpectedEntries,
                                                    const bool bStringInfo,
                                                    const VerseLegacy::SBuildContext& BuildContext,
                                                    const Verse::Vst::Node& ErrorLocus)
{
    const char* MacroName = bStringInfo ? "expected_string_info" : "expected_localization_info";
    ISolarisRuntime& SolarisRuntime = ISolarisModule::Get().GetRuntime().Get();
    ::TArray<FString> ActualEntries;
    for (const FString& TargetName : TargetPackages)
    {
        const bool bInProject = Scope.LastProject.Packages.ContainsByPredicate(
            [&TargetName](const FVersePackageContainer& Pkg) { return Pkg.Name == TargetName; });
        if (!bInProject)
        {
            ++GState.NumErrors;
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                              VerseLegacy::CUTF8String("`%s`: package `%ls` was not built in this scope.", MacroName, *TargetName)),
                SGlitchLocus(&ErrorLocus));
            return;
        }
        VerseLegacy::TArray<VerseLegacy::FSolLocalizationInfo> LocalizationInfos;
        VerseLegacy::TArray<VerseLegacy::FSolLocalizationInfo> StringInfos;
        SolarisRuntime.GetPackageLocalizationInfo(FName(*TargetName), LocalizationInfos, StringInfos);
        for (const VerseLegacy::FSolLocalizationInfo& Info : bStringInfo ? StringInfos : LocalizationInfos)
        {
            const FString Path(FULangConversionUtils::ULangStrToFString(Info.Path));
            const FString Default(FULangConversionUtils::ULangStrToFString(Info.Default));
            const FString Where(FULangConversionUtils::ULangStrToFString(FilePathUtils::GetFileName(Info.Where)));
            ActualEntries.Add(bStringInfo ? FString::Printf(TEXT("%s|%s"), *Default, *Where)
                                          : FString::Printf(TEXT("%s|%s|%s"), *Path, *Default, *Where));
        }
    }

    ::TSet<FString, FLocKeySetFuncs> ActualSet;
    ::TSet<FString, FLocKeySetFuncs> ExpectedSet;
    const auto AddEntry = [](::TSet<FString, FLocKeySetFuncs>& Set, const FString& Entry)
    {
        int32 WhereIndex = INDEX_NONE;
        Set.Add(GState.bQualifyIdentifiers && Entry.FindLastChar(TCHAR('|'), WhereIndex) ? Entry.Left(WhereIndex) : Entry);
    };
    for (const FString& Entry : ActualEntries)
    {
        AddEntry(ActualSet, Entry);
    }
    for (const FString& Entry : ExpectedEntries)
    {
        AddEntry(ExpectedSet, Entry);
    }
    bool bMatches = ActualSet.Num() == ExpectedSet.Num();
    for (const FString& Entry : ExpectedSet)
    {
        bMatches = bMatches && ActualSet.Contains(Entry);
    }
    if (!bMatches)
    {
        CUTF8StringBuilder ErrorBuilder;
        ErrorBuilder.Append("\n\tExpected:");
        for (const FString& Entry : ExpectedEntries)
        {
            ErrorBuilder.AppendFormat("\n\t\t%ls", *Entry);
        }
        ErrorBuilder.Append("\n\tActual:");
        for (const FString& Entry : ActualEntries)
        {
            ErrorBuilder.AppendFormat("\n\t\t%ls", *Entry);
        }
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                          VerseLegacy::CUTF8String("`%s` mismatch after build %d:%s", MacroName, Scope.BuildCount, ErrorBuilder.AsCString())),
            SGlitchLocus(&ErrorLocus));
    }
}

// Defined with the deferred test-script assert machinery below.
AUTORTFM_DISABLE bool ExecuteAssertMethod(const SAssert& Assert, const CUTF8String& SourceFilePath);

// Overlays a built test_package onto the scope so build_packages{} compiles it like any other package,
// and registers its asserts to run after each build. A redeclaration replaces the prior entry by name.
void OverlayTestPackage(FIncrementalScope& Scope, FPendingTestPackage&& Pending)
{
    const FString PackageName = Pending.Container.Name;

    int32 ExistingPackage = INDEX_NONE;
    for (int32 Index = 0; Index < Scope.CumulativePackages.Num(); ++Index)
    {
        if (Scope.CumulativePackages[Index].Name == PackageName)
        {
            ExistingPackage = Index;
            break;
        }
    }
    if (ExistingPackage == INDEX_NONE)
    {
        Scope.CumulativePackages.Add(MoveTemp(Pending.Container));
    }
    else
    {
        Scope.CumulativePackages[ExistingPackage] = MoveTemp(Pending.Container);
    }

    FRegisteredTestPackage Registered{FULangConversionUtils::FStringToULangStr(PackageName), MoveTemp(Pending.Asserts)};
    int32 ExistingRegistration = INDEX_NONE;
    for (int32 Index = 0; Index < Scope.TestPackages.Num(); ++Index)
    {
        if (Scope.TestPackages[Index].Name == Registered.Name)
        {
            ExistingRegistration = Index;
            break;
        }
    }
    if (ExistingRegistration == INDEX_NONE)
    {
        Scope.TestPackages.Add(MoveTemp(Registered));
    }
    else
    {
        Scope.TestPackages[ExistingRegistration] = MoveTemp(Registered);
    }
}

// Runs every registered test_package's asserts against the most recent build. Called after a build that
// recompiled at least one package; a <decides> failure is reported as a test failure. The SAssert records
// were built once (at declaration), so this just locates and invokes each compiled `__tests` function.
AUTORTFM_DISABLE void
RunTestPackages(FIncrementalScope& Scope, const VerseLegacy::SBuildContext& BuildContext, const Verse::Vst::Node& ErrorLocus)
{
    if (Scope.TestPackages.IsEmpty())
    {
        return;
    }
    // The enclosing test-script BuildAll blocks Verse execution while it compiles; the packages these
    // asserts touch finished building above, so execution is safe here.
    const verse::FScopedAllowExecutionForBuild AllowExecution;

    for (const FRegisteredTestPackage& Package : Scope.TestPackages)
    {
        for (const SAssert& Assert : Package.Asserts)
        {
            if (!ExecuteAssertMethod(Assert, GState.CurrentSourceFilePath))
            {
                ++GState.NumErrors;
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                  VerseLegacy::CUTF8String("test_package `%s`: couldn't find compiled assert `%s`.",
                                                     Package.Name.AsCString(),
                                                     Assert.AssertFunctionName.AsCString())),
                    SGlitchLocus(&ErrorLocus));
            }
        }
    }
}
// Maps a Verse access-specifier identifier (e.g. "public", "scoped") to EVerseAccessLevel. Returns false if unknown.
bool TryParseAccessLevel(const FString& Name, EVerseAccessLevel& OutLevel)
{
    if (Name == TEXT("public"))        { OutLevel = EVerseAccessLevel::Public;       return true; }
    if (Name == TEXT("private"))       { OutLevel = EVerseAccessLevel::Private;      return true; }
    if (Name == TEXT("protected"))     { OutLevel = EVerseAccessLevel::Protected;    return true; }
    if (Name == TEXT("internal"))      { OutLevel = EVerseAccessLevel::Internal;     return true; }
    if (Name == TEXT("epic_internal")) { OutLevel = EVerseAccessLevel::EpicInternal; return true; }
    if (Name == TEXT("scoped"))        { OutLevel = EVerseAccessLevel::Scoped;       return true; }
    return false;
}

// UTF-8 spelling of an access level for diagnostics. Returns a `const char*` (not a TCHAR_TO_UTF8 temporary) so it is
// safe to pass through CUTF8String's varargs.
const char* LexAccessLevelUtf8(EVerseAccessLevel Level)
{
    switch (Level)
    {
    case EVerseAccessLevel::Public:       return "public";
    case EVerseAccessLevel::Private:      return "private";
    case EVerseAccessLevel::Protected:    return "protected";
    case EVerseAccessLevel::Internal:     return "internal";
    case EVerseAccessLevel::EpicInternal: return "epic_internal";
    case EVerseAccessLevel::Scoped:       return "scoped";
    default:                              return "<unknown>";
    }
}

// Asserts the access specifier the compiler recorded for PathStr in the registry: its read-access level, and (only when
// LevelStr is "scoped") the exact set of scope paths granted access. Drives `assert_access_specifier`.
AUTORTFM_DISABLE void CheckAccessSpecifier(const FString& PathStr,
                          const FString& LevelStr,
                          const ::TArray<FString>& ScopePaths,
                          const VerseLegacy::SBuildContext& BuildContext,
                          const Verse::Vst::Node& ErrorLocus)
{
    using namespace UE::VersePathRegistry;
    const FVersePathRegistry& Registry = FVersePathRegistry::Get();

    auto Report = [&BuildContext, &ErrorLocus](VerseLegacy::CUTF8String Message) {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection, MoveTemp(Message)), SGlitchLocus(&ErrorLocus));
    };

    EVerseAccessLevel ExpectedLevel;
    if (!TryParseAccessLevel(LevelStr, ExpectedLevel))
    {
        Report(VerseLegacy::CUTF8String("`assert_access_specifier`: unknown access level \"%s\" (expected public, private, "
                                  "protected, internal, epic_internal, or scoped).",
                                  FULangConversionUtils::FStringToULangStr(LevelStr).AsCString()));
        return;
    }

    const UE::Core::FStrongVersePath Path{FWideStringView(PathStr)};
    FPathData PathData;
    if (!Registry.TryGetPathData(Path, PathData))
    {
        Report(VerseLegacy::CUTF8String("`assert_access_specifier`: \"%s\" is not registered in the VersePathRegistry.",
                                  FULangConversionUtils::FStringToULangStr(PathStr).AsCString()));
        return;
    }

    if (PathData.ReadAccess != ExpectedLevel)
    {
        Report(VerseLegacy::CUTF8String("`assert_access_specifier`: \"%s\" has read access `%s`, expected `%s`.",
                                  FULangConversionUtils::FStringToULangStr(PathStr).AsCString(),
                                  LexAccessLevelUtf8(PathData.ReadAccess),
                                  LexAccessLevelUtf8(ExpectedLevel)));
        return;
    }

    if (ExpectedLevel != EVerseAccessLevel::Scoped)
    {
        return;
    }

    // For the scoped level, assert the exact set of scope paths the compiler recorded (order-independent). The registry
    // stores each scope by path, so the paths compare directly.
    if (PathData.ReadScopeAccessPaths.Num() != ScopePaths.Num())
    {
        Report(VerseLegacy::CUTF8String("`assert_access_specifier`: \"%s\" has %d scope path(s), expected %d.",
                                  FULangConversionUtils::FStringToULangStr(PathStr).AsCString(),
                                  PathData.ReadScopeAccessPaths.Num(),
                                  ScopePaths.Num()));
        return;
    }

    ::TArray<UE::Core::FWeakVersePath> ActualScopes;
    for (const FScopeAccessPath& Scope : PathData.ReadScopeAccessPaths)
    {
        ActualScopes.Add(Scope.Path.ToWeak());
    }
    for (const FString& ScopePath : ScopePaths)
    {
        const UE::Core::FStrongVersePath ExpectedScope{FWideStringView(ScopePath)};
        if (!ActualScopes.Contains(ExpectedScope.ToWeak()))
        {
            Report(VerseLegacy::CUTF8String("`assert_access_specifier`: \"%s\" scope set does not grant access to \"%s\".",
                                      FULangConversionUtils::FStringToULangStr(PathStr).AsCString(),
                                      FULangConversionUtils::FStringToULangStr(ScopePath).AsCString()));
            return;
        }
    }
}


// Confirms that each listed Verse path (a class or function) is both registered in the VersePathRegistry and returned by
// some compiled VM object's GetWeakVersePath(). This is the end-to-end check that the handle a VM object resolves maps
// directly onto the registry entry the compiler produced for that definition.
AUTORTFM_DISABLE void CheckExpectedPathHandles(const ::TArray<FString>& ExpectedPaths,
                              const VerseLegacy::SBuildContext& BuildContext,
                              const Verse::Vst::Node& ErrorLocus)
{
    using namespace UE::VersePathRegistry;
    const FVersePathRegistry& Registry = FVersePathRegistry::Get();

    auto ReportPathError = [&BuildContext, &ErrorLocus](VerseLegacy::CUTF8String Message) {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection, MoveTemp(Message)), SGlitchLocus(&ErrorLocus));
    };

    for (const FString& ExpectedPath : ExpectedPaths)
    {
        const UE::Core::FStrongVersePath Expected{FWideStringView(ExpectedPath)};
        if (!Expected.IsValidHandle())
        {
            ReportPathError(VerseLegacy::CUTF8String("`expected_path_handles` entry \"%s\" is not a valid Verse path.",
                                               FULangConversionUtils::FStringToULangStr(ExpectedPath).AsCString()));
            continue;
        }

        FPathData PathData;
        if (!Registry.TryGetPathData(Expected, PathData))
        {
            ReportPathError(VerseLegacy::CUTF8String(
                "`expected_path_handles`: \"%s\" is not registered in the VersePathRegistry after compilation.",
                FULangConversionUtils::FStringToULangStr(ExpectedPath).AsCString()));
            continue;
        }

        // A matching handle plus the registry lookup above proves the VM object's GetWeakVersePath() resolves onto the
        // same registry entry the compiler produced. Modules/data members have no VM object, so only classes and
        // functions are valid entries here.
        const UE::Core::FWeakVersePath ExpectedWeak = Expected.ToWeak();
        bool bFoundHandle = false;
        for (TObjectIterator<UVerseClass> ClassIt; ClassIt; ++ClassIt)
        {
            if (ClassIt->GetWeakVersePath() == ExpectedWeak)
            {
                bFoundHandle = true;
                break;
            }
        }
        if (!bFoundHandle)
        {
            for (TObjectIterator<UVerseFunction> FunctionIt; FunctionIt; ++FunctionIt)
            {
                if (FunctionIt->GetWeakVersePath() == ExpectedWeak)
                {
                    bFoundHandle = true;
                    break;
                }
            }
        }
        if (!bFoundHandle)
        {
            ReportPathError(VerseLegacy::CUTF8String(
                "`expected_path_handles`: no compiled class or function returns \"%s\" from GetWeakVersePath() "
                "(the VM object's payload/registry path mapping is broken or the definition was not compiled).",
                FULangConversionUtils::FStringToULangStr(ExpectedPath).AsCString()));
        }
    }
}

// Asserts whether a cooked client gives PathStr, a compiled class or function, epic_internal capability. A cooked client
// never compiles Verse, so it only has the capable roots its loaded payloads declare. The registry here holds only the
// builtins payload and the payload of the definition at PathStr, stripped as a cook strips them, so the check fails when
// that payload doesn't carry the grant itself. Drives `assert_cooked_epic_internal_scope`.
AUTORTFM_DISABLE void CheckCookedEpicInternalScope(const FString& PathStr,
                                  const bool bExpected,
                                  const VerseLegacy::SBuildContext& BuildContext,
                                  const Verse::Vst::Node& ErrorLocus)
{
    using namespace UE::VersePathRegistry;

    auto Report = [&BuildContext, &ErrorLocus](VerseLegacy::CUTF8String Message) {
        ++GState.NumErrors;
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrToolchain_Injection, MoveTemp(Message)), SGlitchLocus(&ErrorLocus));
    };
    const VerseLegacy::CUTF8String PathUtf8 = FULangConversionUtils::FStringToULangStr(PathStr);

    const UE::Core::FStrongVersePath Path{FWideStringView(PathStr)};
    const UE::Core::FWeakVersePath WeakPath = Path.ToWeak();
    const UObject* PayloadObject = nullptr;
    for (TObjectIterator<UVerseClass> ClassIt; ClassIt && !PayloadObject; ++ClassIt)
    {
        if (ClassIt->GetWeakVersePath() == WeakPath)
        {
            PayloadObject = ClassIt->VersePathData.PathRegistryPayload;
        }
    }
    for (TObjectIterator<UVerseFunction> FunctionIt; FunctionIt && !PayloadObject; ++FunctionIt)
    {
        if (FunctionIt->GetWeakVersePath() == WeakPath)
        {
            PayloadObject = FunctionIt->VersePathData.PathRegistryPayload;
        }
    }
    const UVersePathRegistryPayload* Payload = Cast<UVersePathRegistryPayload>(PayloadObject);
    if (!Payload)
    {
        Report(VerseLegacy::CUTF8String(
            "`assert_cooked_epic_internal_scope`: no compiled class or function at \"%s\" has a registry payload.",
            PathUtf8.AsCString()));
        return;
    }

    ::TArray<const UVersePathRegistryPayload*, ::TInlineAllocator<2>> CookedPayloads;
    const FString BuiltinsPayloadPath =
        FString::Printf(TEXT("%s.%s"), UVersePathRegistryPayload::BuiltinsPackageName, UVersePathRegistryPayload::PayloadObjectName);
    if (const UVersePathRegistryPayload* BuiltinsPayload = FindObject<UVersePathRegistryPayload>(nullptr, *BuiltinsPayloadPath))
    {
        CookedPayloads.Add(BuiltinsPayload);
    }
    CookedPayloads.Add(Payload);

    bool bEpicInternalScope = false;
    if (!::FVerseTestScriptCookedRegistry::TryGetEpicInternalScope(CookedPayloads, WeakPath, bEpicInternalScope))
    {
        Report(VerseLegacy::CUTF8String(
            "`assert_cooked_epic_internal_scope`: \"%s\" isn't in its own cooked payload.", PathUtf8.AsCString()));
        return;
    }
    if (bEpicInternalScope != bExpected)
    {
        Report(VerseLegacy::CUTF8String(
            "`assert_cooked_epic_internal_scope`: \"%s\" %s epic_internal capability in a cooked client, expected otherwise.",
            PathUtf8.AsCString(),
            bEpicInternalScope ? "has" : "lacks"));
    }
}
#endif // WITH_VERSE_BPVM

VerseLegacy::CUTF8StringView StripTrailingNewlines(const VerseLegacy::CUTF8StringView Text)
{
    if (Text.IsEmpty())
    {
        return "";
    }
    const VerseLegacy::UTF8Char* NewEnd = Text._End - 1;
    for (; NewEnd != (Text._Begin - 1); --NewEnd)
    {
        switch (*NewEnd)
        {
        case '\n':
            [[fallthrough]];
        case '\r':
            [[fallthrough]];
        case '\t':
            continue;
        default:
            return VerseLegacy::CUTF8StringView{Text._Begin, NewEnd + 1};
        }
    }
    // Entire string is just made up of newlines
    return "";
};

VerseLegacy::CUTF8String DeduplicateNewlinesAndTrailingWhitespace(const VerseLegacy::CUTF8StringView Text)
{
    VerseLegacy::CUTF8StringBuilder StringBuilder;
    const VerseLegacy::UTF8Char* BeginChar = Text._Begin;
    const VerseLegacy::UTF8Char* CurrentChar = Text._Begin;
    const VerseLegacy::UTF8Char* WhitespaceBeginChar = Text._Begin;
    bool bCurrentlyParsingNewlines = false;
    bool bCurrentlyParsingWhitespace = false;
    for (; CurrentChar < Text._End; ++CurrentChar)
    {
        switch (*CurrentChar)
        {
        case '\r':
            [[fallthrough]];
        case '\n':
            if (bCurrentlyParsingWhitespace)
            {
                // If we were parsing whitespace and hit a newline again after - then the whitespace is not significant.
                StringBuilder.Append({BeginChar, WhitespaceBeginChar});
                StringBuilder.Append('\n');
            }
            else if (!bCurrentlyParsingNewlines)
            {
                StringBuilder.Append({BeginChar, CurrentChar + 1});
            }
            BeginChar = CurrentChar;
            bCurrentlyParsingNewlines = true;
            bCurrentlyParsingWhitespace = false;
            break;
        case ' ':
            if (!bCurrentlyParsingWhitespace)
            {
                WhitespaceBeginChar = CurrentChar;
            }
            bCurrentlyParsingWhitespace = true;
            [[fallthrough]];
        default:
            bCurrentlyParsingWhitespace = false;
            bCurrentlyParsingNewlines = false;
            break;
        }
    }
    StringBuilder.Append({BeginChar, CurrentChar});
    return StringBuilder.MoveToString();
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

/// Used by `toggle_compile_features`.
struct STestFeatures
{
    bool bExportMetadata = false;
    // Forces Verse.RelaxEditableInstantiationCheck on (`Enabled`) or off (`Disabled`) for the enclosed tests, whatever its default.
    enum class EForcedCVar : uint8 { Unchanged, On, Off };
    EForcedCVar RelaxEditableInstantiationCheck = EForcedCVar::Unchanged;
    // TODO: (yiliang.siew) This is not ideal; see https://epicgames.atlassian.net/browse/SOL-9625
    bool bTestIncremental = false;
};

AUTORTFM_DISABLE STestFeatures ParseTestFeatures(const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgClause,
                                                 const SBuildContext& BuildContext)
{
    using namespace Verse::Vst;

    STestFeatures Features;
    for (const TNodeRef<Node>& Arg : ArgClause->GetChildren())
    {
        const Definition* Def = Arg->AsNullable<Definition>();
        if (!Def || Def->GetChildCount() != 2)
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(
                    EDiagnostic::ErrSyntax_InternalError,
                    "Malformed `toggle_compile_features` argument: expected `Enabled := (\"Feature\", ...)` or `Disabled := (\"Feature\", ...)`."),
                SGlitchLocus(Arg));
            continue;
        }

        const Identifier* Name = Def->GetOperandLeft()->AsNullable<Identifier>();
        if (!Name)
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                              "`toggle_compile_features` argument name must be an identifier (expected `Enabled` or `Disabled`)."),
                SGlitchLocus(Def->GetOperandLeft()));
            continue;
        }
        const bool bEnable = Name->GetSourceText() == "Enabled";
        if (!bEnable && Name->GetSourceText() != "Disabled")
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                              CUTF8String("`toggle_compile_features` only supports the `Enabled` and `Disabled` arguments, got `%s`.",
                                          Name->GetSourceText().AsCString())),
                SGlitchLocus(Def->GetOperandLeft()));
            continue;
        }

        const Clause* FeaturesClause = Def->GetOperandRight()->AsNullable<Clause>();
        if (!FeaturesClause || FeaturesClause->GetChildCount() != 1)
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSyntax_InternalError, "Unrecognized feature."),
                SGlitchLocus(Def->GetOperandRight()));
            continue;
        }

        const Parens* FeaturesParens = FeaturesClause->GetChildren()[0]->AsNullable<Parens>();
        if (!FeaturesParens)
        {
            BuildContext._Diagnostics->AppendGlitch(
                SGlitchResult(EDiagnostic::ErrSyntax_InternalError, "Unrecognized feature syntax."),
                SGlitchLocus(FeaturesClause->GetChildren()[0]));
            continue;
        }

        for (const TNodeRef<Node>& Element : FeaturesParens->GetChildren())
        {
            const StringLiteral* Literal = Element->AsNullable<StringLiteral>();
            if (!Literal)
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                                  "`toggle_compile_features` feature names must be string literals."),
                    SGlitchLocus(Element));
                continue;
            }

            const CUTF8String& FeatureString = Literal->GetStringValue();
            if (FeatureString == "RelaxEditableInstantiationCheck")
            {
                Features.RelaxEditableInstantiationCheck = bEnable ? STestFeatures::EForcedCVar::On : STestFeatures::EForcedCVar::Off;
            }
            else if (!bEnable && (FeatureString == "ExportMetadata" || FeatureString == "TestIncremental"))
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                                  CUTF8String("`toggle_compile_features` feature `%s` can only be enabled.", FeatureString.AsCString())),
                    SGlitchLocus(Element));
                continue;
            }
            else if (FeatureString == "ExportMetadata")
            {
                Features.bExportMetadata = true;
            }
            else if (FeatureString == "TestIncremental")
            {
                Features.bTestIncremental = true;
            }
            else
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                                  CUTF8String("Unrecognized `toggle_compile_features` feature: `%s`.",
                                              Literal->GetStringValue().AsCString())),
                    SGlitchLocus(Element));
                continue;
            }
        }
    }
    return Features;
}

class AUTORTFM_DISABLE FScopedTestFeatures
{
public:
    FScopedTestFeatures() {}

    explicit FScopedTestFeatures(const STestFeatures& Features)
    {
#if VERSE_TEST_SCRIPT_RUNTIME
        if (Features.bExportMetadata && !Verse::CVarUseExportMetadata.GetValueOnAnyThread())
        {
            Verse::CVarUseExportMetadata->Set(true);
            bEnabledExportMetadata = true;
            ExportMetadataRegistration.Emplace();
        }
#endif // VERSE_TEST_SCRIPT_RUNTIME
        if (Features.bTestIncremental)
        {
            bTestIncremental = true;
        }
        if (Features.RelaxEditableInstantiationCheck != STestFeatures::EForcedCVar::Unchanged)
        {
            // Defined in the VerseCompiler module (SemanticAnalyzer.cpp), so look it up by name.
            RelaxEditableInstantiationCheckCVar = IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.RelaxEditableInstantiationCheck"));
            ULANG_ASSERTF(RelaxEditableInstantiationCheckCVar, "`Verse.RelaxEditableInstantiationCheck` console variable not found.");
            const bool bForcedValue = Features.RelaxEditableInstantiationCheck == STestFeatures::EForcedCVar::On;
            if (RelaxEditableInstantiationCheckCVar && RelaxEditableInstantiationCheckCVar->GetBool() != bForcedValue)
            {
                RelaxEditableInstantiationCheckCVar->Set(bForcedValue);
                bRestoreRelaxEditableInstantiationCheck = true;
            }
        }
    }

    ~FScopedTestFeatures()
    {
#if VERSE_TEST_SCRIPT_RUNTIME
        if (bEnabledExportMetadata)
        {
            Verse::CVarUseExportMetadata->Set(false);
        }
#endif // VERSE_TEST_SCRIPT_RUNTIME
        if (bRestoreRelaxEditableInstantiationCheck)
        {
            // Restore the value from before the toggle, so the cvar's default (or an enclosing toggle) applies again.
            RelaxEditableInstantiationCheckCVar->Set(!RelaxEditableInstantiationCheckCVar->GetBool());
        }
    }

    FScopedTestFeatures(const FScopedTestFeatures&) = delete;
    FScopedTestFeatures& operator=(const FScopedTestFeatures&) = delete;

private:
#if VERSE_TEST_SCRIPT_RUNTIME
    VerseLegacy::TOptional<VerseLegacy::TModularFeatureRegHandle<FVerseExportMetadataInjection>> ExportMetadataRegistration;
#endif // VERSE_TEST_SCRIPT_RUNTIME

    IConsoleVariable* RelaxEditableInstantiationCheckCVar = nullptr;
    bool bRestoreRelaxEditableInstantiationCheck = false;

public:
    bool bEnabledExportMetadata = false;
    bool bTestIncremental = false;
};

// `bIsTopLevel` is false when recursing into `toggle_compile_features`, whose body has already been
// detached from the file snippet. Generated code re-attached to `TopLevelNode->GetParent()` compiles
// nothing there, so this refuses instead.
AUTORTFM_DISABLE void ProcessAssertPersistenceSnapshotMacro(Verse::Vst::Macro& MacroNode,
                                                            Verse::Vst::TNodeRef<Verse::Vst::Node>& TopLevelNode,
                                                            int32& TopLevelChildIndex,
                                                            bool bIsTopLevel,
                                                            const SBuildContext& BuildContext)
{
    using Verse::SLocus;
    using namespace Verse::Vst;

    // Lowers each `deserialized` clause into a runtime `assert:` that round-trips the
    // stored JSON: `Persistence.FromJson` to decode it, then `Persistence.ToJson` on the
    // result, compared against `Persistence.ToJson[expected]`. The rewritten vpackage then
    // goes to the normal compile+run pass. Checks that JSON written by an older FN version
    // still decodes to the same value.
    //
    // The author writes the `vpackage`, `vmodule` and `snippet` themselves. Runtime asserts
    // only compile inside a vmodule (Script Error 3500), and sibling blocks need different
    // module paths or the later one hits Script Error 3532.
    //
    // Expected usage:
    //     assert_persistence_snapshot {
    //         vpackage(P0, /A, ?Dependencies := ("VerseTestScript/VerseTestScriptCore")):
    //             vmodule(UniqueName):
    //                 snippet: <using, type, optional Equal()<decides> definitions>
    //         serialized:
    //             expected:<Type> = <Type>: <fields>
    //         encodes:                                    # optional
    //             "<json>"
    //         deserialized(UploadedAtFNVersion := <int>): "<json>"
    //         ...
    //     }
    const char* UsageMessage = "Invalid usage. Correct usage is: `assert_persistence_snapshot { "
                               "vpackage(P0, /A, ?Dependencies := (\"VerseTestScript/VerseTestScriptCore\")): "
                               "vmodule(UniqueName): snippet: "
                               "using { /Verse.org/Tests/VerseTestScriptCmd } <type defs> "
                               "[Equal(...)<decides>:void = ...] "
                               "serialized: expected:<Type> = <Type>: <fields> "
                               "[encodes: \"<json>\"] "
                               "deserialized(UploadedAtFNVersion := <int>): \"<json>\" ... }`. "
                               "UploadedAtFNVersion is provenance only and does not affect decoding.";
    // Refuse before the detach and the count below, or the run still reports a block it
    // never compiled.
    if (!bIsTopLevel)
    {
        ReportErrorAndDetailCorrectUsage(
            "`assert_persistence_snapshot` must be at the top level of a file. Move it out "
            "of `toggle_compile_features`; nested there, its generated asserts never reach "
            "the compiler.",
            BuildContext,
            MacroNode);
        return;
    }

    // Capture the containing snippet before detaching the macro below.
    const Verse::Vst::TNodeRef<Verse::Vst::Node> SnippetNode = TopLevelNode->GetParent()->GetSharedSelf();
    TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
    ++GState.NumAssertPersistenceSnapshotCommands;

    if (MacroNode.GetChildCount() != 2)
    {
        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
        return;
    }

    // Body must contain at minimum: vpackage(...), serialized:..., and one deserialized(...):...
    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& BodyClause = MacroNode.GetClause(0);
    if (BodyClause->GetChildCount() < 3)
    {
        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
        return;
    }

    const VerseLegacy::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& BodyChildren = BodyClause->GetChildren();

    const Verse::Vst::TNodeRef<Verse::Vst::Node>& VPackageNode = BodyChildren[0];
    if (!IsMacroIdentifier(*VPackageNode, "vpackage"))
    {
        ReportErrorAndDetailCorrectUsage(
            "First child of `assert_persistence_snapshot` must be a `vpackage(...)` clause "
            "containing the type and `Equal()` definitions.",
            BuildContext,
            *VPackageNode);
        return;
    }

    const Verse::Vst::TNodeRef<Verse::Vst::Node>& SerializedNode = BodyChildren[1];
    const Verse::Vst::Macro* SerializedMacro = SerializedNode->AsNullable<Verse::Vst::Macro>();
    if (!SerializedMacro || !IsMacroIdentifier(*SerializedNode, "serialized") || SerializedMacro->GetChildCount() != 2)
    {
        ReportErrorAndDetailCorrectUsage("Second child of `assert_persistence_snapshot` must be "
                                         "`serialized: expected:<Type> = <Type>: <fields>`.",
                                         BuildContext,
                                         *SerializedNode);
        return;
    }
    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& SerializedBody = SerializedMacro->GetClause(0);
    if (SerializedBody->GetChildCount() != 1 || !SerializedBody->GetChildren()[0]->IsA<Verse::Vst::Definition>())
    {
        ReportErrorAndDetailCorrectUsage("`serialized:` clause must contain exactly one "
                                         "`expected:<Type> = <Type>: <fields>` definition.",
                                         BuildContext,
                                         *SerializedNode);
        return;
    }

    // Extract the persistable type T. Accept both `expected:T = T: <fields>` (TypeSpec LHS,
    // required for persistable archetype instances, Script Error 3547 otherwise) and
    // `expected := T: <fields>` (Identifier LHS). Either way the type is read from the RHS
    // archetype constructor `T: <fields>`, which parses as Clause{ Macro(Identifier T, ...) }.
    const Verse::Vst::Definition& ExpectedDef = SerializedBody->GetChildren()[0]->As<Verse::Vst::Definition>();
    const Verse::Vst::TNodeRef<Verse::Vst::Node>& ExpectedLhs = ExpectedDef.GetOperandLeft();
    const bool bTypeSpecForm = ExpectedLhs->IsA<Verse::Vst::TypeSpec>();
    const Verse::Vst::Identifier* ExpectedName =
        bTypeSpecForm ? (ExpectedLhs->As<Verse::Vst::TypeSpec>().HasLhs()
                             ? ExpectedLhs->As<Verse::Vst::TypeSpec>().GetLhs()->AsNullable<Verse::Vst::Identifier>()
                             : nullptr)
                      : ExpectedLhs->AsNullable<Verse::Vst::Identifier>();
    const Verse::Vst::Clause* ExpectedRhsClause = ExpectedDef.GetOperandRight()->AsNullable<Verse::Vst::Clause>();
    const Verse::Vst::Macro* ExpectedCtorMacro =
        (ExpectedRhsClause && ExpectedRhsClause->GetChildCount() == 1)
            ? ExpectedRhsClause->GetChildren()[0]->AsNullable<Verse::Vst::Macro>()
            : nullptr;
    if (!ExpectedName || ExpectedName->GetSourceText() != "expected" || !ExpectedCtorMacro ||
        !ExpectedCtorMacro->GetName()->IsA<Verse::Vst::Identifier>())
    {
        ReportErrorAndDetailCorrectUsage(
            "`serialized:` must define `expected:<Type> = <Type>: <fields>`.", BuildContext, *SerializedNode);
        return;
    }
    const CUTF8String ExpectedTypeName = ExpectedCtorMacro->GetName()->As<Verse::Vst::Identifier>().GetSourceText();

    // A vpackage body holds only vmodules and snippets, and a vmodule keeps its body in
    // clause 1. See ProcessPackageOrModuleChildren and ProcessModuleMacro above.
    if (!IsWellFormedPackageMacro(VPackageNode->As<Verse::Vst::Macro>()))
    {
        ReportErrorAndDetailCorrectUsage(
            "`vpackage(<name>, <path>):` must have a name, a path, and a body.", BuildContext, *VPackageNode);
        return;
    }
    Verse::Vst::Node* VModuleNode = nullptr;
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& VPackageChild :
         VPackageNode->As<Verse::Vst::Macro>().GetClause(1)->GetChildren())
    {
        if (IsMacroIdentifier(*VPackageChild, "vmodule"))
        {
            VModuleNode = VPackageChild.Get();
            break;
        }
    }
    if (!VModuleNode)
    {
        ReportErrorAndDetailCorrectUsage(
            "`vpackage(...)` must contain a `vmodule(<UniqueName>):` holding the `snippet:` "
            "with the type and `Equal()` definitions. Sibling blocks in one file need "
            "different module paths, so vary the `vpackage` path or the module name.",
            BuildContext,
            *VPackageNode);
        return;
    }

    if (!IsWellFormedModuleMacro(VModuleNode->As<Verse::Vst::Macro>()))
    {
        ReportErrorAndDetailCorrectUsage(
            "`vmodule` needs a name and a body, written `vmodule(<UniqueName>):`. Sibling "
            "blocks in one file need different module paths, so the name is yours to pick.",
            BuildContext,
            *VModuleNode);
        return;
    }

    // The type and Equal() live in the vmodule's snippet(s). Append `expected` and the
    // synthesized asserts into the first snippet so they compile in the same scope.
    Verse::Vst::Clause* TargetSnippetBody = nullptr;
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& VModuleChild :
         VModuleNode->As<Verse::Vst::Macro>().GetClause(1)->GetChildren())
    {
        if (IsMacroIdentifier(*VModuleChild, "snippet"))
        {
            // `snippet` takes an optional settings clause, so the body is clause 1 when
            // one is present and clause 0 when it is not. ProcessSnippetMacro picks the
            // same way. A fixed clause 0 puts `expected` and every assert into the
            // argument list, and the compiler then reports Script Error 3500 against the
            // `serialized:` block instead of the real problem.
            const bool bSnippetHasSettingsClause = VModuleChild->As<Verse::Vst::Macro>().GetChildCount() == 3;
            if (VModuleChild->As<Verse::Vst::Macro>().GetChildCount() != 2 && !bSnippetHasSettingsClause)
            {
                ReportErrorAndDetailCorrectUsage("`snippet` needs a body, written `snippet:` or "
                                                 "`snippet(?Name := \"<Name>\"):`.",
                                                 BuildContext,
                                                 *VModuleChild);
                return;
            }
            TargetSnippetBody =
                VModuleChild->As<Verse::Vst::Macro>().GetClause(bSnippetHasSettingsClause ? 1 : 0).Get();
            break;
        }
    }
    if (!TargetSnippetBody)
    {
        ReportErrorAndDetailCorrectUsage(
            "`vmodule(...)` must contain a `snippet:` with the type and `Equal()` definitions.",
            BuildContext,
            *VModuleNode);
        return;
    }

    // `encodes` is optional. The `deserialized` clauses only ever decode,
    // and the decoder tolerates an unknown JSON key and a missing field alike. See
    // `VClass::FromJSONImpl` on the Verse VM and `FromPersistentJson` on the BPVM. So
    // adding or deleting a field leaves every `deserialized` clause green. Comparing what
    // this build encodes against a stored literal is what catches that.
    const uint32 NumChildren = BodyClause->GetChildCount();
    CUTF8String CanonicalJson;
    bool bHasCanonical = false;
    Verse::SLocus CanonicalWhence;
    if (IsMacroIdentifier(*BodyChildren[2], "encodes"))
    {
        const Verse::Vst::Macro& EncodesMacro = BodyChildren[2]->As<Verse::Vst::Macro>();
        if (EncodesMacro.GetChildCount() != 2)
        {
            ReportErrorAndDetailCorrectUsage("`encodes` takes no arguments. Correct usage is `encodes: \"<json>\"`.",
                                             BuildContext,
                                             *BodyChildren[2]);
            return;
        }
        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& EncodesBody = EncodesMacro.GetClause(0);
        if (EncodesBody->GetChildCount() != 1 || !EncodesBody->GetChildren()[0]->IsA<Verse::Vst::StringLiteral>())
        {
            ReportErrorAndDetailCorrectUsage(
                "`encodes` body must be a single JSON string literal.", BuildContext, *BodyChildren[2]);
            return;
        }
        CanonicalJson = EncodesBody->GetChildren()[0]->As<Verse::Vst::StringLiteral>().GetSourceText();
        CanonicalWhence = BodyChildren[2]->Whence();
        bHasCanonical = true;
    }

    struct SSnapshot
    {
        CUTF8String Json;
        Verse::SLocus Whence;
    };
    VerseLegacy::TArray<SSnapshot> Snapshots;
    for (uint32 Index = bHasCanonical ? 3 : 2; Index < NumChildren; ++Index)
    {
        const Verse::Vst::TNodeRef<Verse::Vst::Node>& ChildNode = BodyChildren[Index];
        const Verse::Vst::Macro* DeserializedMacro = ChildNode->AsNullable<Verse::Vst::Macro>();
        if (!DeserializedMacro || !IsMacroIdentifier(*ChildNode, "deserialized") ||
            DeserializedMacro->GetChildCount() != 3)
        {
            ReportErrorAndDetailCorrectUsage("Children after `serialized:` must each be "
                                             "`deserialized(UploadedAtFNVersion := <int>): "
                                             "\"<json>\"`. An `encodes` clause is optional "
                                             "and goes directly after `serialized:`, before "
                                             "the first `deserialized`.",
                                             BuildContext,
                                             *ChildNode);
            return;
        }
        // `vpackage` validates its own `?UploadedAtFNVersion` by name and int-ness at
        // ProcessPackageMacro above; match that here so a typo is a compile error rather
        // than a silently accepted clause.
        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& DesArgs = DeserializedMacro->GetClause(0);
        const Verse::Vst::Definition* VersionDef =
            DesArgs->GetChildCount() == 1 ? DesArgs->GetChildren()[0]->AsNullable<Verse::Vst::Definition>() : nullptr;
        const Verse::Vst::Identifier* VersionName =
            VersionDef ? VersionDef->GetOperandLeft()->AsNullable<Verse::Vst::Identifier>() : nullptr;
        if (!VersionName || VersionName->GetSourceText() != "UploadedAtFNVersion")
        {
            ReportErrorAndDetailCorrectUsage(
                "`deserialized(...)` takes exactly one argument named `UploadedAtFNVersion`.",
                BuildContext,
                *ChildNode);
            return;
        }
        // A Definition's right operand arrives wrapped in a Clause, same as `expected` above.
        const Verse::Vst::Clause* VersionRhsClause = VersionDef->GetOperandRight()->AsNullable<Verse::Vst::Clause>();
        const Verse::Vst::Node* VersionValue = (VersionRhsClause && VersionRhsClause->GetChildCount() == 1)
                                                   ? VersionRhsClause->GetChildren()[0].Get()
                                                   : VersionDef->GetOperandRight().Get();
        if (!VersionValue || !VersionValue->IsA<Verse::Vst::IntLiteral>())
        {
            ReportErrorAndDetailCorrectUsage(
                "`UploadedAtFNVersion` must be an integer Fortnite release version, without the "
                "dot separating major and minor (42.30 is written 4230).",
                BuildContext,
                *ChildNode);
            return;
        }

        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& DesBody = DeserializedMacro->GetClause(1);
        if (DesBody->GetChildCount() != 1 || !DesBody->GetChildren()[0]->IsA<Verse::Vst::StringLiteral>())
        {
            ReportErrorAndDetailCorrectUsage(
                "`deserialized(...)` body must be a single JSON string literal.", BuildContext, *ChildNode);
            return;
        }
        Snapshots.Add(
            SSnapshot{DesBody->GetChildren()[0]->As<Verse::Vst::StringLiteral>().GetSourceText(), ChildNode->Whence()});
    }

    // The minimum-child-count guard above cannot enforce this on its own: `encodes` is
    // also accepted in that third slot, so a block written as vpackage + serialized +
    // encodes satisfies the count while decoding nothing. Without this it compiles,
    // `encodes` passes against its own stored string, and the run is green.
    if (Snapshots.IsEmpty())
    {
        ReportErrorAndDetailCorrectUsage("`assert_persistence_snapshot` needs at least one "
                                         "`deserialized(UploadedAtFNVersion := <int>): \"<json>\"` clause. `encodes` "
                                         "only compares this build against its own stored string and decodes nothing.",
                                         BuildContext,
                                         MacroNode);
        return;
    }

    // A persistable class is not `comparable`, so `expected = _SnapshotActual` will not compile
    // (Script Error 3509). The re-encoded JSON compare covers every field the encoder writes, at
    // any depth. An author-written `Equal` is an extra assert on top, never a replacement: one
    // that omits a field narrows the check to the fields it lists.
    const bool bAuthorSuppliedEqual = ContainsIdentifier(*VModuleNode, "Equal");

    Verse::Vst::Node::TransferChildren(SerializedBody, TargetSnippetBody->GetSharedSelf(), 0, 0);

    // `Persistence.ToJson` / `.FromJson` are the Verse-facing names of Persistence::ToJson
    // and Persistence::FromJson in VerseTestScriptCore/Private/Persistence.cpp. Reaching
    // them is why every fixture's vpackage needs `?Dependencies := ("VerseTestScript/VerseTestScriptCore")`.
    auto MakeToJsonCall = [](const Verse::SLocus& Whence, const CUTF8StringView ArgName) {
        Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("Persistence", Whence), Whence);
        Call->AppendDotIdent(Whence, Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("ToJson", Whence));
        Verse::Vst::TNodeRef<Verse::Vst::Clause> Args =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
        Args->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(ArgName, Whence));
        Call->AppendCallArgs(/*bCanFail=*/true, Args);
        return Call;
    };

    auto MakeDebugPrint = [](const Verse::SLocus& Whence, Verse::Vst::TNodeRef<Verse::Vst::Node> Argument) {
        Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("DebugPrint", Whence), Whence);
        Verse::Vst::TNodeRef<Verse::Vst::Clause> Args =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
        Args->AppendChild(Argument);
        Call->AppendCallArgs(/*bCanFail=*/false, Args);
        return Call;
    };

    // Under `--print-persistence-snapshot`, print how this build encodes `expected`. The
    // capture step reads that back as the next release's snapshot, so it must come from the
    // same `expected` the asserts below compare against rather than a second copy of the type.
    // The switch is global and every block in every file in the run prints, so each print
    // names its own vmodule. Capture rejects a run that printed more than one.
    if (GState.bPrintPersistenceSnapshot)
    {
        const Verse::SLocus PrintWhence = SerializedNode->Whence();
        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ModuleNameClause =
            VModuleNode->As<Verse::Vst::Macro>().GetClause(0);
        const CUTF8String ModuleName =
            (ModuleNameClause->GetChildCount() == 1 &&
             ModuleNameClause->GetChildren()[0]->IsA<Verse::Vst::Identifier>())
                ? ModuleNameClause->GetChildren()[0]->As<Verse::Vst::Identifier>().GetSourceText()
                : CUTF8String("unknown");

        Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> ToJsonCall = MakeToJsonCall(PrintWhence, "expected");

        // Its own `assert:` so a failing snapshot clause below cannot stop the capture.
        Verse::Vst::TNodeRef<Verse::Vst::Clause> PrintBody = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
            PrintWhence, Verse::Vst::Clause::EForm::HasSemicolonOrNewline);
        PrintBody->AppendChild(
            MakeDebugPrint(PrintWhence,
                           Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(
                               PrintWhence, CUTF8String("%s %s", SnapshotCaptureBeginMarker, ModuleName.AsCString()))));
        PrintBody->AppendChild(MakeDebugPrint(PrintWhence, ToJsonCall));
        PrintBody->AppendChild(MakeDebugPrint(
            PrintWhence,
            Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(PrintWhence, CUTF8String(SnapshotCaptureEndMarker))));
        TargetSnippetBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
            PrintWhence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("assert", PrintWhence),
            Verse::Vst::ClauseArray{PrintBody}));
    }

    // `encodes` compares `Persistence.ToJson[expected]` against the stored string. It runs
    // before the decode asserts because a changed encoder is the cause and a decode failure
    // below is the symptom. The mismatch branch prints both strings because the compare
    // alone reports only "Assertion failed.".
    //
    // Skipped under `--print-persistence-snapshot`: capture overwrites the stored string
    // straight afterwards, so checking it here would only block its own replacement.
    // Capture re-runs the file without the switch, which is what validates the new string.
    if (bHasCanonical && !GState.bPrintPersistenceSnapshot)
    {
        auto MakeCanonicalLiteral = [&CanonicalWhence, &CanonicalJson]() {
            return Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(CanonicalWhence, CanonicalJson);
        };
        auto MakeEncodesMessage = [&CanonicalWhence](const char* Text) {
            return Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(CanonicalWhence, CUTF8String(Text));
        };

        Verse::Vst::TNodeRef<Verse::Vst::Clause> EncodesAssertBody = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
            CanonicalWhence, Verse::Vst::Clause::EForm::HasSemicolonOrNewline);

        EncodesAssertBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
            CanonicalWhence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", CanonicalWhence),
            MakeToJsonCall(CanonicalWhence, "expected")));

        Verse::Vst::TNodeRef<Verse::Vst::Clause> Condition = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
            CanonicalWhence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
        Condition->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::BinaryOpCompare>::New(
            CanonicalWhence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", CanonicalWhence),
            Verse::Vst::BinaryOpCompare::op::noteq,
            MakeCanonicalLiteral()));

        Verse::Vst::TNodeRef<Verse::Vst::Clause> ThenBody = Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
            CanonicalWhence, Verse::Vst::Clause::EForm::HasSemicolonOrNewline);
        ThenBody->AppendChild(MakeDebugPrint(CanonicalWhence,
                                             MakeEncodesMessage("`encodes` mismatch. This build encodes "
                                                                "`expected` differently than the stored string.")));
        ThenBody->AppendChild(MakeDebugPrint(CanonicalWhence, MakeEncodesMessage("  stored:")));
        ThenBody->AppendChild(MakeDebugPrint(CanonicalWhence, MakeCanonicalLiteral()));
        ThenBody->AppendChild(MakeDebugPrint(CanonicalWhence, MakeEncodesMessage("  current:")));
        ThenBody->AppendChild(
            MakeDebugPrint(CanonicalWhence,
                           Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", CanonicalWhence)));
        ThenBody->AppendChild(
            MakeDebugPrint(CanonicalWhence,
                           MakeEncodesMessage("If you renamed the vpackage or the vmodule, the stored string is "
                                              "stale rather than wrong. Re-capture it with `Dev.py test "
                                              "persistence-capture --capture-fn-version <N>`.")));

        Verse::Vst::TNodeRef<Verse::Vst::FlowIf> EncodesMismatchIf =
            Verse::Vst::TNodeRef<Verse::Vst::FlowIf>::New(CanonicalWhence);
        EncodesMismatchIf->AddIfIdentifier(Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(
            CanonicalWhence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline));
        EncodesMismatchIf->AddCondition(Condition);
        EncodesMismatchIf->AddBody(ThenBody);
        EncodesAssertBody->AppendChild(EncodesMismatchIf);

        EncodesAssertBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::BinaryOpCompare>::New(
            CanonicalWhence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", CanonicalWhence),
            Verse::Vst::BinaryOpCompare::op::eq,
            MakeCanonicalLiteral()));

        TargetSnippetBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
            CanonicalWhence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("assert", CanonicalWhence),
            Verse::Vst::ClauseArray{EncodesAssertBody}));
    }

    // Each assert is anchored at its own `deserialized` clause, so a failure names the FN
    // version whose payload broke.
    for (const SSnapshot& Snapshot : Snapshots)
    {
        const Verse::SLocus Whence = Snapshot.Whence;
        Verse::Vst::TNodeRef<Verse::Vst::Clause> AssertBody =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::HasSemicolonOrNewline);

        Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> FromJsonCall = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("Persistence", Whence), Whence);
        FromJsonCall->AppendDotIdent(Whence, Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("FromJson", Whence));
        Verse::Vst::TNodeRef<Verse::Vst::Clause> FromJsonArgs =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
        FromJsonArgs->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(Whence, Snapshot.Json));
        FromJsonArgs->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New(ExpectedTypeName, Whence));
        FromJsonCall->AppendCallArgs(/*bCanFail=*/true, FromJsonArgs);

        Verse::Vst::TNodeRef<Verse::Vst::Definition> ActualDef = Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
            Whence, Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActual", Whence), FromJsonCall);
        AssertBody->AppendChild(ActualDef);

        auto MakeMessage = [&Whence](const char* Text) {
            return Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(Whence, CUTF8String(Text));
        };
        auto MakeEqualCall = [&Whence]() {
            Verse::Vst::TNodeRef<Verse::Vst::PrePostCall> Call = Verse::Vst::TNodeRef<Verse::Vst::PrePostCall>::New(
                Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("Equal", Whence), Whence);
            Verse::Vst::TNodeRef<Verse::Vst::Clause> Args =
                Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
            Args->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("expected", Whence));
            Args->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActual", Whence));
            Call->AppendCallArgs(/*bCanFail=*/true, Args);
            return Call;
        };

        // A failed compare reports only "Assertion failed.", naming no field, so print the
        // three JSON strings first. The `if` condition evaluates both re-encodes before
        // this branch is taken, so neither `ToJson` call can fail here.
        Verse::Vst::TNodeRef<Verse::Vst::Clause> ThenBody =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::HasSemicolonOrNewline);
        ThenBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
            Whence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", Whence),
            MakeToJsonCall(Whence, "_SnapshotActual")));
        ThenBody->AppendChild(Verse::Vst::TNodeRef<Verse::Vst::Definition>::New(
            Whence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotExpectedJson", Whence),
            MakeToJsonCall(Whence, "expected")));
        ThenBody->AppendChild(MakeDebugPrint(Whence,
                                             MakeMessage("`deserialized` mismatch. The stored payload decoded, but "
                                                         "the value differs from `expected`.")));
        ThenBody->AppendChild(MakeDebugPrint(Whence, MakeMessage("  stored:")));
        ThenBody->AppendChild(
            MakeDebugPrint(Whence, Verse::Vst::TNodeRef<Verse::Vst::StringLiteral>::New(Whence, Snapshot.Json)));
        ThenBody->AppendChild(MakeDebugPrint(Whence, MakeMessage("  decoded, re-encoded:")));
        ThenBody->AppendChild(
            MakeDebugPrint(Whence, Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotActualJson", Whence)));
        ThenBody->AppendChild(MakeDebugPrint(Whence, MakeMessage("  expected, re-encoded:")));
        ThenBody->AppendChild(
            MakeDebugPrint(Whence, Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("_SnapshotExpectedJson", Whence)));

        // DesugarFlowIf casts the condition child to a Clause, so the comparison has to be
        // wrapped rather than attached directly.
        Verse::Vst::TNodeRef<Verse::Vst::Clause> Condition =
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline);
        Condition->AppendChild(
            Verse::Vst::TNodeRef<Verse::Vst::BinaryOpCompare>::New(Whence,
                                                                   MakeToJsonCall(Whence, "_SnapshotActual"),
                                                                   Verse::Vst::BinaryOpCompare::op::noteq,
                                                                   MakeToJsonCall(Whence, "expected")));

        Verse::Vst::TNodeRef<Verse::Vst::FlowIf> MismatchIf = Verse::Vst::TNodeRef<Verse::Vst::FlowIf>::New(Whence);
        MismatchIf->AddIfIdentifier(
            Verse::Vst::TNodeRef<Verse::Vst::Clause>::New(Whence, Verse::Vst::Clause::EForm::NoSemicolonOrNewline));
        MismatchIf->AddCondition(Condition);
        MismatchIf->AddBody(ThenBody);
        AssertBody->AppendChild(MismatchIf);

        AssertBody->AppendChild(
            Verse::Vst::TNodeRef<Verse::Vst::BinaryOpCompare>::New(Whence,
                                                                   MakeToJsonCall(Whence, "_SnapshotActual"),
                                                                   Verse::Vst::BinaryOpCompare::op::eq,
                                                                   MakeToJsonCall(Whence, "expected")));

        // Appended after the JSON compare, so the diagnostic above covers the common
        // failure. A plain `<decides>` `Equal` works here as a statement. An `if`
        // condition must be able to roll back, so the same call there is Script Error
        // 3512 unless `Equal` also has `<computes>`. Do not move it into a condition.
        if (bAuthorSuppliedEqual)
        {
            AssertBody->AppendChild(MakeEqualCall());
        }

        Verse::Vst::TNodeRef<Verse::Vst::Macro> AssertMacro = Verse::Vst::TNodeRef<Verse::Vst::Macro>::New(
            Whence,
            Verse::Vst::TNodeRef<Verse::Vst::Identifier>::New("assert", Whence),
            Verse::Vst::ClauseArray{AssertBody});
        TargetSnippetBody->AppendChild(AssertMacro);
    }

    // Hand the rewritten vpackage to the top-level snippet for the normal compile+run pass.
    Verse::Vst::Node::TransferChildren(BodyClause, SnippetNode, 0, 0);
}

// Process a single test-script command macro. Removal of macros from the top-level is handled in-place.
AUTORTFM_DISABLE void ProcessAssertMacro(Verse::Vst::Macro& MacroNode,
                                         Verse::Vst::TNodeRef<Verse::Vst::Node>& TopLevelNode,
                                         int32& TopLevelChildIndex,
                                         const CUTF8String* SourceText,
                                         const Verse::Vst::TNodeRef<Verse::Vst::Clause>& TestScriptModuleBody,
                                         bool bIsTopLevel,
                                         const SBuildContext& BuildContext,
                                         const FScopedTestFeatures& TestFeatures)
{
    using Verse::SLocus;
    using namespace Verse::Vst;
    if (const Identifier* MacroIdentifier = MacroNode.GetName()->AsNullable<Identifier>())
    {
        const CUTF8String& MacroName = MacroIdentifier->GetSourceText();
        // When auto-qualifying identifiers we don't process asserts; instead we wrap each assert
        // (and any `toggle_compile_features` wrapper) in `assert keep` so it round-trips verbatim. The
        // asserts may contain code that won't compile, and auto-qualification needs a valid VST. The
        // VST is then converted back to text with all asserts recreated from their original source.
        // The next pass runs with auto-qualification off and actually processes them. Note that this
        // means auto-qualification isn't done for code inside asserts.
        if (BuildContext._Params._bQualifyIdentifiers)
        {
            if (MacroName == "toggle_compile_features" || IsAssertMacroName(MacroName))
            {
                TNodeRef<Identifier> Name = TNodeRef<Identifier>::New(CUTF8String("assert keep"), MacroNode.Whence());
                if (SourceText)
                {
                    CUTF8StringView Source = TextRangeToStringView(*SourceText, TopLevelNode->Whence());
                    const TNodeRef<Node> Literal = TNodeRef<StringLiteral>::New(MacroNode.Whence(), Source);
                    TNodeRef<Clause> Body =
                        TNodeRef<Clause>::New(Literal, MacroNode.Whence(), Clause::EForm::Synthetic);
                    MacroNode.ReplaceWith(Name, Body);
                }
                else
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "Could not find source text for test script."),
                        SGlitchLocus(&MacroNode));
                }
            }
            return;
        }

        if (MacroName == "toggle_compile_features")
        {
            TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
            if (MacroNode.GetChildCount() != 3)
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSyntax_InternalError,
                                  "Invalid usage of `toggle_compile_features`; it should be "
                                  "`toggle_compile_features(Enabled := (...)) { ... }`"),
                    SGlitchLocus(&MacroNode));
                return;
            }
            const TNodeRef<Clause> BodyClause = MacroNode.GetClause(1);
            if (BodyClause->GetChildCount() == 0)
            {
                return;
            }

            STestFeatures Features = ParseTestFeatures(MacroNode.GetClause(0), BuildContext);
            // Inherit from any enclosing toggle. CVar-backed features (ExportMetadata, RelaxEditableInstantiationCheck) already inherit via
            // the global CVar; TestIncremental is plain data, so OR it in explicitly.
            Features.bTestIncremental |= TestFeatures.bTestIncremental;
#if !VERSE_TEST_SCRIPT_RUNTIME
            // The export metadata injection is an engine piece, so what the body asserts cannot be checked.
            if (Features.bExportMetadata)
            {
                GState.NumNotRunCommands += BodyClause->GetChildCount();
                return;
            }
#endif
            const FScopedTestFeatures ScopedFeatures(Features);

            for (int32 BodyChildIndex = 0; BodyChildIndex < BodyClause->GetChildCount(); ++BodyChildIndex)
            {
                TNodeRef<Node> BodyChildNode = BodyClause->GetChildren()[BodyChildIndex];
                if (BodyChildNode->IsA<Macro>())
                {
                    ProcessAssertMacro(BodyChildNode->As<Macro>(),
                                       BodyChildNode,
                                       BodyChildIndex,
                                       SourceText,
                                       TestScriptModuleBody,
                                       /*bIsTopLevel=*/false,
                                       BuildContext,
                                       ScopedFeatures);
                }
            }
            return;
        }

        {
#if !VERSE_TEST_SCRIPT_RUNTIME
            // In a run that stops after parsing, an assert that needs more than the parser is not run.
            if (GParseOnly && IsAssertMacroName(MacroName) && !IsParserAssertMacroName(MacroName))
            {
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumNotRunCommands;
                return;
            }
#endif
            if (IsEvaluationAssertMacroName(MacroName))
            {
                // Remove the assert{...} macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ProcessEvaluationAssertMacro(TestScriptModuleBody,
                                             MacroName,
                                             MacroNode,
                                             "__TestScript",
                                             ISolIdeDataSource::DefaultDataSourceName,
                                             DefaultVersePath,
                                             BuildContext);
            }
            else if (MacroName == "assert_valid")
            {
                // Remove the assert_valid{...} macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);

                // Validate the macro has a single clause containing 1+ children.
                if (MacroNode.GetChildCount() != 2 && MacroNode.GetChildCount() != 3)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "'assert_valid' macro must have exactly 1 or 2 clauses."),
                        SGlitchLocus(&MacroNode));
                }
                else
                {
                    TNodePtr<Clause> ArgClause;
                    if (MacroNode.GetChildCount() == 3)
                    {
                        if (MacroNode.GetClause(0)->GetTag<vsyntax::res_t>() != vsyntax::res_of)
                        {
                            // Require that there is both an 'of' clause (parenthesized), and an 'in' clause.
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                              CUTF8String("'%s' macro with 2 clauses must have both an of "
                                                          "clause and an in clause.",
                                                          MacroName.AsCString())),
                                SGlitchLocus(&MacroNode));
                        }
                        else
                        {
                            ArgClause = MacroNode.GetClause(0);
                        }
                    }

                    const TNodeRef<Clause>& BodyClause = MacroNode.GetClause(MacroNode.GetChildCount() - 2);
                    if (BodyClause->GetTag<vsyntax::res_t>() != vsyntax::res_none)
                    {
                        // Require that there is both an 'of' clause (parenthesized), and an 'in' clause.
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(
                                EDiagnostic::ErrSemantic_Internal,
                                CUTF8String("'%s' macro with 2 clauses must have both an of clause and an in clause.",
                                            MacroName.AsCString())),
                            SGlitchLocus(&MacroNode));
                    }

                    // Process the assertion.
                    ++GState.NumAssertValidCommands;
                    ProcessAssertValid(MacroNode.Whence(),
                                       AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                       ArgClause,
                                       BodyClause,
                                       BuildContext);
                }
            }
            else if (MacroName == "assert_auto_qualification")
            {
                // Valid usage:
                //   assert_auto_qualification(input){expected result}

                // Remove the assert_auto_qualification{...} macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);

                // Validate the macro has a single clause containing the expected number of childrens.
                if (MacroNode.GetChildCount() != 3)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "'assert_auto_qualification' macro must have exactly 2 clauses."),
                        SGlitchLocus(&MacroNode));
                }
                else
                {
                    const TNodeRef<Clause>& ArgClause = MacroNode.GetClause(0);
                    if (ArgClause->GetTag<vsyntax::res_t>() != vsyntax::res_of)
                    {
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                          CUTF8String("'%s' macro with 2 clauses must have both an of clause and "
                                                      "an in clause, first clause is not an of clause.",
                                                      MacroName.AsCString())),
                            SGlitchLocus(&MacroNode));
                    }

                    const TNodeRef<Clause>& BodyClause = MacroNode.GetClause(1);
                    if (BodyClause->GetTag<vsyntax::res_t>() != vsyntax::res_none)
                    {
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                          CUTF8String("'%s' macro with 2 clauses must have both an of clause and "
                                                      "an in clause, second clause is not an in clause.",
                                                      MacroName.AsCString())),
                            SGlitchLocus(&MacroNode));
                    }

                    const SClauseToStringResult ExpectedOutput = ClauseToStringView(*SourceText, *BodyClause);
                    const CUTF8String ExpectedString = FULangConversionUtils::FStringToULangStr(
                        FULangConversionUtils::ULangStrToFString(ExpectedOutput.Text)
                            .Replace(TEXT("\r\n"), TEXT("\n"), ESearchCase::CaseSensitive));

                    // Process the assertion.
                    ++GState.NumAssertValidCommands;
                    ProcessAssertAutoQualification(MacroNode.Whence(),
                                                   AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                                   ExpectedString,
                                                   ArgClause,
                                                   BuildContext);
                }
            }
            else if (MacroName == "assert_valid_syntax")
            {
                // Validate the macro has a single clause containing 1+ children.
                if (MacroNode.GetChildCount() != 2)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "'assert_valid_syntax' macro must have exactly 1 clause."),
                        SGlitchLocus(&MacroNode));
                }
                else if (MacroNode.GetClause(0)->GetChildCount() == 0)
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      "'assert_valid_syntax' macro clause must contain at least one expression."),
                        SGlitchLocus(MacroNode.GetClause(0)));
                }
                else
                {
                    // Validate that the sole clause is 1+ strings, and concatenate them together into a
                    // single string.
                    CUTF8StringBuilder ValidSourceText;
                    bool bHasSourceText = true;
                    for (const TNodeRef<Node>& Child : MacroNode.GetClause(0)->GetChildren())
                    {
                        if (!Child->IsA<StringLiteral>())
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                              "assert_valid_syntax's 'in' clause must only contain literal strings."),
                                SGlitchLocus(&MacroNode));
                            bHasSourceText = false;
                        }
                        else
                        {
                            StringLiteral& StringNode = Child->As<StringLiteral>();
                            ValidSourceText.Append(StringNode.GetStringValue());
                        }
                    }

                    // Only execute the command if the 'in' clause syntax was correct.
                    if (bHasSourceText)
                    {
                        ++GState.NumAssertValidSyntaxCommands;

                        // Process the assert_syntax_error.
                        ProcessAssertValidSyntax(MacroNode, ValidSourceText.MoveToString());
                    }
                }

                // Afterwards, remove the assert_valid_syntax{...} macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
            }
            else if ((MacroName == "assert_syntax_error") || (MacroName == "assert_semantic_error") ||
                     (MacroName == "assert_ir_error") || (MacroName == "assert_link_error") ||
                     (MacroName == "assert_link_valid"))
            {
                // Validate the macro's syntax.
                if (MacroNode.GetChildCount() != 3 ||
                    MacroNode.GetClause(0)->GetTag<vsyntax::res_t>() != vsyntax::res_of ||
                    MacroNode.GetClause(1)->GetTag<vsyntax::res_t>() != vsyntax::res_none)
                {
                    // Require that there is both an 'of' clause (parenthesized), and an 'in' clause.
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      CUTF8String("'%s' macro must have both an of clause and an in clause.",
                                                  MacroName.AsCString())),
                        SGlitchLocus(&MacroNode));
                }
                else if (!MacroNode.GetClause(1)->GetChildCount())
                {
                    // Require that the 'in' clause is not empty.
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(
                            EDiagnostic::ErrSemantic_Internal,
                            CUTF8String("%s's 'in' clause must have at least one child.", MacroName.AsCString())),
                        SGlitchLocus(&MacroNode));
                }
                else
                {
                    if (MacroName == "assert_link_valid")
                    {
                        // For 'assert_link_valid', the list of expected error codes (the 'of' clause) must be
                        // empty.
                        if (!MacroNode.GetClause(0)->IsEmpty())
                        {
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(
                                    EDiagnostic::ErrSemantic_Internal,
                                    CUTF8String("%s must not specify any error codes.", MacroName.AsCString())),
                                SGlitchLocus(MacroNode.GetClause(0)));
                        }
                        else if (!GState.bStopAfterSemanticAnalysis)
                        {
#if VERSE_TEST_SCRIPT_RUNTIME
                            ++GState.NumAssertLinkValidCommands;

                            ProcessAssertLink(MacroNode.Whence(),
                                              "assert_link_valid",
                                              /*ExpectedErrorCodes*/ {},
                                              AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                              MacroNode.GetClause(1));
#else
                            ++GState.NumNotRunCommands;
#endif // VERSE_TEST_SCRIPT_RUNTIME
                        }
                    }
                    else
                    {
                        // For other error type, the 'of' clause must contain a list of integers representing
                        // Verse error codes, or `_` alone.
                        SExpectedErrorCodes ExpectedErrorCodes;
                        if (ParseExpectedErrorCodes(MacroNode,
                                                    MacroName,
                                                    MacroNode.GetClause(0)->GetChildren(),
                                                    ExpectedErrorCodes,
                                                    BuildContext))
                        {
                            if (MacroName == "assert_semantic_error")
                            {
                                ++GState.NumAssertSemanticErrorCommands;

                                ProcessAssertSemanticError(
                                    MacroNode.Whence(),
                                    ExpectedErrorCodes,
                                    AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                    MacroNode.GetClause(1));
                            }
                            else if (MacroName == "assert_ir_error")
                            {
                                if (!GState.bStopAfterSemanticAnalysis)
                                {
                                    ++GState.NumAssertIrErrorCommands;

                                    ProcessAssertIrError(
                                        MacroNode.Whence(),
                                        ExpectedErrorCodes,
                                        AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                        MacroNode.GetClause(1));
                                }
                            }
                            else if (MacroName == "assert_link_error")
                            {
#if VERSE_TEST_SCRIPT_RUNTIME
                                if (!GState.bStopAfterSemanticAnalysis)
                                {
                                    ++GState.NumAssertLinkErrorCommands;

                                    ProcessAssertLink(MacroNode.Whence(),
                                                      "assert_link_error",
                                                      ExpectedErrorCodes,
                                                      AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux()),
                                                      MacroNode.GetClause(1));
                                }
#else
                                ++GState.NumNotRunCommands;
#endif // VERSE_TEST_SCRIPT_RUNTIME
                            }
                            else if (MacroName == "assert_syntax_error")
                            {
                                // Validate that the 'in' clause is a sequence of strings, and concatenate them
                                // together into a single string.
                                CUTF8StringBuilder MalformedSourceText;
                                bool bHasMalformedSourceText = true;
                                for (const TNodeRef<Node>& Child : MacroNode.GetClause(1)->GetChildren())
                                {
                                    if (!Child->IsA<StringLiteral>())
                                    {
                                        BuildContext._Diagnostics->AppendGlitch(
                                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                                          "assert_syntax_error's 'in' clause must only contain "
                                                          "literal strings."),
                                            SGlitchLocus(&MacroNode));
                                        bHasMalformedSourceText = false;
                                    }
                                    else
                                    {
                                        StringLiteral& StringNode = Child->As<StringLiteral>();
                                        MalformedSourceText.Append(StringNode.GetStringValue());
                                    }
                                }

                                // Only execute the command if the 'in' clause syntax was correct.
                                if (bHasMalformedSourceText)
                                {
                                    ++GState.NumAssertSyntaxErrorCommands;

                                    // Process the assert_syntax_error.
                                    CUTF8String MalformedStr(MalformedSourceText.MoveToString());
                                    ProcessAssertSyntaxError(MacroNode, ExpectedErrorCodes, MalformedStr);
                                }
                            }
                            else
                            {
                                ULANG_UNREACHABLE();
                            }
                        }
                    }
                }

                // Afterwards, remove the macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
            }
            else if (MacroName == "assert_roundtrip")
            {
                GState.NumAssertRoundtripCommands++;

                // Valid usage:
                //   # When input is the same as the expected result:
                //   assert_roundtrip{ input }
                //
                //   # When we expect the input to be reformatted, use:
                //   assert_roundtrip( input ){ expected_result }
                const bool bExactRoundtrip = MacroNode.GetChildCount() == 2 &&
                                             MacroNode.GetClause(0)->GetTag<vsyntax::res_t>() == vsyntax::res_none;

                const bool bUserProvidedGold = MacroNode.GetChildCount() == 3 &&
                                               MacroNode.GetClause(0)->GetTag<vsyntax::res_t>() == vsyntax::res_of &&
                                               MacroNode.GetClause(1)->GetTag<vsyntax::res_t>() == vsyntax::res_none;

                if (!bUserProvidedGold && !bExactRoundtrip)
                {
                    GState.NumErrors++;
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      CUTF8String("'%s' valid usage is 'assert_roundtrip{ input }' or "
                                                  "'assert_roundtrip( input ){ expected_result }'.",
                                                  MacroName.AsCString())),
                        SGlitchLocus(&MacroNode));
                }
                else
                {
                    if (!SourceText)
                    {
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                          "Could not find source text for assert_roundtrip."),
                            SGlitchLocus(&MacroNode));
                    }
                    else
                    {
                        auto const SourceCode = ClauseToStringView(*SourceText, *MacroNode.GetClause(0));
                        auto const ExpectedOutput =
                            (bUserProvidedGold) ? ClauseToStringView(*SourceText, *MacroNode.GetClause(1)) : SourceCode;

                        // TODO: (YiLiangSiew) This is not ideal, but for now, this basically means
                        // "roundtripping ignores Windows/Unix line endings as differences." Ideally this check
                        // _should_ be on, but requires `PrettyPrintVst` to actually allow specifying the
                        // correct line endings first.
                        // TODO: (yiliang.siew) We also force the first element inside the clause being printed
                        // to drop any leading newline information it might be carrying, to ensure that it
                        // roundtrips correctly (since the `assert_roundtrip` macro technically is ignored
                        // during printing)
                        TNodeRef<Clause> ClauseToPrettyPrint = MacroNode.GetClause(0).As<Verse::Vst::Clause>();
                        if (ClauseToPrettyPrint->GetChildren().IsFilled())
                        {
                            ClauseToPrettyPrint->AccessChildren()[0]->SetNumNewLinesBefore(0);
                        }
                        const CUTF8String PrintedSourceUtf8 = FULangConversionUtils::FStringToULangStr(
                            FULangConversionUtils::ULangStrToFString(
                                Verse::PrettyPrintClause(ClauseToPrettyPrint, 0, SourceCode.bBracedClause ? "; " : ""))
                                .Replace(TEXT("\r\n"), TEXT("\n")));

                        const CUTF8String ExpectedString = FULangConversionUtils::FStringToULangStr(
                            FULangConversionUtils::ULangStrToFString(ExpectedOutput.Text)
                                .Replace(TEXT("\r\n"), TEXT("\n"), ESearchCase::CaseSensitive));
                        const bool bMatchedExpectedResult = PrintedSourceUtf8 == ExpectedString;
#if !VERSE_TEST_SCRIPT_RUNTIME
                        RecordAssert(MacroNode.Whence(), "assert_roundtrip", bMatchedExpectedResult, {}, PrintedSourceUtf8);
#endif
                        if (!bMatchedExpectedResult)
                        {
                            GState.NumErrors++;
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                              CUTF8String("assert_roundtrip produced:\n'%s'\nbut expected:\n'%s'",
                                                          PrintedSourceUtf8.AsCString(),
                                                          ExpectedString.AsCString())),
                                SGlitchLocus(&MacroNode));
                        }
                    }
                }

                // Afterwards, remove the macro from the top-level scope.
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
            }
#if VERSE_TEST_SCRIPT_RUNTIME
            else if (MacroName == "assert_digest_generated")
            {
                const char* UsageMessage =
                    "Invalid usage. Correct usage is: `assert_digest_generated { <vpackage>... "
                    "expected_digest(Package := <name>) { <expected unfiltered output> } "
                    "expected_filtered_digest(Package := <name>, Scope := <Verse path or \"\">) { <expected filtered output> } }`.";
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumAssertDigestGeneratedCommands;

                /*
                 * Expected usage of this macro is:
                 * ```
                 * assert_digest_generated { vpackage(P0, /A, ?Scope := PublicUser) { snippet {
                 * input_source_text }} expected_digest(Package := P0) { expected_unfiltered_output_text }
                 * expected_filtered_digest(Package := P0, Scope := /B) { expected_filtered_output_text } ... }
                 * ```
                 */

                // The `assert_digest_generated` macro should have just the name identifier and one argument.
                if (MacroNode.GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                // It should have one or more `vpackage` macros and then at least one `expected_digest` macro after
                // that to test generating different digest variants.
                const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgClause = MacroNode.GetClause(0);
                if (ArgClause->GetChildCount() < 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                // Count the leading `vpackage` macros; everything after them must be `expected_digest` or
                // `expected_filtered_digest` macros.
                int32_t NumVPackageMacros = 0;
                for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : ArgClause->GetChildren())
                {
                    if (!IsMacroIdentifier(*Child, "vpackage"))
                    {
                        break;
                    }
                    ++NumVPackageMacros;
                }
                if (NumVPackageMacros == 0 || NumVPackageMacros == ArgClause->GetChildCount())
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                // Force digests to be generated regardless of whatever mode the test was run with, since we are
                // checking the digest output.
                VerseLegacy::SBuildContext TempContext = {};
                TempContext._AddedInjections = BuildContext._AddedInjections;
                TempContext._BuiltInPackageNames = BuildContext._BuiltInPackageNames;
                if (BuildContext._PackageUsage)
                {
                    TempContext._PackageUsage.SetNew(SPackageUsage{});
                    TempContext._PackageUsage->_Packages = BuildContext._PackageUsage->_Packages;
                }
                TempContext._Params._bSemanticAnalysisOnly = false;
                TempContext._Params._bGenerateDigests = true;
                TempContext._Params._bGenerateCode = false;
                TempContext._Params._bQualifyIdentifiers = false;
                TempContext._Params._Dialect = BuildContext._Params._Dialect;

                const Verse::SLocus AssertLocus = MacroNode.Whence();
                TraceLog("TRACE: %s(%d,%d, %d,%d): Executing `assert_digest_generated`...",
                         GState.CurrentSourceFilePath.AsCString(),
                         AssertLocus.BeginRow() + 1,
                         AssertLocus.BeginColumn() + 1,
                         AssertLocus.EndRow() + 1,
                         AssertLocus.EndColumn() + 1);

                const VerseLegacy::SBuildManagerParams BuildManagerParams = {};
                VerseLegacy::TSRef<VerseLegacy::CProgramBuildManager> ProgramBuildManager =
                    VerseLegacy::TSRef<VerseLegacy::CProgramBuildManager>::New(BuildManagerParams);

                Verse::Vst::TNodeRef<Verse::Vst::Project> AssertProject =
                    Verse::Vst::TNodeRef<Verse::Vst::Project>::New("AssertDigestGeneratedProject");
                Verse::Vst::TNodeRef<Verse::Vst::Package> AssertPackage =
                    Verse::Vst::TNodeRef<Verse::Vst::Package>::New("AssertDigestGeneratedPackage");
                Verse::Vst::TNodeRef<Verse::Vst::Snippet> AssertSnippet =
                    Verse::Vst::TNodeRef<Verse::Vst::Snippet>::New(MacroNode.GetSnippetPath());
                const SAssertValidOrInvalidAttributes Attributes =
                    AnalyzeAssertValidOrInvalidAttributes(MacroIdentifier->GetAux());
                FillInProjectAndPackage(AssertProject,
                                        AssertPackage,
                                        AssertLocus,
                                        Attributes,
                                        TempContext,
                                        EAssertValidOrInvalidStage::Link);
                AssertSnippet->SetWhence(AssertLocus);
                Verse::Vst::Node::TransferChildren(
                    ArgClause,
                    AssertSnippet,
                    0,
                    NumVPackageMacros - 1); // We only want to transfer the `vpackage` clauses, and nothing else.
                AssertPackage->AppendChild(AssertSnippet);
                VerseLegacy::TOptional<VerseLegacy::TSRef<VerseLegacy::CSemanticProgram>> Program;
                const int32 UserCodeStart = AssertProject->GetChildCount();
                ProcessTopLevelModules(*AssertSnippet, TempContext);

                const VerseLegacy::CUTF8String PackageName =
                    AssertProject->GetChildren().Last().As<Verse::Vst::Package>()->_Name;

                // Release any packages created by this assert so incremental compilation cannot re-use them.
                ON_SCOPE_EXIT
                {
                    TSharedRef<ISolarisRuntime> Runtime = ISolarisModule::Get().GetRuntime();
                    ::TArray<FName> AssertPackageNames{FULangConversionUtils::ULangStrToFName(AssertPackage->_Name)};
                    for (int32 Index = UserCodeStart; Index < AssertProject->GetChildCount(); ++Index)
                    {
                        AssertPackageNames.Add(FULangConversionUtils::ULangStrToFName(
                            AssertProject->GetChildren()[Index].As<Verse::Vst::Package>()->_Name));
                    }
                    Runtime->ReleasePackage(AssertPackageNames);

                    TraceLog("TRACE: Calling CollectGarbage with non-incremental purge.");
                    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
                };

                // A compile failure here is a failed assertion, the digest comparison below never runs.
                auto ReportCompileFailure = [&BuildContext, &MacroNode]()
                {
                    ++GState.NumErrors;
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      CUTF8String("`assert_digest_generated` failed to compile its packages.")),
                        SGlitchLocus(&MacroNode));
                };

                ECompilerResult CompileResult =
                    ProgramBuildManager->SemanticAnalyzeVst(Program, AssertProject, TempContext);
                if (!CheckCompileResultAndReportDiagnostics(CompileResult, TempContext) || !Program)
                {
                    ReportCompileFailure();
                    return;
                }

                CompileResult = ProgramBuildManager->IrGenerateProgram(*Program, TempContext);
                if (!CheckCompileResultAndReportDiagnostics(CompileResult, TempContext))
                {
                    ReportCompileFailure();
                    return;
                }

                CompileResult = ProgramBuildManager->AssembleProgram(*Program, TempContext);
                if (!CheckCompileResultAndReportDiagnostics(CompileResult, TempContext))
                {
                    ReportCompileFailure();
                    return;
                }

                TSharedRef<ISolarisRuntime> SolarisRuntime = ISolarisModule::Get().GetRuntime();

                const uint32 NumMacros = ArgClause->GetChildCount();
                const VerseLegacy::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& ArgClauseChildren =
                    ArgClause->GetChildren();
                bool bError = false;
                bool bHasExpectedDigest = false;
                bool bHasExpectedFilteredDigest = false;
                // NOTE: (yiliang.siew) The `vpackage` clause was already transferred out above,
                // so we can iterate over all the remaining `expected_digest`/`expected_filtered_digest` clauses here.
                for (uint32 Index = 0; Index < NumMacros; ++Index)
                {
                    if (bError)
                    {
                        break;
                    }
                    const Verse::Vst::Macro* ExpectedDigestMacro =
                        ArgClauseChildren[Index]->AsNullable<Verse::Vst::Macro>();
                    // Should have the `expected_digest`/`expected_filtered_digest` identifier, the arguments, and the
                    // actual expected digest text as the last argument.
                    if (!ExpectedDigestMacro || ExpectedDigestMacro->GetChildCount() != 3)
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *ArgClauseChildren[Index]);
                        bError = true;
                        break;
                    }
                    const bool bIsFilteredDigest = IsMacroIdentifier(*ExpectedDigestMacro, "expected_filtered_digest");
                    if (!bIsFilteredDigest && !IsMacroIdentifier(*ExpectedDigestMacro, "expected_digest"))
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *ExpectedDigestMacro);
                        bError = true;
                        break;
                    }
                    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ExpectedDigestSettingsClause =
                        ExpectedDigestMacro->GetClause(0);
                    const SExpectedDigestArguments ExpectedDigestSettings =
                        ParseExpectedDigestArguments(ExpectedDigestSettingsClause, BuildContext);
                    if (bIsFilteredDigest != ExpectedDigestSettings.Scope.IsSet())
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *ExpectedDigestMacro);
                        bError = true;
                        break;
                    }
                    bHasExpectedDigest |= !bIsFilteredDigest;
                    bHasExpectedFilteredDigest |= bIsFilteredDigest;
                    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ExpectedDigestTextClause =
                        ExpectedDigestMacro->GetClause(1);
                    const CUTF8String* CurrentSourceText = GState.PathToSource.Find(GState.CurrentSourceFilePath);
                    const SClauseToStringResult ExpectedDigestStringResult =
                        ClauseToStringView(*CurrentSourceText, *ExpectedDigestTextClause);
                    const VerseLegacy::CUTF8String ExpectedDigestText = FULangConversionUtils::FStringToULangStr(
                        FULangConversionUtils::ULangStrToFString(
                            Verse::PrettyPrintClause(
                                ExpectedDigestTextClause, 0, ExpectedDigestStringResult.bBracedClause ? "; " : ""))
                            .Replace(TEXT("\r\n"), TEXT("\n")));

                    VerseLegacy::TOptional<VerseLegacy::CUTF8String> MaybeDigestText;
                    if (bIsFilteredDigest)
                    {
                        if (const VerseLegacy::CAstPackage* AstPackage =
                                (*Program)->GetIrProject()->FindPackageByName(ExpectedDigestSettings.PackageName))
                        {
                            const VerseLegacy::TSRef<VerseLegacy::CDiagnostics> FilteredDigestDiagnostics =
                                VerseLegacy::TSRef<VerseLegacy::CDiagnostics>::New();
                            VerseLegacy::CUTF8String FilteredDigestCode;
                            VerseLegacy::TArray<const VerseLegacy::CAstPackage*> FilteredDigestPackageDependencies;
                            if (VerseLegacy::DigestGenerator::Generate(**Program,
                                                                 *AstPackage,
                                                                 VerseLegacy::DigestGenerator::EDigestGenerationMode::Filtered,
                                                                 ExpectedDigestSettings.Scope,
                                                                 FilteredDigestDiagnostics,
                                                                 nullptr,
                                                                 FilteredDigestCode,
                                                                 FilteredDigestPackageDependencies))
                            {
                                MaybeDigestText = Move(FilteredDigestCode);
                            }
                            for (const TSRef<SGlitch>& Glitch : FilteredDigestDiagnostics->GetGlitches())
                            {
                                ReportGlitch(Glitch);
                            }
                        }
                    }
                    else if (::TOptional<FVersionedDigestCode> MaybeDigest = SolarisRuntime->GetDigestCodeForPackage(
                                 FName{ExpectedDigestSettings.PackageName.AsCString()}))
                    {
                        MaybeDigestText = VerseLegacy::CUTF8String{VerseLegacy::CUTF8StringView{
                            reinterpret_cast<const char*>(MaybeDigest->Code.GetData()),
                            static_cast<size_t>(MaybeDigest->Code.Num())}};
                    }
                    if (!MaybeDigestText)
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                          CUTF8String("`assert_digest_generated` failed to generate the "
                                                      "requested digest.")),
                            SGlitchLocus(ExpectedDigestMacro));
                        bError = true;
                    }
                    else
                    {
                        const VerseLegacy::CUTF8StringView DigestText = MaybeDigestText->ToStringView();

                        // NOTE: (yiliang.siew) As an artifact of how the pretty printer works, it'll introduce
                        // stray newlines after the digest clause, and also introduce additional newlines in
                        // certain contexts, which might be impossible to replicate in the expected case. To
                        // avoid false positives, we just remove all trailing newlines from both the
                        // expected/actual digests. We really should just fix the pretty-printer to have this
                        // behaviour be customizable and overhaul the VST/generator to capture all whitespace.
                        const VerseLegacy::CUTF8String ActualText =
                            StripTrailingNewlines(DeduplicateNewlinesAndTrailingWhitespace(DigestText));
                        const VerseLegacy::CUTF8String ExpectedText =
                            StripTrailingNewlines(DeduplicateNewlinesAndTrailingWhitespace(ExpectedDigestText));
                        if (ActualText != ExpectedText)
                        {
                            ++GState.NumErrors;
                            BuildContext._Diagnostics->AppendGlitch(
                                SGlitchResult(
                                    EDiagnostic::ErrSemantic_Internal,
                                    VerseLegacy::CUTF8String("`assert_digest_generated` produced:\n%s\nbut expected:\n%s\n",
                                                       ActualText.AsCString(),
                                                       ExpectedText.AsCString())),
                                SGlitchLocus(ExpectedDigestMacro));
                        }
                    }
                }
                if (!bError && (!bHasExpectedDigest || !bHasExpectedFilteredDigest))
                {
                    ++GState.NumErrors;
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      CUTF8String("`assert_digest_generated` requires both an `expected_digest` and an "
                                                  "`expected_filtered_digest`.")),
                        SGlitchLocus(&MacroNode));
                }
                if (bError)
                {
                    return;
                }
            }
            else if (MacroName == "assert_used_assets")
            {
                const char* UsageMessage = "Invalid usage. Correct usage is: `assert_used_assets "
                                           "{ vpackage(...){} expected_used_assets:= array{\"/asset/path\", ...}`.";
                // Remove top-level macro
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumAssertUsedAssetsCommands;

                /*
                 * Expected usage of this macro is:
                 * ```
                 * assert_used_assets {
                 *      vpackage(Assets, /A, ?PackageType=Asset, ?Scope:= InternalUser) { snippet {...} }
                 *      expected_used_assets := array{"/asset/path1", "/asset/path2"}
                 * ```
                 */

                // The `assert_used_assets` macro should have just the name identifier and one argument.
                if (MacroNode.GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                // It should have at least one pair of `vpackage` and `expected_used_assets` macros to
                // validate the used assets determined from the compile of the vpackage and its dependencies
                const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgClause = MacroNode.GetClause(0);
                if (ArgClause->GetChildCount() < 2 || (ArgClause->GetChildCount() & 1) != 0)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                const uint32 NumMacros = ArgClause->GetChildCount();
                TMap<CUTF8String, FVersePackageContainer> PackageMap;
                for (uint32 Index = 0; Index < NumMacros; Index += 2)
                {
                    bool bError = false;
                    const Verse::Vst::TNodeRef<Verse::Vst::Node>& VPackageMacro = ArgClause->GetChildren()[Index];
                    const Verse::Vst::TNodeRef<Verse::Vst::Node>& ExpectedUsedAssetsNode =
                        ArgClause->GetChildren()[Index + 1];
                    if (!IsMacroIdentifier(*VPackageMacro, "vpackage"))
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                        continue;
                    }

                    // Determine the expected set of used assets after our compile
                    TSet<FName> ExpectedUsedAssets;
                    {
                        if (!ValidateDefinition(*ExpectedUsedAssetsNode, "expected_used_assets"))
                        {
                            bError = true;
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                            continue;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Macro>& ArrayMacroNode =
                            ExpectedUsedAssetsNode->As<Verse::Vst::Definition>()
                                .GetOperandRight()
                                .As<Verse::Vst::Macro>();
                        const Verse::Vst::TNodeRef<Verse::Vst::Node>& ArrayMacro = ArrayMacroNode->GetChildren()[0];
                        if (!IsMacroIdentifier(*ArrayMacro, "array"))
                        {
                            bError = true;
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                            continue;
                        }

                        for (Verse::Vst::TNodeRef<Verse::Vst::Node> ArrayElement :
                             ArrayMacro->GetChildren()[1]->GetChildren())
                        {
                            Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> AssetPath =
                                ArrayElement.As<Verse::Vst::StringLiteral>();
                            if (!AssetPath)
                            {
                                bError = true;
                                ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *ArrayElement);
                                break;
                            }

                            ExpectedUsedAssets.Insert(
                                FULangConversionUtils::ULangStrToFName(AssetPath->GetSourceText()));
                        }
                    }
                    if (bError)
                    {
                        continue;
                    }

                    // Process the VST to pull out enough information to create the higher-level constructs for
                    // projects, packages and source files so we can perform a build through SolarisIde.
                    FVerseProjectContainer ProjectContainer;
                    {
                        VerseLegacy::SBuildContext TempContext = {};
                        Verse::Vst::TNodeRef<Verse::Vst::Project> VstProject =
                            Verse::Vst::TNodeRef<Verse::Vst::Project>::New("AssertUsedAssetsProject");
                        ProcessPackageMacro(VPackageMacro->As<Macro>(), *VstProject, TempContext);

                        for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& ProjectChild : VstProject->GetChildren())
                        {
                            const Verse::Vst::TNodeRef<Verse::Vst::Package> Package =
                                ProjectChild.As<Verse::Vst::Package>();
                            // The package under test goes in at index 0; its already-built dependency
                            // packages are carried in after it so they build alongside it.
                            ProjectContainer.Packages.Add(MakeVersePackageContainer(*Package));
                            for (const CUTF8String& DependentPackage : Package->_DependencyPackages)
                            {
                                if (FVersePackageContainer* ExistingPackage = PackageMap.Find(DependentPackage))
                                {
                                    ProjectContainer.Packages.Add(*ExistingPackage);
                                }
                            }
                            PackageMap.Insert(Package->_Name, ProjectContainer.Packages[0]);
                        }
                    }
                    CompileAssertProject(
                        ProjectContainer,
                        ESolIdeFlags::WithAssetUsage,
                        TEXT("AssertUsedAssetsProject"),
                        TestFeatures.bTestIncremental,
                        [&](ISolarisIde& SolarisIde) {
                            // Verify the Actual UsedAssets matches the Expected.
                            FVersePackageContainer& UserPackage = ProjectContainer.Packages[0];
                            const ::TArray<FName>* UsedAssets = nullptr;
                            ::TMap<FString, ::TArray<FName>> PackageAssetMap;
                            bool bSuccess = SolarisIde.GetUsedAssetDependencies(PackageAssetMap);
                            if (bSuccess)
                            {
                                bSuccess = false;
                                UsedAssets = PackageAssetMap.Find(UserPackage.Name);
                                if (UsedAssets)
                                {
                                    bSuccess = UsedAssets->Num() == ExpectedUsedAssets.Num();
                                    if (bSuccess)
                                    {
                                        for (FName AssetPath : *UsedAssets)
                                        {
                                            bSuccess &= ExpectedUsedAssets.Contains(AssetPath);
                                        }
                                    }
                                }
                            }

                            if (!bSuccess)
                            {
                                CUTF8StringBuilder ErrorBuilder;
                                auto PrintContainer = [](auto& Container, CUTF8StringBuilder& Builder) {
                                    Builder.Append("[");
                                    for (const FName AssetPath : Container)
                                    {
                                        Builder.AppendFormat(
                                            "%s, ", FULangConversionUtils::FNameToULangStr(AssetPath).AsCString());
                                    }
                                    if (!Container.IsEmpty())
                                    {
                                        Builder.TrimEnd(' ');
                                        Builder.TrimEnd(',');
                                    }
                                    Builder.Append("]");
                                };
                                ErrorBuilder.Append("\n\tExpected: ");
                                PrintContainer(ExpectedUsedAssets, ErrorBuilder);
                                ErrorBuilder.Append("\n\tActual: ");
                                PrintContainer(UsedAssets ? *UsedAssets : ::TArray<FName>{}, ErrorBuilder);
                                ++GState.NumErrors;
                                BuildContext._Diagnostics->AppendGlitch(
                                    SGlitchResult(
                                        EDiagnostic::ErrToolchain_Injection,
                                        VerseLegacy::CUTF8String(
                                            "`assert_used_assets` found mismatch for vpackage %s version=%d:%s",
                                            FULangConversionUtils::FStringToULangStr(UserPackage.Name).AsCString(),
                                            UserPackage.Settings.VerseVersion.Get(1),
                                            ErrorBuilder.AsCString())),
                                    SGlitchLocus(ExpectedUsedAssetsNode));
                            }
                        });
                }
            }
            else if (MacroName == "assert_persistence_snapshot")
            {
                ProcessAssertPersistenceSnapshotMacro(
                    MacroNode, TopLevelNode, TopLevelChildIndex, bIsTopLevel, BuildContext);
            }
            else if (MacroName == "assert_exported_metadata")
            {
                const char* UsageMessage =
                    "Invalid usage. Correct usage is: `assert_exported_metadata { vpackage(...) { "
                    "snippet { ... } } exported_metadata_for_package(P) { "
                    "\"Category|Key|Value|SourceFilePath\", ... } }`.";
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumAssertExportedMetadata;
                // The `assert_exported_metadata` macro should have just the name identifier and one argument.
                if (MacroNode.GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }
                // Collect the `vpackage` macro(s) to compile and the `exported_metadata_for_package`
                // macro(s) describing the metadata each compiled package is expected to export.
                const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgClause = MacroNode.GetClause(0);
                TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>> VPackageMacros;
                TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>> ExportedMetadataMacros;
                for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : ArgClause->GetChildren())
                {
                    if (IsMacroIdentifier(*Child, "vpackage"))
                    {
                        VPackageMacros.Add(Child);
                    }
                    else if (IsMacroIdentifier(*Child, "exported_metadata_for_package"))
                    {
                        ExportedMetadataMacros.Add(Child);
                    }
                }
                if (VPackageMacros.Num() == 0 || ExportedMetadataMacros.Num() == 0)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }
                const Verse::SLocus AssertLocus = MacroNode.Whence();
                TraceLog("TRACE: %s(%d,%d, %d,%d): Executing `assert_exported_metadata`...",
                         GState.CurrentSourceFilePath.AsCString(),
                         AssertLocus.BeginRow() + 1,
                         AssertLocus.BeginColumn() + 1,
                         AssertLocus.EndRow() + 1,
                         AssertLocus.EndColumn() + 1);
                Verse::Vst::TNodeRef<Verse::Vst::Project> AssertProject =
                    Verse::Vst::TNodeRef<Verse::Vst::Project>::New("AssertExportedMetadataProject");
                AssertProject->SetWhence(AssertLocus);
                for (Verse::Vst::TNodeRef<Verse::Vst::Node>& VPackageMacro : VPackageMacros)
                {
                    ProcessPackageMacro(VPackageMacro->As<Verse::Vst::Macro>(), *AssertProject, BuildContext);
                }
                // Convert the parsed `vpackage` packages into the container that SolarisIde builds from.
                FVerseProjectContainer ProjectContainer;
                for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& ProjectChild : AssertProject->GetChildren())
                {
                    ProjectContainer.Packages.Add(MakeVersePackageContainer(*ProjectChild.As<Verse::Vst::Package>()));
                }
                auto ProcessExportedMetadataMacro = [&UsageMessage,
                                                     &BuildContext](const Verse::Vst::Macro& Macro) -> bool {
                    if (!IsMacroIdentifier(Macro, "exported_metadata_for_package"))
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, Macro);
                        return false;
                    }
                    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& PackageNameClause = Macro.GetClause(0);
                    // NOTE: (yiliang.siew) Standardize on requiring parentheses for consistency.
                    if (PackageNameClause->GetTag<vsyntax::res_t>() != vsyntax::res_of ||
                        PackageNameClause->GetChildCount() != 1)
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, Macro);
                        return false;
                    }
                    const Verse::Vst::TNodeRef<Verse::Vst::Node>& PackageClauseIdentifierNode =
                        PackageNameClause->GetChildren()[0];
                    VerseLegacy::CUTF8String PackageName;
                    if (const Verse::Vst::Identifier* PackageClauseIdentifier =
                            PackageClauseIdentifierNode->AsNullable<Verse::Vst::Identifier>();
                        PackageClauseIdentifier)
                    {
                        PackageName = PackageClauseIdentifier->GetSourceText();
                    }
                    if (PackageName.IsEmpty())
                    {
                        ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, Macro);
                        return false;
                    }
                    const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ExpectedMetadataClause = Macro.GetClause(1);
                    ::TSet<VerseLegacy::CUTF8String> ExpectedExportedMetadata;
                    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Node : ExpectedMetadataClause->GetChildren())
                    {
                        if (const Verse::Vst::StringLiteral* StringLiteral =
                                Node->AsNullable<Verse::Vst::StringLiteral>())
                        {
                            ExpectedExportedMetadata.Add(StringLiteral->GetSourceText());
                        }
                        else if (const Verse::Vst::InterpolatedString* InterpolatedString =
                                     Node->AsNullable<Verse::Vst::InterpolatedString>())
                        {
                            // TODO: (yiliang.siew) This is only necessary because interpolants currently
                            // contain additional whitespace that is part of the block indentation and not
                            // part of the interpolant.
                            auto HackGetInterpolatedStringText =
                                [&BuildContext](const Verse::Vst::InterpolatedString& InterpolatedString) {
                                    CUTF8StringBuilder Builder;
                                    for (const TNodeRef<Verse::Vst::Node>& Child : InterpolatedString.GetChildren())
                                    {
                                        if (const Verse::Vst::StringLiteral* StringLiteral =
                                                Child->AsNullable<Verse::Vst::StringLiteral>())
                                        {
                                            Builder.Append(StringLiteral->GetSourceText());
                                        }
                                        else if (const Verse::Vst::Interpolant* Interpolant =
                                                     Child->AsNullable<Verse::Vst::Interpolant>())
                                        {
                                            Builder.Append(Interpolant->_OriginalCode);
                                        }
                                    }
                                    return Builder.MoveToString();
                                };
                            ExpectedExportedMetadata.Add(HackGetInterpolatedStringText(*InterpolatedString));
                        }
                        else
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, Macro);
                            return false;
                        }
                    }
                    TSharedRef<ISolarisRuntime> SolarisRuntime = ISolarisModule::Get().GetRuntime();
                    VerseLegacy::TArray<VerseLegacy::SExportedMetadata> ExportedMetadata;
                    ::TSet<VerseLegacy::CUTF8String> ActualExportedMetadata;
                    if (SolarisRuntime->GetPackageExportedMetadata(FULangConversionUtils::ULangStrToFName(PackageName),
                                                                   ExportedMetadata))
                    {
                        for (const VerseLegacy::SExportedMetadata& Datum : ExportedMetadata)
                        {
                            ActualExportedMetadata.Add(Datum.ToEventString());
                        }
                    };
                    // NOTE: (yiliang.siew) The order in which the metadata is exported should be an implementation
                    // detail.
                    if (ExpectedExportedMetadata.Num() == ActualExportedMetadata.Num() &&
                        ExpectedExportedMetadata.Includes(ActualExportedMetadata))
                    {
                        return true;
                    }
                    else
                    {
                        ++GState.NumErrors;
                        auto SetToString = [](const ::TSet<VerseLegacy::CUTF8String>& Set) {
                            VerseLegacy::CUTF8StringBuilder Builder;
                            for (const VerseLegacy::CUTF8String& String : Set)
                            {
                                Builder.Append(String);
                                Builder.Append("\n");
                            }
                            return Builder;
                        };
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                          VerseLegacy::CUTF8String("`assert_exported_metadata` found mismatch for "
                                                             "exported metadata on package:\n%s\n"
                                                             "expected:\n%s\nbut got:\n%s\n",
                                                             PackageName.AsCString(),
                                                             SetToString(ExpectedExportedMetadata).AsCString(),
                                                             SetToString(ActualExportedMetadata).AsCString())),
                            SGlitchLocus(&Macro));
                        return false;
                    }
                };
                CompileAssertProject(
                    ProjectContainer,
                    ESolIdeFlags::WithVerseExportMetadata,
                    TEXT("AssertExportedMetadataProject"),
                    TestFeatures.bTestIncremental,
                    [&](ISolarisIde&) {
                        // The exported metadata is now in the Compiled Package Registry; verify each
                        // package's metadata while the build's packages are still live.
                        for (Verse::Vst::TNodeRef<Verse::Vst::Node>& ExportedMetadataMacro : ExportedMetadataMacros)
                        {
                            if (Verse::Vst::Macro* Macro = ExportedMetadataMacro->AsNullable<Verse::Vst::Macro>())
                            {
                                (void)ProcessExportedMetadataMacro(*Macro);
                            }
                        }
                    });
            }
            else if (MacroName == "incremental_compilation")
            {
                // Expected usage: an evolving project run through a sequence of incremental builds.
                //
                //   incremental_compilation:
                //       vpackage(P0, /A, ?Scope:=InternalUser): snippet: ...
                //       build_packages{}                                  # compile the cumulative source (a phase)
                //       expected_rebuild_set := array{ "P0" }             # assert the just-built rebuild set
                //       expected_used_assets(array{"P0"}): array{ ... }   # assert P0's used-asset set
                //       expected_localization_info(array{"P0"}): array{ ... } # assert P0's `<localizes>` definitions
                //       expected_string_info(array{"P0"}): array{ ... }   # assert P0's string literals
                //       assert_package_private{"P0", "A.c.F", true}       # assert P0's A.c.F is unlinkable
                //       assert_cooked_epic_internal_scope{"/A/C", true}   # assert /A/C's own payload grants epic_internal
                //       expected_diagnostics := array{ "2009" }           # assert the phase's diagnostic codes
                //       expected_statistics := array{ "classes=1" }       # assert the phase's build statistics
                //       expected_persistent_weak_maps(array{"P0"}): array{ "/A/Mod/Global" }  # P0's persistent `var`s
                //       expected_persistent_external_write_weak_maps(array{"P0"}): array{ ... } # externally writable
                //       record_persistent_weak_maps{}                     # snapshot both lists of every package
                //       expected_persistent_weak_maps_match_record{}      # both lists equal the snapshot, in order
                //       test_package(T, ?Dependencies:=("P0")): assert: ... # run asserts against each build
                //
                //       vpackage(P0, /A, ?Scope:=InternalUser): snippet: ... # redeclare = overlay/edit
                //       build_packages{}
                //       expected_rebuild_set := array{ "P0" }
                //
                // vpackage(...) declarations accumulate; build_packages{} compiles the cumulative source as one
                // phase (build_packages{simulate_process_restart} first simulates a cold process boot); each following
                // expected_* asserts against the most recent build. Un-redeclared packages carry their prior source
                // forward. One IDE lives for the whole scope so the Compiled Package Registry persists between builds
                // -- that persistence is what makes compilation incremental.
                //
                // A `test_package(...)` houses `assert`-family blocks; it compiles like any package and its asserts
                // run after each `build_packages{}` that recompiled anything (see the test_package handling below).
                const char* UsageMessage =
                    "Invalid usage. Correct usage: `incremental_compilation { <stmt>... }` where each statement is a "
                    "`vpackage(...)` declaration, a `build_packages{}` (or `build_packages{simulate_process_restart}`, "
                    "`build_packages{UploadedAtFNVersion := <int>}`) "
                    "barrier, "
                    "`expected_rebuild_set := array{\"P0\", ...}`"
                    ", `expected_used_assets(array{\"P0\", ...}): array{\"/path\", ...}`"
                    ", `expected_localization_info(array{\"P0\", ...}): array{\"Path|Default|Where\", ...}`"
                    ", `expected_string_info(array{\"P0\", ...}): array{\"Value|Where\", ...}`"
                    ", `expected_diagnostics := array{\"2009\", ...}`"
                    ", `expected_statistics := array{\"classes=1\", ...}`"
                    ", `expected_persistent_weak_maps(array{\"P0\", ...}): array{\"/Pkg/Mod/Global\", ...}`"
                    ", `expected_persistent_external_write_weak_maps(array{\"P0\", ...}): "
                    "array{\"/Pkg/Mod/Global\", ...}`"
                    ", `record_persistent_weak_maps{}`"
                    ", `expected_persistent_weak_maps_match_record{}`"
                    ", `expected_path_handles := array{\"/Pkg/Mod/Class\", ...}`"
                    ", `assert_access_specifier{\"/path\", <public|private|protected|internal|epic_internal|scoped>, "
                    "?array{\"/scope\", ...}}`"
                    ", `assert_package_private{\"P0\", \"Mod.class.Member\", <true|false>}`"
                    ", `assert_cooked_epic_internal_scope{\"/path\", <true|false>}`"
                    ", or a `test_package(Name, ?Dependencies:=(...)): <asserts>` declaration"
                    ". Each assertion runs "
                    "against the most recent `build_packages{}`.";
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumIncrementalCompilationCommands;

                if (MacroNode.GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                const Verse::Vst::TNodeRef<Verse::Vst::Clause>& BodyClause = MacroNode.GetClause(0);
                if (BodyClause->GetChildCount() < 1)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                struct FIncrementalStep
                {
                    enum class EKind
                    {
                        Build,
                        ExpectRebuildSet,
                        ExpectUsedAssets,
                        ExpectLocalizationInfo,
                        ExpectStringInfo,
                        ExpectDiagnostics,
                        ExpectStatistics,
                        ExpectPersistentWeakMaps,
                        ExpectPersistentExternalWriteWeakMaps,
                        RecordPersistentWeakMaps,
                        ExpectPersistentWeakMapsMatchRecord,
                        ExpectPathHandles,
                        AssertAccessSpecifier,
                        AssertPackagePrivate,
                        AssertCookedEpicInternalScope
                    };
                    EKind Kind;
                    ::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>
                        VPackages;                      // Build: vpackages to overlay this phase
                    FBuildPackagesOptions BuildOptions; // Build
                    ::TArray<FString> TargetPackages;   // ExpectUsedAssets: package(s) to inspect
                    // ExpectRebuildSet: package names; ExpectUsedAssets: asset paths;
                    // ExpectDiagnostics: diagnostic reference codes; ExpectStatistics: "<name>=<count>"
                    // ExpectPersistentWeakMaps, ExpectPersistentExternalWriteWeakMaps: full Verse weak-map paths of
                    // TargetPackages
                    ::TArray<FString> ExpectedNames;
                    ::TArray<FPendingTestPackage> TestPackages; // Build: test_package declarations this phase
                    // ExpectPathHandles: the Verse paths to validate. AssertAccessSpecifier: the scope paths (when scoped)
                    ::TArray<FString> StringArgs;
                    // AssertAccessSpecifier, AssertPackagePrivate, AssertCookedEpicInternalScope: subject path
                    FString Path0;
                    FString Token;          // AssertAccessSpecifier: access level; AssertPackagePrivate: package
                    // AssertPackagePrivate: whether the subject should be package-private. AssertCookedEpicInternalScope:
                    // whether its cooked payload should grant epic_internal capability
                    bool bExpected = false;
                    const Verse::Vst::Node* ErrorLocus = nullptr;
                };
                ::TArray<FIncrementalStep> Steps;
                ::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>> PendingVPackages;
                ::TArray<FPendingTestPackage> PendingTestPackages;
                bool bParseError = false;
                bool bSawBuild = false;

                for (Verse::Vst::TNodeRef<Verse::Vst::Node> Child : BodyClause->GetChildren())
                {
                    if (IsMacroIdentifier(*Child, "vpackage"))
                    {
                        PendingVPackages.Add(Child);
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "test_package"))
                    {
                        const Verse::Vst::Macro& TestPackageMacro = Child->As<Verse::Vst::Macro>();
                        if (TestPackageMacro.GetChildCount() != 3)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`test_package(Name, ?Dependencies:=(...)): <snippet>` is malformed.",
                                BuildContext,
                                *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::Clause& SettingsClause = *TestPackageMacro.GetClause(0);
                        if (SettingsClause.GetChildCount() < 1 ||
                            !SettingsClause.GetChildren()[0]->IsA<Verse::Vst::Identifier>())
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`test_package` requires a package name as its first argument.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        const CUTF8String PackageName =
                            SettingsClause.GetChildren()[0]->As<Verse::Vst::Identifier>().GetSourceText();
                        const CUTF8String PackageVersePath("/%s", PackageName.AsCString());
                        VerseLegacy::EVerseScope PackageScope = VerseLegacy::EVerseScope::InternalUser;
                        ::TArray<CUTF8String> Dependencies;
                        for (int32 ArgIndex = 1; ArgIndex < SettingsClause.GetChildCount(); ++ArgIndex)
                        {
                            TOptional<SNamedArgument> NamedArgument =
                                ProcessNamedArgument(SettingsClause.GetChildren()[ArgIndex], BuildContext);
                            if (!NamedArgument)
                            {
                                bParseError = true;
                                break;
                            }
                            const CUTF8String& ArgName = NamedArgument->_Name->GetSourceText();
                            if (ArgName == "Dependencies")
                            {
                                const Verse::Vst::Parens* DepParens =
                                    NamedArgument->_Value->AsNullable<Verse::Vst::Parens>();
                                if (!DepParens)
                                {
                                    ReportErrorAndDetailCorrectUsage(
                                        "`test_package` `?Dependencies` must be a parenthesized list, e.g. "
                                        "`?Dependencies:=(\"P0\", \"P1\")`.",
                                        BuildContext,
                                        *NamedArgument->_Value);
                                    bParseError = true;
                                    break;
                                }
                                for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& DepNode : DepParens->GetChildren())
                                {
                                    if (const Verse::Vst::Identifier* DepId =
                                            DepNode->AsNullable<Verse::Vst::Identifier>())
                                    {
                                        Dependencies.Add(DepId->GetSourceText());
                                    }
                                    else if (const Verse::Vst::StringLiteral* DepStr =
                                                 DepNode->AsNullable<Verse::Vst::StringLiteral>())
                                    {
                                        Dependencies.Add(DepStr->GetSourceText());
                                    }
                                    else
                                    {
                                        ReportErrorAndDetailCorrectUsage(
                                            "`test_package` `?Dependencies` entries must be "
                                            "package names (identifiers or string "
                                            "literals).",
                                            BuildContext,
                                            *DepNode);
                                        bParseError = true;
                                        break;
                                    }
                                }
                                if (bParseError)
                                {
                                    break;
                                }
                            }
                            else if (ArgName == "Scope")
                            {
                                const Verse::Vst::Identifier* ScopeId =
                                    NamedArgument->_Value->AsNullable<Verse::Vst::Identifier>();
                                const TOptional<EVerseScope> ParsedScope =
                                    ScopeId ? ToVerseScope(ScopeId->GetSourceText()) : TOptional<EVerseScope>{};
                                if (!ParsedScope)
                                {
                                    ReportErrorAndDetailCorrectUsage(
                                        "`test_package` `?Scope` must be one of PublicAPI, InternalAPI, PublicUser, or "
                                        "InternalUser.",
                                        BuildContext,
                                        *NamedArgument->_Value);
                                    bParseError = true;
                                    break;
                                }
                                PackageScope = *ParsedScope;
                            }
                            else
                            {
                                ReportErrorAndDetailCorrectUsage(
                                    VerseLegacy::CUTF8String("Unknown `test_package` named argument `%s`. Known arguments: "
                                                       "Dependencies, Scope.",
                                                       ArgName.AsCString()),
                                    BuildContext,
                                    *NamedArgument->_Name);
                                bParseError = true;
                                break;
                            }
                        }
                        if (bParseError)
                        {
                            break;
                        }

                        FPendingTestPackage Pending;
                        TOptional<FVersePackageContainer> Container = MakeTestPackage(*TestPackageMacro.GetClause(1),
                                                                                      PackageName,
                                                                                      PackageVersePath,
                                                                                      PackageScope,
                                                                                      Dependencies,
                                                                                      BuildContext,
                                                                                      *Child,
                                                                                      Pending.Asserts);
                        if (!Container)
                        {
                            // MakeTestPackage reported the specific glitch.
                            bParseError = true;
                            break;
                        }
                        Pending.Container = MoveTemp(*Container);
                        PendingTestPackages.Add(MoveTemp(Pending));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "build_packages"))
                    {
                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::Build;
                        Step.VPackages = MoveTemp(PendingVPackages);
                        PendingVPackages.Reset();
                        Step.TestPackages = MoveTemp(PendingTestPackages);
                        PendingTestPackages.Reset();
                        Step.ErrorLocus = &*Child;

                        const Verse::Vst::Macro& BuildMacro = Child->As<Verse::Vst::Macro>();
                        if (BuildMacro.GetChildCount() >= 2)
                        {
                            for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Arg :
                                 BuildMacro.GetClause(0)->GetChildren())
                            {
                                const Verse::Vst::Identifier* ArgId = Arg->AsNullable<Verse::Vst::Identifier>();
                                if (ArgId && ArgId->GetSourceText() == "simulate_process_restart")
                                {
                                    Step.BuildOptions.bSimulateProcessRestart = true;
                                    continue;
                                }
                                if (const Verse::Vst::Definition* ArgDef = Arg->AsNullable<Verse::Vst::Definition>();
                                    ArgDef && ArgDef->GetChildCount() == 2)
                                {
                                    const Verse::Vst::Identifier* ArgName = ArgDef->GetOperandLeft()->AsNullable<Verse::Vst::Identifier>();
                                    const Verse::Vst::Node* ArgValue = &*ArgDef->GetOperandRight();
                                    if (const Verse::Vst::Clause* ArgValueClause = ArgValue->AsNullable<Verse::Vst::Clause>();
                                        ArgValueClause && ArgValueClause->GetChildCount() == 1)
                                    {
                                        ArgValue = &*ArgValueClause->GetChildren()[0];
                                    }
                                    if (int32 UploadedAtFNVersion = 0;
                                        ArgName && ArgName->GetSourceText() == "UploadedAtFNVersion" && ArgValue->IsA<Verse::Vst::IntLiteral>()
                                        && ParseIntLiteral(ArgValue->As<Verse::Vst::IntLiteral>().GetStringValue(), UploadedAtFNVersion))
                                    {
                                        Step.BuildOptions.UploadedAtFNVersion.Emplace(UploadedAtFNVersion);
                                        continue;
                                    }
                                }
                                ReportErrorAndDetailCorrectUsage("Unknown `build_packages{...}` option; only "
                                                                 "`simulate_process_restart` and `UploadedAtFNVersion := <int>` are supported.",
                                                                 BuildContext,
                                                                 *Arg);
                                bParseError = true;
                                break;
                            }
                        }
                        if (bParseError)
                        {
                            break;
                        }

                        Steps.Add(MoveTemp(Step));
                        bSawBuild = true;
                        continue;
                    }

                    if (ValidateDefinition(*Child, "expected_rebuild_set"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_rebuild_set` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Macro> RhsMacro =
                            Child->As<Verse::Vst::Definition>().GetOperandRight().As<Verse::Vst::Macro>();
                        if (!RhsMacro || RhsMacro->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::ExpectRebuildSet;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*RhsMacro->GetChildren()[0],
                                                     "expected_rebuild_set",
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (ValidateDefinition(*Child, "expected_diagnostics"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_diagnostics` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Macro> RhsMacro =
                            Child->As<Verse::Vst::Definition>().GetOperandRight().As<Verse::Vst::Macro>();
                        if (!RhsMacro || RhsMacro->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::ExpectDiagnostics;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*RhsMacro->GetChildren()[0],
                                                     "expected_diagnostics",
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (ValidateDefinition(*Child, "expected_statistics"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_statistics` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Macro> RhsMacro =
                            Child->As<Verse::Vst::Definition>().GetOperandRight().As<Verse::Vst::Macro>();
                        if (!RhsMacro || RhsMacro->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::ExpectStatistics;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*RhsMacro->GetChildren()[0],
                                                     "expected_statistics",
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    const bool bExpectExternalWriteWeakMaps =
                        IsMacroIdentifier(*Child, "expected_persistent_external_write_weak_maps");
                    if (bExpectExternalWriteWeakMaps || IsMacroIdentifier(*Child, "expected_persistent_weak_maps"))
                    {
                        const char* const StatementName = bExpectExternalWriteWeakMaps
                                                              ? "expected_persistent_external_write_weak_maps"
                                                              : "expected_persistent_weak_maps";
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                CUTF8String("`%s` must follow a `build_packages{}`.", StatementName),
                                BuildContext,
                                *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::Macro& ExpectedWeakMapsMacro = Child->As<Verse::Vst::Macro>();
                        if (ExpectedWeakMapsMacro.GetChildCount() != 3 ||
                            ExpectedWeakMapsMacro.GetClause(0)->GetChildCount() < 1 ||
                            ExpectedWeakMapsMacro.GetClause(1)->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = bExpectExternalWriteWeakMaps
                                        ? FIncrementalStep::EKind::ExpectPersistentExternalWriteWeakMaps
                                        : FIncrementalStep::EKind::ExpectPersistentWeakMaps;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*ExpectedWeakMapsMacro.GetClause(0)->GetChildren()[0],
                                                     CUTF8String("%s target package list", StatementName).AsCString(),
                                                     BuildContext,
                                                     *Child,
                                                     Step.TargetPackages) ||
                            !ParseStringLiteralArray(*ExpectedWeakMapsMacro.GetClause(1)->GetChildren()[0],
                                                     StatementName,
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        if (Step.TargetPackages.IsEmpty())
                        {
                            ReportErrorAndDetailCorrectUsage(
                                CUTF8String("`%s` target must name at least one package.", StatementName),
                                BuildContext,
                                *Child);
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    const bool bRecordWeakMaps = IsMacroIdentifier(*Child, "record_persistent_weak_maps");
                    if (bRecordWeakMaps || IsMacroIdentifier(*Child, "expected_persistent_weak_maps_match_record"))
                    {
                        const char* const StatementName = bRecordWeakMaps
                                                              ? "record_persistent_weak_maps"
                                                              : "expected_persistent_weak_maps_match_record";
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                CUTF8String("`%s{}` must follow a `build_packages{}`.", StatementName),
                                BuildContext,
                                *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::Macro& RecordMacro = Child->As<Verse::Vst::Macro>();
                        if (RecordMacro.GetChildCount() != 2 || RecordMacro.GetClause(0)->GetChildCount() != 0)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                CUTF8String("`%s{}` takes no arguments.", StatementName), BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        if (!bRecordWeakMaps)
                        {
                            const int32 RecordIndex = Steps.FindLastByPredicate([](const FIncrementalStep& Earlier) {
                                return Earlier.Kind == FIncrementalStep::EKind::RecordPersistentWeakMaps;
                            });
                            if (RecordIndex == INDEX_NONE)
                            {
                                ReportErrorAndDetailCorrectUsage(
                                    "`expected_persistent_weak_maps_match_record{}` needs an earlier "
                                    "`record_persistent_weak_maps{}`.",
                                    BuildContext,
                                    *Child);
                                bParseError = true;
                                break;
                            }
                            const int32 BuildIndex = Steps.FindLastByPredicate([](const FIncrementalStep& Earlier) {
                                return Earlier.Kind == FIncrementalStep::EKind::Build;
                            });
                            if (BuildIndex < RecordIndex)
                            {
                                ReportErrorAndDetailCorrectUsage(
                                    "`expected_persistent_weak_maps_match_record{}` needs a `build_packages{}` after "
                                    "the last `record_persistent_weak_maps{}`.",
                                    BuildContext,
                                    *Child);
                                bParseError = true;
                                break;
                            }
                        }

                        FIncrementalStep Step;
                        Step.Kind = bRecordWeakMaps ? FIncrementalStep::EKind::RecordPersistentWeakMaps
                                                    : FIncrementalStep::EKind::ExpectPersistentWeakMapsMatchRecord;
                        Step.ErrorLocus = &*Child;
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "expected_used_assets"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_used_assets` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::Macro& ExpectedUsedAssetsMacro = Child->As<Verse::Vst::Macro>();
                        if (ExpectedUsedAssetsMacro.GetChildCount() != 3 ||
                            ExpectedUsedAssetsMacro.GetClause(0)->GetChildCount() < 1 ||
                            ExpectedUsedAssetsMacro.GetClause(1)->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::ExpectUsedAssets;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*ExpectedUsedAssetsMacro.GetClause(0)->GetChildren()[0],
                                                     "expected_used_assets target package list",
                                                     BuildContext,
                                                     *Child,
                                                     Step.TargetPackages) ||
                            !ParseStringLiteralArray(*ExpectedUsedAssetsMacro.GetClause(1)->GetChildren()[0],
                                                     "expected_used_assets",
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        if (Step.TargetPackages.IsEmpty())
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_used_assets` target must name at least one package.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "expected_localization_info") || IsMacroIdentifier(*Child, "expected_string_info"))
                    {
                        const bool bStringInfo = IsMacroIdentifier(*Child, "expected_string_info");
                        const char* StepName = bStringInfo ? "expected_string_info" : "expected_localization_info";
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                VerseLegacy::CUTF8String("`%s` must follow a `build_packages{}`.", StepName), BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::Macro& ExpectedMacro = Child->As<Verse::Vst::Macro>();
                        if (ExpectedMacro.GetChildCount() != 3 || ExpectedMacro.GetClause(0)->GetChildCount() < 1 ||
                            ExpectedMacro.GetClause(1)->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = bStringInfo ? FIncrementalStep::EKind::ExpectStringInfo
                                                : FIncrementalStep::EKind::ExpectLocalizationInfo;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(*ExpectedMacro.GetClause(0)->GetChildren()[0],
                                                     StepName,
                                                     BuildContext,
                                                     *Child,
                                                     Step.TargetPackages) ||
                            !ParseStringLiteralArray(*ExpectedMacro.GetClause(1)->GetChildren()[0],
                                                     StepName,
                                                     BuildContext,
                                                     *Child,
                                                     Step.ExpectedNames))
                        {
                            bParseError = true;
                            break;
                        }
                        if (Step.TargetPackages.IsEmpty())
                        {
                            ReportErrorAndDetailCorrectUsage(
                                VerseLegacy::CUTF8String("`%s` target must name at least one package.", StepName), BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (ValidateDefinition(*Child, "expected_path_handles"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`expected_path_handles` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Macro> RhsMacro =
                            Child->As<Verse::Vst::Definition>().GetOperandRight().As<Verse::Vst::Macro>();
                        if (!RhsMacro || RhsMacro->GetChildCount() < 1)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::ExpectPathHandles;
                        Step.ErrorLocus = &*Child;
                        if (!ParseStringLiteralArray(
                                *RhsMacro->GetChildren()[0], "expected_path_handles", BuildContext, *Child, Step.StringArgs))
                        {
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "assert_access_specifier"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`assert_access_specifier` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        // assert_access_specifier("/path", <level>, ?array{"/scope", ...})
                        const Verse::Vst::Macro& SpecifierMacro = Child->As<Verse::Vst::Macro>();
                        if (SpecifierMacro.GetChildCount() < 2)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgsClause = SpecifierMacro.GetClause(0);
                        if (ArgsClause->GetChildCount() < 2)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> PathLit =
                            ArgsClause->GetChildren()[0].As<Verse::Vst::StringLiteral>();
                        const Verse::Vst::Identifier* LevelId =
                            ArgsClause->GetChildren()[1]->AsNullable<Verse::Vst::Identifier>();
                        if (!PathLit || !LevelId)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        FIncrementalStep Step;
                        Step.Kind = FIncrementalStep::EKind::AssertAccessSpecifier;
                        Step.ErrorLocus = &*Child;
                        Step.Path0 = FULangConversionUtils::ULangStrToFString(PathLit->GetSourceText());
                        Step.Token = FULangConversionUtils::ULangStrToFString(LevelId->GetSourceText());
                        if (ArgsClause->GetChildCount() >= 3
                            && !ParseStringLiteralArray(*ArgsClause->GetChildren()[2],
                                                                 "assert_access_specifier scopes",
                                                                 BuildContext,
                                                                 *Child,
                                                                 Step.StringArgs))
                        {
                            bParseError = true;
                            break;
                        }
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "assert_package_private"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`assert_package_private` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        // assert_package_private("P0", "domain.scope.path", true|false)
                        const Verse::Vst::Macro& PackagePrivateMacro = Child->As<Verse::Vst::Macro>();
                        if (PackagePrivateMacro.GetChildCount() < 2 ||
                            PackagePrivateMacro.GetClause(0)->GetChildCount() != 3)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgsClause = PackagePrivateMacro.GetClause(0);
                        const Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> PackageLit =
                            ArgsClause->GetChildren()[0].As<Verse::Vst::StringLiteral>();
                        const Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> PathLit =
                            ArgsClause->GetChildren()[1].As<Verse::Vst::StringLiteral>();
                        const Verse::Vst::Identifier* ExpectedId =
                            ArgsClause->GetChildren()[2]->AsNullable<Verse::Vst::Identifier>();
                        FIncrementalStep Step;
                        if (!PackageLit || !PathLit || !ExpectedId ||
                            !ParseBoolLiteral(ExpectedId->GetSourceText(), Step.bExpected))
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        Step.Kind = FIncrementalStep::EKind::AssertPackagePrivate;
                        Step.ErrorLocus = &*Child;
                        Step.Token = FULangConversionUtils::ULangStrToFString(PackageLit->GetSourceText());
                        Step.Path0 = FULangConversionUtils::ULangStrToFString(PathLit->GetSourceText());
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    if (IsMacroIdentifier(*Child, "assert_cooked_epic_internal_scope"))
                    {
                        if (!bSawBuild)
                        {
                            ReportErrorAndDetailCorrectUsage(
                                "`assert_cooked_epic_internal_scope` must follow a `build_packages{}`.", BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        // assert_cooked_epic_internal_scope("/path", true|false)
                        const Verse::Vst::Macro& CookedScopeMacro = Child->As<Verse::Vst::Macro>();
                        if (CookedScopeMacro.GetChildCount() < 2 || CookedScopeMacro.GetClause(0)->GetChildCount() != 2)
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }
                        const Verse::Vst::TNodeRef<Verse::Vst::Clause>& ArgsClause = CookedScopeMacro.GetClause(0);
                        const Verse::Vst::TNodeRef<Verse::Vst::StringLiteral> PathLit =
                            ArgsClause->GetChildren()[0].As<Verse::Vst::StringLiteral>();
                        const Verse::Vst::Identifier* ExpectedId =
                            ArgsClause->GetChildren()[1]->AsNullable<Verse::Vst::Identifier>();
                        FIncrementalStep Step;
                        if (!PathLit || !ExpectedId || !ParseBoolLiteral(ExpectedId->GetSourceText(), Step.bExpected))
                        {
                            ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                            bParseError = true;
                            break;
                        }

                        Step.Kind = FIncrementalStep::EKind::AssertCookedEpicInternalScope;
                        Step.ErrorLocus = &*Child;
                        Step.Path0 = FULangConversionUtils::ULangStrToFString(PathLit->GetSourceText());
                        Steps.Add(MoveTemp(Step));
                        continue;
                    }

                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, *Child);
                    bParseError = true;
                    break;
                }

                if (bParseError)
                {
                    return;
                }
                if (!bSawBuild)
                {
                    ReportErrorAndDetailCorrectUsage(
                        "`incremental_compilation` needs at least one `build_packages{}`.", BuildContext, MacroNode);
                    return;
                }
                if (!PendingVPackages.IsEmpty() || !PendingTestPackages.IsEmpty())
                {
                    ReportErrorAndDetailCorrectUsage("`vpackage(...)` or `test_package(...)` declared after the last "
                                                     "`build_packages{}` is never built; add a trailing "
                                                     "`build_packages{}`.",
                                                     BuildContext,
                                                     MacroNode);
                    return;
                }

#if WITH_VERSE_BPVM
                FIncrementalScope Scope(
                    ISolarisModule::Get().MakeDevEnvironment(GetDefaultIdeConfig(ESolIdeFlags::WithAssetUsage)));

                // Release the scope's packages when it ends. A later scope can reuse their names, and a package it
                // leaves out would otherwise stay compiled and registered, referring to the packages it rebuilds.
                ON_SCOPE_EXIT
                {
                    ::TArray<FName> PackageNames;
                    for (const FVersePackageContainer& Pkg : Scope.CumulativePackages)
                    {
                        PackageNames.Emplace(Pkg.Name);
                    }
                    ISolarisModule::Get().GetRuntime()->ReleasePackage(PackageNames);
                };

                for (FIncrementalStep& Step : Steps)
                {
                    bool bAbortScope = false;
                    switch (Step.Kind)
                    {
                    case FIncrementalStep::EKind::Build:
                        // test_packages are first-class packages: overlay them so this phase compiles them too.
                        for (FPendingTestPackage& TestPkg : Step.TestPackages)
                        {
                            OverlayTestPackage(Scope, MoveTemp(TestPkg));
                        }
                        // A build failure means there is nothing coherent to assert against, so abort
                        bAbortScope =
                            !AdvanceIncrementalPhase(Scope, Step.VPackages, Step.BuildOptions, BuildContext, MacroNode);
                        if (!bAbortScope)
                        {
                            // Run the registered test_packages' <test*> entrypoints, unless nothing was rebuilt
                            // (an empty rebuild set means no behaviour could have changed since the last run).
                            bool bAnyRecompiled = false;
                            for (const ::TPair<FName, ISolarisModule::EPackageIncrementalOutcome>& Outcome :
                                 Scope.LastOutcomes)
                            {
                                if (Outcome.Value == ISolarisModule::EPackageIncrementalOutcome::WillBeCompiled)
                                {
                                    bAnyRecompiled = true;
                                    break;
                                }
                            }
                            if (bAnyRecompiled)
                            {
                                // The nested build must leave the enclosing test-script build's block in place.
                                if (!verse::IsExecutionBlocked())
                                {
                                    ++GState.NumErrors;
                                    BuildContext._Diagnostics->AppendGlitch(
                                        SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                                      VerseLegacy::CUTF8String("`incremental_compilation` build %d left Verse "
                                                                         "execution unblocked.",
                                                                         Scope.BuildCount)),
                                        SGlitchLocus(Step.ErrorLocus));
                                }
                                RunTestPackages(Scope, BuildContext, *Step.ErrorLocus);
                            }
                        }
                        break;
                    case FIncrementalStep::EKind::ExpectRebuildSet:
                        CheckExpectedRebuildSet(Scope, Step.ExpectedNames, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectUsedAssets:
                        CheckExpectedUsedAssets(
                            Scope, Step.TargetPackages, Step.ExpectedNames, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectLocalizationInfo:
                    case FIncrementalStep::EKind::ExpectStringInfo:
                        CheckExpectedLocalizationInfo(Scope,
                                                      Step.TargetPackages,
                                                      Step.ExpectedNames,
                                                      Step.Kind == FIncrementalStep::EKind::ExpectStringInfo,
                                                      BuildContext,
                                                      *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectDiagnostics:
                        CheckExpectedDiagnostics(Scope, Step.ExpectedNames, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectStatistics:
                        CheckExpectedStatistics(Scope, Step.ExpectedNames, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectPersistentWeakMaps:
                    case FIncrementalStep::EKind::ExpectPersistentExternalWriteWeakMaps:
                        CheckExpectedPersistentWeakMaps(
                            Scope,
                            Step.TargetPackages,
                            Step.ExpectedNames,
                            Step.Kind == FIncrementalStep::EKind::ExpectPersistentExternalWriteWeakMaps,
                            BuildContext,
                            *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::RecordPersistentWeakMaps:
                        RecordPersistentWeakMaps(Scope, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectPersistentWeakMapsMatchRecord:
                        CheckPersistentWeakMapsMatchRecord(Scope, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::ExpectPathHandles:
                        CheckExpectedPathHandles(Step.StringArgs, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::AssertAccessSpecifier:
                        CheckAccessSpecifier(Step.Path0, Step.Token, Step.StringArgs, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::AssertPackagePrivate:
                        CheckPackagePrivate(
                            Scope, Step.Token, Step.Path0, Step.bExpected, BuildContext, *Step.ErrorLocus);
                        break;
                    case FIncrementalStep::EKind::AssertCookedEpicInternalScope:
                        CheckCookedEpicInternalScope(Step.Path0, Step.bExpected, BuildContext, *Step.ErrorLocus);
                        break;
                    }
                    if (bAbortScope)
                    {
                        break;
                    }
                }
                if (GOptions->bUseAllHostPackages)
                {
                    ReleaseIncrementalScopePackages(Scope);
                }
#else  // !WITH_VERSE_BPVM
                TraceLog("TRACE: %s: `incremental_compilation` skipped on this build "
                         "(requires WITH_VERSE_BPVM).",
                         GState.CurrentSourceFilePath.AsCString());
#endif // WITH_VERSE_BPVM
            }
            else if (MacroName == "assert_fingerprint_determinism")
            {
                const char* UsageMessage = "Invalid usage. Correct usage: `assert_fingerprint_determinism { "
                                           "vpackage(P0, /A): snippet: ... iterations := N }`. The vpackage is "
                                           "compiled N times in isolated builds, and the PublicDigest text is "
                                           "asserted byte-stable across all iterations.";
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumAssertFingerprintDeterminismCommands;

                if (MacroNode.GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                const Verse::Vst::TNodeRef<Verse::Vst::Clause>& BodyClause = MacroNode.GetClause(0);
                if (BodyClause->GetChildCount() != 2)
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                const VerseLegacy::TArray<Verse::Vst::TNodeRef<Verse::Vst::Node>>& BodyChildren = BodyClause->GetChildren();
                const Verse::Vst::TNodeRef<Verse::Vst::Node>& VPackageNode = BodyChildren[0];
                const Verse::Vst::TNodeRef<Verse::Vst::Node>& IterationsNode = BodyChildren[1];

                if (!IsMacroIdentifier(*VPackageNode, "vpackage"))
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }
                if (!ValidateDefinition(*IterationsNode, "iterations"))
                {
                    ReportErrorAndDetailCorrectUsage(UsageMessage, BuildContext, MacroNode);
                    return;
                }

                // Parse iterations count from the RHS IntLiteral. The Verse parser may wrap simple Definition RHS
                // values inside a Clause (or similar single-child wrapper) when emitted from a macro body, so
                // walk through single-child nodes until we find the literal (or hit a fork / leaf that isn't one).
                int32 Iterations = 0;
                {
                    Verse::Vst::TNodeRef<Verse::Vst::Node> RhsRef =
                        IterationsNode->As<Verse::Vst::Definition>().GetOperandRight();
                    const Verse::Vst::IntLiteral* IntLit = RhsRef->AsNullable<Verse::Vst::IntLiteral>();

                    // Unwrap single-child wrapper nodes emitted around the literal.
                    Verse::Vst::Node* Cursor = &*RhsRef;
                    while (!IntLit && Cursor && Cursor->GetChildCount() == 1)
                    {
                        Cursor = &*Cursor->GetChildren()[0];
                        IntLit = Cursor->AsNullable<Verse::Vst::IntLiteral>();
                    }
                    if (!IntLit)
                    {
                        ReportErrorAndDetailCorrectUsage(
                            "`iterations` must be a positive integer literal.", BuildContext, *IterationsNode);
                        return;
                    }
                    Iterations = FCString::Atoi(*FULangConversionUtils::ULangStrToFString(IntLit->GetSourceText()));
                }
                if (Iterations < 2)
                {
                    ReportErrorAndDetailCorrectUsage("`iterations` must be at least 2 - determinism is defined as "
                                                     "byte-equality of digests across multiple builds.",
                                                     BuildContext,
                                                     *IterationsNode);
                    return;
                }

#if WITH_VERSE_BPVM
                // Convert the vpackage VST into the runtime FVerseProjectContainer
                // shape that CreateProjectSource expects.
                FVerseProjectContainer ProjectContainer;
                FName PackageNameUE;
                FString PackageNameStr;
                {
                    VerseLegacy::SBuildContext TempContext = {};
                    Verse::Vst::TNodeRef<Verse::Vst::Project> VstProject =
                        Verse::Vst::TNodeRef<Verse::Vst::Project>::New("AssertFingerprintDeterminismProject");
                    ProcessPackageMacro(VPackageNode->As<Macro>(), *VstProject, TempContext);

                    for (Verse::Vst::TNodeRef<Verse::Vst::Node> ProjectChild : VstProject->GetChildren())
                    {
                        FVersePackageContainer PkgContainer =
                            MakeVersePackageContainer(*ProjectChild.As<Verse::Vst::Package>());
                        if (PackageNameStr.IsEmpty())
                        {
                            PackageNameStr = PkgContainer.Name;
                            PackageNameUE = FName(*PackageNameStr);
                        }
                        ProjectContainer.Packages.Add(MoveTemp(PkgContainer));
                    }
                }
                if (ProjectContainer.Packages.Num() == 0 || PackageNameUE.IsNone())
                {
                    ReportErrorAndDetailCorrectUsage("`assert_fingerprint_determinism` requires the vpackage to "
                                                     "produce at least one package with a non-empty name.",
                                                     BuildContext,
                                                     MacroNode);
                    return;
                }

                ISolarisModule& SolarisModule = ISolarisModule::Get();
                TSharedRef<ISolarisRuntime> SolarisRuntime = SolarisModule.GetRuntime();

                // Do the actual compilation work
                // Each iteration creates a project and builds it. The Compiled Package Registry will begin capturing
                // fingerprints for the compiled packages. We can then inspect the digests for each package to determine
                // if the API has changed for the packages allowing us to confirm if a change should rebuild a single
                // package (e.g. function body change) or recompile referers (e.g. API change)
                ::TArray<::TArray<uint8>> DigestPerIteration;
                DigestPerIteration.Reserve(Iterations);
                bool bDeterminismRunError = false;

                for (int32 Iter = 0; Iter < Iterations; ++Iter)
                {
                    TSharedRef<ISolarisIde> SolarisIde =
                        SolarisModule.MakeDevEnvironment(GetDefaultIdeConfig(ESolIdeFlags::WithAssetUsage));
                    TSharedRef<ISolIdeSourceProject> NewSourceProject =
                        *CreateSourceProject(TEXT("AssertFingerprintDeterminismProject"),
                                             ISolarisModule::EBuildMode::Incremental,
                                             &ProjectContainer);
                    SolarisIde->SetSourceProject(NewSourceProject);

                    FSolIdeBuildSettings Settings;
                    Settings.bQualifyIdentifiers = GState.bQualifyIdentifiers;
                    Settings.bPrintQualifiedCode = GState.bPrintQualifiedCode;
                    Settings.bVerbose = GState.bVerbose;
                    Settings.LinkSettings = SBuildParams::ELinkParam::RequireComplete;
                    Settings.MaxNumPersistentVars = GState.MaxNumPersistentVars;
                    Settings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
                    Settings.Dialect = GState.Dialect;
                    const VerseLegacy::SBuildParams BuildParams{._Dialect = Settings.Dialect,
                                                          ._bGenerateDigests = true,
                                                          ._bGenerateCode = true,
                                                          ._bGenerateAutoRTFMBytecode =
                                                              Settings.bGenerateAutoRTFMBytecode};

                    if (!SolarisIde->BuildAll(Settings, MakeDefaultLoggingIdeDiagnostics()))
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                          VerseLegacy::CUTF8String("`assert_fingerprint_determinism` "
                                                             "iteration %d BuildAll failed.",
                                                             Iter + 1)),
                            SGlitchLocus(&MacroNode));
                        bDeterminismRunError = true;
                        break;
                    }

                    ::TOptional<FVersionedDigestCode> DigestCode =
                        SolarisRuntime->GetDigestCodeForPackage(PackageNameUE);
                    if (!DigestCode)
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                          VerseLegacy::CUTF8String("`assert_fingerprint_determinism` "
                                                             "iteration %d produced no PublicDigest.",
                                                             Iter + 1)),
                            SGlitchLocus(&MacroNode));
                        bDeterminismRunError = true;
                        break;
                    }
                    DigestPerIteration.Add(MoveTemp(DigestCode.GetValue().Code));
                }

                if (bDeterminismRunError)
                {
                    return;
                }

                // Pairwise compare digests against the first iteration digests
                for (int32 Iter = 1; Iter < DigestPerIteration.Num(); ++Iter)
                {
                    if (DigestPerIteration[0] != DigestPerIteration[Iter])
                    {
                        ++GState.NumErrors;
                        BuildContext._Diagnostics->AppendGlitch(
                            SGlitchResult(EDiagnostic::ErrToolchain_Injection,
                                          VerseLegacy::CUTF8String("`assert_fingerprint_determinism` failed: "
                                                             "iteration 0's PublicDigest (%d bytes) "
                                                             "differs from iteration %d's (%d bytes). "
                                                             "Stage 2's public-interface fingerprint "
                                                             "depends on byte-stable digests; a "
                                                             "non-deterministic emitter silently "
                                                             "over-invalidates dependents.",
                                                             DigestPerIteration[0].Num(),
                                                             Iter + 1,
                                                             DigestPerIteration[Iter].Num())),
                            SGlitchLocus(&MacroNode));
                        break;
                    }
                }
#else  // !WITH_VERSE_BPVM
                TraceLog("TRACE: %s: `assert_fingerprint_determinism` skipped on this "
                         "build (requires WITH_VERSE_BPVM).",
                         GState.CurrentSourceFilePath.AsCString());
#endif // WITH_VERSE_BPVM
            }
#else
            else if (MacroName == "assert_digest_generated" ||
                     MacroName == "assert_used_assets" ||
                     MacroName == "assert_persistence_snapshot" ||
                     MacroName == "assert_exported_metadata" ||
                     MacroName == "incremental_compilation" ||
                     MacroName == "assert_fingerprint_determinism")
            {
                TopLevelNode->RemoveFromParent(TopLevelChildIndex--);
                ++GState.NumNotRunCommands;
            }
#endif // VERSE_TEST_SCRIPT_RUNTIME
        }
    }
}

void CTestScriptVstFilter::Filter(Verse::Vst::TNodeRef<Verse::Vst::Snippet>& VstSnippet,
                                  const SBuildContext& BuildContext)
{
    using Verse::SLocus;
    using namespace Verse::Vst;

    // Don't apply the filter to non-.versetest files.
    if (!VstSnippet->_Path.ToStringView().EndsWith(".versetest"))
    {
        return;
    }

    // Add the __TestScript class as a top-level child of the snippet.
    const SLocus TestScriptWhence(0, 0, 0, 1);
    TNodeRef<Clause> TestScriptModuleBody =
        TNodeRef<Clause>::New(TestScriptWhence, Clause::EForm::HasSemicolonOrNewline);
    TNodeRef<Macro> TestScriptModule = TNodeRef<Macro>::New(
        TestScriptWhence, TNodeRef<Identifier>::New("module", TestScriptWhence), ClauseArray{TestScriptModuleBody});
    TNodeRef<Definition> TestScriptModuleDef = TNodeRef<Definition>::New(
        TestScriptWhence, TNodeRef<Identifier>::New("__TestScript", TestScriptWhence), TestScriptModule);

    // We will not do the asserts at the same time as auto qualifying the identifiers.
    if (!BuildContext._Params._bQualifyIdentifiers)
    {
        VstSnippet->AppendChild(TestScriptModuleDef);
    }

    // Find the Solaris package by crawling the VST
    bool bRestoreFloatingVSTPackages = false;
    Project* SnippetProject = const_cast<Project*>(VstSnippet->GetParentOfType<Project>());

    if (!GState.FloatingVSTPackages.Num())
    {
        const Package* SnippetPackage = VstSnippet->GetParentOfType<Package>();
        if (SnippetProject && SnippetPackage)
        {
            TArray<TNodeRef<Node>> FloatingVSTPackages =
                SnippetProject->GetChildren().FilterByPredicate([&](const TNodeRef<Node>& Child) {
                    return Child->GetElementType() == NodeType::Package && Child.Get() != SnippetPackage;
                });
            // Remove the floating packages from the project and reverse their order for easy use with PrependChildren.
            for (int32_t Index = FloatingVSTPackages.Num() - 1; Index >= 0; --Index)
            {
                TNodeRef<Node>& FloatingPackage = FloatingVSTPackages[Index];
                FloatingPackage->RemoveFromParent();
                GState.FloatingVSTPackages.Add(Move(FloatingPackage));
            }
            bRestoreFloatingVSTPackages = true;
        }
    }

    // Find top-level test script commands.
    const CUTF8String* SourceText = GState.PathToSource.Find(GState.CurrentSourceFilePath);
    for (int32_t TopLevelChildIndex = 0; TopLevelChildIndex < VstSnippet->GetChildCount(); ++TopLevelChildIndex)
    {
        TNodeRef<Node> TopLevelNode = VstSnippet->GetChildren()[TopLevelChildIndex];
        if (TopLevelNode->IsA<Macro>())
        {
            // NOTE: (yiliang.siew) Top level default feature state.
            const FScopedTestFeatures Features;
            Macro& MacroNode = TopLevelNode->As<Macro>();
            ProcessAssertMacro(MacroNode,
                               TopLevelNode,
                               TopLevelChildIndex,
                               SourceText,
                               TestScriptModuleBody,
                               /*bIsTopLevel=*/true,
                               BuildContext,
                               Features);
        }
    }

    // Also look for module definitions and extract those
    const int32 ScriptPackagesStart = SnippetProject ? SnippetProject->GetChildCount() : 0;
    ProcessTopLevelModules(*VstSnippet, BuildContext);
    if (SnippetProject)
    {
        for (int32 Index = ScriptPackagesStart; Index < SnippetProject->GetChildCount(); ++Index)
        {
            if (const TNodeRef<Node>& Child = SnippetProject->GetChildren()[Index]; Child->IsA<Package>())
            {
                GState.ScriptPackageNames.AddUnique(FULangConversionUtils::ULangStrToFName(Child->As<Package>()._Name));
            }
        }
    }
    if (_bPrintVst)
    {
        AlwaysLog("%s", Verse::PrettyPrintVst(VstSnippet).AsCString());
    }

    if (bRestoreFloatingVSTPackages)
    {
        // "Return" the built-in package back to its owner.
        SnippetProject->PrependChildren(GState.FloatingVSTPackages);
        GState.FloatingVSTPackages.Reset();
    }
}

AUTORTFM_DISABLE void RecursiveValidateLocus(Verse::Vst::Node& Node, const SBuildContext& BuildContext)
{
    // Does this node have a locus at all?
    bool bIsNodeLocusValid = Node.Whence().IsValid();
    if (!bIsNodeLocusValid)
    {
        // Try to find a parent that has a locus
        const Verse::Vst::Node* ParentWithLocus = nullptr;
        for (ParentWithLocus = Node.GetParent(); ParentWithLocus; ParentWithLocus = ParentWithLocus->GetParent())
        {
            if (!ParentWithLocus->Whence().IsEmpty() && !ParentWithLocus->Whence().IsInvalid())
            {
                break;
            }
        }

        // Report the bad locus
        BuildContext._Diagnostics->AppendGlitch(
            SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                          "Found VST node with invalid locus in this approximate vicinity."),
            SGlitchLocus(ParentWithLocus ? ParentWithLocus : &Node));
    }

    // Validate children
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Child : Node.GetChildren())
    {
        bool bIsChildLocusValid = Child->Whence().IsValid();
        if (bIsChildLocusValid)
        {
            // Validate parent pointer
            if (Child->GetParent() != &Node)
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  "VST node's parent pointer does not point to parent."),
                    SGlitchLocus(Child));
            }

            // Check for proper parent relationship
            if (bIsNodeLocusValid && !Child->Whence().IsContainedIn(Node.Whence()))
            {
                BuildContext._Diagnostics->AppendGlitch(
                    SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                  "VST node's locus not fully contained in parent's locus."),
                    SGlitchLocus(Child));
            }

            // Check for proper sibling relationship
            for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Sibling : Node.GetChildren())
            {
                // Only test left siblings of this child to avoid duplicate testing
                if (Sibling == Child)
                {
                    break;
                }

                // Overlap?
                bool bIsSiblingLocusValid = Sibling->Whence().IsValid();
                if (bIsSiblingLocusValid && Child->Whence().Overlaps(Sibling->Whence()))
                {
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal, "VST node's locus overlaps locus of sibling."),
                        SGlitchLocus(&Node));
                }
            }
        }

        // And recurse into this child
        RecursiveValidateLocus(*Child, BuildContext);
    }
}

void CValidateLociVstFilter::Filter(Verse::Vst::TNodeRef<Verse::Vst::Snippet>& VstSnippet,
                                    const SBuildContext& BuildContext)
{
    for (const Verse::Vst::TNodeRef<Verse::Vst::Node>& Node : VstSnippet->GetChildren())
    {
        RecursiveValidateLocus(*Node, BuildContext);
    }
}

void CValidateExpressionTypesFilter::FilterAst(const TSRef<CSemanticProgram>& Program,
                                               const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject,
                                               const SBuildContext& BuildContext,
                                               const SProgramContext& ProgramContext)
{
    Program->_AstProject->VisitChildrenLambda(
        [&Program, &BuildContext](SAstVisitor& RecurseVisitor, CAstNode& AstNode) {
            if (const CExpressionBase* Expression = AstNode.AsExpression())
            {
                const CTypeBase* ResultType = Expression->GetResultType(*Program);
                if (!ResultType)
                {
                    GState.NumAstNodesWithoutType += 1;
                    BuildContext._Diagnostics->AppendGlitch(
                        SGlitchResult(EDiagnostic::ErrSemantic_Internal,
                                      CUTF8String("Found '%s' AST node with GetResultType()==nullptr",
                                                  Expression->GetErrorDesc().AsCString())),
                        SGlitchLocus(Expression));
                }
            }

            AstNode.VisitChildren(RecurseVisitor);
        });
}

void CPrintAstFilter::FilterAst(const TSRef<CSemanticProgram>& Program,
                                const Verse::Vst::TNodeRef<Verse::Vst::Project>& VstProject,
                                const SBuildContext& BuildContext,
                                const SProgramContext& ProgramContext)
{
    if (_bPrintAst)
    {
        AlwaysLog("%s", PrintAst(*Program, *Program->_AstProject).AsCString());
    }
}

void CPrintIrFilter::FilterIr(const TSRef<CSemanticProgram>& Program,
                              const SBuildContext& BuildContext,
                              const SProgramContext& ProgramContext)
{
    if (_bPrintIr)
    {
        AlwaysLog("%s", PrintAst(*Program, *Program->GetIrProject()).AsCString());
    }
}

#if VERSE_TEST_SCRIPT_RUNTIME
static bool IsTestDisabled(const CUTF8StringView& SourceFilePath)
{
    bool bRet = false;

    if (AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled())
    {
        // #jira SOL-6693 - these all fail with what I suspect is actual test case issues not respecting
        // the aborting nested transactions.
        if (AutoRTFM::ForTheRuntime::ShouldRetryNestedTransactionsToo())
        {
            bRet |= SourceFilePath.EndsWith(
                "SOL-4389-VerseTypeInitializationDoesNotProperlyHandleInitializationOverrides.versetest");
            bRet |= SourceFilePath.EndsWith("ClassBlockClause.versetest");
            bRet |= SourceFilePath.EndsWith("Effects.versetest");
            bRet |= SourceFilePath.EndsWith("defer.versetest");
        }

#if WITH_VERSE_BPVM
        // nb: this test invokes "client-only" logic in predicts-core that asserts that autortfm is
        //     disabled. this will change once autortfm support happens on clients.
        bRet |= SourceFilePath.EndsWith("PredictsNetRelevancy.versetest");
        bRet |= SourceFilePath.EndsWith("PredictsMultiplayer.versetest");
        bRet |= SourceFilePath.EndsWith("PredictsClientCircuitBreaker.versetest");
        bRet |= SourceFilePath.EndsWith("PredictsClientLoad.versetest");
        bRet |= SourceFilePath.EndsWith("PredictsIrisHandleChurn.versetest");
        bRet |= SourceFilePath.EndsWith("PredictsObjectLifetime.versetest");
#endif
    }

#if !WITH_VERSE_BPVM
    {
        const bool bIsPredictsTest = SourceFilePath.Contains("/Predicts") && SourceFilePath.EndsWith(".versetest");
        // nb: vvm predicts tests can only run in FrankenServer mode
#if WITH_ENGINE
        bRet |= bIsPredictsTest;
#else
        bRet |= bIsPredictsTest && !Verse::Predicts::Testing::IsFrankenServer();
#endif
    }
#endif

#if !WITH_TEXT_ARCHIVE_SUPPORT
    // These use serialization_mode.Text.
    bRet |= SourceFilePath.Contains("/Serialization/") && SourceFilePath.EndsWith(".versetest");
    bRet |= SourceFilePath.EndsWith("FORT-779858-CrashDeltaSerializingAgainstUninitializedDynamicallyTypedValue.versetest");
#endif

    if (!FPlatformProperties::HasEditorOnlyData())
    {
        // These query the compiled package registry for module-scoped instances and editable classes, which it only
        // tracks with editor-only data.
        bRet |= SourceFilePath.EndsWith("ModuleScopedInstances.versetest");
        bRet |= SourceFilePath.EndsWith("EditableClasses.versetest");
    }

    // Allocates 4 GiB.
    bRet |= SourceFilePath.EndsWith("FORT-555213-DontSignedInt32OverflowInArrayBytes.versetest") && (!GOptions->bSupportsLargeAllocations || FPlatformMemory::GetConstants().TotalPhysical < (uint64(8) << 30));

    return bRet;
}

void ProcessAssertOptions(const TArray<VerseLegacy::CUTF8String>& AssertOptions, const bool bState)
{
    for (const VerseLegacy::CUTF8String& AssertOption : AssertOptions)
    {
        for (const SAssertOption& Option : GAssertOptions)
        {
            if (AssertOption == VerseLegacy::CUTF8StringView(Option.Name))
            {
                Option.Apply(bState);
                break;
            }
        }
    }
}

// Executes a single evaluation assert against the currently loaded Verse runtime and reports pass/fail
// through GState. Returns false if the assert's container class couldn't be found (BPVM builds only).
AUTORTFM_DISABLE bool ExecuteAssertMethod(const SAssert& Assert, const CUTF8String& SourceFilePath)
{
    // We don't have an actual UWorld to use as the outer for our FContentScope, so we
    // synthesize an empty placeholder object.
    static UPlaceholderObjectForContentScope* PlaceholderObject = UPlaceholderObjectForContentScope::MakeRooted();

    {
        TGuardValue<VerseLegacy::TOptional<SAssert>> CurrentAssert(GState.CurrentAssert, Assert);

        const CUTF8String DecoratedString("(%s/%s:)%s",
                                          *GState.CurrentAssert->PackageVersePath,
                                          *GState.CurrentAssert->ModuleName,
                                          *GState.CurrentAssert->AssertFunctionName);

#if WITH_VERSE_BPVM
        const FString TestScriptPackagePath =
            FString(Verse::Names::GetUPackagePathForContent<UTF8CHAR>(*GState.CurrentAssert->PackageName));
        const FString TestScriptClassAssetPath =
            FString::Printf(TEXT("%s.%hs"), *TestScriptPackagePath, *GState.CurrentAssert->ModuleName);
        FName UEFName = Verse::Names::VerseFuncToUEFName(DecoratedString);

        // Find the assert container class generated by the Vst filter.  Note that no UClass is
        // generated if the corresponding Verse module is empty.
        UClass* TestScriptClass = FindObject<UClass>(nullptr, *TestScriptClassAssetPath);
        if (!TestScriptClass)
        {
            return false;
        }
        ULANG_ASSERTF(TestScriptClass->GetDefaultObject(false),
                      "`assert` container class doesn't have a class default object");
#else
        const CUTF8String ModuleVersePath(
            "%s/%s", *GState.CurrentAssert->PackageVersePath, *GState.CurrentAssert->ModuleName);
#endif

        Verse::SLocus AssertLocus = GState.CurrentAssert->_Locus;
        TraceLog("TRACE: %s(%d,%d, %d,%d): Executing %s",
                 SourceFilePath.AsCString(),
                 AssertLocus.BeginRow() + 1,
                 AssertLocus.BeginColumn() + 1,
                 AssertLocus.EndRow() + 1,
                 AssertLocus.EndColumn() + 1,
                 DecoratedString.AsCString());

        // `assert_bytecode` compiles its block into a function and verifies the disassembled bytecode against
        // the `# CHECK:` directives embedded in the block. If the bytecode matches, the block is then *also*
        // executed and checked exactly like a plain `assert` (so it must succeed at runtime).
        if (Assert._AssertType == EAssertType::AssertBytecode)
        {
#if WITH_VERSE_BPVM
            // Bytecode disassembly comparison is only meaningful on the Verse VM; skip these under the BPVM.
            return true;
#else
            ++GState.NumAssertBytecodeCommands;

            verse::FExecutionContext BytecodeExecContext = verse::FExecutionContext::GetActiveContext();
            FVerseFunction BytecodeDefinition(BytecodeExecContext,
                                              *GState.CurrentAssert->PackageName,
                                              FULangConversionUtils::ULangStrToFUtf8StringView(ModuleVersePath),
                                              FULangConversionUtils::ULangStrToFUtf8StringView(DecoratedString));
            TVerseFunction<EVerseTrue(FDecidesContext)> BytecodeFunction(BytecodeDefinition);

            const FString DisassemblyText =
                Verse::PrintProcedure(BytecodeExecContext.GetContext(),
                                      BytecodeFunction.ResolveFunction(BytecodeExecContext.GetContext())->Procedure.Get().StaticCast<Verse::VProcedure>());

            CUTF8String CheckError;
            if (!RunBytecodeChecks(DisassemblyText, Assert.BytecodeChecks, CheckError))
            {
                // Bytecode didn't match the CHECKs; report it and don't bother executing the block.
                ReportError(AssertLocus, CheckError.AsCString());
                ++GState.NumErrors;
                return true;
            }
            // Bytecode matched - fall through to execute and result-check the block like a plain `assert`.
#endif // WITH_VERSE_BPVM
        }

        // Suppress messages from stdout when executing assert_runtime_error.
        bool bSuppressVerseErrorLogs = Assert._AssertType == EAssertType::AssertRuntimeError ||
                                       Assert._AssertType == EAssertType::AssertSuccessOrRuntimeError;

        if (bSuppressVerseErrorLogs)
        {
            FVerseErrorLogs::Suppress();
        }

        ULANG_ASSERTF(::Verse::Stm::IsStmEmpty(),
                      "Software Transactional Memory is out of sync before: %s",
                      SourceFilePath.AsCString());

        ProcessAssertOptions(Assert._AssertOptions, true);

        verse::FExecutionContext ExecContext = verse::FExecutionContext::GetActiveContext();

        TIfNoRuntimeError<::TOptional<EVerseTrue>> WrappedResult;
        GState.LastRuntimeError.Reset();
        TSharedRef<verse::FContentScope> ContentScope = verse::MakeContentScope(PlaceholderObject);

        auto&& MaybeRunGCBefore = [](TVerseCall<void>& WeakCall, SState& State) {
            TStrongVerseCall<void> Call{WeakCall};

            switch (State.NextTickGC)
            {
                using enum SState::ENextTickGC;
            case None:
                break;
            case Incremental:
                unimplemented();
                break;
            case Full:
                CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, true);
                break;
            }
            State.NextTickGC = SState::ENextTickGC::None;
        };

#if WITH_VERSE_BPVM

        UFunction* AssertUnrealFunction = TestScriptClass->GetDefaultObject(false)->FindFunction(UEFName);
        ULANG_ASSERTF(AssertUnrealFunction, "Couldn't find assert function");
        TVerseFunction<::TOptional<EVerseTrue>()> AssertFunction(TestScriptClass->GetDefaultObject(false), UEFName);

        // Reset the script runaway execution counters.
        GInitRunaway();

        // Run a GC mark phase before each assert, but don't purge the unreachable objects immediately.
        // This gives a chance to detect cases where the assert execution makes something reachable
        // and then the incremental purge happening immediately afterwards triggers the issue.
        TraceLog("TRACE: Calling CollectGarbage with incremental purge.");
        CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS, false);

        // Invoke the assert-function.
        {
            AutoRTFM::ETransactionResult TransactResult = AutoRTFM::ETransactionResult::Committed;
            {
                verse::FContentScopeGuard ContentScopeGuard(ContentScope);
                TransactResult = AutoRTFM::Transact([&WrappedResult, &AssertFunction, ExecContext] {
                    // Reset before each call to the assert function. We do this in the transaction so
                    // that if we need to retry the transaction, the state will be reset on the retry!
                    verse::CoroUtils::Reset();
                    verse::ProfUtils::Reset();

                    WrappedResult = AssertFunction(ExecContext, nullptr);
                });
            }

            // Continue processing until `TickQueue` is fully drained,
            // stopping early if we hit a runtime error.
            for (;;)
            {
                // If the transaction succeeded but the content scope was terminated...
                if (TransactResult == AutoRTFM::ETransactionResult::Committed && ContentScope->WasTerminated())
                {
                    // ... this indicates an internal Verse runtime error.
                    // Manually reset the result and stop processing.
                    WrappedResult = TIfNoRuntimeError<::TOptional<EVerseTrue>>{};
                    GState.TickQueue.Empty();
                    break;
                }

                TVerseCall<void> Call;
                if (!GState.TickQueue.Dequeue(Call))
                {
                    // We've fully drained the queue and can stop processing.
                    break;
                }

                MaybeRunGCBefore(Call, GState);

                // Continue execution.
                TransactResult = AutoRTFM::Transact([&WrappedResult, &Call, ExecContext] { Call.Return(ExecContext); });
                if (AutoRTFM::HasAborted(TransactResult))
                {
                    // Manually reset the result and stop processing.
                    WrappedResult = TIfNoRuntimeError<::TOptional<EVerseTrue>>{};
                    GState.TickQueue.Empty();
                    break;
                }
            }

            switch (TransactResult)
            {
            case AutoRTFM::ETransactionResult::AbortedByRequest:
            case AutoRTFM::ETransactionResult::AbortedByLanguage:
            default:
                // The outer WrappedResult needs to be set (otherwise it signals runtime error).
                // The inner TOptional needs to be unset to indicate failure.
                WrappedResult = ::TOptional<EVerseTrue>{};
                break;
            case AutoRTFM::ETransactionResult::Committed:
            case AutoRTFM::ETransactionResult::AbortedByCascadingAbort:
                break;
            }
        }

#else // !WITH_VERSE_BPVM

        FVerseFunction AssertDefinition(ExecContext,
                                        *GState.CurrentAssert->PackageName,
                                        FULangConversionUtils::ULangStrToFUtf8StringView(ModuleVersePath),
                                        FULangConversionUtils::ULangStrToFUtf8StringView(DecoratedString));

        TVerseFunction<EVerseTrue(FDecidesContext)> AssertFunction(AssertDefinition);

        bool bTriggeredFallback = false;
        const bool bWasAutoRTFMEnabled = AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled();
        {
            verse::FContentScopeGuard ContentScopeGuard(ContentScope);
            FDecidesContext::Transact([&](FDecidesContext Context) -> ::TOptional<EVerseTrue> {
                // Reset before each call to the assert function. We do this in the transaction so
                // that if we need to retry the transaction, the state will be reset on the retry!
                verse::CoroUtils::Reset();
                verse::ProfUtils::Reset();
                WrappedResult = AssertFunction(ExecContext, Context);
                if (GAutoRTFMTriggerFallbackOnAssert && AutoRTFM::IsClosed())
                {
                    AutoRTFM::Open([&bTriggeredFallback] { bTriggeredFallback = true; });
                    AutoRTFM::Testing::TriggerLanguageAbort();
                }
                return NullOpt; // return value ignored
            });
        }
        if (bTriggeredFallback)
        {
            ULANG_ASSERTF(!AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled(),
                "Expected AutoRTFM runtime to be disabled after fallback retry.");
        }

        // Continue processing until `TickQueue` is fully drained,
        // stopping early if we hit a runtime error.
        TVerseCall<void> Call;
        while (GState.TickQueue.Dequeue(Call))
        {
            MaybeRunGCBefore(Call, GState);

            ::TOptional<EVerseTrue> Success = FDecidesContext::Transact(
                [&Call, &WrappedResult, ExecContext](FDecidesContext Context) -> ::TOptional<EVerseTrue> {
                    Call.Return(ExecContext).IsError();
                    return EVerseTrue::Value;
                });
            if (!Success.IsSet())
            {
                // Manually reset the result and stop processing.
                WrappedResult = TIfNoRuntimeError<::TOptional<EVerseTrue>>{};
                GState.TickQueue.Empty();
                break;
            }
        }

        if (GAutoRTFMTriggerFallbackOnAssert && bWasAutoRTFMEnabled)
        {
            // Keep AutoRTFM disabled during fallback tick processing, then re-enable it for the next assert.
            const AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState PreviousState =
                AutoRTFM::Testing::ForceSetAutoRTFMRuntime(AutoRTFM::ForTheRuntime::AutoRTFM_Enabled);
            if (bTriggeredFallback)
            {
                ULANG_ASSERTF(PreviousState == AutoRTFM::ForTheRuntime::AutoRTFM_OverriddenDisabled,
                    "Expected AutoRTFM runtime to be OverriddenDisabled after fallback retry.");
            }
        }

#endif // WITH_VERSE_BPVM

        // Terminate any lingering tasks associated with this content scope.
        verse::FContentScopeGuard::ScheduleTerminateContentScope(ContentScope);

#if !WITH_VERSE_BPVM
        if (Verse::FSamplingProfiler* Sampler = Verse::GetSamplingProfiler())
        {
            // Flush any profiler samples after each assert as Samples hold
            // VCell references which can keep old UClasses alive which may cause
            // instancing issues on the next assert
            Sampler->ProcessSamples();
        }
#endif

        TraceLog("TRACE: Purging garbage.");
        IncrementalPurgeGarbage(false);

        ProcessAssertOptions(Assert._AssertOptions, false);

        if (bSuppressVerseErrorLogs)
        {
            FVerseErrorLogs::Unsuppress();
        }

        bool bResultIsUnexpected = false;
        switch (Assert._AssertType)
        {
        case EAssertType::AssertRuntimeError: {
            ++GState.NumAssertRuntimeErrorCommands;

            ULANG_ASSERTF(::Verse::Stm::IsStmEmpty(),
                          "Software Transactional Memory is out of sync after runtime error: %s",
                          SourceFilePath.AsCString());

            const ::TOptional<Verse::ERuntimeDiagnostic> ExpectedRuntimeError = Assert._ExpectedRuntimeError;

            if (WrappedResult.IsSet())
            {
                ReportError(Assert._Locus, "Expected runtime error but got a result.");
                bResultIsUnexpected = true;
            }
            else if (ExpectedRuntimeError.IsSet())
            {
                const char* ExpectedName = Verse::GetRuntimeDiagnosticInfo(*ExpectedRuntimeError).Name;

                if (!GState.LastRuntimeError.IsSet())
                {
                    ReportError(
                        Assert._Locus,
                        CUTF8String("Expected runtime error %s but none was reported.", ExpectedName).AsCString());
                    bResultIsUnexpected = true;
                }
                else if (GState.LastRuntimeError->Diagnostic != *ExpectedRuntimeError)
                {
                    const Verse::SRuntimeDiagnosticInfo& Actual =
                        Verse::GetRuntimeDiagnosticInfo(GState.LastRuntimeError->Diagnostic);
                    ReportError(Assert._Locus,
                                CUTF8String("Expected runtime error %s but got %s: %s",
                                            ExpectedName,
                                            Actual.Name,
                                            TCHAR_TO_UTF8(*GState.LastRuntimeError->Message))
                                    .AsCString());
                    bResultIsUnexpected = true;
                }
            }
            break;
        }
        case EAssertType::AssertBytecode:
        case EAssertType::Assert: {
            // `assert_bytecode` has already counted itself and been bytecode-checked above; here it is just
            // executed and result-checked like a plain `assert`.
            if (Assert._AssertType == EAssertType::Assert)
            {
                ++GState.NumAssertCommands;
            }

            if (!WrappedResult.IsSet())
            {
                if (GState.LastRuntimeError.IsSet())
                {
                    const Verse::SRuntimeDiagnosticInfo& Info =
                        Verse::GetRuntimeDiagnosticInfo(GState.LastRuntimeError->Diagnostic);
                    ReportError(Assert._Locus,
                                CUTF8String("Expected result but encountered runtime error: %s (%s)",
                                            Info.Name,
                                            TCHAR_TO_UTF8(*GState.LastRuntimeError->Message))
                                    .AsCString());
                }
                else
                {
                    ReportError(Assert._Locus, "Expected result but encountered runtime error.");
                }
                bResultIsUnexpected = true;
                break;
            }

            ULANG_ASSERTF(::Verse::Stm::IsStmEmpty(),
                          "Software Transactional Memory is out of sync after: %s",
                          SourceFilePath.AsCString());

            ::TOptional<EVerseTrue> Result = WrappedResult.GetValue();
            if (!Result)
            {
                ReportError(Assert._Locus, "Assertion failed.");
                bResultIsUnexpected = true;
            }

            break;
        }
        case EAssertType::AssertSuccessOrRuntimeError: {
            ++GState.NumAssertOrRuntimeError;
            if (WrappedResult.IsSet())
            {
                ::TOptional<EVerseTrue> Result = WrappedResult.GetValue();
                if (!Result)
                {
                    ReportError(Assert._Locus, "Assertion failed.");
                    bResultIsUnexpected = true;
                }
            }
            ULANG_ASSERTF(::Verse::Stm::IsStmEmpty(),
                          "Software Transactional Memory is out of sync after: %s",
                          SourceFilePath.AsCString());
            break;
        }
        }

        if (bResultIsUnexpected)
        {
            if (FPlatformMisc::IsDebuggerPresent())
            {
#if WITH_VERSE_BPVM
                GLog->Logf(TEXT("****** %s @ %p ******"), *AssertUnrealFunction->GetName(), AssertUnrealFunction);
                FKismetBytecodeDisassembler Disasm(*GLog);
                Disasm.DisassembleStructure(AssertUnrealFunction);
#else
                GLog->Logf(TEXT("****** %s ******"), UTF8_TO_TCHAR(*DecoratedString));
                FString DisassemblyText = Verse::PrintProcedure(
                    ExecContext.GetContext(), AssertFunction.ResolveFunction(ExecContext.GetContext())->Procedure.Get().StaticCast<Verse::VProcedure>());
                GLog->Log(DisassemblyText);
#endif // WITH_VERSE_BPVM
            }
            ++GState.NumErrors;
        }
    }

    return true;
}

// Creates the source project for a test run, adjusted to the configuration of the current run;
// returns null if project creation fails. Currently the adjustment is: without --framework, the
// framework (vk) packages are stripped so the base suite compiles against the same package set as
// before the VerseFrameworkTestScriptCmd merge. The modules stay linked (their VNI bindings are
// inert), but their Verse sources would otherwise be recompiled by BuildAll in every test process
// and per-file dev environment. Dependency edges onto the removed packages are stripped too: the
// harness's own VNI package lists them as dependencies because they are link-time module
// dependencies, not because any base Verse code uses them.
AUTORTFM_DISABLE ::TOptional<TSharedRef<ISolIdeSourceProject>> CreateSourceProject(
    const TCHAR* ProjectName,
    ISolarisModule::EBuildMode BuildMode,
    const FVerseProjectContainer* AdditionalPackages,
    bool bIncrementalizeHostPackages)
{
    ::TOptional<TSharedRef<ISolIdeSourceProject>> MaybeSourceProject = ISolarisModule::Get().CreateProjectSource(
        ProjectName,
        BuildMode,
        MakeIdeDiagnostics([](const FSolDiagnostic& Diagnostic) { VerseLegacy::ReportSolDiagnostic(Diagnostic); }),
        AdditionalPackages);
    if (MaybeSourceProject && GOptions->bUseAllHostPackages && bIncrementalizeHostPackages)
    {
        const VerseLegacy::SBuildParams BuildParams{._Dialect = GState.Dialect,
                                              ._bGenerateDigests = true,
                                              ._bGenerateCode = true,
                                              ._bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode};
        ISolarisModule::Get().IncrementalizeProjectSource(*MaybeSourceProject, BuildParams);
    }
    if (!MaybeSourceProject || GState.bIncludeFramework)
    {
        return MaybeSourceProject;
    }
    const VerseLegacy::TSRef<VerseLegacy::CSourceProject>& SourceProject = (*MaybeSourceProject)->GetProject();

    // Package names are "MountPointName/CppModuleName"; match on the trailing module component.
    const auto IsFrameworkPackageName = [](const VerseLegacy::CUTF8StringView& Name) {
        for (const FString& Module : GOptions->FrameworkModules)
        {
            const VerseLegacy::CUTF8String Suffix("/%s", static_cast<const char*>(TCHAR_TO_UTF8(*Module)));
            if (Name.EndsWith(Suffix.ToStringView()))
            {
                return true;
            }
        }
        return false;
    };

    SourceProject->_Packages.RemoveAll([&](const VerseLegacy::CSourceProject::SPackage& Package) {
        return Package._Package && IsFrameworkPackageName(Package._Package->GetName().ToStringView());
    });
    for (VerseLegacy::CSourceProject::SPackage& Package : SourceProject->_Packages)
    {
        if (!Package._Package)
        {
            continue;
        }
        VerseLegacy::TArray<VerseLegacy::CUTF8String> Dependencies = Package._Package->GetSettings()._DependencyPackages;
        const int32_t NumRemoved = Dependencies.RemoveAll(
            [&](const VerseLegacy::CUTF8String& Dependency) { return IsFrameworkPackageName(Dependency.ToStringView()); });
        if (NumRemoved > 0)
        {
            Package._Package->SetDependencyPackages(Move(Dependencies));
        }
    }

    return MaybeSourceProject;
}

AUTORTFM_DISABLE bool RunTestScriptMethods(const CUTF8String& SourceFilePath)
{
    bool bRunDisabledTests = VerseLegacy::CommandLine::Get()._Switches.Contains("-run-disabled-tests");

    for (auto& S : VerseLegacy::CommandLine::Get()._Switches)
    {
        GLog->Logf(TEXT("bRunDisabledTests '%i' %s"), bRunDisabledTests, ANSI_TO_TCHAR(*S));
    }

    if (!bRunDisabledTests && IsTestDisabled(SourceFilePath.ToStringView()))
    {
        GLog->Logf(TEXT("****** Test is disabled. Please fix this test ASAP: '%s' ******"),
                   ANSI_TO_TCHAR(*SourceFilePath));
        return true;
    }

    // Call each assert method
    for (const SAssert& Assert : GState.Asserts)
    {
        if (!ExecuteAssertMethod(Assert, SourceFilePath))
        {
            return false;
        }
    }

    return true;
}

AUTORTFM_DISABLE VerseLegacy::TSRef<VerseLegacy::CSourceProject>
CreateAmalgamatedDigestPackages(const VerseLegacy::TSRef<VerseLegacy::CSourceProject>& SourceProject)
{
    // Make a shallow copy of the source project; this will be the one that gets the new amalagmated packages
    // and also the dependencies set up right.
    VerseLegacy::TSRef<VerseLegacy::CSourceProject> ProjectWithAmalgamatedPackage =
        VerseLegacy::TSRef<VerseLegacy::CSourceProject>::New(*SourceProject);
    VerseLegacy::TSRef<FSolFileSystemBroker> Filesystem = VerseLegacy::TSRef<FSolFileSystemBroker>::New();
    // Must be topologically sorted in order of dependency for the algorithm below to work
    struct VRIToAmalgamate
    {
        VerseLegacy::CUTF8String RootVRI;
        VerseLegacy::CUTF8String DigestBaseName;
    };
    // NOTE: (yiliang.siew) These VRIs are hardcoded and based off the available current public APIs.
    VerseLegacy::TArray<VRIToAmalgamate> VRIsToAmalgamate;
    VRIsToAmalgamate.Add({"/Verse.org", "Verse"});
    if (GState.bIncludeFramework)
    {
        VRIsToAmalgamate.Add({"/UnrealEngine.com", "UnrealEngine"});
    }
    const int32_t VRIsToAmalgamateNum = VRIsToAmalgamate.Num();
    VerseLegacy::TArray<VerseLegacy::TSRef<VerseLegacy::CSourcePackage>> PackagesAmalgamated;
    PackagesAmalgamated.Reserve(VRIsToAmalgamateNum);
    VerseLegacy::TMap<VerseLegacy::CUTF8String, VerseLegacy::CUTF8String> HiddenPackageNames;
    VerseLegacy::CUTF8String AmalgamatedDigestText;
    // Store a map of package names that have been amalgamated to the name of the new package that contains them.
    VerseLegacy::TMap<VerseLegacy::CUTF8String, VerseLegacy::CUTF8String> MapOfPackagesAmalgamated;
    for (const VRIToAmalgamate& VRI : VRIsToAmalgamate)
    {
        bool bFoundAnyPackagesToAmalgamate = false;
        for (uint32_t VerseVersion = Verse::Version::Minimum; VerseVersion <= Verse::Version::Maximum; ++VerseVersion)
        {
            VerseLegacy::TArray<VerseLegacy::CUTF8String> AmalgamatedDependencyPackages;
            const int32_t NumPackagesAmalgamated = VerseLegacy::DigestUtils::AmalgamateDigestsUnderRoot(
                SourceProject,
                nullptr,
                {},
                VRI.RootVRI,
                VerseVersion,
                /* bAmalgamatePackagesWithSource */ true, // Because source code _is_ available
                HiddenPackageNames,
                AmalgamatedDigestText,
                PackagesAmalgamated,
                AmalgamatedDependencyPackages,
                *Filesystem.Get());
            if (!NumPackagesAmalgamated)
            {
                continue;
            }

            bFoundAnyPackagesToAmalgamate = true;
            GState.NumAmalgamated += NumPackagesAmalgamated;

            const VerseLegacy::CUTF8String NewDigestPackageName(
                "%s_%u_DigestPackage", VRI.DigestBaseName.AsCString(), VerseVersion);
            const VerseLegacy::SPackageRef OutNewDigestPackageRef = VerseLegacy::DigestUtils::CreateAmalgamatedDigestPackage(
                NewDigestPackageName,
                "", // No directory needed since this package is in-memory only; the amalgamated digest is not written
                    // to disk
                VRI.RootVRI,
                VRI.DigestBaseName,
                AmalgamatedDependencyPackages);

            // Construct the `CSourcePackage` that will hold our newly-amalgamated digest.
            const VerseLegacy::TSRef<VerseLegacy::CSourceModule> NewDigestModule = VerseLegacy::TSRef<VerseLegacy::CSourceModule>::New(
                VerseLegacy::CUTF8String("%s_DigestModule", VRI.DigestBaseName.AsCString()));
            // Amalgamated digests by definition have no dependencies; they're just "header files".
            VerseLegacy::CSourcePackage::SSettings NewDigestPackageSettings{OutNewDigestPackageRef._Desc->_Settings};
            NewDigestPackageSettings._DependencyPackages.Empty();
            const VerseLegacy::TSRef<VerseLegacy::CSourceDataPackage> NewDigestPackage =
                VerseLegacy::TSRef<VerseLegacy::CSourceDataPackage>::New(
                    NewDigestPackageName,
                    OutNewDigestPackageRef._FilePath.IsSet() ? *OutNewDigestPackageRef._FilePath : "",
                    NewDigestPackageSettings);
            NewDigestPackage->_RootModule = NewDigestModule;
            ProjectWithAmalgamatedPackage->_Packages.Add({NewDigestPackage, true});
        }

        if (!bFoundAnyPackagesToAmalgamate)
        {
            ++GState.NumErrors;
            ReportError(VerseLegacy::STextRange{},
                        VerseLegacy::CUTF8String("Failed to amalgamate digests for VRI: %s",
                                           VerseLegacy::CUTF8String(VRI.RootVRI).AsCString())
                            .AsCString());
        }
    }

    // Then we need to remove the dependencies from the other packages that _didn't_ get amalgamated, but now
    // rely on packages which have been amalgamated and thus removed - then also set those packages to depend on
    // our newly-amalgamated digest package.
    for (const VerseLegacy::CSourceProject::SPackage& SPackage : ProjectWithAmalgamatedPackage->_Packages)
    {
        TSPtr<VerseLegacy::CSourcePackage> Package = SPackage._Package;
        const VerseLegacy::CSourcePackage::SSettings& CurrentPackageSettings = Package->GetSettings();
        if (CurrentPackageSettings._DependencyPackages.IsEmpty())
        {
            continue;
        }
        TArray<VerseLegacy::CUTF8String> NewPackageDependencies(CurrentPackageSettings._DependencyPackages);
        const int32_t NumNewPackageDependencies = NewPackageDependencies.Num();
        TSet<VerseLegacy::CUTF8String> NamesOfAmalgamatedPackagesToAdd;
        for (int32_t Index = NumNewPackageDependencies - 1; Index >= 0; --Index)
        {
            if (const VerseLegacy::CUTF8String* AmalgamatedPackageName =
                    MapOfPackagesAmalgamated.Find(NewPackageDependencies[Index]))
            {
                NewPackageDependencies.RemoveAt(Index);
                NamesOfAmalgamatedPackagesToAdd.Insert(VerseLegacy::CUTF8String(*AmalgamatedPackageName));
            }
        }
        for (const VerseLegacy::CUTF8String& Name : NamesOfAmalgamatedPackagesToAdd)
        {
            NewPackageDependencies.Add(Name);
        }
        Package->SetDependencyPackages(Move(NewPackageDependencies));
    }
    return ProjectWithAmalgamatedPackage;
}

AUTORTFM_DISABLE const rapidjson::Value* ParseInfo(const char* Kind, const char* Source, rapidjson::Document& Document)
{
    // If there is an UTF8BOM then skip it since the parser can't handle it
    bool SkipBoom = true;
    UTF8CHAR UTF8BOM[] = {(UTF8CHAR)0xEF, (UTF8CHAR)0xBB, (UTF8CHAR)0xBF};
    for (int Index = 0; SkipBoom && Index < sizeof(UTF8BOM); ++Index)
    {
        SkipBoom = UTF8BOM[Index] == (UTF8CHAR)Source[Index];
    }
    if (SkipBoom)
    {
        Source += sizeof(UTF8BOM);
    }
    Document.Parse(Source);

    if (Document.HasParseError())
    {
        ReportError(STextRange{},
                    CUTF8String("Error(%d) at %d while parsing reference %s info.",
                                Document.GetParseError(),
                                Document.GetErrorOffset(),
                                Kind)
                        .AsCString());
        ++GState.NumErrors;
        return nullptr;
    }
    auto Localizations = Document.FindMember("localizations");
    if (Localizations == Document.MemberEnd() || !Localizations->value.IsArray())
    {
        ReportError(STextRange{}, "Missing toplevel \"localization\" array in reference localization.");
        ++GState.NumErrors;
        return nullptr;
    }
    return &Localizations->value;
}

AUTORTFM_DISABLE const rapidjson::Value*
VerifyString(const char* Kind, int Index, const char* Name, const rapidjson::Value& Item)
{
    auto String = Item.FindMember(Name);
    if (String == Item.MemberEnd() || !String->value.IsString())
    {
        ReportError(
            STextRange{},
            CUTF8String("Item[%d] in reference %s has no value with the name \"%s\" of type string", Index, Kind, Name)
                .AsCString());
        ++GState.NumErrors;
        return nullptr;
    }
    return &String->value;
}

AUTORTFM_DISABLE bool VerifyValue(
    const char* Kind, int Index, const char* Name, const rapidjson::Value& Reference, const CUTF8String& Generated)
{
    const rapidjson::Value* StringValue = VerifyString(Kind, Index, Name, Reference);
    if (!StringValue)
    {
        return false;
    }
    if (CUTF8StringView(Generated) != CUTF8StringView(StringValue->GetString()))
    {
        ReportError(STextRange{},
                    CUTF8String("Item[%d] \"%s\" differs from the reference %s value\nreference: "
                                "%s\ngenerated: %s",
                                Index,
                                Name,
                                Kind,
                                StringValue->GetString(),
                                Generated.AsCString())
                        .AsCString());
        ++GState.NumErrors;
        return false;
    }
    return true;
}

// Need to skip initial part since it depends one where the test is done
AUTORTFM_DISABLE bool
VerifyWhere(const char* Kind, int Index, const rapidjson::Value& Reference, const CUTF8String& Generated)
{
    const rapidjson::Value* StringValue = VerifyString(Kind, Index, "where", Reference);
    if (!StringValue)
    {
        return false;
    }
    if (!CUTF8StringView(Generated).EndsWith(CUTF8StringView(StringValue->GetString())))
    {
        ReportError(STextRange{},
                    CUTF8String("Item[%d] \"where\" doesn't end with the reference %s value\nreference: "
                                "%s\ngenerated: %s",
                                Index,
                                Kind,
                                StringValue->GetString(),
                                Generated.AsCString())
                        .AsCString());
        ++GState.NumErrors;
        return false;
    }
    return true;
}
AUTORTFM_DISABLE bool
VerifyItem(const char* Kind, int Index, const rapidjson::Value& Reference, const FSolLocalizationInfo& Generated)
{
    return VerifyValue(Kind, Index, "path", Reference, Generated.Path) &&
           VerifyValue(Kind, Index, "default", Reference, Generated.Default) &&
           VerifyWhere(Kind, Index, Reference, Generated.Where);
}

AUTORTFM_DISABLE void CheckInfo(const char* Kind,
                                const CUTF8String& ReferencePath,
                                const VerseLegacy::TArray<VerseLegacy::FSolLocalizationInfo>& Generated)
{
    // If the reference file exists, then check that generated information matches the ones saved in the file.
    TSRef<FSolFileSystemBroker> FileSystem = TSRef<FSolFileSystemBroker>::New();
    if (FileSystem->DoesFileExist(ReferencePath.AsCString()))
    {
        CUTF8StringBuilder ReferenceBuilder;
        const bool bReadSuccess =
            FileSystem->FileRead(ReferencePath.AsCString(), [&ReferenceBuilder](size_t ExistingSize) -> void* {
                return ReferenceBuilder.AppendBuffer(ExistingSize);
            });
        if (!bReadSuccess)
        {
            ReportError(
                STextRange{},
                CUTF8String("Found reference %s file (%s), but failed to read it.", Kind, ReferencePath.AsCString())
                    .AsCString());
            ++GState.NumErrors;
        }
        else
        {
            rapidjson::Document ReferenceDoc;

            if (const rapidjson::Value* Reference = ParseInfo(Kind, ReferenceBuilder.AsCString(), ReferenceDoc))
            {
                rapidjson::SizeType GeneratedSize = Generated.Num();
                rapidjson::SizeType ReferenceSize = Reference->Size();
                if (GeneratedSize < ReferenceSize)
                {
                    ReportError(STextRange{},
                                CUTF8String("Reference %s contains %d items, generated %s contains %d.",
                                            Kind,
                                            ReferenceSize,
                                            Kind,
                                            GeneratedSize)
                                    .AsCString());
                    ++GState.NumErrors;
                }
                else
                {
                    // If not --incremental is used then a lot of strings from, e.g., .native.verse files are
                    // collected. They all end up at the start, and we skip them here.
                    // This makes it possible to use the same reference files for all usages of VerseTestScriptCmd.
                    rapidjson::SizeType Offset = GeneratedSize - ReferenceSize;
                    rapidjson::SizeType End = ReferenceSize;

                    for (rapidjson::SizeType Index = 0; Index < End; Index++)
                    {
                        if (!VerifyItem(Kind, Index, (*Reference)[Index], Generated[Index + Offset]))
                        {
                            break; // Only report the first error.
                        }
                    }
                }
            }
        }
    }
}

CUTF8String EscapeJSONString(const CUTF8String& Input)
{
    CUTF8StringView ResidualInput = Input;
    CUTF8StringBuilder Result;
    while (ResidualInput.ByteLen())
    {
        SUniCodePointLength CodePoint = ResidualInput.PopFirstCodePoint();
        switch (CodePoint._CodePoint)
        {
        case '\b':
            Result.Append("\\b");
            break;
        case '\f':
            Result.Append("\\f");
            break;
        case '\n':
            Result.Append("\\n");
            break;
        case '\r':
            Result.Append("\\r");
            break;
        case '\t':
            Result.Append("\\t");
            break;
        case '\"':
        case '\\':
            Result.AppendFormat("\\%c", static_cast<char>(CodePoint._CodePoint));
            break;
        default:
            if (CodePoint._CodePoint >= 32 && CodePoint._CodePoint <= 126)
            {
                Result.Append(static_cast<UTF8Char>(CodePoint._CodePoint));
            }
            else
            {
                Result.AppendFormat("\\u%.4x", CodePoint._CodePoint);
            }
            break;
        };
    }
    return Result.MoveToString();
}

AUTORTFM_DISABLE void DumpInfo(const char* Kind,
                               const CUTF8String& ReferencePath,
                               const VerseLegacy::TArray<VerseLegacy::FSolLocalizationInfo>& Generated)
{
    // If the reference file exists, then update it with the generated info.
    TSRef<FSolFileSystemBroker> FileSystem = TSRef<FSolFileSystemBroker>::New();
    if (FileSystem->DoesFileExist(ReferencePath.AsCString()))
    {
        CUTF8StringBuilder ReferenceBuilder;
        ReferenceBuilder.Append("{\n\t\"localizations\": [\n");
        for (int32_t Index = 0; Index < Generated.Num(); ++Index)
        {
            const VerseLegacy::FSolLocalizationInfo& Item = Generated[Index];
            ReferenceBuilder.Append("\t\t{\n");
            ReferenceBuilder.AppendFormat("\t\t\t\"path\": \"%s\",\n", EscapeJSONString(Item.Path).AsCString());
            ReferenceBuilder.AppendFormat("\t\t\t\"default\": \"%s\",\n", EscapeJSONString(Item.Default).AsCString());
            ReferenceBuilder.AppendFormat("\t\t\t\"where\": \"%s\"\n",
                                          EscapeJSONString(FilePathUtils::GetFileName(Item.Where)).AsCString());
            ReferenceBuilder.Append("\t\t}");
            if (Index + 1 < Generated.Num())
            {
                ReferenceBuilder.Append(",");
            }
            ReferenceBuilder.Append("\n");
        }
        ReferenceBuilder.Append("\t]\n}\n");

        if (!FileSystem->FileWrite(ReferencePath.AsCString(), ReferenceBuilder.AsCString(), ReferenceBuilder.ByteLen()))
        {
            ReportError(
                STextRange{},
                CUTF8String("Failed to write reference %s file '%s'.", Kind, ReferencePath.AsCString()).AsCString());
            ++GState.NumErrors;
        }
    }
}

AUTORTFM_DISABLE void CheckOrDumpInfo(const char* Kind,
                                      const CUTF8String& SourceFilePath,
                                      const VerseLegacy::TArray<VerseLegacy::FSolLocalizationInfo>& Generated,
                                      const char* Suffix)
{
    CUTF8StringView Stem;
    CUTF8StringView Extension;
    FilePathUtils::SplitFileName(SourceFilePath, Stem, Extension);

    CUTF8String ReferencePath = Stem;
    ReferencePath += Suffix;

    if (GState.bUpdateLocalizationReferenceFiles)
    {
        DumpInfo(Kind, ReferencePath, Generated);
    }
    else if (!GState.bIgnoreLocalizationReferenceFiles)
    {
        CheckInfo(Kind, ReferencePath, Generated);
    }
}

AUTORTFM_DISABLE
void TestIncrementalDependencies(TSharedRef<ISolarisIde> SolarisIde,
                                 TSharedRef<ISolIdeSourceProject> SourceProject,
                                 const VerseLegacy::SBuildParams& BuildParams,
                                 const FSolIdeBuildSettings& Settings,
                                 const TOptional<VerseLegacy::CUTF8String> SourceFilePath)
{
    // NOTE: (yiliang.siew) In order to make sure that incremental compilation actually
    // works, we check the package map dependencies from what was already generated and
    // compare before/after the build to make sure that they didn't change after the
    // incremental build was performed.
    ::TMap<FString, ::TArray<FName>> PluginDependencies;
    SolarisIde->GetUsedPluginDependencies(PluginDependencies);
    ::TMap<FString, ::TArray<FName>> AssetDependencies;
    SolarisIde->GetUsedAssetDependencies(AssetDependencies);

    ISolarisModule::Get().IncrementalizeProjectSource(SourceProject, BuildParams);
    if (SolarisIde->BuildAll(Settings, MakeDefaultLoggingIdeDiagnostics()))
    {
        ::TMap<FString, ::TArray<FName>> NewPluginDependencies;
        SolarisIde->GetUsedPluginDependencies(NewPluginDependencies);
        ::TMap<FString, ::TArray<FName>> NewAssetDependencies;
        SolarisIde->GetUsedAssetDependencies(NewAssetDependencies);
        if (!PluginDependencies.OrderIndependentCompareEqual(NewPluginDependencies))
        {
            ++GState.NumErrors;
            if (SourceFilePath)
            {
                ReportError(VerseLegacy::STextRange{},
                            CUTF8String("The plugin dependencies have changed between the original and subsequent "
                                        "incremental builds for: %s. This would result in incorrect behaviour.",
                                        SourceFilePath.GetValue().AsCString())
                                .AsCString());
            }
            else
            {
                ReportError(VerseLegacy::STextRange{},
                            "The plugin dependencies have changed between the original and subsequent "
                            "incremental builds. This would result in incorrect behaviour.");
            }
        }
        if (!AssetDependencies.OrderIndependentCompareEqual(NewAssetDependencies))
        {
            ++GState.NumErrors;
            if (SourceFilePath)
            {
                ReportError(VerseLegacy::STextRange{},
                            CUTF8String("The asset dependencies have changed between the original and subsequent "
                                        "incremental builds for: %s. This would result in incorrect behaviour.",
                                        SourceFilePath.GetValue().AsCString())
                                .AsCString());
            }
            else
            {
                ReportError(VerseLegacy::STextRange{},
                            "The asset dependencies have changed between the original and subsequent "
                            "incremental builds. This would result in incorrect behaviour.");
            }
        }
    }
    else
    {
        ++GState.NumErrors;
        if (SourceFilePath)
        {
            ReportError(
                STextRange{},
                CUTF8String("Incremental build for: %s failed!", SourceFilePath.GetValue().AsCString()).AsCString());
        }
        else
        {
            ReportError(STextRange{}, "Incremental build failed!");
        }
    }
}

AUTORTFM_DISABLE void RunTestScript(const CUTF8String& SourceFilePath, const bool bTestFingerprints)
{
    ISolarisModule& SolarisModule = ISolarisModule::Get();
    VerboseLog(ELogVerbosity::Display, CUTF8String("Begin testing %s", SourceFilePath.AsCString()).AsCString());
    TraceLog("TRACE: %s: Executing test script", SourceFilePath.AsCString());

    // Load the test file
    {
        FString SourceTextAsFString;
        if (!FFileHelper::LoadFileToString(SourceTextAsFString, StringCast<TCHAR>(SourceFilePath.AsCString()).Get()))
        {
            AlwaysLog(ELogVerbosity::Error,
                      CUTF8String("Failed to open file '%s'.", SourceFilePath.AsCString()).AsCString());
            ++GState.NumErrors;
            return;
        }
        GState.PathToSource.Empty();
        GState.PathToSource[SourceFilePath] = FULangConversionUtils::FStringToULangStr(SourceTextAsFString);
    }

    GState.CurrentSourceFilePath = SourceFilePath;
    GState.Asserts.Reset();

    // Reset state after test script completed
    ON_SCOPE_EXIT
    {
        GState.CurrentSourceFilePath.Reset();
        GState.PathToSource.Empty();
    };

    if (GState.bAmalgamateDigests)
    {
        TGuardValue<bool> StopAfterSemanticAnalysis(GState.bStopAfterSemanticAnalysis, true);

        FSolIdeConfig IdeConfig = GetDefaultIdeConfig();
        IdeConfig.DataSourcePackageDir = VerseLegacy::FilePathUtils::GetDirectory(SourceFilePath);
        TSharedRef<ISolarisIde> SolarisIde = SolarisModule.MakeDevEnvironment(IdeConfig);
        SolarisIde->SetSourceProject((*GState.MaybeSourceProject)->MakeShallowCopy());

        VerseLegacy::TSRef<VerseLegacy::CSourceProject> AmalgamatedSourceProject =
            CreateAmalgamatedDigestPackages(SolarisIde->GetBuildManager()->GetSourceProject());
        SolarisIde->GetBuildManager()->SetSourceProject(AmalgamatedSourceProject);

        TSharedRef<ISolIdeDataSource> TestScript = SolarisIde->AddDataSource(SourceFilePath);
        FSolIdeBuildSettings Settings;
        Settings.MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
        Settings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
        Settings.Dialect = GState.Dialect;
        if (!SolarisIde->BuildAll(Settings, MakeDefaultLoggingIdeDiagnostics()))
        {
            ReportError(STextRange{}, "Failed to analyze amalgamated digest.");
            ++GState.NumErrors;
        }

        GState.Asserts.Reset();
    }

    // Create a new SolarisIde environment, add the source file to it, and build it.
    {
        // Create a new SolarisIde from the given source project
        FSolIdeConfig IdeConfig = GetDefaultIdeConfig();
        IdeConfig.DataSourcePackageDir = VerseLegacy::FilePathUtils::GetDirectory(GState.CurrentSourceFilePath);
        TSharedRef<ISolarisIde> SolarisIde = SolarisModule.MakeDevEnvironment(IdeConfig);
        TSharedRef<ISolIdeSourceProject> NewSourceProject = (*GState.MaybeSourceProject)->MakeShallowCopy();
        SolarisIde->SetSourceProject(NewSourceProject);
        // Add source snippet and build all.
        // The text returned by TestScript should be the same as the one stored in PathToSource.
        TSharedRef<ISolIdeDataSource> TestScript = SolarisIde->AddDataSource(GState.CurrentSourceFilePath);
        FSolIdeBuildSettings Settings;
        Settings.bQualifyIdentifiers = GState.bQualifyIdentifiers;
        Settings.bPrintQualifiedCode = GState.bPrintQualifiedCode;
        Settings.bVerbose = GState.bVerbose;
        Settings.LinkSettings = SBuildParams::ELinkParam::RequireComplete;
        Settings.MaxNumPersistentVars = GState.MaxNumPersistentVars; // Tested in weak_map.versetest
        Settings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
        Settings.Dialect = GState.Dialect;
#if WITH_VERSE_VM
        Settings.bUObjectLeniency = Verse::GUObjectLeniency;
#endif
        VerseLegacy::SBuildParams BuildParams{._Dialect = Settings.Dialect,
                                        ._bGenerateDigests = Settings.bGenerateDigests,
                                        ._bGenerateCode = Settings.bGenerateCode,
                                        ._bGenerateAutoRTFMBytecode = Settings.bGenerateAutoRTFMBytecode,
                                        ._bUObjectLeniency = Settings.bUObjectLeniency};
        SolarisIde->GetBuildManager()->SetPathToSource(&GState.PathToSource);
        // Every test file's build parses the same library digests, so reuse the previous parse. Auto-qualification
        // pretty-prints and re-parses every snippet, digests included, so that variant parses them as before.
        SolarisIde->GetBuildManager()->EnableVstReuse(!GState.bQualifyIdentifiers);
        if (!SolarisIde->BuildAll(Settings, MakeDefaultLoggingIdeDiagnostics()))
        {
            ReportError(STextRange{}, CUTF8String("Failed to compile: %s", SourceFilePath.AsCString()).AsCString());
            ++GState.NumErrors;
        }
        else
        {
            VerseLegacy::TSPtr<VerseLegacy::CProgramBuildManager> BuildManager = SolarisIde->GetBuildManager();

            if (!GState.bQualifyIdentifiers) // Auto qualification mess up position information.
            {
                CheckOrDumpInfo("localization", SourceFilePath, BuildManager->TakeLocalizationInfo(), ".json");
                CheckOrDumpInfo("string", SourceFilePath, BuildManager->TakeStringInfo(), ".string.json");
            }

            // Execute the assert methods
            if (!RunTestScriptMethods(SourceFilePath) && !GState.Asserts.IsEmpty())
            {
                // If runtime asserts were present, the corresponding Verse module shouldn't be
                // empty and the assert container UClass should have been generated.
                ReportError(STextRange{}, "Failed to find test script class.");
                ++GState.NumErrors;
            }

            // NOTE: (yiliang.siew) Also check that incremental compilation of this test script actually works.
            // We do this by running the code that will set the package state to not require re-compilation, and
            // then re-compiling the project again to make sure that the packages are still at-least compiling fine,
            // and that the original dependencies calculated remain the same.
            if (bTestFingerprints)
            {
                GState.Asserts.Reset();
                TestIncrementalDependencies(SolarisIde, NewSourceProject, BuildParams, Settings, {SourceFilePath});
            }
        }
    }

    // Make sure the Unreal objects created by building/running the tests are cleaned up between test scripts.
    verse::ResetPersistenceRecordedUpdates();
    ::TArray<FName> ScriptPackageNames = MoveTemp(GState.ScriptPackageNames);
    ScriptPackageNames.Add(FName(TEXT("SolIdeDataSources")));
    ISolarisModule::Get().GetRuntime()->ReleasePackage(ScriptPackageNames);
    ISolarisModule::Get().ResetPersistence();
#if !WITH_VERSE_BPVM
    if (Verse::FSamplingProfiler* Sampler = Verse::GetSamplingProfiler())
    {
        // Flush any profiler samples before the cross-script GC. Samples hold
        // VCell references which may cause instancing issues on the next script compile
        Sampler->ProcessSamples();
    }
#endif
    TraceLog("TRACE: Calling CollectGarbage with non-incremental purge.");
    CollectGarbage(GARBAGE_COLLECTION_KEEPFLAGS);
    // ULANG_ASSERTF(!FindObject<UClass>(nullptr, TestScriptClassAssetPath), "__TestScript class wasn't cleaned up");

    GLog->Logf(TEXT("")); // Spacer between tests
}
#endif // VERSE_TEST_SCRIPT_RUNTIME

AUTORTFM_DISABLE TArray<CUTF8String> EnumerateTestScripts(const CUTF8String& FileOrDirectoryPath)
{
    TArray<CUTF8String> Result;
    if (FileOrDirectoryPath.ToStringView().EndsWith(".versetest"))
    {
        Result.Add(FileOrDirectoryPath);
    }
    else
    {
#if VERSE_TEST_SCRIPT_RUNTIME
        TSRef<FSolFileSystemBroker>::New()->IterateDirectory(
#else
        TSRef<CFileSystem>::New()->IterateDirectory(
#endif // VERSE_TEST_SCRIPT_RUNTIME
            FileOrDirectoryPath.AsCString(),
            /*bRecursive =*/true,
            [&Result](const CUTF8StringView& FileName, const CUTF8StringView& Path, bool bIsDirectory) {
                if (!bIsDirectory)
                {
                    if (FileName.EndsWith(".versetest"))
                    {
                        Result.Add(
                            CUTF8String(Path.ByteLen() + 1 + FileName.ByteLen(), [&Path, &FileName](UTF8Char* Memory) {
                                memcpy(Memory, Path._Begin, Path.ByteLen());
                                Memory[Path.ByteLen()] = '/';
                                memcpy(Memory + 1 + Path.ByteLen(), FileName._Begin, FileName.ByteLen());

                                for (UTF8Char* Ch = Memory; Ch < Memory + Path.ByteLen(); ++Ch)
                                {
                                    if (*Ch == '\\')
                                    {
                                        *Ch = '/';
                                    }
                                }
                            }));
                    }
                }

                return true; // continue iteration
            },
            /*bIsVisitorThreadSafe =*/false);
    }
    return Result;
}
#if !VERSE_TEST_SCRIPT_RUNTIME
#include "TestScript/LegacyTestScriptHost.inl"
#endif // !VERSE_TEST_SCRIPT_RUNTIME

} // namespace VerseLegacy
#if VERSE_TEST_SCRIPT_RUNTIME

AUTORTFM_DISABLE static void RunVerseTestScriptCmd(int32 ArgC, TCHAR* ArgV[])
{
#if PLATFORM_SUPPORTS_VECTOR_CONTROL_REGISTERS
    const uint32 SavedFloatControlRegister = VectorGetControlRegister();
    ON_SCOPE_EXIT { VectorSetControlRegister(SavedFloatControlRegister); };
#endif
    Verse::CVarForceCompileFramework->Set(false);
    Verse::CVarPredictsEnabled->Set(true);

    // Initialize the garbage collector. (Otherwise, if no active test uses garbage collection,
    // `CollectGarbage` can potentially fail.)
    FGCObject::StaticInit();
    verse::CoroUtils::Initialize();

    // Loading the Solaris module initializes the uLang system params for UE integration.
    ISolarisModule& SolarisModule = ISolarisModule::Get();

    VerseLegacy::CUTF8String WorkingDirectory(StringCast<char>(FPlatformMisc::LaunchDir()).Get());


    // uLang parses UTF-8 arguments.
    TArray<TUniquePtr<FTCHARToUTF8>> Utf8Args;
    TArray<char*> Utf8ArgV;
    for (int32 Arg = 0; Arg < ArgC; ++Arg)
    {
        Utf8ArgV.Add(const_cast<char*>(reinterpret_cast<const char*>(Utf8Args.Add_GetRef(MakeUnique<FTCHARToUTF8>(ArgV[Arg]))->Get())));
    }
    VerseLegacy::CommandLine::Reset();
    VerseLegacy::CommandLine::Init(ArgC, Utf8ArgV.GetData());

    const VerseLegacy::SCommandLine& CmdLine = VerseLegacy::CommandLine::Get();

    GState.bIncludeFramework = CmdLine._Switches.Contains("-framework");
    GState.bIncludeFramework |= GOptions->bUseAllHostPackages;
    if (GState.bIncludeFramework)
    {
        IVersePrintModule::Get().RegisterPrintHandler(&GTestPrintHandler);

        // Nothing in this program requests the framework modules, so they must be started explicitly:
        // several register their attribute handlers from StartupModule.
        for (const FString& Module : GOptions->FrameworkModules)
        {
            FModuleManager::LoadModuleChecked<IModuleInterface>(FName(*Module));
        }
    }

#if WITH_VERSE_VM
    Verse::CVarEnableVerseUnions->Set(true, ECVF_SetByCommandline);
    Verse::CVarEnableReactiveProgramming->Set(true, ECVF_SetByCommandline);
#endif
        Verse::CVarEnableMapRemoval->Set(true, ECVF_SetByCommandline);

    static constexpr char AutoRTFMRuntimeText[] = "-autortfm-runtime=";
    const VerseLegacy::CUTF8String* AutoRTFMRuntimeOption = CmdLine._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(AutoRTFMRuntimeText); });
    if (AutoRTFMRuntimeOption)
    {
        const VerseLegacy::CUTF8String AutoRTFMRuntimeValue = **AutoRTFMRuntimeOption + (sizeof(AutoRTFMRuntimeText) - 1);

        if (AutoRTFMRuntimeValue == "disabled")
        {
            AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(
                AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_ForcedDisabled);
        }
        else if (AutoRTFMRuntimeValue == "everywhere")
        {
            AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(
                AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_Enabled);
        }
        else
        {
            ULANG_LOGF(Error, "Unknown value for option '%s'\n", AutoRTFMRuntimeOption->AsCString());
        }
    }
    else
    {
        AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(
            AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_Enabled);
    }

    // We tell AutoRTFM not to raise ensures on abort-by-language (because we are going to test we hit those
    // code-paths!).
    AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);
    AutoRTFM::ForTheRuntime::SetInternalAbortAction(
        AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Abort);

    static constexpr char AutoRTFMRetryText[] = "-autortfm-retry=";
    const VerseLegacy::CUTF8String* AutoRTFMRetryOption = CmdLine._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(AutoRTFMRetryText); });
    if (AutoRTFMRetryOption)
    {
        const VerseLegacy::CUTF8String AutoRTFMRetryValue = **AutoRTFMRetryOption + (sizeof(AutoRTFMRetryText) - 1);

        if (AutoRTFMRetryValue == "disabled")
        {
            AutoRTFM::ForTheRuntime::SetRetryTransaction(
                AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::NoRetry);
        }
        else if (AutoRTFMRetryValue == "nonnested")
        {
            AutoRTFM::ForTheRuntime::SetRetryTransaction(
                AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::RetryNonNested);
        }
        else if (AutoRTFMRetryValue == "nestedtoo")
        {
            AutoRTFM::ForTheRuntime::SetRetryTransaction(
                AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::RetryNestedToo);
        }
        else if (AutoRTFMRetryValue == "fallback")
        {
#if WITH_VERSE_BPVM
            ULANG_LOGF(Error, "Option '-autortfm-retry=fallback' is only supported with the new Verse VM (not BPVM).\n");
            return;
#else
            GAutoRTFMTriggerFallbackOnAssert = true;
            AutoRTFM::ForTheRuntime::SetRetryTransaction(
                AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::NoRetry);
            AutoRTFM::ForTheRuntime::SetInternalAbortAction(
                AutoRTFM::ForTheRuntime::EAutoRTFMInternalAbortActionState::Fallback);
#endif
        }
        else
        {
            ULANG_LOGF(Error, "Unknown value for option '%s'\n", AutoRTFMRetryOption->AsCString());
        }
    }
    else
    {
        // By default, do not retry transactions.
        AutoRTFM::ForTheRuntime::SetRetryTransaction(
            AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::NoRetry);
    }

#if AUTORTFM_SANITIZER
    {
        bool const bRecordWriteCallstacks =
            CmdLine._Switches.Contains("-autortfm-sanitizer-record-closed-write-callstacks");
        AutoRTFM::Sanitizer::SetRecordClosedWriteCallstacks(bRecordWriteCallstacks);
    }
    if (CmdLine._Switches.Contains("-autortfm-sanitizer-warn"))
    {
        AutoRTFM::Sanitizer::SetMode(AutoRTFM::Sanitizer::EMode::Warn);
    }
#endif

    bool bRunTests = true;
#if !WITH_VERSE_BPVM
    Verse::SocketDebugger::FDebuggerScope DebuggerScope;
    static constexpr char DebuggerPskText[] = "-debugger-psk=";
    const VerseLegacy::CUTF8String* DebuggerPskOption = CmdLine._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(DebuggerPskText); });
    if (CmdLine._Switches.Contains("-wait-for-debugger"))
    {
        if (DebuggerPskOption)
        {
            // Accept the debug adapter over TLS, as a remote debugging session would, to test that path.
            TOptional<TArray<uint8>> PreSharedKey = HexToBytes(**DebuggerPskOption + (sizeof(DebuggerPskText) - 1));
            if (PreSharedKey && !PreSharedKey->IsEmpty())
            {
                DebuggerScope = Verse::SocketDebugger::ListenTls(*PreSharedKey);
            }
            else
            {
                ULANG_LOGF(Error, "--debugger-psk: expected a non-empty, even number of hex digits\n");
            }
        }
        else
        {
            DebuggerScope = Verse::SocketDebugger::Listen();
        }
        if (DebuggerScope)
        {
            // No cells are on the stack yet, so it can be declared empty while waiting without heap access.
            Verse::FRunningContext RunningContext = Verse::FRunningContextPromise{};
            Verse::FIOContext IOContext = RunningContext.RelinquishAccessForManualStackScanning();
            IOContext.SetIsInManuallyEmptyStack(true);
            ON_SCOPE_EXIT
            {
                IOContext.SetIsInManuallyEmptyStack(false);
                IOContext.AcquireAccessForManualStackScanning();
            };
            DebuggerScope.WaitForAttach(IOContext);
        }
        else
        {
            ULANG_LOGF(Error, "--wait-for-debugger: no debugger connection could be accepted\n");
            ++GState.NumErrors;
            bRunTests = false;
        }
    }
    else if (DebuggerPskOption)
    {
        ULANG_LOGF(Error, "--debugger-psk requires --wait-for-debugger\n");
        ++GState.NumErrors;
        bRunTests = false;
    }
    else if (CmdLine._Switches.Contains("-enable-debugger"))
    {
        DebuggerScope = Verse::SocketDebugger::Listen();
    }
#endif
    // Disable computation limits by default. They are enabled per assert that requires them via options.
    int32 SavedMaximumLoopIterations = INT32_MAX;
    FBlueprintCoreDelegates::SwapScriptMaximumLoopIterations(SavedMaximumLoopIterations);
    ON_SCOPE_EXIT { FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(SavedMaximumLoopIterations); };
    VerseComputationLimitControl::SetComputationLimits(false);

    GState.bQualifyIdentifiers = CmdLine._Switches.Contains("-qualify-identifiers") ||
                                 Verse::CVarAutoQualifyBeforeCompile.GetValueOnAnyThread();
    GState.bPrintQualifiedCode = CmdLine._Switches.Contains("-print-qualified-code") ||
                                 Verse::CVarLogAutoQualifiedCode.GetValueOnAnyThread();
    GState.bPrintPersistenceSnapshot = CmdLine._Switches.Contains("-print-persistence-snapshot");

    // One or two dashes: `CommandLine::Init` strips exactly one. Matched without the `=` so the
    // space-separated spelling reaches the diagnostic below. Mirrors the language server.
    static constexpr char MaxNumPersistentVarsText[] = "-max-num-persistent-vars";
    static constexpr char MaxNumPersistentVarsTextShort[] = "max-num-persistent-vars";
    // Last occurrence wins, as a shell does: Dev.py generates the command line.
    const int32_t MaxNumPersistentVarsIndex =
        CmdLine._Switches.FindLastByPredicate([](const VerseLegacy::CUTF8String& Switch) {
            const VerseLegacy::CUTF8StringView View = Switch.ToStringView();
            const bool bLong = View.StartsWith(MaxNumPersistentVarsText);
            if (!bLong && !View.StartsWith(MaxNumPersistentVarsTextShort))
            {
                return false;
            }
            // Reject a longer switch that merely starts the same way.
            const char* Rest =
                *Switch + (bLong ? sizeof(MaxNumPersistentVarsText) : sizeof(MaxNumPersistentVarsTextShort)) - 1;
            return *Rest == '=' || *Rest == '\0';
        });
    if (MaxNumPersistentVarsIndex != VerseLegacy::IndexNone)
    {
        const VerseLegacy::CUTF8String& Option = CmdLine._Switches[MaxNumPersistentVarsIndex];
        const VerseLegacy::CUTF8StringView OptionView = Option.ToStringView();
        const size_t PrefixLen = OptionView.StartsWith(MaxNumPersistentVarsText)
                                     ? sizeof(MaxNumPersistentVarsText) - 1
                                     : sizeof(MaxNumPersistentVarsTextShort) - 1;
        const char* ValueStart = *Option + PrefixLen;
        if (*ValueStart != '=')
        {
            // `CommandLine::Init` files a following `6` as a token, not part of the switch.
            AlwaysLog(VerseLegacy::ELogVerbosity::Error,
                      "`--max-num-persistent-vars` needs its value attached, as "
                      "`--max-num-persistent-vars=N`.");
            ++GState.NumErrors;
        }
        else
        {
            const VerseLegacy::CUTF8String ValueText = ValueStart + 1;
            int32_t Value = 0;
            // `ParseIntLiteral` accepts the empty string as 0, so a bare `=` would otherwise
            // mean "no persistent vars at all".
            if (!ValueText.IsEmpty() && VerseLegacy::ParseIntLiteral(ValueText, Value))
            {
                GState.MaxNumPersistentVars = Value;
            }
            else
            {
                AlwaysLog(VerseLegacy::ELogVerbosity::Error,
                          "`--max-num-persistent-vars=` expects a 32-bit integer, got '%s'.",
                          ValueText.AsCString());
                ++GState.NumErrors;
            }
        }
    }

    // NOTE: (yiliang.siew) We want to to be able to debug this functionality, but not spam Crash Reporter every
    // single time someone runs `VerseTestScriptCmd`.
    IConsoleVariable* ReportVerseRuntimeErrorsCVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Diagnostics.ReportVerseRuntimeErrors"));
    ULANG_ASSERTF(
        ReportVerseRuntimeErrorsCVar,
        "`Verse.Diagnostics.ReportVerseRuntimeErrorsCVar` console variable not found. Did its name change?");
    if (ReportVerseRuntimeErrorsCVar)
    {
        ReportVerseRuntimeErrorsCVar->Set(
            static_cast<int32>(ISolarisModule::EReportVerseRuntimeErrors::GenerateCrashReportOnly));
    }

    // Making sure the root module scope feature is tested even when the feature is disabled by default.
    IConsoleVariable* UseRootModuleScopesCVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.UseRootModuleScopes"));
    ULANG_ASSERTF(UseRootModuleScopesCVar,
                  "`Verse.UseRootModuleScopes` console variable not found. Did its name change?");
    if (UseRootModuleScopesCVar)
    {
        UseRootModuleScopesCVar->Set(true);
    }

    // TODO: (yiliang.siew) This is a HACK because `vpackage` macros are not usable with `assert`s right now.
    // in `DebugStackTrace.versetest`, the code is `epic_internal`, which normally would mean that no debug data
    // would be generated for it, but we need to make an exception since the test relies on that debug data being
    // available. Also, this is currently wrapped with the BPVM check since currently debug data only exists in the
    // Solaris codegenerator.
#if WITH_VERSE_BPVM
    IConsoleVariable* AlwaysGenerateVerseDebugDataCVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.Diagnostics.AlwaysGenerateVerseDebugData"));
    ULANG_ASSERTF(AlwaysGenerateVerseDebugDataCVar,
                  "`Verse.Diagnostics.AlwaysGenerateVerseDebugData` console variable not found. Did its "
                  "name change?");
    if (AlwaysGenerateVerseDebugDataCVar)
    {
        AlwaysGenerateVerseDebugDataCVar->Set(1);
    }

    // Enabling IDOs to be created for newly created objects (e.g., spawned) will cause warnings to be emitted
    // for the objects with NULL properties used in the DataMemberValidation tests. This is because IDOs will
    // be serialized from those Verse objects and the serialization system will emit warnings about NULL serialized
    // values on non-nullable properties.
    IConsoleVariable* EnableIDOsForSpawnedObjectsCVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("IDO.EnableOnSpawnedObjects"));

    if (EnableIDOsForSpawnedObjectsCVar)
    {
        EnableIDOsForSpawnedObjectsCVar->Set(0);
    }
#endif // WITH_VERSE_BPVM
   // Register the Verse compilation pipeline hooks used by VerseTestScriptCmd.
    const bool bPrintVst = VerseLegacy::CommandLine::Get()._Switches.Contains("-print-vst");
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CTestScriptVstFilter> TestScriptVstFilterRegistration(bPrintVst);
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CValidateLociVstFilter> ValidateLociVstFilterRegistration;
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CValidateExpressionTypesFilter>
        ValidateExpressionTypesFilterRegistration;

    const bool bPrintAst = VerseLegacy::CommandLine::Get()._Switches.Contains("-print-ast");
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CPrintAstFilter> PrintAstFilterRegistration(bPrintAst);

    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CStopAfterSemanticAnalysis> StopAfterSemanticAnalysisFilterRegistration;

    // assert_valid tests inspect HasUseOfDeprecatedDefinition()/HasUseOfDiscontinuedDefinition()
    // in the build context, so this injection must run for every test compile. (@experimental
    // uses are recorded inline by SemanticAnalyzer and don't need the injection registered.)
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CDeprecatedUsageTelemetryInjection> DeprecatedUsageTelemetryRegistration;

    const bool bPrintIr = VerseLegacy::CommandLine::Get()._Switches.Contains("-print-ir");
    VerseLegacy::TModularFeatureRegHandle<VerseLegacy::CPrintIrFilter> PrintIrFilterRegistration(bPrintIr);

    // Register VerseTestScriptCmd's BPVM exception handler.
    const FDelegateHandle ScriptExceptionHandle =
        FBlueprintCoreDelegates::OnScriptException.AddStatic(&VerseLegacy::OnScriptException);

    const bool bPrintDisassembly = VerseLegacy::CommandLine::Get()._Switches.Contains("-print-disassembly");
    const bool bTestDisassembly =
        VerseLegacy::CommandLine::Get()._Switches.Contains("-test-disassembly") || bPrintDisassembly;

    const bool bDebugFunctionReport = VerseLegacy::CommandLine::Get()._Switches.Contains("-debug-function-report");
    IConsoleManager::Get().FindConsoleVariable(TEXT("Verse.LogEpicAPICalls"))->Set(bDebugFunctionReport);
#if WITH_SOL_DISASSEMBLY && WITH_VERSE_BPVM
    if (bPrintDisassembly && bTestDisassembly)
    {
        ULANG_LOGF(Warning,
                   "Both `--test-disassembly` and `--print-disassembly` were specified; defaulting to "
                   "`--print-disassembly`.");
    }
    IConsoleVariable* EnablePrintDisasmVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("sol.EnablePrintDisassembly"));
    ensureMsgf(EnablePrintDisasmVar,
               TEXT("sol.EnablePrintDisassembly console variable not found. Did its name change?"));
    if (bPrintDisassembly)
    {
        if (EnablePrintDisasmVar && (EnablePrintDisasmVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor)
        {
            EnablePrintDisasmVar->Set(static_cast<int32>(EPrintDisassemblyBehaviour::Stdout));
        }
    }
    else if (bTestDisassembly)
    {
        // Enable disassembly on compilation
        // Not restored to previous state when done with tests to keep this simple
        if (EnablePrintDisasmVar && (EnablePrintDisasmVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor)
        {
            // This mimics legacy behaviour where we still output to the VS debug output window.
            EnablePrintDisasmVar->Set(static_cast<int32>(EPrintDisassemblyBehaviour::DebugPrintOnly));
        }
    }

#else
    if (bTestDisassembly || bPrintDisassembly)
    {
        ULANG_LOGF(Error,
                   "`--test-disassembly` or `--print-disassembly` was specified, but this executable was not "
                   "compiled with `WITH_SOL_DISASSEMBLY` and `WITH_VERSE_BPVM`. Please check the compilation "
                   "settings and try again.");
    }
#endif

#if !WITH_ENGINE
    { // <predicts> franken-test setup
        auto&& FindOptionValue = [&](VerseLegacy::CUTF8String OptionName) -> FString {
            const VerseLegacy::CUTF8String* FoundOption = VerseLegacy::CommandLine::Get()._Switches.FindByPredicate(
                [&](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(OptionName); });
            if (!FoundOption)
            {
                return {};
            }

            const VerseLegacy::CUTF8String Value = **FoundOption + OptionName.ByteLen();
            return FULangConversionUtils::ULangStrToFString(Value);
        };

        if (FString ServerPath = FindOptionValue("-predicts-frankenserver="); !ServerPath.IsEmpty())
        {
            Verse::Predicts::Testing::FrankenSetup(/* bClient = */ false, ServerPath);
        }
        else if (FString ClientPath = FindOptionValue("-predicts-frankenclient="); !ClientPath.IsEmpty())
        {
            Verse::Predicts::Testing::FrankenSetup(/* bClient = */ true, ClientPath);
        }
    }
#endif

#if !WITH_VERSE_BPVM
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-dump-bytecode"))
    {
        Verse::CVarDumpBytecode->Set(true);
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-trace"))
    {
        Verse::CVarTrace->Set(true);
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-single-step"))
    {
        Verse::CVarTraceSingleStep->Set(true);
    }
    static constexpr char TraceFuncListText[] = "-func-list=";
    const VerseLegacy::CUTF8String* TraceFuncListOption = VerseLegacy::CommandLine::Get()._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(TraceFuncListText); });
    if (TraceFuncListOption)
    {
        VerseLegacy::CUTF8String FuncList = **TraceFuncListOption + (sizeof(TraceFuncListText) - 1);
        Verse::CVarTraceFuncList->Set(*FULangConversionUtils::ULangStrToFString(FuncList));
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-skip-module-top-level-trace"))
    {
        Verse::CVarTraceSkipModuleTopLevel->Set(true);
    }
    // `-sample` collects samples; `-sample=<path>` additionally writes a kept `.utrace` to that path.
    static constexpr char SampleText[] = "-sample=";
    const VerseLegacy::CUTF8String* SampleOption = VerseLegacy::CommandLine::Get()._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(SampleText); });
    const bool bSample = SampleOption || VerseLegacy::CommandLine::Get()._Switches.Contains("-sample");
    if (SampleOption)
    {
        VerseLegacy::CUTF8String SamplePath = **SampleOption + (sizeof(SampleText) - 1);
        GState.SampleTraceFile =
            FPaths::ConvertRelativePathToFull(*FULangConversionUtils::ULangStrToFString(SamplePath));
    }

    // `-test-profiler` layers trace verification on top of `-sample`. When used without an explicit
    // `-sample=<path>`, it traces to a temp file so it can be verified.
    const bool bTestSamplingProfiler = VerseLegacy::CommandLine::Get()._Switches.Contains("-test-profiler");
    if (bTestSamplingProfiler && GState.SampleTraceFile.IsEmpty())
    {
        GState.SampleTraceFile = FPaths::ConvertRelativePathToFull(
            FPaths::CreateTempFilename(*FPaths::ProjectSavedDir(), TEXT("SamplingProfilerTest_"), TEXT(".utrace")));
    }

    // `-sample-interval-us=<N>` sets the sampler's mean interval and `-sample-precise` makes it spin to each deadline,
    // also where verse.SamplingProfiler.AllowPreciseTiming is off by default (Linux).
    static constexpr char SampleIntervalText[] = "-sample-interval-us=";
    const VerseLegacy::CUTF8String* SampleIntervalOption = VerseLegacy::CommandLine::Get()._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(SampleIntervalText); });
    const bool bSamplePrecise = VerseLegacy::CommandLine::Get()._Switches.Contains("-sample-precise");
    if (SampleIntervalOption || bSamplePrecise)
    {
        Verse::FSamplingProfilerSettings SamplerSettings = Verse::GetEffectiveSamplingProfilerSettings();
        if (SampleIntervalOption)
        {
            SamplerSettings.IntervalMicroseconds = uint32(FMath::Max(
                TCString<ANSICHAR>::Atoi(**SampleIntervalOption + (sizeof(SampleIntervalText) - 1)), 0));
        }
        if (bSamplePrecise)
        {
            Verse::CVarSamplingProfilerAllowPreciseTiming->Set(true, ECVF_SetByCode);
        }
        SamplerSettings.bPreciseTiming = bSamplePrecise;
        Verse::SetSamplingProfilerSettings(SamplerSettings);
    }

    GState.bSampleEnabled = bSample || bTestSamplingProfiler;
    if (GState.bSampleEnabled && !Verse::GetSamplingProfiler())
    {
        Verse::SetSamplingProfiler(new Verse::FSamplingProfiler());
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-enable-bytecode-regalloc"))
    {
        Verse::CVarBytecodeRegisterAllocation->Set(Verse::BytecodeRegisterAllocation::AllocateRegisters);
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-disable-bytecode-regalloc"))
    {
        Verse::CVarBytecodeRegisterAllocation->Set(Verse::BytecodeRegisterAllocation::SetLiveRanges);
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-disable-liveness-analysis"))
    {
        Verse::CVarBytecodeRegisterAllocation->Set(Verse::BytecodeRegisterAllocation::Off);
    }
    static constexpr char UObjectProbablityText[] = "-uobject-probability=";
    const VerseLegacy::CUTF8String* UObjectProbablityOption = VerseLegacy::CommandLine::Get()._Switches.FindByPredicate(
        [](const VerseLegacy::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(UObjectProbablityText); });
    if (UObjectProbablityOption)
    {
        float UObjectProbablity =
            TCString<ANSICHAR>::Atof(**UObjectProbablityOption + (sizeof(UObjectProbablityText) - 1));
        Verse::CVarUObjectProbability->Set(UObjectProbablity);
    }
    if (VerseLegacy::CommandLine::Get()._Switches.Contains("-uobject-leniency"))
    {
        Verse::CVarUObjectLeniency->Set(true);
    }
#endif

    const bool bWasDebuggingAllowed = SolarisModule.IsDebuggingAllowed();
    SolarisModule.AllowDebugging(true);
    ON_SCOPE_EXIT { SolarisModule.AllowDebugging(bWasDebuggingAllowed); };

    bool bUseFingerprints = CmdLine._Switches.Contains("-fingerprints") ||
                            Verse::CVarUseIncrementalBuildFingerprints.GetValueOnAnyThread();

    bool bUseFingerprintsDebugging = CmdLine._Switches.Contains("-fingerprints-debugging");
    // The dependency re-check rebuilds the library and every test script a second time, so only variants that ask for it
    // pay for it; BPVM builds fingerprint by default, which would otherwise put every BPVM variant through it.
    const bool bTestFingerprints = CmdLine._Switches.Contains("-test-fingerprints");
    if (bTestFingerprints)
    {
        bUseFingerprints = true;
    }
    if ((bUseFingerprints || bUseFingerprintsDebugging))
    {
        Verse::CVarUseIncrementalBuildFingerprints.AsVariable()->Set((int32)bUseFingerprints +
                                                                     (int32)bUseFingerprintsDebugging);
    }
    else
    {
        Verse::CVarUseIncrementalBuildFingerprints.AsVariable()->Set(0);
    }

    GState.bTraceTests = CmdLine._Switches.Contains("-trace-tests");

    GState.bVerbose = CmdLine._Switches.Contains("v") || CmdLine._Switches.Contains("-verbose");

    // This is to test what happens when the compiler or runtime are invoked in a FP environment
    // with problematic settings.
    UE::SetProblematicFloatingPointStateForTesting();

    GState.bAmalgamateDigests = CmdLine._Switches.Contains("-amalgamate-digests");
    GState.bStopAfterSemanticAnalysis = false;

    FDelegateHandle VerseProfileEventDelegateHandle;
    if (GState.bVerbose)
    {
        // Output profile events to the console
        VerseProfileEventDelegateHandle =
            FVerseProfilingDelegates::OnEndProfilingEvent.AddStatic(VerseLegacy::ReportVerseProfileEvents);
    }

    // Link profile events to the profile support utils
    verse::ProfUtils::Register();

    ISolarisModule::EReportVerseRuntimeErrors ReportRuntimeErrors =
        CmdLine._Switches.Contains("-report-runtime-errors") ? ISolarisModule::EReportVerseRuntimeErrors::Always
                                                             : ISolarisModule::EReportVerseRuntimeErrors::Never;
    Verse::CVarReportVerseRuntimeErrors->Set(static_cast<int32>(ReportRuntimeErrors));

    FDelegateHandle VerseRuntimeErrorDelegateHandle =
        FVerseRuntimeErrorDelegates::OnVerseRuntimeError.AddStatic(VerseLegacy::HandleVerseRuntimeError);

    GState.bUpdateLocalizationReferenceFiles = CmdLine._Switches.Contains("-update-localization-reference-files");

    const bool bLoop = CmdLine._Switches.Contains("-loop");

    if (CmdLine._Switches.Contains("-enable-bp-verse"))
    {
        GState.Dialect = VerseLegacy::EVerseDialect::BPVerse;
    }

    // Call GetDiagnosticFromReferenceCode to make sure the glitch reference code->EDiagnostic map validation is
    // being hit by our tests.
    VerseLegacy::GetDiagnosticFromReferenceCode(VerseLegacy::GetDiagnosticInfo(VerseLegacy::EDiagnostic::Ok).ReferenceCode);
    if (CmdLine._Switches.Contains("-help"))
    {
        AlwaysLog("Usage: VerseTestScriptCmd"
                  " [--verbose|-v]"
                  " [--help|-h]"
                  " [--disable-fingerprints]"
                  " [--fingerprints]"
                  " [--fingerprints-debugging]"
                  " [--test-fingerprints]"
                  " [--print-vst]"
                  " [--print-ast]"
                  " [--print-ir]"
#if WITH_VERSE_BPVM
                  " [--print-disassembly]"
                  " [--test-disassembly]"
                  " [--debug-function-report]"
#else
                  " [--wait-for-debugger [--debugger-psk=<hex>]|--enable-debugger]"
                  " [--dump-bytecode]"
                  " [--trace]"
                  "   [--single-step]"
                  "   [--func-list=\"Func1,Func2,...]\""
                  "   [--skip-module-top-level-trace]"
                  " [--sample[=<path-to-utrace>]]"
                  "   [--sample-interval-us=<100..2000>]"
                  "   [--sample-precise]"
                  " [--[enable|disable]-bytecode-regalloc]"
                  " [--uobject-probability=<value_from_0_to_1>]"
                  " [--uobject-leniency]"
#endif
                  " [--trace-tests]"
                  " [--autortfm-runtime=(disabled|failure|everywhere)]"
                  " [--framework]"
                  " [--amalgamate-digests]"
                  " [--enable-bp-verse]"

                  " [--qualify-identifiers]"
                  " [--print-qualified-code]"
                  " [--print-persistence-snapshot]"

                  " [--max-num-persistent-vars=N]"
                  " [--report-runtime-errors]"
                  " [--update-localization-reference-files]"
#if UE_AUTORTFM
                  " [--run-disabled-tests]"
#endif
#if AUTORTFM_SANITIZER
                  " [--autortfm-sanitizer-record-closed-write-callstacks]"
                  " [--autortfm-sanitizer-warn]"
#endif
                  " [--verbose|-v]"
                  " [--loop]"
                  " [--help]"
                  " <versetest_path>*\n\n"
                  "Options:\n\n"

                  "--verbose: Enables detailed logging output while the tests are running.\n\n"
                  "--help: Shows this message.\n\n"

                  "--test-disassembly: Enables disassembly of functions as they are generated. Helps to check if "
                  "bytecode being generated is possibly malformed.\n\n"
                  "--print-disassembly: Same as `test-disassembly`, but also outputs the disassembly information "
                  "to `stdout`. Implies `--test-disassembly`. WARNING: This can result in really long output!\n\n"
                  "--framework : Makes the framework packages visible to the tests.\n\n"
                  "--amalgamate-digests : Enables amalgamation of digests generated and tries to compile it, along "
                  "with writing the output to `stdout`.\n\n"
                  "--enable-bp-verse : Compiles every test build with the BPVerse dialect.\n\n"
                  "--test-fingerprints : Checks that plugin and asset dependencies survive an incremental rebuild "
                  "after the project build and after each test script. Implies fingerprints-on.\n\n"
                  "--qualify-identifiers : Enables automatically qualifying all un-qualified identifiers and "
                  "running the tests against those sources to verify.\n\n"
                  "--print-qualified-code : Only used together with `--qualify-identifiers`, in which case it "
                  "prints the qualified code.\n\n"
                  "--print-persistence-snapshot : Makes every `assert_persistence_snapshot` block also print "
                  "how this build encodes its `expected`, between @@PERSISTENCE_SNAPSHOT_BEGIN <vmodule> and "
                  "@@PERSISTENCE_SNAPSHOT_END markers. Used by `Dev.py test persistence-capture "
                  "--capture-fn-version <N>` to record a new per-release snapshot. The "
                  "`deserialized` asserts still run; the `encodes` check is skipped.\n\n"
                  "--max-num-persistent-vars=N : Maximum number of persistent `var`s a `Source` package may "
                  "declare, defaulting to 4 for this tool. `Dev.py test persistent-var-limits` runs each file "
                  "under `NegativeTests/PersistentVarLimits` at the limit its header names; running them by "
                  "hand at the default will not reproduce what they assert.\n\n"
                  "--report-runtime-errors : If specified, each Verse runtime errors will generate a XML file that "
                  "is compatible with `CrashReportClient`.\n\n"
#if AUTORTFM_SANITIZER
                  "--autortfm-sanitizer-record-closed-write-callstacks : Capture the callstacks for writes "
                  "performed in the closed. Aids in debugging of sanitizer failures.\n"
                  "--autortfm-sanitizer-warn : Warn instead of erroring and aborting on first sanitizer failure.\n"
#endif
        );
        ++GState.NumErrors;
    }
    else if (bRunTests)
    {
        VerboseLog("*** VerseTestScriptCmd fingerprints=%s, fingerprints-debugging=%s, "
                   "test-fingerprints=%s, print-disassembly=%s, print-vst=%s, "
                   "trace=%s, amalgamate-digests=%s, qualify-identifiers=%s, dialect=%s ***",
                   bUseFingerprints ? "YES" : "NO",
                   bUseFingerprintsDebugging ? "YES" : "NO",
                   bTestFingerprints ? "YES" : "NO",
                   bPrintDisassembly ? "YES" : "NO",
                   bPrintVst ? "YES" : "NO",
                   GState.bTraceTests ? "YES" : "NO",
                   GState.bAmalgamateDigests ? "YES" : "NO",
                   GState.bQualifyIdentifiers ? "YES" : "NO",
                   VerseLegacy::ToString(GState.Dialect));

        // Build a list of source files from the paths on the command-line by expanding directories.

        VerseLegacy::TArray<VerseLegacy::CUTF8String> SourceFilePaths;

        if (CmdLine._Tokens.Num() > 0)
        {
            for (const VerseLegacy::CUTF8String& Token : CmdLine._Tokens)
            {
                VerseLegacy::CUTF8String NormalizedPath = VerseLegacy::FilePathUtils::NormalizePath(Token);
                SourceFilePaths.Append(EnumerateTestScripts(NormalizedPath));
            }
        }
        else if (!GOptions->GetDefaultTestsPath)
        {
            AlwaysLog("No test paths were given and this host has no default tests folder.");
            ++GState.NumErrors;
        }
        else
        {
            VerseLegacy::CUTF8String ExePath(TCHAR_TO_UTF8(*GOptions->GetDefaultTestsPath()));

            VerseLegacy::CUTF8String NormalizedPath = VerseLegacy::FilePathUtils::NormalizePath(ExePath);
            SourceFilePaths.Append(EnumerateTestScripts(NormalizedPath));
        }
#if WITH_VERSE_VM
        if (GState.bSampleEnabled)
        {
            // `-test-profiler` must read back a deterministic file, so force a file trace even if an
            // Insights auto-connection already grabbed the session.
            if (bTestSamplingProfiler && FTraceAuxiliary::IsConnected())
            {
                FTraceAuxiliary::Stop();
            }

            // Trace Verse only: disable any auto-connected/default channels first, then enable Verse.
            FTraceAuxiliary::DisableChannels();
            if (FTraceAuxiliary::IsConnected())
            {
                FTraceAuxiliary::EnableChannels(TEXT("Verse"));
            }
            else if (!GState.SampleTraceFile.IsEmpty())
            {
                GState.bSampleTraceToFile = FTraceAuxiliary::Start(
                    FTraceAuxiliary::EConnectionType::File, *GState.SampleTraceFile, TEXT("Verse"));
            }
        }
#endif

        FAutoScopedDurationTimer Timer;
        do
        {
            if (SourceFilePaths.IsFilled())
            {
                // Generate the source project
                GState.MaybeSourceProject =
                    VerseLegacy::CreateSourceProject(TEXT("VerseTestScriptCmd"),
                                               ISolarisModule::EBuildMode::Incremental);

                if (GState.MaybeSourceProject)
                {
                    // Compile the source project and generate digests for it
                    TSharedRef<ISolarisIde> SolarisIde =
                        ISolarisModule::Get().MakeDevEnvironment(GetDefaultIdeConfig());
                    SolarisIde->SetSourceProject(*GState.MaybeSourceProject);

                    FSolIdeBuildSettings BuildSettings{.bGenerateDigests = true,
                                                       .bGenerateCode = true,
                                                       .bQualifyIdentifiers = GState.bQualifyIdentifiers,
                                                       .bPrintQualifiedCode = GState.bPrintQualifiedCode,
                                                       .bVerbose = GState.bVerbose};
                    BuildSettings.bGenerateAutoRTFMBytecode = bGenerateAutoRTFMBytecode;
                    BuildSettings.Dialect = GState.Dialect;
                    VerseLegacy::SBuildParams BuildParams{._Dialect = BuildSettings.Dialect,
                                                    ._bGenerateDigests = BuildSettings.bGenerateDigests,
                                                    ._bGenerateCode = BuildSettings.bGenerateCode,
                                                    ._bGenerateAutoRTFMBytecode =
                                                        BuildSettings.bGenerateAutoRTFMBytecode};
                    const TSharedRef<ISolarisIdeDiagnostics> Diagnostics = MakeIdeDiagnostics(
                        [](const FSolDiagnostic& Diagnostic) { VerseLegacy::ReportSolDiagnostic(Diagnostic); });

                    if (SolarisIde->BuildAll(BuildSettings, Diagnostics))
                    {
                        IVerseModule::Get(); // To run VerseModule::StartupModule(). TODO: this is hacky.

                        if (bTestFingerprints)
                        {
                            TestIncrementalDependencies(
                                SolarisIde, *GState.MaybeSourceProject, BuildParams, BuildSettings, {});
                        }
                        else
                        {
                            ISolarisModule::Get().IncrementalizeProjectSource(*GState.MaybeSourceProject,
                                                                              BuildParams);
                        }
                        // Run all the test scripts.
                        for (const VerseLegacy::CUTF8String& SourceFilePath : SourceFilePaths)
                        {
                            if (VerseLegacy::FilePathUtils::IsPathRelative(SourceFilePath))
                            {
                                VerseLegacy::CUTF8String AbsoluteSourceFilePath = VerseLegacy::FilePathUtils::NormalizePath(
                                    VerseLegacy::FilePathUtils::ConvertRelativePathToFull(SourceFilePath,
                                                                                    WorkingDirectory));
                                VerseLegacy::RunTestScript(AbsoluteSourceFilePath, bTestFingerprints);
                            }
                            else
                            {
                                VerseLegacy::RunTestScript(SourceFilePath, bTestFingerprints);
                            }
                        }
                    }
                    else
                    {
                        ++GState.NumErrors;
                        ReportError(VerseLegacy::STextRange{}, "Failed to build Verse library source project");
                    }
                }
                else
                {
                    // We assume that GetProjectSource() above will report error messages if anything goes wrong
                    ++GState.NumErrors;
                    ReportError(VerseLegacy::STextRange{}, "Missing Verse library source project");
                }
            }
            else
            {
                AlwaysLog(VerseLegacy::ELogVerbosity::Error, "error: No source files found!");
                ++GState.NumErrors;
            }
        } while (bLoop);
        Timer.Stop();

        if (!GState.NumErrors)
        {
            VerboseLog("*** Testing completed with no errors. ***");
        }
        else
        {
            AlwaysLog("*** Testing completed with %zu errors. ***", GState.NumErrors);
        }

        if (GState.NumAstNodesWithoutType > 0)
        {
            AlwaysLog("*** %zu nodes with invalid GetResultType(). ***", GState.NumAstNodesWithoutType);
        }

        VerboseLog("Processed commands:\n"
                   "  %zu assert\n"
                   "  %zu assert_valid\n"
                   "  %zu assert_valid_syntax\n"
                   "  %zu assert_runtime_error\n"
                   "  %zu assert_syntax_error\n"
                   "  %zu assert_semantic_error\n"
                   "  %zu assert_ir_error\n"
                   "  %zu assert_link_error\n"
                   "  %zu assert_link_valid\n"
                   "  %zu assert_roundtrip\n"
                   "  %zu assert_digest_generated\n"
                   "  %zu assert_used_assets\n"
                   "  %zu assert_persistence_snapshot\n"
                   "  %zu assert_bytecode\n"
                   "  %zu incremental_compilation\n"
                   "  %zu assert_fingerprint_determinism\n"
                   "  %zu assert_success_or_runtime_error\n"
                   "  %zu packages had their digests amalgamated\n"
                   "  from %d files in %.2fs.",
                   GState.NumAssertCommands,
                   GState.NumAssertValidCommands,
                   GState.NumAssertValidSyntaxCommands,
                   GState.NumAssertRuntimeErrorCommands,
                   GState.NumAssertSyntaxErrorCommands,
                   GState.NumAssertSemanticErrorCommands,
                   GState.NumAssertIrErrorCommands,
                   GState.NumAssertLinkErrorCommands,
                   GState.NumAssertLinkValidCommands,
                   GState.NumAssertRoundtripCommands,
                   GState.NumAssertDigestGeneratedCommands,
                   GState.NumAssertUsedAssetsCommands,
                   GState.NumAssertPersistenceSnapshotCommands,
                   GState.NumAssertBytecodeCommands,
                   GState.NumIncrementalCompilationCommands,
                   GState.NumAssertFingerprintDeterminismCommands,
                   GState.NumAssertOrRuntimeError,
                   GState.NumAmalgamated,
                   SourceFilePaths.Num(),
                   Timer.GetTime());
        if (!GState.bVerbose && GState.NumErrors == 0)
        {
            const bool DidRunAnyAsserts =
                (GState.NumAssertCommands + GState.NumAssertValidCommands + GState.NumAssertValidSyntaxCommands +
                 GState.NumAssertRuntimeErrorCommands + GState.NumAssertSyntaxErrorCommands +
                 GState.NumAssertSemanticErrorCommands + GState.NumAssertIrErrorCommands +
                 GState.NumAssertLinkErrorCommands + GState.NumAssertLinkValidCommands +
                 GState.NumAssertRoundtripCommands + GState.NumAssertDigestGeneratedCommands +
                 GState.NumAssertUsedAssetsCommands + GState.NumAssertPersistenceSnapshotCommands +
                 GState.NumAssertBytecodeCommands + GState.NumIncrementalCompilationCommands +
                 GState.NumAssertFingerprintDeterminismCommands +
                 GState.NumAssertOrRuntimeError) > 0;
            if (!DidRunAnyAsserts)
            {
                AlwaysLog("*** Warning: test had zero asserts in it ***");
            }
        }
        if (bDebugFunctionReport)
        {
            AlwaysLog("%s",
                      FULangConversionUtils::FStringToULangStr(
                          FVerseFunctionReport::GetRuntime().GetReadableFunctionReport())
                          .AsCString());
        }
    }
#if !WITH_VERSE_BPVM
    if (Verse::FSamplingProfiler* SamplingProfiler = Verse::GetSamplingProfiler())
    {
        SamplingProfiler->Stop();
    }
    if (GState.bSampleTraceToFile)
    {
        FEventRef TraceClosedEvent(EEventMode::ManualReset);
        const FDelegateHandle TraceClosedHandle =
            FTraceAuxiliary::OnClosed.AddLambda([&TraceClosedEvent]() { TraceClosedEvent->Trigger(); });
        FTraceAuxiliary::Stop();
        TraceClosedEvent->Wait();
        FTraceAuxiliary::OnClosed.Remove(TraceClosedHandle);
        AlwaysLog("Wrote sampling profiler trace to %s", StringCast<char>(*GState.SampleTraceFile).Get());
        if (bTestSamplingProfiler)
        {
            GState.NumErrors += FSamplingProfilerTestRunner::VerifySamplingProfilerTrace(GState.SampleTraceFile);
        }
    }
#endif

    FVerseRuntimeErrorDelegates::OnVerseRuntimeError.Remove(VerseRuntimeErrorDelegateHandle);
    if (VerseProfileEventDelegateHandle.IsValid())
    {
        FVerseProfilingDelegates::OnEndProfilingEvent.Remove(VerseProfileEventDelegateHandle);
    }
    verse::ProfUtils::Unregister();
    if (GState.bIncludeFramework)
    {
        IVersePrintModule::Get().UnregisterPrintHandler(&GTestPrintHandler);
    }
    FBlueprintCoreDelegates::OnScriptException.Remove(ScriptExceptionHandle);
    VerseLegacy::CommandLine::Reset();
}

#if IS_MONOLITHIC
namespace verse::Verse {
VERSE_API TIfNoRuntimeError<bool> CanCallerAccessEpicInternal(verse::FExecutionContext Context);
}
#endif

namespace verse {
namespace VerseTestScriptCmd {

AUTORTFM_DISABLE void ReportNativeAssertionFailure(const TCHAR* Message)
{
	VerseLegacy::ReportError(GState.CurrentAssert ? GState.CurrentAssert->_Locus : VerseLegacy::STextRange{}, TCHAR_TO_UTF8(Message));
	++GState.NumErrors;
}

void DebugPrint(const verse::string& String)
{
    AutoRTFM::Open([&String] { AlwaysLog("%s", *String); });
}

AUTORTFM_OPEN bool TestPrintScriptCallstackOpen()
{
    bool bIsValid = true;

#if UE_ENABLE_PRINT_SCRIPT_CALLSTACK
    // Only run the test if PrintScriptCallstack is enabled.
    FCaptureWarningContext WarningContext;

    ::PrintScriptCallstack();

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
    // The source positions change slightly when --qualify-identifiers is used, so we don't assert on them here.
    bIsValid &= WarningContext.HasWarningSubstring(TEXT("Verse Stack:"));
    bIsValid &=
        WarningContext.HasWarningSubstring(TEXT("(/Verse.org/Tests/VerseTestScriptCmd:)TestPrintScriptCallstack"));
    bIsValid &= WarningContext.HasWarningSubstring(TEXT("(/Verse.org/VerseTests:)RunScriptCallstackTest"));
    bIsValid &= WarningContext.HasWarningSubstring(TEXT("(/Verse.org/VerseTests/__TestScript:)assert0"));
#endif
#if WITH_VERSE_BPVM
    static_assert(DO_BLUEPRINT_GUARD,
                  "UE_ENABLE_PRINT_SCRIPT_CALLSTACK should imply at least one of WITH_VERSE_VM or DO_BLUEPRINT_GUARD.");
    bIsValid &= WarningContext.HasWarningSubstring(TEXT("Script Stack"));
    bIsValid &= WarningContext.HasWarningSubstring(TEXT("_L_2fVerse_2eorg_2fVerseTests_N_RRunScriptCallstackTest"));
#endif // DO_BLUEPRINT_GUARD
#endif // !UE_ENABLE_PRINT_SCRIPT_CALLSTACK

    return bIsValid;
}

bool TestPrintScriptCallstack() { return TestPrintScriptCallstackOpen(); }

TOptional<EVerseTrue> TestRuntimeErrorHasValidCallstack()
{
    const FString& ErrorText = GState.LastRuntimeErrorText;

    bool bIsValid = ErrorText.Contains(TEXT("ErrorRequested: A runtime error was explicitly raised from user code. "
                                            "(User Message: 'Runtime error for callstack test')"));

    // The source positions change slightly based on VM and --qualify-identifiers, so we don't assert on them here.
    bIsValid &= ErrorText.Contains(TEXT("Truncated callstack follows:"));
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
    bIsValid &= ErrorText.Contains(TEXT("(/Verse.org/Verse:)Err(:[]char)\t(Source: Unknown source location.)"));
#endif
    bIsValid &= ErrorText.Contains(
        TEXT("(/Verse.org/VerseTests:)RaiseRuntimeErrorForCallstackTest\t(Source: RuntimeErrorCallstack.versetest("));
    bIsValid &= ErrorText.Contains(TEXT("(/Verse.org/VerseTests/__TestScript:)assert0\t("));

    return bIsValid ? TOptional{EVerseTrue::Value} : NullOpt;
}

TOptional<EVerseTrue> TestComputationLimitHasValidCallstack()
{
    const FString& ErrorText = GState.LastRuntimeErrorText;

    bool bIsValid = true;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
    bIsValid &= ErrorText.Contains(TEXT("ErrRuntime_ComputationLimitExceeded: The runtime terminated prematurely "
                                        "because Verse code took too long to execute within a single server tick."));
#endif
#if WITH_VERSE_BPVM
    bIsValid &= ErrorText.Contains(TEXT("ErrRuntime_InfiniteLoop: The runtime terminated prematurely because Verse "
                                        "code was running in an infinite loop."));
#endif

    // The leaf frame's line is wherever the watchdog happened to interrupt the loop, so only its function is checked.
    // The source positions change slightly based on VM and --qualify-identifiers, so we don't assert on them here.
    bIsValid &= ErrorText.Contains(TEXT("Truncated callstack follows:"));
    bIsValid &=
        ErrorText.Contains(TEXT("(/Verse.org/VerseTests:)SpinForCallstackTest\t(Source: ComputationLimit.versetest("));
    bIsValid &=
        ErrorText.Contains(TEXT("(/Verse.org/VerseTests:)HangForCallstackTest\t(Source: ComputationLimit.versetest("));
    bIsValid &= ErrorText.Contains(TEXT("(/Verse.org/VerseTests/__TestScript:)assert0\t("));

    return bIsValid ? TOptional{EVerseTrue::Value} : NullOpt;
}

EVerseFalse DebugUnreachable()
{
    ULANG_ERRORF("DebugUnreachable was called.");
    ULANG_UNREACHABLE();
}

bool TestCanCallerAccessEpicInternalFromNative()
{
    // Invoke through the <native_callable> stub so the call dispatches through the VM (pushing the shim
    // frame), matching the stack shape of a Verse caller.
#if IS_MONOLITHIC
    return verse::Verse::CanCallerAccessEpicInternal(verse::FExecutionContext::GetActiveContext()).GetValue();
#else
    RAISE_VERSE_RUNTIME_ERROR_FORMAT(::Verse::ERuntimeDiagnostic::ErrRuntime_NativeInternal,
        TEXT("`TestCanCallerAccessEpicInternalFromNative` needs the Verse module linked into this binary."));
    return false;
#endif
}

FVerseResult NextTick(TVerseCall<void> Call)
{
    verse::CoroUtils::LogEvent(">");
    GState.TickQueue.Enqueue(MoveTemp(Call));
    return FVerseResult::Suspend();
}

TArray<verse::string> DebugStackTrace()
{
    TArray<FSolMethodDiagnosticLocus> Diagnostics;
    ::Verse::GetCallstack(Diagnostics, ::Verse::ECallstackOptions::Default);
    int32 FrameIndex = 0;

#if WITH_VERSE_VM
    // Skip over the `DebugStackTrace` native frame at the start of the trace.
    // (BPVM doesn't show native frames in its stack crawls, so it doesn't need to skip over anything.)
    ++FrameIndex;
#endif

    TArray<verse::string> Result;
    Result.Reserve(Diagnostics.Num() - FrameIndex);
    for (; FrameIndex < Diagnostics.Num(); ++FrameIndex)
    {
        const FSolMethodDiagnosticLocus& Frame = Diagnostics[FrameIndex];
        const FString& FrameIdentifier = !Frame.FunctionName.IsEmpty() ? Frame.FunctionName : Frame.Location.FilePath;
        FString Locus = Frame.Location.RowSpan.X
                            ? FString::Printf(TEXT("%s:%d"), *FrameIdentifier, Frame.Location.RowSpan.X)
                            : FrameIdentifier;
        Result.Add(FStringToVerseString(Locus));
    }
    return Result;
}

FVerseValue ToComparable(FVerseValue const& Any) { return Any; }

FVerseValue MakeNull(verse::type t)
{
    check(!t.IsNullUnsafeDoNotUse());
    return FVerseValue(TObjectPtr<UObject>(nullptr));
}

FVerseValue MakeNullFunction()
{
#if WITH_VERSE_VM
    return FVerseValue(FVerseValue::EConstruct::UninitializedValue);
#else
    FVerseFunction Function(verse::FExecutionContext::GetActiveContext(), nullptr, NAME_None);
    return FVerseValue(Function);
#endif
}

void TestForEachSubobject(const FVerseValue& Value, TVerseFunction<void(const FVerseValue&)> Callback)
{
#if !WITH_VERSE_VM
    Value.GetType().ForEachSubobject(Value.GetDataPointer(), [Callback](const UObject* Object) {
        Callback(verse::FExecutionContext::GetActiveContext(), FVerseValue(TObjectPtr<const UObject>(Object)));
    });
#endif
}

int64 ToUtf8CodeUnit(verse::char8 Char) { return static_cast<int64>(Char); }
int64 ToUnicodeCodePoint(verse::char32 Char) { return static_cast<int64>(Char); }

verse::char8 ToChar(int64 CodeUnit)
{
    check(CodeUnit >= 0 && CodeUnit <= UINT8_MAX);
    return static_cast<verse::char8>(CodeUnit);
}

verse::char32 ToChar32(int64 CodePoint)
{
    check(CodePoint >= 0 && CodePoint <= 0x10ffff);
    return static_cast<verse::char32>(CodePoint);
}

int64 ToInteger(const verse::string& Value) { return FCStringUtf8::Atoi(*Value); }

TOptional<EVerseTrue> IsAutoRTFMEnabled()
{
    return AutoRTFM::ForTheRuntime::IsAutoRTFMRuntimeEnabled() ? TOptional{EVerseTrue::Value} : NullOpt;
}

TOptional<EVerseTrue> IsAutoRTFMRetryEnabled()
{
    return AutoRTFM::ForTheRuntime::GetRetryTransaction() !=
                   AutoRTFM::ForTheRuntime::EAutoRTFMRetryTransactionState::NoRetry
               ? TOptional{EVerseTrue::Value}
               : NullOpt;
}

FVerseResult RunGCFull(TVerseCall<void> Call)
{
    GState.NextTickGC = SState::ENextTickGC::Full;
    return NextTick(MoveTemp(Call));
}

TOptional<EVerseTrue> IsUObject(const FVerseValue& Value)
{
    return Value.IsUObject() ? TOptional{EVerseTrue::Value} : NullOpt;
}

double GetCVarUObjectProbability()
{
#if WITH_VERSE_VM
    return ::Verse::GUObjectProbability;
#else
    return 1.0;
#endif
}

int64 TestConvergesConstructorFunction(int64 X) { return X; }

} // namespace VerseTestScriptCmd
} // namespace verse

namespace UE::VerseTestScript
{
AUTORTFM_DISABLE size_t Run(int32 ArgC, TCHAR* ArgV[], const FOptions& Options)
{
    TGuardValue<const FOptions*> OptionsGuard(GOptions, &Options);
    RunVerseTestScriptCmd(ArgC, ArgV);
    const size_t NumErrors = GState.NumErrors;
    GState.~SState();
    new (&GState) SState();
    return NumErrors;
}
} // namespace UE::VerseTestScript

IMPLEMENT_MODULE(FDefaultModuleImpl, VerseTestScriptCore)
#endif // VERSE_TEST_SCRIPT_RUNTIME
