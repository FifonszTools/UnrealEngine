// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Logging/LogVerbosity.h"
#include "VVMBuildDiagnostic.h"

enum class EPrintDisassemblyBehaviour : int32
{
	NoDisassembly = 0,
	TestOnly,
	DebugPrintOnly,
	Stdout
};

using FSolDiagnosticInfo = Verse::FDiagnosticInfo;
using FSolDiagnosticLocus = Verse::FDiagnosticLocus;
using FSolDiagnostic = Verse::FDiagnostic;
using FSolBuildStatistics = Verse::FBuildStatistics;
using FSolMethodDiagnosticLocus = Verse::FMethodDiagnosticLocus;

#if WITH_VERSE_COMPILER
struct ISolarisIdeDiagnostics;

SOLARIS_API const TSharedRef<ISolarisIdeDiagnostics> MakeNoLoggingIdeDiagnostics();
SOLARIS_API const TSharedRef<ISolarisIdeDiagnostics> MakeDefaultLoggingIdeDiagnostics();
SOLARIS_API void LogDefaultDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogDiagnosticMessageAsSuccess(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogWarningDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogDisplayDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
#endif
