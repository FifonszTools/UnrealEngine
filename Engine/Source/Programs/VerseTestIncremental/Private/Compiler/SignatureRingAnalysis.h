// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FDefinition;
struct FExpressionAnalysis;

// As Instantiate of a function whose signature is being analyzed (LSA:23816-23826), of a use of Function in a value
// written where a type of a declaration is: bOutCloses if the use closes a ring of types, which is reported on the definee
// of Function, and the use is an error. False if not handled.
[[nodiscard]] bool ReportFunctionUseThatClosesRing(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Function, bool& bOutCloses);
