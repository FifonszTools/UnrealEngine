// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VVMULangNames.h"
#include "ULangUEUtils.h"
#include "UObject/Package.h"
#include "VerseVM/VVMNames.h"
#include "VerseVM/VVMPackageName.h"
#include "VerseVM/VVMPackageTypes.h"
#include "uLang/Diagnostics/Diagnostics.h"
#include "uLang/Diagnostics/Glitch.h"
#include "uLang/Semantics/Expression.h"
#include "uLang/Semantics/SemanticScope.h"

namespace Verse::Names
{

FName GetTruncatedFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, FStringView Name)
{
	if (Diagnostics != nullptr)
	{
		if (Name.Len() >= NAME_SIZE)
		{
			Diagnostics->AppendGlitch(uLang::EDiagnostic::ErrSemantic_TooLongIdentifier, LocusExpr);
			Name.LeftInline(NAME_SIZE - 1); // Brutal truncation to make it possible to continue
		}
	}
	return FName(Name);
}

FName VersePropToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName, const uLang::CUTF8StringView& CrcVerseName, bool* bWasVerseName /* = nullptr */)
{
	// Non-FName names are mangled
	FString UEName = VersePropToUEName(FULangConversionUtils::ULangStrToFString(VerseName), FULangConversionUtils::ULangStrToFString(CrcVerseName), bWasVerseName);
	return GetTruncatedFName(Diagnostics, LocusExpr, UEName);
}

FName VersePropToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName, bool* bWasVerseName /* = nullptr */)
{
	return VersePropToUEFName(Diagnostics, LocusExpr, VerseName, VerseName, bWasVerseName);
}

// This version of the method above will not generate any diagnostics if the name gets truncated.
FName VersePropToUEFName(const uLang::CUTF8StringView& VerseName, const uLang::CUTF8StringView& CrcVerseName, bool* bWasVerseName /* = nullptr */)
{
	return VersePropToUEFName(nullptr, nullptr, VerseName, CrcVerseName, bWasVerseName);
}

FName VersePropToUEFName(const uLang::CUTF8StringView& VerseName, bool* bWasVerseName /* = nullptr */)
{
	return VersePropToUEFName(nullptr, nullptr, VerseName, VerseName, bWasVerseName);
}

FName VerseFuncToUEFName(uLang::CDiagnostics* Diagnostics, const uLang::CAstNode* LocusExpr, const uLang::CUTF8StringView& VerseName)
{
	FString UEName = VerseFuncToUEName(FULangConversionUtils::ULangStrToFString(VerseName));
	return GetTruncatedFName(Diagnostics, LocusExpr, UEName);
}

FName VerseFuncToUEFName(const uLang::CUTF8StringView& VerseName)
{
	return VerseFuncToUEFName(nullptr, nullptr, VerseName);
}

} // namespace Verse::Names