// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "TestScript/TestScriptResult.h"

#include "Containers/Array.h"
#include "Containers/StringView.h"
#include "HAL/Platform.h"
#include "Misc/Optional.h"

#include "uLang/Common/Text/UTF8String.h"

// Stands in for the engine's package type, which the runner reads `?PackageType` of a `vpackage` as: the case is ignored
enum class EVersePackageType : uint8
{
	VNI,
	Content,
	PublishedContent,
	Assets
};

TOptional<EVersePackageType> ToVersePackageType(const FStringView String);

namespace VerseLegacy
{
	/**
	 * Runs one .versetest file, or every one under a directory, through the Legacy compiler copy.
	 * Front end only. The packages of the project at EnvironmentProjectPath are what the tests compile against.
	 * If bParseOnly, nothing is analyzed: a script is parsed, and of its asserts only those the parser alone decides are run.
	 * If bIdentifiers, an entry also gets the identifier dump of the body of each assert_valid and assert_semantic_error.
	 * OutResults, if given, gets one entry per script.
	 */
	bool RunTestScripts(const uLang::CUTF8String& EnvironmentProjectPath, const uLang::CUTF8String& FileOrDirectoryPath, bool bVerbose, bool bParseOnly, bool bIdentifiers, ::TArray<FTestScriptResult>* OutResults);
}
