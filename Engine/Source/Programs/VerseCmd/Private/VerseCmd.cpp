// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM.h"
#include "AutoRTFM/AutoRTFMTestingUE.h"
#include "Containers/Map.h"
#include "Containers/StringView.h"
#include "Containers/UnrealString.h"
#include "Env.h"
#include "EventLoop.h"
#include "GenericPlatform/GenericPlatformMisc.h"
#include "ISolarisModule.h"
#include "Misc/CString.h"
#include "Misc/FileHelper.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"
#include "Misc/CommandLine.h"
#include "Misc/CoreDelegates.h"
#include "Modules/ModuleManager.h"
#include "Script.h"
#include "Templates/SharedPointer.h"
#include "Templates/UnrealTemplate.h"
#include "VerseString.h"
#include "VerseVM/VVMCVars.h"
#include "VerseVM/VVMContext.h"
#include "VerseVM/VVMSocketDebugger.h"
#include <stdio.h>  // for fprintf
#include <string.h> // for strchr

#include "MainLoopSteps.inl" // AddProgramSteps and the step tables it adds

IMPLEMENT_PROGRAM_MODULE(VerseCmd, "verse");

namespace {
struct FVerseCmdCommandLine
{
    bool bHelp{false};
    bool bWaitForDebugger{false};
    bool bEnableDebugger{false};
    TArray<VerseCmd::FMount> Mounts;
    FUtf8String ScriptFilePath;
    TArray<FUtf8String> ScriptArguments;
};
}

AUTORTFM_DISABLE static void PrintHelp()
{
    fprintf(stdout,
            "Usage: verse [options] <script file> [script arguments]\n"
            "\n"
            "Arguments before <script file> are processed by verse.\n"
            "Arguments after <script file> are passed through to the script.\n"
            "\n"
            "Options:\n"
            "--help                                    Shows this message.\n"
            "--mount|-m <verse path>:<directory>       Makes the Verse module in <directory>\n"
            "                                            available for the script to import as\n"
            "                                            <verse path>.\n"
            "--wait-for-debugger                       Before running the script, starts a\n"
            "                                            debug server and waits for a debugger\n"
            "                                            to attach to it.\n"
            "--enable-debugger                         Starts a debug server, then runs the\n"
            "                                            script without waiting for a debugger\n"
            "                                            to attach.\n");
}

AUTORTFM_DISABLE static bool ParseCommandLine(int argc, char* argv[], FVerseCmdCommandLine& OutCommandLine)
{
    for (int i = 1; i < argc; ++i)
    {
        if (argv[i][0] == '-')
        {
            if (!strcmp(argv[i], "--help"))
            {
                OutCommandLine.bHelp = true;
            }
            else if (!strcmp(argv[i], "--wait-for-debugger"))
            {
                OutCommandLine.bWaitForDebugger = true;
            }
            else if (!strcmp(argv[i], "--enable-debugger"))
            {
                OutCommandLine.bEnableDebugger = true;
            }
            else if (!strcmp(argv[i], "-m") || !strcmp(argv[i], "--mount"))
            {
                if (i + 1 >= argc)
                {
                    fprintf(stderr, "Error: Expected argument following %s\n", argv[i]);
                    return false;
                }
                ++i;

                const char* Colon = TCString<ANSICHAR>::Strchr(argv[i], ':');
                if (!Colon)
                {
                    fprintf(
                        stderr,
                        "Error: Expected '<verse path>:<directory>' as mount specification after '%s', but got '%s'\n",
                        argv[i - 1],
                        argv[i]);
                    return false;
                }

                FUtf8StringView VersePath(argv[i], Colon - argv[i]);
                FUtf8StringView Directory(Colon + 1);
                OutCommandLine.Mounts.Add(
                    VerseCmd::FMount{.VersePath = FUtf8String(VersePath), .Directory = FUtf8String(Directory)});
            }
            else
            {
                fprintf(stderr, "Error: Unrecognized flag '%s'\n", argv[i]);
                return false;
            }
        }
        else
        {
            OutCommandLine.ScriptFilePath = FUtf8String(argv[i]);

            // Interpret the rest of the arguments as arguments to the script.
            for (++i; i < argc; ++i)
            {
                OutCommandLine.ScriptArguments.Add(FUtf8String(argv[i]));
            }

            return true;
        }
    }

    if (OutCommandLine.bHelp)
    {
        return true;
    }

    fprintf(stderr, "Error: Did not find script file path on command line.\n");
    return false;
}

struct FVerseCmdMainInitScope
{
    AUTORTFM_DISABLE bool Init(int argc, char* argv[])
    {
        AutoRTFM::Testing::PrintCallstackOnCrash(/* 30 min timeout */ 60 * 30);

        // Causes FApp:IsUnattended()=true, which prevents the crash reporter from popping up a dialog.
        GIsAutomationTesting = true;

        GIsEditor = true;

        // Skip startup work this program never uses: the AssetRegistry file system scan, and the editor preview platforms,
        // whose config hierarchies are otherwise loaded on every run.
        const char* ExtraUECommandLine = "-NOCONSOLE -AssetGatherAll=0 -NoPreviewPlatforms -LogCmds=\"global Warning\"";

        using namespace UE::MainLoop;
        Context.CommandLine = FCommandLine::BuildFromArgV(nullptr, 1, argv, ExtraUECommandLine);
        AddProgramSteps(Loop, { Steps::PluginsPostConfigInit, Steps::EnginePreExit, Steps::EarlyModuleUnload });
        if (!Loop.Init())
        {
            fprintf(stderr, "Failed to initialize the engine.\n"); // uLang not initialized yet here
            return false;
        }

        // Initialize the garbage collector. (Otherwise, if no active test uses garbage collection,
        // `CollectGarbage` can potentially fail.)
        FGCObject::StaticInit();

        // Loading the Solaris module initializes the uLang system params for UE integration.
        ISolarisModule::Get();

        // These features are not shipped yet, but scripts may use them.
        Verse::CVarEnableVerseUnions->Set(true, ECVF_SetByCommandline);
        Verse::CVarEnableReactiveProgramming->Set(true, ECVF_SetByCommandline);
        Verse::CVarEnableMapRemoval->Set(true, ECVF_SetByCommandline);

        bInitialized = true;
        return true;
    }

    AUTORTFM_DISABLE ~FVerseCmdMainInitScope()
    {
        if (bInitialized)
        {
            RequestEngineExit(TEXT("verse completed."));
        }
    }

private:
    UE::MainLoop::FContext Context;
    // Exits when it is destroyed.
    UE::MainLoop::FLoop Loop{Context};
    bool bInitialized = false;
};

AUTORTFM_DISABLE int main(int argc, char* argv[])
{
    FVerseCmdMainInitScope UEInitScope;
    if (!UEInitScope.Init(argc, argv))
    {
        return 1;
    }

    FVerseCmdCommandLine CommandLine;
    if (!ParseCommandLine(argc, argv, CommandLine))
    {
        PrintHelp();
        return 1;
    }

    if (CommandLine.bHelp)
    {
        PrintHelp();
        return 0;
    }

    Verse::SocketDebugger::FDebuggerScope DebuggerScope;
    if (CommandLine.bWaitForDebugger)
    {
        DebuggerScope = Verse::SocketDebugger::Listen();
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
    }
    else if (CommandLine.bEnableDebugger)
    {
        DebuggerScope = Verse::SocketDebugger::Listen();
    }

    // Resolve the script path to absolute for BuildScript, which uses UE file APIs
    // that don't respect the process CWD (UE changes it to the engine base dir).
    FUtf8String AbsScriptPath = CommandLine.ScriptFilePath;
    if (FPaths::IsRelative(FString(AbsScriptPath)))
    {
        AbsScriptPath = FUtf8String(
            StringCast<UTF8CHAR>(*FPaths::Combine(FPlatformMisc::LaunchDir(), FString(AbsScriptPath))).Get());
    }

    TSharedPtr<VerseCmd::FScript> Script = VerseCmd::BuildScript(AbsScriptPath, CommandLine.Mounts);
    if (!Script)
    {
        return 1;
    }

    TArray<verse::string> CombinedScriptArguments;
    CombinedScriptArguments.Add(verse::string(CommandLine.ScriptFilePath));
    for (const FUtf8String& Arg : CommandLine.ScriptArguments)
    {
        CombinedScriptArguments.Add(verse::string(Arg));
    }

    TMap<verse::string, verse::string> ScriptEnvironment = VerseCmd::GetProcessEnvironment();

    VerseCmd::FEventLoopExit Exit = VerseCmd::RunScript(Script, CombinedScriptArguments, ScriptEnvironment);
    if (Exit.Reason == VerseCmd::FEventLoopExit::EReason::Error)
    {
        fprintf(stderr, "Error: error encountered while executing script.\n");
    }

    return Exit.ExitCode;
}
