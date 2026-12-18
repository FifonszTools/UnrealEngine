// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR

#include "EntityMetaDataLog.h"
#include "HAL/IConsoleManager.h"
#include "Misc/AutomationTest.h"

/** What the console commands that build test content (SceneGraph.EntityMetaData.BuildGym) report through, and the settings they check. */
namespace UE::EntityMetaData::Tests::GymCommand
{

/**
 * The errors, warnings and infos MakeGym reports, logged (LogEntityMetaData) instead of collected for a test: MakeGym reports to an
 * FAutomationTestBase, the tests' own reporting.
 *
 * Registered with the automation framework for the command's call only, as every FAutomationTestBase is from its construction to its
 * destruction, under a name no test uses. It lists no test (GetTests) and runs nothing (RunTest).
 */
class FGymBuildLog final : public FAutomationTestBase
{
public:
	FGymBuildLog()
		: FAutomationTestBase(TEXT("EntityMetaData.BuildGymCommandLog"), /*bInComplexTask*/ false)
	{
	}

	virtual EAutomationTestFlags GetTestFlags() const override
	{
		return EAutomationTestFlags::EditorContext | EAutomationTestFlags::StressFilter;
	}

	virtual uint32 GetRequiredDeviceNum() const override
	{
		return 1;
	}

	virtual FString GetBeautifiedTestName() const override
	{
		return TEXT("EntityMetaData.BuildGymCommandLog");
	}

	virtual void GetTests(TArray<FString>& OutBeautifiedNames, TArray<FString>& OutTestCommands) const override
	{
	}

	virtual bool RunTest(const FString& Parameters) override
	{
		return false;
	}

	AUTORTFM_OPEN virtual void AddError(const FString& InError, int32 InStackOffset = 0) override
	{
		++NumErrors;
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: %ls", *InError);
	}

	AUTORTFM_OPEN virtual void AddWarning(const FString& InWarning, int32 InStackOffset = 0) override
	{
		UE_LOGF(LogEntityMetaData, Warning, "SceneGraph.EntityMetaData.BuildGym: %ls", *InWarning);
	}

	AUTORTFM_OPEN virtual void AddInfo(const FString& InLogItem, int32 InStackOffset = 0, bool bInCaptureStack = false) override
	{
		UE_LOGF(LogEntityMetaData, Display, "SceneGraph.EntityMetaData.BuildGym: %ls", *InLogItem);
	}

	int32 NumErrors = 0;
};

/** Whether the bool console variable InName exists and is on; logs why the command refuses otherwise. */
inline bool IsSettingOn(const TCHAR* InName)
{
	const IConsoleVariable* Variable = IConsoleManager::Get().FindConsoleVariable(InName);
	if (Variable == nullptr)
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: the console variable '%ls' does not exist in this editor, and the gym needs it on. Nothing was built.", InName);
		return false;
	}
	if (!Variable->GetBool())
	{
		UE_LOGF(LogEntityMetaData, Error, "SceneGraph.EntityMetaData.BuildGym: '%ls' is off, and the gym is saved with it on. Turn it on (in the console: %ls 1) and run the command again. Nothing was built.", InName, InName);
		return false;
	}
	return true;
}

} // namespace UE::EntityMetaData::Tests::GymCommand

#endif // WITH_DEV_AUTOMATION_TESTS && WITH_AUTOMATION_WORKER && WITH_EDITOR
