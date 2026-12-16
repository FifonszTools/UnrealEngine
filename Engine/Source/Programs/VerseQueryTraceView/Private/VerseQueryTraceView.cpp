// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseQueryTraceView.h"

#include "SQueryTraceWindow.h"

#include "Framework/Application/SlateApplication.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "RequiredProgramMainCPPInclude.h"
#include "StandaloneRenderer.h"
#include "Styling/AppStyle.h"
#include "Styling/StarshipCoreStyle.h"
#include "Widgets/SWindow.h"

DEFINE_LOG_CATEGORY(LogVerseQueryTraceView);

IMPLEMENT_APPLICATION(VerseQueryTraceView, "VerseQueryTraceView");

// The trace files to open: those of -File=<path>+<path>, and each argument that is one
static TArray<FString> FindTraceFileArguments(const TCHAR* CommandLine)
{
	TArray<FString> FileNames;

	FString FileArgument;
	if (FParse::Value(CommandLine, TEXT("-File="), FileArgument))
	{
		FileArgument.ParseIntoArray(FileNames, TEXT("+"), /*InCullEmpty =*/true);
	}

	TArray<FString> Tokens;
	TArray<FString> Switches;
	FCommandLine::Parse(CommandLine, Tokens, Switches);
	for (const FString& Token : Tokens)
	{
		if (Token.EndsWith(TEXT(".utrace")))
		{
			FileNames.Add(Token);
		}
	}
	return FileNames;
}

int32 VerseQueryTraceViewMain(const TCHAR* CommandLine)
{
	FTaskTagScope TaskTagScope(ETaskTag::EGameThread);

	if (const int32 Result = GEngineLoop.PreInit(CommandLine))
	{
		return Result;
	}

	ProcessNewlyLoadedUObjects();
	FModuleManager::Get().StartProcessingNewlyLoadedObjects();

	FSlateApplication::InitializeAsStandaloneApplication(GetStandardStandaloneRenderer());
	FSlateApplication::InitHighDPI(true);
	FAppStyle::SetAppStyleSetName(FStarshipCoreStyle::GetCoreStyle().GetStyleSetName());

	TSharedPtr<SQueryTraceWindow> TraceWindow;
	const TSharedRef<SWindow> Window = SNew(SWindow)
		.Title(FText::FromString(TEXT("Verse Query Trace View")))
		.ClientSize(FVector2f(1600.0f, 900.0f))
		[
			SAssignNew(TraceWindow, SQueryTraceWindow)
		];
	Window->SetOnWindowClosed(FOnWindowClosed::CreateLambda([](const TSharedRef<SWindow>&)
	{
		RequestEngineExit(TEXT("Window closed"));
	}));
	FSlateApplication::Get().AddWindow(Window);

	for (const FString& FileName : FindTraceFileArguments(FCommandLine::Get()))
	{
		TraceWindow->OpenTrace(FileName);
	}

	while (!IsEngineExitRequested())
	{
		BeginExitIfRequested();

		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
		UE::Stats::FStats::AdvanceFrame(false);
		FTSTicker::GetCoreTicker().Tick(FApp::GetDeltaTime());
		FSlateApplication::Get().PumpMessages();
		FSlateApplication::Get().Tick();
		FPlatformProcess::Sleep(0.01f);

		GFrameCounter++;
	}

	FCoreDelegates::OnExit.Broadcast();
	FSlateApplication::Shutdown();
	FModuleManager::Get().UnloadModulesAtShutdown();

	GEngineLoop.AppPreExit();
	GEngineLoop.AppExit();

	return 0;
}
