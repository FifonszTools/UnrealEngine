// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FExpressionAnalysis;
struct FScope;
struct FType;
struct FTypeRelationContext;

// As ApplyTypeToType (LSA:23952-24000): Type as the argument of a type that is applied to it. `void` in a type type of
// it is `true` (AsIdentityType, LSA:23924-23950). OutType: Type where nothing of it changes. False if not handled.
[[nodiscard]] bool ApplyTypeToType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, TQueryHandle<FType>& OutType);

// The same of a type no analysis of an expression has, as that of the body of a function with no return type, read where its
// signature is: Scope is the scope the expression is in
[[nodiscard]] bool ApplyTypeToType(FTypeRelationContext& Relation, const TQueryHandle<FScope>& Scope, const TQueryHandle<FType>& Type, TQueryHandle<FType>& OutType);
