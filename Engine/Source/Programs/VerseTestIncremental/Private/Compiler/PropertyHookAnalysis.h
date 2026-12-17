// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/QueryHandle.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

struct FDefinition;
struct FExpressionAnalysis;

// The function the legacy analyzer makes in a class that implements `property_changed_interface` for a `var` an attribute
// names the hook of (TrySynthesizePropertyChangedInterfaceVarOnChangeHooks, LSA:6031-6115): Prefix, the name of the `var`
// and Suffix. No query has it as a member.

// Whether no type Class is or inherits from has such a function of the name Name: Name is not made that way, or none of
// them has a `var` of that name with a string that holds Name under an attribute. False where one may have it, and where
// it is not handled.
[[nodiscard]] bool HasNoPropertyChangedHook(FExpressionAnalysis& Analysis, const TQueryHandle<FDefinition>& Class, const uLang::CUTF8String& Name, const uLang::CUTF8String& Prefix,
	const uLang::CUTF8String& Suffix);
