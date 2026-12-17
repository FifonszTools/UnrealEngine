// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "HAL/Platform.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FExpressionAnalysis;
namespace VerseInc
{
class CExprIdentifierUnresolved;
}

// As AnalyzeDefinitionQualifier and VerifyQualificationIsOk (LSA:21031-21041, 21135-21205) of the qualifier of Identifier,
// the name of Local, a local of the tree, that is not `(local:)`. Handled where an error is reported of the qualifier
// and nothing but the local has its name, so that it is in conflict with nothing whatever its qualifier. False if not
// handled.
[[nodiscard]] bool AnalyzeLocalDefinitionQualifier(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, int32 Local);
