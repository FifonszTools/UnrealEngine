// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/Utf8String.h"
#include "CoreMinimal.h"
#include "VerseVM/VVMPackageTypes.h"
#include "uLang/Common/Text/UTF8String.h"

struct FTopLevelAssetPath;

namespace uLang
{
class CAstNode;
class CDiagnostics;
class CScope;
} // namespace uLang

namespace Verse::Names
{

// Return a truncated FName and generate a diagnostic message.
VERSEVMCODEGEN_API FName GetTruncatedFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, FStringView Name);

// Convert a verse property name to a UE name.  If Diagnostics is supplied, then
// a diagnostic entry will be added if the name is too long to fix into an FName.
// If diagnostics aren't supplied, the routine will generate a runtime failure.
VERSEVMCODEGEN_API FName VersePropToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName, const uLang::CUTF8StringView& CrcVerseName, bool* bWasVerseName = nullptr);
// This variant can not be used for data members in interfaces.
VERSEVMCODEGEN_API FName VersePropToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName, bool* bWasVerseName = nullptr);

// This version of the method above will generate an runtime failure if the name is too long
VERSEVMCODEGEN_API FName VersePropToUEFName(const uLang::CUTF8StringView& VerseName, const uLang::CUTF8StringView& CrcVerseName, bool* bWasVerseName = nullptr);
// This variant can not be used for data members in interfaces.
VERSEVMCODEGEN_API FName VersePropToUEFName(const uLang::CUTF8StringView& VerseName, bool* bWasVerseName = nullptr);

// Convert a verse function name to a UE name.  If Diagnostics is supplied, then
// a diagnostic entry will be added if the name is too long to fix into an FName.
// If diagnostics aren't supplied, the routine will generate a runtime failure.
VERSEVMCODEGEN_API FName VerseFuncToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName);

// This version of the method above will generate an runtime failure if the name is too long
VERSEVMCODEGEN_API FName VerseFuncToUEFName(const uLang::CUTF8StringView& VerseName);
} // namespace Verse::Names