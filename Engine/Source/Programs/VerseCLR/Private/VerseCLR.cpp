// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseCLR.h"
#include "AutoRTFM/AutoRTFMUE.h"
#include "AutoRTFM/AutoRTFMTestingUE.h"
#include "HAL/PlatformCrashContext.h"
#include "ISolarisIde.h"
#include "ISolarisModule.h"
#include "IVerseModule.h"
#include "Misc/FileHelper.h" // for FFileHelper
#include "Misc/ScopeExit.h"  //for ON_SCOPE_EXIT
#include "ScriptDisassembler.h"
#include "SolBuildDiagnostic.h"
#include "ULangUEUtils.h" // for FULangConversionUtils
#include "UObject/ReachabilityAnalysis.h"
#include "VerseVM/VVMCVars.h"
#include "VerseCLRLog.h"
#include "VerseCLR.gen.h"
#include "VerseCLR.gen.ipp"
#include "uLang/Common/Common.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/Common/Text/StringUtils.h"
#include "uLang/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "uLang/Semantics/AstPrinter.h"
#include "uLang/Syntax/VstNode.h"
#include "uLang/Toolchain/CommandLine.h"
#include "uLang/Toolchain/Toolchain.h"
#include "VerseCLR.create_field_test_class.gen.ipp"

#include <errno.h>  // for errno
#include <stdio.h>  // for vsprintf(), FILENAME_MAX
#include <string.h> // for strerror()

// interactive mode
#include <iostream>
#include <string>

ULANG_THIRD_PARTY_INCLUDES_START
#include "Blueprint/BlueprintExceptionInfo.h"
#include "HAL/ExceptionHandling.h"
#include "HAL/IConsoleManager.h"
#include "HAL/PlatformMisc.h"
#include "Misc/AssertionMacros.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "ProfilingDebugging/ScopedTimers.h"
#include "UObject/Script.h"
ULANG_THIRD_PARTY_INCLUDES_END

#include "Commands/CommandsStorage.h"
#include "Commands/ExecuteFunctionCommand.h"
#include "InteractiveMode.h"

ULANG_THIRD_PARTY_INCLUDES_START

#include "MainLoopSteps.inl" // AddProgramSteps and the step tables it adds
ULANG_THIRD_PARTY_INCLUDES_END

IMPLEMENT_PROGRAM_MODULE(VerseCLR, "VerseCLR");

namespace VerseCLRLog
{
    bool GLogMode = true;
}

namespace {

const uLang::CUTF8String*
CommandLineFindSwitch(const uLang::TArray<uLang::CUTF8String>& Switches, const uLang::CUTF8StringView& SwitchName, int32* DataPosition)
{
    *DataPosition = uLang::IndexNone;
    return Switches.FindByPredicate(
        [&DataPosition, &SwitchName](const uLang::CUTF8String& Switch) {
            *DataPosition = Switch.ToStringView().Find(SwitchName);
            if (*DataPosition != uLang::IndexNone)
            {
                *DataPosition += SwitchName.ByteLen();
                if (Switch.ToStringView().SubView(*DataPosition).StartsWith("="))
                {
                    *DataPosition += 1;
                    return true;
                }
            }
            return false;
        });
}

bool CommandLineIsSwitchExist(const uLang::CUTF8String* CLSwitch)
{
    return CLSwitch != nullptr && CLSwitch->IsFilled();
}

AUTORTFM_DISABLE TPair<bool, uLang::CUTF8String> CommandLineExtractSwitchValue(const uLang::CUTF8StringView& Name)
{
    int32 Position = uLang::IndexNone;
    const uLang::CUTF8String* FilterSwitch =
        CommandLineFindSwitch(uLang::CommandLine::Get()._Switches, Name, &Position);
    if (CommandLineIsSwitchExist(FilterSwitch))
    {
        return {true, FilterSwitch->ToStringView().SubView(Position)};
    }
    return {uLang::CommandLine::Get()._Switches.Contains(Name), ""};
}


inline void LogFunction(uLang::ELogVerbosity Verbosity, const uLang::CUTF8String& S) {
    switch (Verbosity)
    {
    case uLang::ELogVerbosity::Error:
        VerseCLRLog::ErrorLog("%s", S.AsCString());
        break;
    case uLang::ELogVerbosity::Warning:
        VerseCLRLog::AlwaysLog("%s", S.AsCString());
        break;
    case uLang::ELogVerbosity::Display:
        VerseCLRLog::AlwaysLog("%s", S.AsCString());
        break;
    case uLang::ELogVerbosity::Log:
        VerseCLRLog::Log("%s", S.AsCString());
        break;
    case uLang::ELogVerbosity::Verbose:
        VerseCLRLog::VerboseLog("%s", S.AsCString());
        break;
    }
};

static bool bHadRuntimeError;
void OnScriptException(const UObject* /*obj*/, const struct FFrame& /*f*/, const FBlueprintExceptionInfo& info)
{
    VerseCLRLog::ErrorLog("OnScriptException: %s", FULangConversionUtils::FStringToULangStr(info.GetDescription().ToString()).AsCString());
    bHadRuntimeError = true;
}

AUTORTFM_DISABLE void PrintInvokeResult(const CmdRunner::ExecuteFunctionResult& Result)
{
    if (Result.IsOk())
    {
        if (!Result.ResultString.IsEmpty())
        {
            VerseCLRLog::AlwaysLog("%s", Result.ResultString.AsCString());
        }
    }
    else if (Result.IsWarning() || Result.IsNotification())
    {
        VerseCLRLog::Log("%s", Result.ResultString.AsCString());
    }
    else
    {
        VerseCLRLog::ErrorLog("%s", Result.ResultString.AsCString());
    }
}

AUTORTFM_DISABLE uLang::TModularFeatureRegHandle<CmdRunner::CVerseScriptVstFilter> CreateVstFilterHandler(bool bPrintVst)
{
    return {bPrintVst, LogFunction};
}

AUTORTFM_DISABLE CmdRunner::CProgramBuilder CreateProgramBuilder()
{
    return {[](const uLang::TSRef<uLang::SGlitch>& Glitch) {
        VerseCLRLog::ErrorLog("Build Failure: %s", Glitch->AsFormattedString().AsCString());
    }};
}

uLang::CUTF8String RunResultToString(CmdRunner::RunResult Result)
{
    switch (Result)
    {
    case CmdRunner::RunResult::Ok:
        return "No failures";
    case CmdRunner::RunResult::InvalidArguments:
        return "Provided arguments are invalid";
    case CmdRunner::RunResult::ProjectDoesNotExist:
        return "Project does not exist";
    case CmdRunner::RunResult::FunctionDoesNotExist:
        return "Function does not exist";
    case CmdRunner::RunResult::InvalidProject:
        return "Project is incorrect";
    case CmdRunner::RunResult::CompilationFailed:
        return "Compilation failed";
    case CmdRunner::RunResult::ErrorInExecute:
        return "Runtime verse error";
    case CmdRunner::RunResult::Max:
        break;
    default:
        break;
    }
    return uLang::CUTF8String("Unknown issue: %d", int(Result));
}
}

namespace CmdRunner {
class AUTORTFM_DISABLE SetLogCommand : public TCommand<SetLogCommand>
{
public:
    static constexpr const char* NAME = "log";
    static constexpr const char* DESCRIPTION = "Set log level. Choose from: verbose, display, none, warning, and error.";
    RunResult Invoke(uLang::TSRef<CommandContext>& RunContext) override
    {
        // Convert arg value to uppercase so we can do string comparison
        uLang::CUTF8String VerboseArgumentValue = ToUpper(CommandLineExtractSwitchValue("-log").Value);

        uLang::ELogVerbosity NewVerbosityLevel = uLang::ELogVerbosity::Verbose;

        if (VerboseArgumentValue == "VERBOSE")
        {
            NewVerbosityLevel = uLang::ELogVerbosity::Verbose;
        }
        else if (VerboseArgumentValue == "DISPLAY")
        {
            NewVerbosityLevel = uLang::ELogVerbosity::Display;
        }
        else if (VerboseArgumentValue == "NONE")
        {
            // NONE is a special logging case specifically for VerseCLR.exe where only VerseCLR output gets printed to console.
            // The verbosity level is still "display" because the output of VerseCLR gets printed to console, but none of the VerseCLR logging gets printed.
            VerseCLRLog::GLogMode = false;
            NewVerbosityLevel = uLang::ELogVerbosity::Display;
        }
        else if (VerboseArgumentValue == "WARNING")
        {
            NewVerbosityLevel = uLang::ELogVerbosity::Warning;
        }
        else if (VerboseArgumentValue == "ERROR")
        {
            NewVerbosityLevel = uLang::ELogVerbosity::Error;
        }
        else
        {
            VerseCLRLog::ErrorLog("Invalid log level specified. Choose from (verbose, display, none, warning, error)");
            return RunResult::InvalidArguments;
        }

        uLang::SetGlobalVerbosity(NewVerbosityLevel);

        return RunResult::Ok;
    };
};

// Only desktop builds have someone at a terminal to type into the prompt.
#if PLATFORM_DESKTOP
class AUTORTFM_DISABLE InteractiveCommand : public TCommand<InteractiveCommand>
{
public:
    static constexpr const char* NAME = "interactive";
    static constexpr const char* DESCRIPTION = "Trigger an interactive mode";

    InteractiveCommand(CommandsStorage& CommandsRef)
        : _CommandsRef(CommandsRef) {}

    Access GetAccessLevel() const override { return Access::CommandLine; }

    RunResult Invoke(uLang::TSRef<CommandContext>& RunContext) override
    {
        if (uLang::TSPtr<Context> ThisContext = RunContext.As<Context>())
        {
            InteractiveMode Im(_CommandsRef, ThisContext->_ProjectContext);
            VerseCLRLog::AlwaysLog("Type ? or /help to print help.");
            std::string StdUserInput;
            while (true)
            {
                std::cout << "< ";
                std::getline(std::cin, StdUserInput);
                if (!Im.HandleInput(StdUserInput.c_str()))
                {
                    return RunResult::Ok;
                }
            }
        }
        return RunResult::InvalidArguments;
    }

private:
    CommandsStorage& _CommandsRef;
};
#endif // PLATFORM_DESKTOP

struct AUTORTFM_DISABLE ExecuteTargetContext : public ProjectCommandContext
{
    ExecuteTargetContext(const uLang::TSRef<ProjectContext>& PrjCtx, const uLang::CUTF8String& String)
        : ProjectCommandContext(PrjCtx)
    {
        uLang::CUTF8String ArgumentsCmdValue = CommandLineExtractSwitchValue("-args").Value;
        _UserTargets.Append(CmdRunner::GenerateInputTargets(String, ArgumentsCmdValue, PrjCtx->GetProgramBuilder()));
    }

    uLang::TArray<CmdRunner::TInputTarget> _UserTargets;
};

class AUTORTFM_DISABLE TargetCommand : public TCommand<TargetCommand>
{
public:
    static constexpr const char* NAME = "target";
    static constexpr const char* DESCRIPTION = "Clone of --do for command line triggering with --args";

    using Context = ExecuteTargetContext;

    TargetCommand(CommandsStorage& CommandsRef) : _CommandsRef(CommandsRef) {}

    Access GetAccessLevel() const override { return Access::CommandLine; }

    RunResult Invoke(uLang::TSRef<CommandContext>& RunContext) override
    {
        if (uLang::TSPtr<Context> ThisContext = RunContext.As<Context>())
        {
            CmdRunner::RunResult ExecuteResult = _CommandsRef.Invoke<CmdRunner::ExecuteFunctionCommand>(
                ThisContext->_ProjectContext, uLang::Move(ThisContext->_UserTargets));
            return ExecuteResult;
        }
        return RunResult::InvalidArguments;
    }

private:
    CommandsStorage& _CommandsRef;
};
}

AUTORTFM_DISABLE int GuardedMain(int argc, char* argv[]);
AUTORTFM_DISABLE CmdRunner::RunResult SolarisMain();
AUTORTFM_DISABLE bool ExecuteFunction(const CmdRunner::FunctionToCall& VerseFunction,
                                      const uLang::TArray<CmdRunner::VerseArgument>& Arguments);

#if PLATFORM_ANDROID || PLATFORM_IOS
// Android and IOS: the startup file in Private/<Platform> calls this (TestActivity's runTests, or a thread once UIKit has launched the app).
#define main VerseCLRMain
#endif
AUTORTFM_DISABLE int main(int argc, char* argv[])
#if PLATFORM_ANDROID || PLATFORM_IOS
#undef main
#endif
{
    AutoRTFM::Testing::PrintCallstackOnCrash(/* 30 min timeout */ 60 * 30);

    // Causes FApp:IsUnattended()=true, which prevents the crash reporter from popping up a dialog.
    GIsAutomationTesting = true;

    // SetHandler(nullptr) sets up default behavior for Linux and Mac interfacing with CrashReportClient
    FPlatformCrashContext::SetHandler(nullptr);

    GIsGuarded = true;
    return GuardedMain(argc, argv);
}

AUTORTFM_DISABLE int GuardedMain(int argc, char* argv[])
{
#if WITH_EDITORONLY_DATA
    GIsEditor = true;
#endif
    CmdRunner::RunResult Result = CmdRunner::RunResult::Ok;

    // Only log fatal commands from LogAssetRegistry (otherwise stdout gets a little spammed). The editor preview platforms'
    // config hierarchies are never used here, so skip loading them on every run.
    using namespace UE::MainLoop;
    FContext LoopContext(FCommandLine::BuildFromArgV(nullptr, argc, argv, "-NOCONSOLE -LogCmds=\"LogAssetRegistry Fatal\" -AssetGatherAll=0 -AssetGatherSync=1 -NoPreviewPlatforms"));
    FLoop Loop(LoopContext);
    AddProgramSteps(Loop, { Steps::PluginsPostConfigInit, Steps::EnginePreExit, Steps::EarlyModuleUnload });
    if (!Loop.Init())
    {
        VerseCLRLog::ErrorLog("%s","Failed to initialize the engine"); // uLang not initialized yet here
        return LoopContext.GetExitCode();
    }
    {
        FGCObject::StaticInit();

        // Loading the Solaris module initializes the uLang system params for UE integration.
        ISolarisModule& SolarisModule = ISolarisModule::Get();
        //FModuleManager::LoadModuleChecked<IModuleInterface>(FName(TEXT("VerseSimulationMetadata")));

        uLang::CommandLine::Init(argc, argv);

#if WITH_VERSE_VM
        Verse::CVarEnableVerseUnions->Set(true, ECVF_SetByCommandline);
        Verse::CVarEnableReactiveProgramming->Set(true, ECVF_SetByCommandline);
#endif
        Verse::CVarEnableMapRemoval->Set(true, ECVF_SetByCommandline);

        static constexpr char AutoRTFMRuntimeText[] = "-autortfm-runtime=";
        const uLang::CUTF8String* AutoRTFMRuntimeOption = uLang::CommandLine::Get()._Switches.FindByPredicate(
            [](const uLang::CUTF8String& Switch) { return Switch.ToStringView().StartsWith(AutoRTFMRuntimeText); });
        if (AutoRTFMRuntimeOption)
        {
            const uLang::CUTF8String AutoRTFMRuntimeValue = **AutoRTFMRuntimeOption + (sizeof(AutoRTFMRuntimeText) - 1);
            if (AutoRTFMRuntimeValue == "disabled")
            {
                AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_ForcedDisabled);
            }
            else if (AutoRTFMRuntimeValue == "everywhere")
            {
                AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_Enabled);
            }
            else
            {
                VerseCLRLog::ErrorLog("Unknown value for option '%s'", AutoRTFMRuntimeOption->AsCString());
            }
        }
        else
        {
            // Always enable AutoRTFM for testing when its compile on.
            AutoRTFM::ForTheRuntime::SetAutoRTFMRuntime(AutoRTFM::ForTheRuntime::EAutoRTFMEnabledState::AutoRTFM_Enabled);
        }

        // We don't want to trigger ensure's on abort because we might be testing that..
        AutoRTFM::ForTheRuntime::SetEnsureOnInternalAbort(false);

        SetIncrementalReachabilityAnalysisEnabled(true);

        Result = SolarisMain();
    }

    if (uLang::CommandLine::Get()._Switches.Contains("-pauseonexit"))
    {
        VerseCLRLog::AlwaysLog("Press any key to continue..");
        getchar();
    }

    // Shut the engine down gracefully.
    RequestEngineExit(TEXT("VerseCLR completed."));
    Loop.Exit();

    const int ExitCode = int(Result);
    if (FParse::Param(FCommandLine::Get(), TEXT("PrintExitCode")))
    {
        // For launchers that don't report the program's exit code.
        fflush(stderr);
        printf("\nVerseCLR exited with code %d\n", ExitCode);
        fflush(stdout);
    }
    return ExitCode;
}

// Filter to print the AST.
class AUTORTFM_DISABLE CPrintIrFilter : public uLang::IPostIrFilter
{
public:
    CPrintIrFilter(bool bPrintIr) : _bPrintIr(bPrintIr) {}

    //~ Begin IPostIrFilter interface
    virtual void FilterIr(const uLang::TSRef<uLang::CSemanticProgram>& IrResult,
                          const uLang::SBuildContext& BuildContext,
                          const uLang::SProgramContext& ProgramContext) override;
    //~ End IPostVstFilter interface
private:
    const bool _bPrintIr;
};

void CPrintIrFilter::FilterIr(const uLang::TSRef<uLang::CSemanticProgram>& Program,
                              const uLang::SBuildContext& BuildContext,
                              const uLang::SProgramContext& ProgramContext)
{
    if (_bPrintIr)
    {
        VerseCLRLog::AlwaysLog("%s", PrintAst(*Program, *Program->GetIrProject()).AsCString());
    }
}

CmdRunner::RunResult SolarisMain()
{
    // Loading the Solaris module initializes the uLang system params for UE integration.
    ISolarisModule& SolarisModule = ISolarisModule::Get();

    // Set the maximum execution time to an arbitrarily high limit.
    FBlueprintCoreDelegates::SetScriptMaximumLoopIterations(INT32_MAX);
    IConsoleVariable* HangDetectionThresholdCVar =
        IConsoleManager::Get().FindConsoleVariable(TEXT("verse.HangDetectionThresholdSeconds"));
    ULANG_ASSERTF(HangDetectionThresholdCVar,
                    "verse.HangDetectionThresholdSeconds console variable not found. Did its name change?");
    if (HangDetectionThresholdCVar &&
        (HangDetectionThresholdCVar->GetFlags() & ECVF_SetByMask) == ECVF_SetByConstructor)
    {
        HangDetectionThresholdCVar->Set(10000000.0f);
    }

    const bool bPrintIr = uLang::CommandLine::Get()._Switches.Contains("-print-ir");
    uLang::TModularFeatureRegHandle<CPrintIrFilter> PrintIrFilterRegistration(bPrintIr);

    // Register VerseCLR's BPVM exception handler.
    FBlueprintCoreDelegates::OnScriptException.AddStatic(&OnScriptException);

    const bool bPrintVst = uLang::CommandLine::Get()._Switches.Contains("-print-vst");
    uLang::TModularFeatureRegHandle<CmdRunner::CVerseScriptVstFilter> CVerseScriptVstFilter =
        CreateVstFilterHandler(bPrintVst);
    uLang::TSRef<CmdRunner::ProjectContext> ProjectContext =
        uLang::TSRef<CmdRunner::ProjectContext>::New(uLang::Move(CVerseScriptVstFilter), CreateProgramBuilder());

    // keep in order
    CmdRunner::CommandsStorage Commands;
    Commands.Insert<CmdRunner::SetLogCommand>();
    Commands.Insert<CmdRunner::UnknownCommand>(LogFunction);
    Commands.Insert<CmdRunner::SetTraceExecutionCommand>();
    Commands.Insert<CmdRunner::SetPrintDisassemblyCommand>();
    Commands.Insert<CmdRunner::SetDebugFunctionReportCommand>();

    Commands.Insert<CmdRunner::SetDumpBytecodeCommand>();
    Commands.Insert<CmdRunner::SetAllowDebuggingCommand>();
#if !WITH_VERSE_BPVM
    Commands.Insert<CmdRunner::SetAllowSamplingCommand>();
#endif

    Commands.Insert<CmdRunner::OpenCommand>(LogFunction);
    Commands.Insert<CmdRunner::BuildCommand>(LogFunction);

    Commands.Insert<CmdRunner::DescribeCommand>(LogFunction);
    Commands.Insert<CmdRunner::ListCommand>(LogFunction);
    Commands.Insert<CmdRunner::ExecuteFunctionCommand>(PrintInvokeResult);
    Commands.Insert<CmdRunner::TargetCommand>(Commands);
#if PLATFORM_DESKTOP
    Commands.Insert<CmdRunner::InteractiveCommand>(Commands);
#endif

    uLang::TArray<uLang::TSRef<CmdRunner::Command>> CommandsWithHelp;
    Commands.ForEachCommand([&](const uLang::TSRef<CmdRunner::Command>& Object) {
        CommandsWithHelp.Add(Object);
        return true;
    });
    Commands.Insert<CmdRunner::HelpCommand>(uLang::Move(CommandsWithHelp), LogFunction);

    // remove after a few revisions
    TPair<bool, uLang::CUTF8String> VProjectValue = CommandLineExtractSwitchValue("-vproject");
    TPair<bool, uLang::CUTF8String> VerseFileValue = CommandLineExtractSwitchValue("-versefile");
    if (VProjectValue.Key || VerseFileValue.Key)
    {
        VerseCLRLog::ErrorLog("%s", "Please specify --open=<> instead of --versefile=<> and --vproject=<>\n");
        Commands.Invoke<CmdRunner::HelpCommand>();
        return CmdRunner::RunResult::InvalidArguments;
    }
    //

    TPair<bool, uLang::CUTF8String> TargetCmdValue = CommandLineExtractSwitchValue("-target");
    TPair<bool, uLang::CUTF8String> DoCmdValue = CommandLineExtractSwitchValue("-do");
    if (DoCmdValue.Key && TargetCmdValue.Key)
    {
        VerseCLRLog::ErrorLog("%s", "ERROR: Please define either --do or --target with/without --args\n");
        return CmdRunner::RunResult::InvalidArguments;
    }

    if (uLang::CommandLine::Get()._Switches.Contains("-help"))
    {
        Commands.Invoke<CmdRunner::HelpCommand>();
        return CmdRunner::RunResult::Ok;
    }

    bool AnyCommandLineActionPresent = false;
    CmdRunner::RunResult Result = CmdRunner::RunResult::Ok;
    Commands.ForEachCommand([&](const uLang::TSRef<CmdRunner::Command>& Object) {
        if (!Object->IsCommandLineAccess())
        {
            return true;
        }
        uLang::CUTF8String Name = Object->GetName();
        uLang::CUTF8String Switch{"-%s", Name.AsCString()};
        TPair<bool, uLang::CUTF8String> SwitchValue = CommandLineExtractSwitchValue(Switch);
        if (SwitchValue.Key)
        {
            VerseCLRLog::VerboseLog("\nLaunching command: '%s' %s%s",
                       Name.AsCString(),
                       SwitchValue.Value.IsEmpty() ? "without parameters" : "with ",
                       SwitchValue.Value.AsCString());

            Result = Commands.InvokeFromString(Name, ProjectContext, SwitchValue.Value);
            if (Result != CmdRunner::RunResult::Ok)
            {
                VerseCLRLog::ErrorLog("Command: --%s=%s failed: %s\n",
                         Name.AsCString(), SwitchValue.Value.AsCString(),
                         RunResultToString(Result).AsCString());
                return false;
            }
            AnyCommandLineActionPresent |= Commands.Find(Name)->IsActionCommand();
        }
        return true;
    });

    if (Result != CmdRunner::RunResult::Ok)
    {
        return Result;
    }

    if (uLang::CommandLine::Get()._Switches.Contains("-buildonly"))
    {
        return CmdRunner::RunResult::Ok;
    }

    if (!AnyCommandLineActionPresent)
    {
        if (ProjectContext->IsProjectValid())
        {
            uLang::TArray<CmdRunner::TInputTarget> UserTargets;
            UserTargets.Append(CmdRunner::GenerateDefaultTarget(ProjectContext->GetProgramBuilder()));
            Result = Commands.Invoke<CmdRunner::ExecuteFunctionCommand>(ProjectContext, uLang::Move(UserTargets));
        }
        else
        {
            Commands.Invoke<CmdRunner::HelpCommand>();
        }
    }

    if (bHadRuntimeError)
    {
        Result = CmdRunner::RunResult::ErrorInExecute;
    }

    return Result;
}

namespace verse {
void VerseCLR::Print(const verse::string& String)
{
    // VerseCLR Print is purposefully allowed to be in closed code.
    AutoRTFM::Open([&] { ULANG_LOGF(Display, "%s", *String); });
}

void VerseCLR::DebugBreak()
{
    // VerseCLR DebugBreak is purposefully allowed to be in closed code.
    AutoRTFM::Open([&] { ULANG_BREAK(); });
}

FVerseResult VerseCLR::NextTick(TVerseCall<void> Call)
{
    Call.AddRef();
    CmdRunner::ExecuteFunctionCommand::CallsToTick.Enqueue(MoveTemp(Call));
    return FVerseResult::Suspend();
}
}
