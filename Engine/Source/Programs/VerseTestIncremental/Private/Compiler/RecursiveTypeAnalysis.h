// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FType;
struct FTypeRelationContext;

// As RequireTypeIsNotRecursive (LSA:22435-22626), with no glitch: whether Type, which may have flow types of the analysis
// of Relation in it, is made of itself. Not for the analysis of a signature, whose type variables may have no bounds yet.
// False if not handled.
[[nodiscard]] bool IsRecursiveType(FTypeRelationContext& Relation, const TQueryHandle<FType>& Type, bool& bOutRecursive);
