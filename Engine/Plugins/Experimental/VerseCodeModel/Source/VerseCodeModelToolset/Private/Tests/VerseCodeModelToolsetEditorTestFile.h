// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

// Defines WITH_AUTOMATION_TESTS, so it has to come before the guard rather than inside it.
#include "Misc/AutomationTest.h"

#if WITH_AUTOMATION_TESTS

#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "Misc/CoreMiscDefines.h"

namespace UE::VerseCodeModel::Toolset::Tests
{

/**
 * A Verse class the editor's own program compiles for a test's duration: a .verse file written under the Verse content
 * of a project plugin and built as the editor builds, so a class added beside it has a module with a folder to be
 * authored into. On the way out the file goes and the program is rebuilt without it. The host is the first enabled
 * project plugin that can contain Verse. The code model's tests keep one of their own, which this does not reach: a
 * test fixture is not the model's public API.
 */
class FToolsetEditorTestFile
{
public:
	/** Writes InClassText, which declares InClassName at its top level, as InClassName.verse and builds. */
	FToolsetEditorTestFile(const FString& InClassName, const FString& InClassText);

	~FToolsetEditorTestFile();

	UE_NONCOPYABLE(FToolsetEditorTestFile);

	/** Fails the test when no host plugin was found or the file did not build, with the reason in the report. */
	bool ReportCompiled(FAutomationTestBase& Test) const;

	/** The module the file declares into: the host's Verse path under the tests' own folder. */
	const UE::Core::FVersePath& GetModulePath() const { return ModulePath; }

	const FString& GetFilePath() const { return FilePath; }

private:
	static bool Rebuild();

	UE::Core::FVersePath ModulePath;

	UE::Core::FVersePath ClassPath;

	FString FilePath;

	FString ClassText;

	bool bCompiled = false;
};

} // namespace UE::VerseCodeModel::Toolset::Tests

#endif // WITH_AUTOMATION_TESTS
