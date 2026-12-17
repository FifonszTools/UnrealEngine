// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "AutoRTFM/AutoRTFMTestingUE.h"
#include "AutoRTFM/Defines.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "Modules/Boilerplate/ModuleBoilerplate.h"

#include "uLang/Common/Common.h"
#include "uLang/HostServices/CoreHelpers.h" // for DefaultAssertHandler()
#include "uLang/HostServices/FileSystem.h"
#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/FilePathUtils.h"
#include "uLang/SourceProject/SourceFileProject.h"
#include "uLang/SourceProject/SourceProjectWriter.h"
#include "uLang/Toolchain/ProgramBuildManager.h"
#include "uLang/Toolchain/ModularFeatureManager.h"
#include "uLang/Parser/ParserPass.h"
#include "uLang/SemanticAnalyzer/IRGeneratorPass.h"
#include "uLang/SemanticAnalyzer/SemanticAnalyzerPass.h"
#include "uLang/HostServices/CmdLineUtils.h"

#include "uLang/Toolchain/CommandLine.h"

#include <errno.h>  // for errno
#include <stdio.h>  // for vsprintf(), FILENAME_MAX, fprintf(), etc.
#include <string.h> // for strerror()
#if ULANG_PLATFORM_WINDOWS
#	include <direct.h>
#else
#	include <unistd.h>
#endif

/**
 * Application entry point
 *
 * @param	ArgC	Command-line argument count
 * @param	ArgV	Argument strings
 */
AUTORTFM_DISABLE int main(int ArgC, char* ArgV[])
{
	using namespace uLang;

    AutoRTFM::Testing::PrintCallstackOnCrash(/* 30 min timeout */ 60 * 30);

    ON_SCOPE_EXIT
    {
        // Unload modules before static destructors tear down uLang's CModularFeatureManager.
        FModuleManager::Get().UnloadModulesAtShutdown();

        // Set the GIsRequestingExit flag so that static destructors don't crash.
        if (!IsEngineExitRequested())
        {
            RequestEngineExit(TEXT("VerseCompilerCmd completed"));
        }
    };
    
    SSystemParams SystemParams = { ULANG_API_VERSION, &malloc, &realloc, &free, &DefaultAssertHandler, &DefaultLogMessage };
    Initialize(SystemParams);

    CommandLine::Init(ArgC, ArgV);

    TSRef<CFileSystem> FileSystem = TSRef<CFileSystem>::New();
    CUTF8String ProjectFilePath;
    if (CommandLine::Get()._Tokens.Num() == 0)
    {
        ULANG_LOGF(Error, "No project file provided.");
        return 1;
    }
    else
    {
        // The CSourceFileProject code assumes that it is given an absolute path, so convert the
        // path given on the command-line to an absolute path.
        CUTF8String WorkingDirectory;
        if (!FileSystem->GetCurrentWorkingDirectory(WorkingDirectory))
        {
            ULANG_LOGF(Error, "Couldn't get current working directory.");
            return 1;
        }

        ProjectFilePath = FilePathUtils::NormalizePath(FilePathUtils::ConvertRelativePathToFull(
            CommandLine::Get()._Tokens[0],
            WorkingDirectory));
    }

    // Route the status message straight to the log to reduce output spam.
    ULANG_LOGF(Log, "Compiling VNI bindings for '%s'", ProjectFilePath.AsCString());

    // Set up build configuration

    SBuildContext BuildConfig;
    BuildConfig._Diagnostics = TSRef<CDiagnostics>::New();
    BuildConfig._Diagnostics->OnGlitchEvent().Subscribe([](const TSRef<SGlitch>& Glitch)
        {
            // Purposely not printed to stderr to support VisualStudio's jump-to on double-click functionality (from the output log)
            ULANG_LOGF(Display, "%s", Glitch->AsFormattedString().AsCString());
        }
    );

    // HACK_VMSWITCH - remove this once VerseVM is fully brought up
    BuildConfig._Params._TargetVM = SBuildParams::EWhichVM::VerseVM;
    for (const CUTF8String& CmdSwitch : CommandLine::Get()._Switches)
    {
        CUTF8StringView SwitchValue;
        if (CmdLineUtils::ParseSwitchValue(CmdSwitch, "useVerseBPVM", SwitchValue))
        {
            BuildConfig._Params._TargetVM = SBuildParams::EWhichVM::BPVM;
            break;
        }
    }

    // Parse project

    CSourceFileProject ProjectSource(ProjectFilePath, FileSystem, BuildConfig._Diagnostics);

    if (!BuildConfig._Diagnostics->HasErrors())
    {
        // Load modules
        for (const CUTF8StringView& Switch : CommandLine::Get()._Switches)
        {
            CUTF8StringView Value;
            if (CmdLineUtils::ParseSwitchValue(Switch, "module", Value))
            {
                CUTF8String ModuleName(Value);
                ULANG_LOGF(Log, "Loading module '%s'...", ModuleName.AsCString());
                if (!FModuleManager::Get().LoadModule(*FString(ModuleName.AsCString())))
                {
                    ULANG_LOGF(Error, "Failed to load module '%s'.", ModuleName.AsCString());
                    return 1;
                }
            }
        }

        // Compile

        SBuildManagerParams PbmParams;

        //
        TModularFeatureRegHandle<CParserPass> DefaultParser;
        TModularFeatureRegHandle<CSemanticAnalyzerPass> DefaultSemAnalyzer;
        TModularFeatureRegHandle<CIrGeneratorPass> DefaultIrGenerator;

        CProgramBuildManager ProgramBuilder(PbmParams);

        ProgramBuilder.BuildProject(ProjectSource, BuildConfig);
    }

    int32_t WarningNum = 0;
    int32_t ErrorNum = 0;

    if (BuildConfig._Diagnostics->HasGlitches())
    {
        WarningNum = BuildConfig._Diagnostics->GetWarningNum();
        ErrorNum   = BuildConfig._Diagnostics->GetErrorNum();
    }

    if (ErrorNum)
    {
        ULANG_LOGF(
            Error,
            "VNI Compilation FAILED -- %d error%s, %d warning%s!",
            ErrorNum, (ErrorNum == 1 ? "" : "s"),
            WarningNum, (WarningNum == 1 ? "" : "s"));
    }
    else if (WarningNum)
    {
        ULANG_LOGF(
            Display,
            "VNI Compilation SUCCESS -- %d warning%s!",
            WarningNum, (WarningNum == 1 ? "" : "s"));
    }
    else
    {
        // Do not display success message to keep build spam down
        ULANG_LOGF(Log, "VNI Compilation SUCCESS!");
    }

    // Create source snapshot if requested
    CUTF8String SnapshotRoot;
    for (const CUTF8StringView& Switch : CommandLine::Get()._Switches)
    {
        CUTF8StringView SnapshotRootView;
        if (CmdLineUtils::ParseSwitchValue(Switch, "snapshot", SnapshotRootView))
        {
            SnapshotRoot = FilePathUtils::NormalizePath(SnapshotRootView);
            break;
        }
    }

    if ((ErrorNum == 0) && !SnapshotRoot.IsEmpty())
    {
        ULANG_LOGF(Display, "Writing snapshot to: %s", SnapshotRoot.AsCString());
        CSourceProjectWriter Writer(FileSystem, BuildConfig._Diagnostics);
        CUTF8String ResultProjectPath;
        Writer.WriteProject(ProjectSource, SnapshotRoot, &ResultProjectPath);
    }

    return BuildConfig._Diagnostics->HasErrors();
}

IMPLEMENT_MODULE(FDefaultModuleImpl, VerseCompilerCmd)
TCHAR GInternalProjectName[64] = TEXT("VerseCompilerCmd");
IMPLEMENT_FOREIGN_ENGINE_DIR()
