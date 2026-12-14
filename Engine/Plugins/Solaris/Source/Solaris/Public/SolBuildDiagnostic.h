// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreMinimal.h"
#include "Logging/LogVerbosity.h"
#include "VerseVM/VVMDiagnostic.h"

#if WITH_VERSE_COMPILER
#include "VVMBuildDiagnostic.h"
#endif

enum class EPrintDisassemblyBehaviour : int32
{
	NoDisassembly = 0,
	TestOnly,
	DebugPrintOnly,
	Stdout
};

using FSolDiagnosticLocus = Verse::FDiagnosticLocus;
using FSolMethodDiagnosticLocus = Verse::FMethodDiagnosticLocus;

#if WITH_VERSE_COMPILER
using FSolDiagnosticInfo = Verse::FDiagnosticInfo;
using FSolDiagnostic = Verse::FDiagnostic;
using FSolBuildStatistics = Verse::FBuildStatistics;

struct ISolarisIdeDiagnostics;

SOLARIS_API const TSharedRef<ISolarisIdeDiagnostics> MakeNoLoggingIdeDiagnostics();
SOLARIS_API const TSharedRef<ISolarisIdeDiagnostics> MakeDefaultLoggingIdeDiagnostics();
SOLARIS_API void LogDefaultDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogDiagnosticMessageAsSuccess(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogWarningDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
SOLARIS_API void LogDisplayDiagnosticMessage(const FSolDiagnostic& BuildDiagnostic);
#endif
