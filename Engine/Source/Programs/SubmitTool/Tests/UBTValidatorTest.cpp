// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#if WITH_LOW_LEVEL_TESTS

#include "TestHarness.h"
#include "TestCommon/Expectations.h"

#include "Async/TaskGraphInterfaces.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformProcess.h"
#include "HAL/PlatformProperties.h"
#include "Logging/LogScopedVerbosityOverride.h"
#include "Logging/SubmitToolLog.h"
#include "Misc/FileHelper.h"
#include "Misc/Guid.h"
#include "Misc/Paths.h"
#include "Misc/ScopeExit.h"

#include "Logic/Validators/UBTValidator.h"
#include "Logic/Services/SubmitToolServiceProvider.h"
#include "Models/SCFile.h"
#include "Parameters/SubmitToolParameters.h"

// A base so these are constructed before, and destroyed after, the validator that keeps references to them
struct FUBTValidatorTestDependencies
{
	FSubmitToolParameters Parameters;
	TSharedRef<FSubmitToolServiceProvider> Provider = MakeShared<FSubmitToolServiceProvider>();
};

class FUBTValidatorTestHelper : private FUBTValidatorTestDependencies, public FUBTValidator
{
public:
	explicit FUBTValidatorTestHelper(const FString& InDefinition = FString{})
		: FUBTValidatorTestDependencies()
		, FUBTValidator(FName(TEXT("TestUBT")), Parameters, Provider, InDefinition)
	{}

	virtual ~FUBTValidatorTestHelper() override
	{
		// LogFailure queues telemetry that captures the validator; drain before destroying it.
		FTaskGraphInterface::Get().ProcessThreadUntilIdle(ENamedThreads::GameThread);
	}

	TArray<FString> TestFilterFiles(const TArray<FString>& InFiles, const FString& InDirectory, const TArray<FString>& InExcludedDirectories)
	{
		return FilterFiles(InFiles, InDirectory, InExcludedDirectories);
	}

	void TestBuildTargetLines(const TArray<FString>& InFiles, const TArray<FString>& InTargetTypes, TArray<FUBTTargetLine>& OutLines, TArray<FString>& OutUnassignedFiles, const TCHAR* InArguments = TEXT("-HostArgs"))
	{
		FUBTTargetSelection Selection;
		Selection.EngineDir = TEXT("/d/root/Engine");
		Selection.Platform = TEXT("Win64");
		Selection.Configuration = TEXT("Development");
		Selection.TargetTypes = InTargetTypes;
		Selection.Arguments = InArguments;
		Selection.PlatformArguments = TEXT("-PlatformArgs");
		BuildTargetLines(InFiles, Selection, OutLines, OutUnassignedFiles);
	}

	FString TestFormatTargetLine(const FUBTTargetLine& InLine, const FString& InFileListPath) const
	{
		return FormatTargetLine(InLine, InFileListPath);
	}

	TMap<FString, TArray<FString>> TestWorkspacePlatforms(const FString& InEngineDir) const
	{
		return FUBTValidator::GetDiscoveredPlatforms(InEngineDir);
	}

	void SetPendingLines(const TArray<FUBTTargetLine>& InLines)
	{
		PendingLines = InLines;
	}

	TArray<FString> TestTargetTypesForSelectedPlatform(const FString& InPlatform, const FString& InHostPlatform, const FString& InConfiguration, const FString& InTarget) const
	{
		return GetTargetTypesForSelectedPlatform(InPlatform, InHostPlatform, InConfiguration, InTarget);
	}

	TArray<FString> TestPlatformsToCheck(const TArray<FUBTTargetLine>& InLines) const
	{
		return GetPlatformsToCheck(InLines);
	}

	void TestParsePlatformValidateLine(const FString& InLine)
	{
		ParsePlatformValidateLine(InLine);
	}

	void TestRemoveLinesWithoutSDK(TArray<FUBTTargetLine>& InOutLines)
	{
		RemoveLinesWithoutSDK(InOutLines);
	}

	void TestExcludeUncompiledFiles(TArray<FSCFileRef>& InOutFiles) const
	{
		ExcludeUncompiledFiles(InOutFiles);
	}

	const TMap<FString, bool>& GetPlatformSDKStatus() const
	{
		return PlatformSDKStatus;
	}

	bool HasMissingPlatformSDKFailure() const
	{
		return bMissingPlatformSDKFailure;
	}

	bool TestResolveProjectTargets(const FString& InProjectFile, TMap<FString, FString>& OutTargetsByType) const
	{
		return FUBTValidator::ResolveProjectTargets(InProjectFile, OutTargetsByType);
	}

	void AddFakeFile(const FString& InDirectory, const FString& InFileName)
	{
		FakeFiles.FindOrAdd(InDirectory).Add(InFileName);
	}

	void SetFakeTargetSource(const FString& InTargetFile, const FString& InSource)
	{
		FakeTargetSources.Add(InTargetFile, InSource);
	}

	const TArray<FString>& GetUnsupportedProgramFiles() const { return UnsupportedProgramFiles; }
	const TArray<FString>& GetUnsupportedProgramWarnings() const { return UnsupportedProgramWarnings; }

	static TMap<FString, FUBTTargetClassInfo> TestParseTargetClasses(const FString& InTargetSource)
	{
		TMap<FString, FUBTTargetClassInfo> Classes;
		ParseTargetClasses(InTargetSource, Classes);
		return Classes;
	}

	bool TestGetProgramSupportedPlatforms(const FString& InTargetName, const FString& InTargetFile, TArray<FString>& OutPlatforms) const
	{
		return GetProgramSupportedPlatforms(InTargetName, InTargetFile, OutPlatforms);
	}

	void TestBuildTargetLinesForPlatform(const TArray<FString>& InFiles, const FString& InPlatform, TArray<FUBTTargetLine>& OutLines, TArray<FString>& OutUnassignedFiles)
	{
		FUBTTargetSelection Selection;
		Selection.EngineDir = TEXT("/d/root/Engine");
		Selection.Platform = InPlatform;
		Selection.Configuration = TEXT("Development");
		Selection.TargetTypes = { TEXT("Game") };
		BuildTargetLines(InFiles, Selection, OutLines, OutUnassignedFiles);
	}

protected:
	virtual bool LoadTargetSource(const FString& InTargetFile, FString& OutSource) const override
	{
		const FString* Source = FakeTargetSources.Find(InTargetFile);
		if(Source != nullptr)
		{
			OutSource = *Source;
		}
		return Source != nullptr;
	}

	virtual TArray<FString> FindFilesInDirectory(const FString& InDirectory, const FString& InWildcard) const override
	{
		TArray<FString> Result;
		if(const TArray<FString>* Files = FakeFiles.Find(InDirectory))
		{
			for(const FString& File : *Files)
			{
				if(File.MatchesWildcard(InWildcard))
				{
					Result.Add(File);
				}
			}
		}
		return Result;
	}

	virtual TMap<FString, TArray<FString>> GetDiscoveredPlatforms(const FString& InEngineDir) const override
	{
		return {
			{ TEXT("Windows"), { TEXT("Win64"), TEXT("FakeWinChild") } },
			{ TEXT("FakeConsole"), { TEXT("FakeConsole") } },
			{ TEXT("OtherConsole"), { TEXT("OtherConsole") } },
			{ TEXT("FakeParent"), { TEXT("FakeConsole"), TEXT("OtherConsole") } },
			{ TEXT("Linux"), { TEXT("Linux") } },
		};
	}

public:
	void SetRunningWithPendingSDKCheck()
	{
		State = EValidationStates::Running;
		bSDKCheckPending = true;
	}

	void SetState(EValidationStates InState)
	{
		State = InState;
	}

	EFailureReason GetFailureReason() const
	{
		return FailureReason;
	}

	void SetFilteredFiles(const TArray<FSCFileRef>& InFiles)
	{
		FilteredFiles = InFiles;
	}

	const TArray<FSCFileRef>& GetFilteredFiles() const
	{
		return FilteredFiles;
	}

	void TestOnSDKCheckComplete(const TArray<FString>& InCheckedPlatforms, int32 InReturnCode)
	{
		OnSDKCheckComplete(InCheckedPlatforms, InReturnCode);
	}

	bool IsValidationPassed() const
	{
		return GetValidatorState() == EValidationStates::Valid;
	}

protected:
	virtual bool ResolveProjectTargets(const FString& InProjectFile, TMap<FString, FString>& OutTargetsByType) const override
	{
		const TMap<FString, FString>* Targets = FakeProjectTargets.Find(InProjectFile);
		if(Targets == nullptr)
		{
			return false;
		}
		OutTargetsByType = *Targets;
		return true;
	}

public:
	void SetFakeProjectTargets(const FString& InProjectFile, const TMap<FString, FString>& InTargetsByType)
	{
		FakeProjectTargets.Add(InProjectFile, InTargetsByType);
	}

	void MarkUncompiled(const FString& InFile)
	{
		UncompiledFiles.Add(InFile);
	}

private:
	TMap<FString, TArray<FString>> FakeFiles;
	TMap<FString, FString> FakeTargetSources;
	TMap<FString, TMap<FString, FString>> FakeProjectTargets;
};

namespace UBTValidatorTest
{
	FUBTTargetLine MakeDiscoveredLine(const FString& InPlatform)
	{
		FUBTTargetLine Line;
		Line.Platform = InPlatform;
		Line.bDiscoveredPlatform = true;
		Line.Files = { FString::Printf(TEXT("/d/root/Engine/Platforms/%s/alpha.cpp"), *InPlatform) };
		return Line;
	}
}

namespace UBTValidatorTest
{
	int32 CountLines(const TArray<FUBTTargetLine>& InLines, const FString& InPlatform, const FString& InTargetType)
	{
		return InLines.FilterByPredicate([&InPlatform, &InTargetType](const FUBTTargetLine& Line)
		{
			return Line.Platform == InPlatform && Line.TargetType == InTargetType;
		}).Num();
	}
}


GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::EmptyInput", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Result = Helper.TestFilterFiles({}, TEXT("/d/root/Engine"), {});
	CHECK_EQUALS(TEXT("Empty input produces empty output"), Result.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::FileUnderDirectory", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = { TEXT("/d/root/Engine/Source/Runtime/alpha.cpp") };
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), {});
	CHECK_EQUALS(TEXT("File under directory is included"), Result.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::FileNotUnderDirectory", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = { TEXT("/d/other/Source/beta.cpp") };
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), {});
	CHECK_EQUALS(TEXT("File not under directory is excluded"), Result.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::FileUnderExcludedDirectory", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = { TEXT("/d/root/Engine/Plugins/Game/alpha.cpp") };
	TArray<FString> Excluded = { TEXT("/d/root/Engine/Plugins") };
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), Excluded);
	CHECK_EQUALS(TEXT("File under excluded directory is excluded"), Result.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::MixedFiles", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = {
		TEXT("/d/root/Engine/Source/alpha.cpp"),
		TEXT("/d/other/beta.cpp"),
		TEXT("/d/root/Engine/Source/baz.cpp"),
	};
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), {});
	CHECK_EQUALS(TEXT("Only files under directory are included"), Result.Num(), 2);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::ExcludedDirectoryTakesPrecedence", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = {
		TEXT("/d/root/Engine/Source/Runtime/alpha.cpp"),
		TEXT("/d/root/Engine/Plugins/beta.cpp"),
	};
	TArray<FString> Excluded = { TEXT("/d/root/Engine/Plugins") };
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), Excluded);
	CHECK_EQUALS(TEXT("Excluded directory takes precedence over parent directory match"), Result.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FilterFiles::SiblingWithSamePrefixIsExcluded", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FString> Files = { TEXT("/d/root/EngineFoo/alpha.cpp") };
	TArray<FString> Result = Helper.TestFilterFiles(Files, TEXT("/d/root/Engine"), {});
	CHECK_EQUALS(TEXT("Sibling directory sharing a prefix is excluded"), Result.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramWithTarget", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Tool"), TEXT("Tool.Build.cs"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Tool"), TEXT("Tool.Target.cs"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Source/Programs/Tool/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One program line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Program target name"), Lines.Num() == 1 ? Lines[0].Target : FString(), FString(TEXT("Tool")));
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramUnsupportedOnPlatformIsSkipped", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Mac/MacTool"), TEXT("MacTool.Build.cs"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Mac/MacTool"), TEXT("MacTool.Target.cs"));
	Helper.SetFakeTargetSource(TEXT("/d/root/Engine/Source/Programs/Mac/MacTool/MacTool.Target.cs"), TEXT("using UnrealBuildTool;\n\n[SupportedPlatforms(\"Mac\")]\npublic class MacToolTarget : TargetRules\n{\n}\n"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Tool"), TEXT("Tool.Build.cs"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Tool"), TEXT("Tool.Target.cs"));
	Helper.SetFakeTargetSource(TEXT("/d/root/Engine/Source/Programs/Tool/Tool.Target.cs"), TEXT("[SupportedPlatforms(\"Win64\", \"Mac\")]\npublic class ToolTarget : TargetRules\n"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidators, ELogVerbosity::Error);
		Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Source/Programs/Mac/MacTool/Private/alpha.cpp"), TEXT("/d/root/Engine/Source/Programs/Tool/Private/beta.cpp") }, { TEXT("Editor") }, Lines, Unassigned);
	}

	CHECK_EQUALS(TEXT("Only the Win64 program gets a line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Line is for the supported program"), Lines.Num() == 1 ? Lines[0].Target : FString(), FString(TEXT("Tool")));
	CHECK_MESSAGE(TEXT("Skipped program's file is not reported again as unassigned"), Unassigned.IsEmpty());
	CHECK_EQUALS(TEXT("Skipped program's file is recorded"), Helper.GetUnsupportedProgramFiles().Num(), 1);
	CHECK_EQUALS(TEXT("Recorded file is the Mac program's"), Helper.GetUnsupportedProgramFiles().Num() == 1 ? Helper.GetUnsupportedProgramFiles()[0] : FString(), FString(TEXT("/d/root/Engine/Source/Programs/Mac/MacTool/Private/alpha.cpp")));
	CHECK_EQUALS(TEXT("One warning for the skipped program"), Helper.GetUnsupportedProgramWarnings().Num(), 1);
	CHECK_MESSAGE(TEXT("Warning names the program and its platform"), Helper.GetUnsupportedProgramWarnings().Num() == 1 && Helper.GetUnsupportedProgramWarnings()[0].Contains(TEXT("Program MacTool only supports Mac")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::ParseTargetClasses", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	auto Parse = [](const TCHAR* InSource, const TCHAR* InClass) -> FUBTTargetClassInfo
	{
		const TMap<FString, FUBTTargetClassInfo> Classes = FUBTValidatorTestHelper::TestParseTargetClasses(InSource);
		const FUBTTargetClassInfo* Info = Classes.Find(InClass);
		return Info != nullptr ? *Info : FUBTTargetClassInfo{ TEXT("<missing>") };
	};

	FUBTTargetClassInfo Info = Parse(TEXT("[SupportedPlatforms(\"Mac\")]\npublic class ToolTarget : TargetRules\n{\n}"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("String literal"), Info.bHasAttribute && !Info.bAnyPlatform && Info.Platforms == TArray<FString>{ TEXT("Mac") });
	CHECK_EQUALS(TEXT("Base class"), Info.BaseClass, FString(TEXT("TargetRules")));

	Info = Parse(TEXT("  [SupportedPlatforms(UnrealTargetPlatform.Win64, UnrealTargetPlatform.Linux)]\n  public sealed class ToolTarget : UnrealBuildTool.TargetRules {"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("Enum values"), Info.Platforms == TArray<FString>({ TEXT("Win64"), TEXT("Linux") }));
	CHECK_EQUALS(TEXT("Namespace is stripped from the base"), Info.BaseClass, FString(TEXT("TargetRules")));

	Info = Parse(TEXT("[SupportedPlatforms(\"Mac\")]\n[SupportedPlatforms(\"Linux\")]\nclass ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_EQUALS(TEXT("Several attributes combine"), Info.Platforms.Num(), 2);

	Info = Parse(TEXT("[SupportedPlatforms(UnrealPlatformClass.Desktop)]\npublic class ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("Desktop class is expanded"), !Info.bAnyPlatform && Info.Platforms.Contains(TEXT("Win64")) && Info.Platforms.Contains(TEXT("Mac")) && !Info.Platforms.Contains(TEXT("PS4")));

	Info = Parse(TEXT("[SupportedPlatforms(UnrealPlatformClass.All)]\npublic class ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("All allows any platform"), Info.bHasAttribute && Info.bAnyPlatform);

	Info = Parse(TEXT("[SupportedPlatforms(SomeHelper.Platforms)]\npublic class ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("Unreadable argument allows any platform"), Info.bAnyPlatform);

	Info = Parse(TEXT("[SupportedPlatforms(\"Win64\")] public class ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("Attribute on the class line"), Info.Platforms == TArray<FString>{ TEXT("Win64") });

	Info = Parse(TEXT("// [SupportedPlatforms(\"Mac\")]\npublic class ToolTarget : TargetRules"), TEXT("ToolTarget"));
	CHECK_FALSE_MESSAGE(TEXT("Commented out attribute"), Info.bHasAttribute);

	const FString TwoClasses = TEXT("[SupportedPlatforms(\"Win64\")]\npublic abstract class ToolBaseTarget : TargetRules\n{\n\tLog(\"Not a class here\");\n}\n\npublic class ToolTarget : ToolBaseTarget\n{\n}\n");
	Info = Parse(*TwoClasses, TEXT("ToolBaseTarget"));
	CHECK_MESSAGE(TEXT("Attribute belongs to the first class"), Info.bHasAttribute && Info.Platforms == TArray<FString>{ TEXT("Win64") });
	Info = Parse(*TwoClasses, TEXT("ToolTarget"));
	CHECK_MESSAGE(TEXT("Second class has no attribute of its own"), !Info.bHasAttribute && Info.BaseClass == TEXT("ToolBaseTarget"));
	CHECK_EQUALS(TEXT("Only declarations are classes"), FUBTValidatorTestHelper::TestParseTargetClasses(TwoClasses).Num(), 2);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::GetProgramSupportedPlatforms", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FString Dir = TEXT("/d/root/Engine/Source/Programs/Group/Tool");
	Helper.AddFakeFile(Dir, TEXT("Tool2022.Target.cs"));
	Helper.AddFakeFile(Dir, TEXT("Tool2023.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Tool2022.Target.cs"), TEXT("[SupportedPlatforms(\"Win64\")]\npublic abstract class ToolBaseTarget : TargetRules\n{\n}\npublic class Tool2022Target : ToolBaseTarget\n{\n}\n"));
	Helper.SetFakeTargetSource(Dir / TEXT("Tool2023.Target.cs"), TEXT("public class Tool2023Target : ToolBaseTarget\n{\n}\n"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Group"), TEXT("Shared.Target.cs"));
	Helper.SetFakeTargetSource(TEXT("/d/root/Engine/Source/Programs/Group/Shared.Target.cs"), TEXT("[SupportedPlatforms(\"Linux\")]\npublic abstract class GroupBaseTarget : TargetRules\n{\n}\n"));
	Helper.AddFakeFile(Dir, TEXT("Tool2024.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Tool2024.Target.cs"), TEXT("public class Tool2024Target : GroupBaseTarget\n{\n}\n"));
	Helper.AddFakeFile(Dir, TEXT("Plain.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Plain.Target.cs"), TEXT("public class PlainTarget : TargetRules\n{\n}\n"));
	Helper.AddFakeFile(Dir, TEXT("Lost.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Lost.Target.cs"), TEXT("public class LostTarget : MissingBaseTarget\n{\n}\n"));
	Helper.AddFakeFile(Dir, TEXT("Loop.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Loop.Target.cs"), TEXT("public class LoopTarget : LoopTarget\n{\n}\n"));

	TArray<FString> Platforms;
	CHECK_MESSAGE(TEXT("Base in the same file"), Helper.TestGetProgramSupportedPlatforms(TEXT("Tool2022"), Dir / TEXT("Tool2022.Target.cs"), Platforms) && Platforms == TArray<FString>{ TEXT("Win64") });
	CHECK_MESSAGE(TEXT("Base in a sibling file"), Helper.TestGetProgramSupportedPlatforms(TEXT("Tool2023"), Dir / TEXT("Tool2023.Target.cs"), Platforms) && Platforms == TArray<FString>{ TEXT("Win64") });
	CHECK_MESSAGE(TEXT("Base in a parent folder"), Helper.TestGetProgramSupportedPlatforms(TEXT("Tool2024"), Dir / TEXT("Tool2024.Target.cs"), Platforms) && Platforms == TArray<FString>{ TEXT("Linux") });
	CHECK_FALSE_MESSAGE(TEXT("No attribute in the chain"), Helper.TestGetProgramSupportedPlatforms(TEXT("Plain"), Dir / TEXT("Plain.Target.cs"), Platforms));
	CHECK_FALSE_MESSAGE(TEXT("Base not found"), Helper.TestGetProgramSupportedPlatforms(TEXT("Lost"), Dir / TEXT("Lost.Target.cs"), Platforms));
	CHECK_FALSE_MESSAGE(TEXT("Cycle ends"), Helper.TestGetProgramSupportedPlatforms(TEXT("Loop"), Dir / TEXT("Loop.Target.cs"), Platforms));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::DesktopProgramIsSkippedOnConsole", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FString Dir = TEXT("/d/root/Engine/Platforms/FakeConsole/Source/Programs/Worker");
	Helper.AddFakeFile(Dir, TEXT("Worker.Build.cs"));
	Helper.AddFakeFile(Dir, TEXT("Worker.Target.cs"));
	Helper.SetFakeTargetSource(Dir / TEXT("Worker.Target.cs"), TEXT("[SupportedPlatforms(UnrealPlatformClass.Desktop)]\npublic class WorkerTarget : TargetRules\n{\n}\n"));

	const TArray<FString> Files = { Dir / TEXT("Private/Worker.cpp") };
	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	{
		LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidators, ELogVerbosity::Error);
		Helper.TestBuildTargetLinesForPlatform(Files, TEXT("FakeConsole"), Lines, Unassigned);
	}
	CHECK_MESSAGE(TEXT("No program line on a console"), !Lines.ContainsByPredicate([](const FUBTTargetLine& Line) { return Line.Target == TEXT("Worker"); }));
	CHECK_EQUALS(TEXT("Program file is recorded as unsupported"), Helper.GetUnsupportedProgramFiles().Num(), 1);

	Lines.Reset();
	Helper.TestBuildTargetLinesForPlatform(Files, TEXT("Win64"), Lines, Unassigned);
	CHECK_MESSAGE(TEXT("Program line on a desktop platform"), Lines.ContainsByPredicate([](const FUBTTargetLine& Line) { return Line.Target == TEXT("Worker"); }));
	CHECK_MESSAGE(TEXT("Nothing unsupported on desktop"), Helper.GetUnsupportedProgramFiles().IsEmpty());
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramLineHasNoAllModules", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FString ProgramDir = TEXT("/d/root/Engine/Source/Programs/Tool");
	Helper.AddFakeFile(ProgramDir, TEXT("Tool.Build.cs"));
	Helper.AddFakeFile(ProgramDir, TEXT("Tool.Target.cs"));
	Helper.SetFakeTargetSource(ProgramDir / TEXT("Tool.Target.cs"), TEXT("public class ToolTarget : TargetRules\n{\n}\n"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Runtime/Core"), TEXT("Core.Build.cs"));

	const TArray<FString> Files = { ProgramDir / TEXT("Private/Tool.cpp"), TEXT("/d/root/Engine/Source/Runtime/Core/Private/Core.cpp") };
	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	const FString Arguments = TEXT("-NoPCH -allmodules \"-AllModules\" -Define:\"A=1  -AllModules\" \"-Log=C:/My Logs/x.txt\" -NoLink");
	Helper.TestBuildTargetLines(Files, { TEXT("Editor") }, Lines, Unassigned, *Arguments);

	const FUBTTargetLine* ProgramLine = Lines.FindByPredicate([](const FUBTTargetLine& Line) { return Line.Target == TEXT("Tool"); });
	const FUBTTargetLine* EngineLine = Lines.FindByPredicate([](const FUBTTargetLine& Line) { return Line.Target.IsEmpty() && Line.TargetType == TEXT("Editor"); });
	// The quoted switch is removed too; -AllModules inside another quoted argument and spaces in quotes are kept as they are.
	CHECK_EQUALS(TEXT("Program line drops -AllModules"), ProgramLine ? ProgramLine->Arguments : FString(),
		FString(TEXT("-NoPCH -Define:\"A=1  -AllModules\" \"-Log=C:/My Logs/x.txt\" -NoLink")));
	CHECK_EQUALS(TEXT("Engine line keeps -AllModules"), EngineLine ? EngineLine->Arguments : FString(), Arguments);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramModuleWithoutTargetIsUnassigned", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.AddFakeFile(TEXT("/d/root/Engine/Restricted/Source/Programs/Module"), TEXT("Module.Build.cs"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Restricted/Source/Programs/Module/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No lines"), Lines.Num(), 0);
	CHECK_EQUALS(TEXT("File reported as unassigned"), Unassigned.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramTargetOverride", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(ProgramTargetOverrides=((Directory=\"/d/root/Engine/Restricted/Source/Programs/Module\",Target=\"Tool\")))"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Restricted/Source/Programs/Module"), TEXT("Module.Build.cs"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Restricted/Source/Programs/Module/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One program line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Override target name"), Lines.Num() == 1 ? Lines[0].Target : FString(), FString(TEXT("Tool")));
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramTargetOverrideOutsideSourcePrograms", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(ProgramTargetOverrides=((Directory=\"/d/root/Project/Source\",Target=\"Tool\")))"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Project/Source/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One program line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Override target name"), Lines.Num() == 1 ? Lines[0].Target : FString(), FString(TEXT("Tool")));
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramTargetOverridesShareDirectory", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(ProgramTargetOverrides=((Directory=\"/d/root/Project/Source\",Target=\"ToolA\"),(Directory=\"/d/root/Project/Source\",Target=\"ToolB\")))"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Project/Source/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One line per target"), Lines.Num(), 2);
	TSet<FString> Targets;
	for(const FUBTTargetLine& Line : Lines)
	{
		Targets.Add(Line.Target);
		CHECK_EQUALS(TEXT("Each line builds the file"), Line.Files.Num(), 1);
	}
	CHECK_MESSAGE(TEXT("Both targets named"), Targets.Contains(TEXT("ToolA")) && Targets.Contains(TEXT("ToolB")));
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::TargetTypesExpandProjectAndEngine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Source/alpha.cpp"), TEXT("/d/root/Engine/Source/Runtime/beta.cpp") }, { TEXT("Editor"), TEXT("Client"), TEXT("Server") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("Project and engine lines for each target type"), Lines.Num(), 6);
	CHECK_EQUALS(TEXT("Project lines"), Lines.FilterByPredicate([](const FUBTTargetLine& Line) { return Line.Project == TEXT("/d/root/Game/Game.uproject"); }).Num(), 3);
	CHECK_EQUALS(TEXT("Server lines"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Server")), 2);
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::AllTargetTypesFilteredByProjectTargetInfo", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bBuildAllTargetTypes=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));
	Helper.SetFakeProjectTargets(TEXT("/d/root/Game/Game.uproject"), { { TEXT("Editor"), TEXT("GameEditor") }, { TEXT("Client"), TEXT("GameClient") } });

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Source/alpha.cpp"), TEXT("/d/root/Engine/Source/Runtime/beta.cpp") }, { TEXT("Editor"), TEXT("Client"), TEXT("Server") }, Lines, Unassigned);

	TArray<FUBTTargetLine> ProjectLines = Lines.FilterByPredicate([](const FUBTTargetLine& Line) { return !Line.Project.IsEmpty(); });
	CHECK_EQUALS(TEXT("Project lines skip the unresolved Server target"), ProjectLines.Num(), 2);
	CHECK_EQUALS(TEXT("Project lines name their target"), ProjectLines.FilterByPredicate([](const FUBTTargetLine& Line) { return Line.Target == TEXT("GameEditor") || Line.Target == TEXT("GameClient"); }).Num(), 2);
	CHECK_EQUALS(TEXT("Engine lines use every target type"), Lines.FilterByPredicate([](const FUBTTargetLine& Line) { return Line.Project.IsEmpty() && Line.Target.IsEmpty(); }).Num(), 3);
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::MissingTargetInfoFallsBackToEditor", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bBuildAllTargetTypes=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Source/alpha.cpp") }, { TEXT("Editor"), TEXT("Client"), TEXT("Server") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Editor line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::PlatformFilesOfProjectWithoutClientGetNoPlatformLine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));
	Helper.SetFakeProjectTargets(TEXT("/d/root/Game/Game.uproject"), { { TEXT("Editor"), TEXT("GameEditor") } });

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Platforms/FakeConsole/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No platform line"), UBTValidatorTest::CountLines(Lines, TEXT("FakeConsole"), TEXT("Client")), 0);
	CHECK_EQUALS(TEXT("Still on the selected platform's line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::PlatformFilesOfProjectWithoutTargetInfoGetNoPlatformLine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Platforms/FakeConsole/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No platform line"), UBTValidatorTest::CountLines(Lines, TEXT("FakeConsole"), TEXT("Client")), 0);
	CHECK_EQUALS(TEXT("Still on the selected platform's line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::PlatformLinesUseNamedClientTarget", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));
	Helper.SetFakeProjectTargets(TEXT("/d/root/Game/Game.uproject"), { { TEXT("Editor"), TEXT("GameEditor") }, { TEXT("Client"), TEXT("GameClient") } });

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Platforms/FakeConsole/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	const FUBTTargetLine* PlatformLine = Lines.FindByPredicate([](const FUBTTargetLine& Line) { return Line.Platform == TEXT("FakeConsole"); });
	CHECK_EQUALS(TEXT("Named client target"), PlatformLine ? PlatformLine->Target : FString(), FString(TEXT("GameClient")));
	CHECK_EQUALS(TEXT("Marked as a discovered platform line"), PlatformLine != nullptr && PlatformLine->bDiscoveredPlatform, true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::PlatformFilesGetPlatformLine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/FakeConsole/Source/alpha.cpp"), TEXT("/d/root/Engine/Source/Runtime/beta.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("Host and platform lines"), Lines.Num(), 2);
	CHECK_EQUALS(TEXT("Host editor line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
	CHECK_EQUALS(TEXT("Platform client line"), UBTValidatorTest::CountLines(Lines, TEXT("FakeConsole"), TEXT("Client")), 1);
	const FUBTTargetLine* PlatformLine = Lines.FindByPredicate([](const FUBTTargetLine& Line) { return Line.Platform == TEXT("FakeConsole"); });
	CHECK_EQUALS(TEXT("Platform line uses platform arguments"), PlatformLine ? PlatformLine->Arguments : FString(), FString(TEXT("-PlatformArgs")));
	CHECK_EQUALS(TEXT("Platform line only has the platform file"), PlatformLine ? PlatformLine->Files.Num() : 0, 1);
	// Platform folders also hold host modules, e.g. Platforms/<Console>/Source/Developer
	const FUBTTargetLine* HostLine = Lines.FindByPredicate([](const FUBTTargetLine& Line) { return Line.Platform == TEXT("Win64"); });
	CHECK_EQUALS(TEXT("Host line keeps the platform file"), HostLine ? HostLine->Files.Num() : 0, 2);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::SelectedPlatformFolderStaysOnSelectedPlatform", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/Windows/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Host editor line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ExcludedAndUnknownPlatformsStayOnSelectedPlatform", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true,ExcludedPlatforms=(\"Linux\"))"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/Linux/Source/alpha.cpp"), TEXT("/d/root/Engine/Platforms/SharedGroup/Source/beta.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Host editor line has both files"), Lines.Num() == 1 ? Lines[0].Files.Num() : 0, 2);
	CHECK_EQUALS(TEXT("Host editor line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::GetDiscoveredPlatforms::ReadsWorkspacePlatformInfo", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FString EngineDir = FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("UBTValidatorTest"), FGuid::NewGuid().ToString(), TEXT("Engine"));
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*FPaths::GetPath(EngineDir), false, true);
	};

	auto WriteInfo = [&EngineDir](const FString& InRelativeDir, const FString& InKeys)
	{
		FFileHelper::SaveStringToFile(TEXT("[DataDrivenPlatformInfo]\n") + InKeys, *FPaths::Combine(EngineDir, InRelativeDir, TEXT("DataDrivenPlatformInfo.ini")));
	};
	const FString HostPrefix = FString(ANSI_TO_TCHAR(FPlatformProperties::IniPlatformName())) + TEXT(":");

	WriteInfo(TEXT("Config/FakeDesktop"), TEXT("bIsEnabled=true\nUBTPlatformName=FakeDesktop64\n"));
	// A Platforms folder without an info file must not hide the Config one
	IFileManager::Get().MakeDirectory(*FPaths::Combine(EngineDir, TEXT("Platforms"), TEXT("FakeDesktop"), TEXT("Source")), true);
	WriteInfo(TEXT("Platforms/FakeConsole/Config"), HostPrefix + TEXT("bIsEnabled=true\nIniParent=SharedGroup\n"));
	WriteInfo(TEXT("Platforms/SharedGroup/Config"), TEXT("bIsFakePlatform=true\nbIsEnabled=true\n"));
	WriteInfo(TEXT("Platforms/FakeDisabled/Config"), HostPrefix + TEXT("bIsEnabled=false\nIniParent=SharedGroup\n"));
	IFileManager::Get().MakeDirectory(*FPaths::Combine(EngineDir, TEXT("Platforms"), TEXT("NoInfo")), true);

	TMap<FString, TArray<FString>> Platforms = Helper.TestWorkspacePlatforms(EngineDir);

	auto GetOnlyPlatform = [&Platforms](const TCHAR* InFolder)
	{
		const TArray<FString>* FolderPlatforms = Platforms.Find(InFolder);
		return FolderPlatforms != nullptr && FolderPlatforms->Num() == 1 ? (*FolderPlatforms)[0] : FString();
	};
	CHECK_EQUALS(TEXT("Three folders"), Platforms.Num(), 3);
	CHECK_EQUALS(TEXT("UBTPlatformName is used"), GetOnlyPlatform(TEXT("FakeDesktop")), FString(TEXT("FakeDesktop64")));
	CHECK_EQUALS(TEXT("Host-prefixed key is read and the folder name is the default UBT name"), GetOnlyPlatform(TEXT("FakeConsole")), FString(TEXT("FakeConsole")));
	CHECK_EQUALS(TEXT("Fake parent folder maps to its enabled child only"), GetOnlyPlatform(TEXT("SharedGroup")), FString(TEXT("FakeConsole")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::ResolveProjectTargets::ReadsTargetInfoAndDefaults", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FString ProjectDir = FPaths::Combine(FPlatformProcess::UserTempDir(), TEXT("UBTValidatorTest"), FGuid::NewGuid().ToString());
	ON_SCOPE_EXIT
	{
		IFileManager::Get().DeleteDirectory(*ProjectDir, false, true);
	};

	FFileHelper::SaveStringToFile(TEXT("{ \"Targets\": [")
		TEXT(" { \"Name\": \"GameEditor\", \"Type\": \"Editor\", \"DefaultTarget\": true }, { \"Name\": \"GameEditorVM\", \"Type\": \"Editor\", \"DefaultTarget\": false },")
		TEXT(" { \"Name\": \"GameClient\", \"Type\": \"Client\" }, { \"Name\": \"GameClientAlt\", \"Type\": \"Client\" },")
		TEXT(" { \"Name\": \"GameServer\", \"Type\": \"Server\" }, { \"Name\": \"GameServerAlt\", \"Type\": \"Server\" },")
		TEXT(" { \"Name\": \"GameGame\", \"Type\": \"Game\" } ] }"),
		*FPaths::Combine(ProjectDir, TEXT("Intermediate"), TEXT("TargetInfo.json")));
	FFileHelper::SaveStringToFile(TEXT("[/Script/BuildSettings.BuildSettings]\nDefaultClientTarget=GameClient\n"),
		*FPaths::Combine(ProjectDir, TEXT("Config"), TEXT("DefaultEngine.ini")));

	TMap<FString, FString> Targets;
	CHECK_EQUALS(TEXT("TargetInfo.json is read"), Helper.TestResolveProjectTargets(FPaths::Combine(ProjectDir, TEXT("Game.uproject")), Targets), true);
	CHECK_EQUALS(TEXT("DefaultTarget flag picks the editor"), Targets.FindRef(TEXT("Editor")), FString(TEXT("GameEditor")));
	CHECK_EQUALS(TEXT("DefaultEngine.ini picks the client"), Targets.FindRef(TEXT("Client")), FString(TEXT("GameClient")));
	CHECK_EQUALS(TEXT("Several servers and no default leave Server out"), Targets.Contains(TEXT("Server")), false);
	CHECK_EQUALS(TEXT("Single target of a type is used"), Targets.FindRef(TEXT("Game")), FString(TEXT("GameGame")));

	TMap<FString, FString> MissingTargets;
	CHECK_EQUALS(TEXT("Missing TargetInfo.json returns false"), Helper.TestResolveProjectTargets(FPaths::Combine(ProjectDir, TEXT("Missing"), TEXT("Game.uproject")), MissingTargets), false);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::DiscoveryDisabledKeepsPlatformFilesOnSelectedPlatform", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/FakeConsole/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("One line"), Lines.Num(), 1);
	CHECK_EQUALS(TEXT("Host editor line"), UBTValidatorTest::CountLines(Lines, TEXT("Win64"), TEXT("Editor")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::FileOutsideEngineAndProjectsIsUnassigned", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Other/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No lines"), Lines.Num(), 0);
	CHECK_EQUALS(TEXT("File reported as unassigned"), Unassigned.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::FormatTargetLine::ProjectAndProgramLines", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(ProjectArgument=\"-Project=\",FileListArgument=\"-FileList=\")"));

	FUBTTargetLine ProjectLine;
	ProjectLine.TargetType = TEXT("Editor");
	ProjectLine.Platform = TEXT("Win64");
	ProjectLine.Configuration = TEXT("Development");
	ProjectLine.Arguments = TEXT("-NoLink");
	ProjectLine.Project = TEXT("/d/root/Game/Game.uproject");
	CHECK_EQUALS(TEXT("Project line format"), Helper.TestFormatTargetLine(ProjectLine, TEXT("/tmp/list.txt")),
		FString(TEXT("Win64 Development -TargetType=Editor -NoLink -Project=\"/d/root/Game/Game.uproject\" -FileList=\"/tmp/list.txt\"")));

	FUBTTargetLine ProgramLine;
	ProgramLine.Target = TEXT("Tool");
	ProgramLine.Platform = TEXT("Win64");
	ProgramLine.Configuration = TEXT("Development");
	ProgramLine.Arguments = TEXT("-NoLink");
	CHECK_EQUALS(TEXT("Program line format"), Helper.TestFormatTargetLine(ProgramLine, TEXT("/tmp/list.txt")),
		FString(TEXT("Tool Win64 Development -NoLink -FileList=\"/tmp/list.txt\"")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProgramSearchStopsAtSourcePrograms", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source/Programs/Library"), TEXT("Library.Build.cs"));
	Helper.AddFakeFile(TEXT("/d/root/Engine/Source"), TEXT("UnrealEditor.Target.cs"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Source/Programs/Library/Private/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No engine target picked up"), Lines.Num(), 0);
	CHECK_EQUALS(TEXT("File reported as unassigned"), Unassigned.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::GetTargetTypesForSelectedPlatform::HostAndOtherPlatforms", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper AllTypesHelper(TEXT("(bBuildAllTargetTypes=true)"));
	CHECK_EQUALS(TEXT("Host platform builds every type"), AllTypesHelper.TestTargetTypesForSelectedPlatform(TEXT("Win64"), TEXT("Win64"), TEXT("Development"), TEXT("Editor")).Num(), 3);
	TArray<FString> ShippingTypes = AllTypesHelper.TestTargetTypesForSelectedPlatform(TEXT("Win64"), TEXT("Win64"), TEXT("Shipping"), TEXT("Editor"));
	CHECK_EQUALS(TEXT("Shipping leaves out Editor"), ShippingTypes.Num() == 2 && !ShippingTypes.Contains(TEXT("Editor")), true);
	TArray<FString> OtherPlatformTypes = AllTypesHelper.TestTargetTypesForSelectedPlatform(TEXT("FakeConsole"), TEXT("Win64"), TEXT("Development"), TEXT("Editor"));
	CHECK_EQUALS(TEXT("Other platform builds the platform target type"), OtherPlatformTypes.Num() == 1 ? OtherPlatformTypes[0] : FString(), FString(TEXT("Client")));

	FUBTValidatorTestHelper SelectedTypeHelper;
	TArray<FString> SelectedTypes = SelectedTypeHelper.TestTargetTypesForSelectedPlatform(TEXT("FakeConsole"), TEXT("Win64"), TEXT("Shipping"), TEXT("Editor"));
	CHECK_EQUALS(TEXT("Without bBuildAllTargetTypes the selected target is kept"), SelectedTypes.Num() == 1 ? SelectedTypes[0] : FString(), FString(TEXT("Editor")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::PlatformsToCheckOnlyCoversDiscoveredPlatforms", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FUBTTargetLine> Lines;
	Lines.AddDefaulted_GetRef().Platform = TEXT("Win64");
	Lines.AddDefaulted_GetRef().Platform = TEXT("SelectedConsole");
	Lines.Add(UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")));
	Lines.Add(UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")));
	Lines.Add(UBTValidatorTest::MakeDiscoveredLine(TEXT("OtherConsole")));

	CHECK_EQUALS(TEXT("Discovered platforms only, once each"), Helper.TestPlatformsToCheck(Lines).Num(), 2);

	Helper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: FakeConsole VALID 1.2.3"));
	TArray<FString> Remaining = Helper.TestPlatformsToCheck(Lines);
	CHECK_EQUALS(TEXT("Known platform is not checked again"), Remaining.Num() == 1 ? Remaining[0] : FString(), FString(TEXT("OtherConsole")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::ParsePlatformValidateLine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.TestParsePlatformValidateLine(TEXT("LogUbt: ##PlatformValidate: FakeConsole VALID 1.2.3"));
	Helper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: OtherConsole INVALID <UNKNOWN>"));
	Helper.TestParsePlatformValidateLine(TEXT("Some unrelated output VALID"));

	const TMap<FString, bool>& Status = Helper.GetPlatformSDKStatus();
	CHECK_EQUALS(TEXT("Two platforms recorded"), Status.Num(), 2);
	CHECK_EQUALS(TEXT("Valid SDK"), Status.FindRef(TEXT("FakeConsole")), true);
	CHECK_EQUALS(TEXT("Invalid SDK"), Status.Contains(TEXT("OtherConsole")) && !Status.FindRef(TEXT("OtherConsole")), true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::RemoveLinesWithoutSDK", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	// The configured failure logs at Error, which Horde counts as a step error.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidators, ELogVerbosity::Fatal);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidatorsResult, ELogVerbosity::Fatal);

	auto MakeLines = []()
	{
		TArray<FUBTTargetLine> Lines;
		Lines.AddDefaulted_GetRef().Platform = TEXT("Win64");
		Lines.AddDefaulted_GetRef().Platform = TEXT("SelectedConsole");
		Lines.Add(UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")));
		Lines.Add(UBTValidatorTest::MakeDiscoveredLine(TEXT("OtherConsole")));
		return Lines;
	};

	FUBTValidatorTestHelper WarnHelper;
	WarnHelper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: FakeConsole VALID"));
	WarnHelper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: OtherConsole INVALID"));
	TArray<FUBTTargetLine> WarnLines = MakeLines();
	WarnHelper.TestRemoveLinesWithoutSDK(WarnLines);
	CHECK_EQUALS(TEXT("Host, selected and valid discovered lines are kept"), WarnLines.Num(), 3);
	CHECK_EQUALS(TEXT("Missing SDK only warns by default"), WarnHelper.HasMissingPlatformSDKFailure(), false);

	FUBTValidatorTestHelper FailHelper(TEXT("(bFailOnMissingPlatformSDK=true)"));
	FailHelper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: FakeConsole VALID"));
	FailHelper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: OtherConsole INVALID"));
	TArray<FUBTTargetLine> FailLines = MakeLines();
	FailHelper.TestRemoveLinesWithoutSDK(FailLines);
	CHECK_EQUALS(TEXT("Missing SDK line removed"), FailLines.Num(), 3);
	CHECK_EQUALS(TEXT("Missing SDK fails when configured"), FailHelper.HasMissingPlatformSDKFailure(), true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::FailedCheckSkipsLinesWithoutCaching", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	const FUBTTargetLine PlatformLine = UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole"));
	Helper.SetPendingLines({ PlatformLine });
	Helper.SetFilteredFiles({
		MakeShared<FSCFile>(PlatformLine.Files[0], TEXT("//depot/FakeConsole/alpha.cpp"), ESCFileState::Edit),
		MakeShared<FSCFile>(TEXT("/d/root/Engine/Source/gamma.cpp"), TEXT("//depot/Engine/Source/gamma.cpp"), ESCFileState::Edit),
	});
	Helper.SetRunningWithPendingSDKCheck();

	Helper.TestOnSDKCheckComplete({ TEXT("FakeConsole") }, 6);

	CHECK_EQUALS(TEXT("Nothing is cached"), Helper.GetPlatformSDKStatus().Num(), 0);
	CHECK_EQUALS(TEXT("With nothing left to build the validation passes by default"), Helper.IsValidationPassed(), true);
	const TArray<FSCFileRef>& CacheFiles = Helper.GetFilteredFiles();
	CHECK_EQUALS(TEXT("Only the compiled file is left for the incremental cache"), CacheFiles.Num() == 1 ? CacheFiles[0]->GetFilename() : FString(), FString(TEXT("/d/root/Engine/Source/gamma.cpp")));
	TArray<FUBTTargetLine> NextRunLines = { UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")) };
	CHECK_EQUALS(TEXT("Checked again next time"), Helper.TestPlatformsToCheck(NextRunLines).Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::MissingSDKFailsValidationWhenConfigured", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	// The expected failure logs at Error, which Horde counts as a step error.
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidators, ELogVerbosity::Fatal);
	LOG_SCOPE_VERBOSITY_OVERRIDE(LogValidatorsResult, ELogVerbosity::Fatal);

	FUBTValidatorTestHelper Helper(TEXT("(bFailOnMissingPlatformSDK=true)"));
	Helper.SetPendingLines({ UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")) });
	Helper.SetRunningWithPendingSDKCheck();
	Helper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: FakeConsole INVALID"));

	Helper.TestOnSDKCheckComplete({ TEXT("FakeConsole") }, 0);

	CHECK_EQUALS(TEXT("Validation finishes as failed"), Helper.GetValidatorState() == EValidationStates::Failed, true);
	CHECK_EQUALS(TEXT("Failure reason is set"), Helper.GetFailureReason() == EFailureReason::Errors, true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::InvalidResultIsCheckedAgain", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: FakeConsole INVALID"));
	Helper.TestParsePlatformValidateLine(TEXT("##PlatformValidate: OtherConsole VALID"));

	TArray<FString> Platforms = Helper.TestPlatformsToCheck({ UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")), UBTValidatorTest::MakeDiscoveredLine(TEXT("OtherConsole")) });
	CHECK_EQUALS(TEXT("Only the invalid platform is checked again"), Platforms.Num() == 1 ? Platforms[0] : FString(), FString(TEXT("FakeConsole")));
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::ProjectWithOnlyAmbiguousTypesGetsNoLine", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bBuildAllTargetTypes=true)"));
	Helper.AddFakeFile(TEXT("/d/root/Game"), TEXT("Game.uproject"));
	Helper.SetFakeProjectTargets(TEXT("/d/root/Game/Game.uproject"), TMap<FString, FString>());

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Game/Source/alpha.cpp") }, { TEXT("Editor"), TEXT("Client"), TEXT("Server") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("No -TargetType line for the project"), Lines.Num(), 0);
	CHECK_EQUALS(TEXT("File reported as unassigned"), Unassigned.Num(), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::SharedParentFolderBuildsForEachChild", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/FakeParent/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("Selected platform line plus one per child platform"), Lines.Num(), 3);
	CHECK_EQUALS(TEXT("FakeConsole client line"), UBTValidatorTest::CountLines(Lines, TEXT("FakeConsole"), TEXT("Client")), 1);
	CHECK_EQUALS(TEXT("OtherConsole client line"), UBTValidatorTest::CountLines(Lines, TEXT("OtherConsole"), TEXT("Client")), 1);
	CHECK_EQUALS(TEXT("No unassigned files"), Unassigned.Num(), 0);

	FUBTValidatorTestHelper ExcludingHelper(TEXT("(bDiscoverPlatforms=true,ExcludedPlatforms=(\"OtherConsole\"))"));
	TArray<FUBTTargetLine> ExcludingLines;
	TArray<FString> ExcludingUnassigned;
	ExcludingHelper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/FakeParent/Source/alpha.cpp") }, { TEXT("Editor") }, ExcludingLines, ExcludingUnassigned);
	CHECK_EQUALS(TEXT("Excluded child gets no line"), UBTValidatorTest::CountLines(ExcludingLines, TEXT("OtherConsole"), TEXT("Client")), 0);
	CHECK_EQUALS(TEXT("Other child keeps its line"), UBTValidatorTest::CountLines(ExcludingLines, TEXT("FakeConsole"), TEXT("Client")), 1);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::BuildTargetLines::SelectedPlatformFolderIgnoresOtherChildren", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper(TEXT("(bDiscoverPlatforms=true)"));

	TArray<FUBTTargetLine> Lines;
	TArray<FString> Unassigned;
	Helper.TestBuildTargetLines({ TEXT("/d/root/Engine/Platforms/Windows/Source/alpha.cpp") }, { TEXT("Editor") }, Lines, Unassigned);

	CHECK_EQUALS(TEXT("Only the selected platform's line"), Lines.Num() == 1 && Lines[0].Platform == TEXT("Win64") && !Lines[0].bDiscoveredPlatform, true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::SDKCheck::CheckFinishingOutsideItsRunIsIgnored", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	Helper.SetPendingLines({ UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")) });
	Helper.SetRunningWithPendingSDKCheck();
	Helper.SetState(EValidationStates::Skipped);

	// The old check finishes while the task is skipped, then again during a later run
	Helper.TestOnSDKCheckComplete({ TEXT("FakeConsole") }, 0);
	CHECK_EQUALS(TEXT("The skipped task is not finished by the old check"), Helper.GetValidatorState() == EValidationStates::Skipped, true);
	Helper.SetState(EValidationStates::Running);
	Helper.TestOnSDKCheckComplete({ TEXT("FakeConsole") }, 0);

	CHECK_EQUALS(TEXT("The later run is not finished by the old check"), Helper.GetValidatorState() == EValidationStates::Running, true);
}

GROUP_TEST_CASE("UBTValidatorTest", "SubmitTool::Logic::Validators::FUBTValidator::ExcludeUncompiledFiles", "[SubmitTool][Logic][Validators][FUBTValidator]")
{
	FUBTValidatorTestHelper Helper;
	TArray<FUBTTargetLine> Lines = { UBTValidatorTest::MakeDiscoveredLine(TEXT("FakeConsole")) };
	Helper.TestRemoveLinesWithoutSDK(Lines);
	Helper.MarkUncompiled(TEXT("/d/root/Other/beta.cpp"));

	TArray<FSCFileRef> Files = {
		MakeShared<FSCFile>(TEXT("/d/root/Engine/Platforms/FakeConsole/alpha.cpp"), TEXT("//depot/Engine/Platforms/FakeConsole/alpha.cpp"), ESCFileState::Edit),
		MakeShared<FSCFile>(TEXT("/d/root/Other/beta.cpp"), TEXT("//depot/Other/beta.cpp"), ESCFileState::Edit),
		MakeShared<FSCFile>(TEXT("/d/root/Engine/Source/gamma.cpp"), TEXT("//depot/Engine/Source/gamma.cpp"), ESCFileState::Edit),
	};
	Helper.TestExcludeUncompiledFiles(Files);

	CHECK_EQUALS(TEXT("Only the compiled file is left for the incremental cache"), Files.Num() == 1 ? Files[0]->GetFilename() : FString(), FString(TEXT("/d/root/Engine/Source/gamma.cpp")));
}

#endif
