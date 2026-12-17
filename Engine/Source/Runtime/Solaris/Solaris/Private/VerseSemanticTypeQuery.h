// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#if WITH_VERSE_COMPILER && WITH_VERSE_BPVM

#include "CoreTypes.h"
#include "uLang/Semantics/SemanticClass.h"
#include "uLang/Semantics/SemanticEnumeration.h"
#include "uLang/Semantics/SemanticProgram.h"
#include "ULangUEUtils.h"
#include "UObject/CoreRedirects.h"
#include "VerseVM/VVMPackageName.h"

namespace Verse
{

template <typename ULangSemanticType>
struct FVerseSemanticTypeQuery
{
	static constexpr bool bIsVoid = std::is_same_v<ULangSemanticType, void>;
	static constexpr bool bIsClass = std::is_same_v<ULangSemanticType, uLang::CClass>;
	static constexpr bool bIsModule = std::is_same_v<ULangSemanticType, uLang::CModulePart>;
	static constexpr bool bIsTuple = std::is_same_v<ULangSemanticType, uLang::CTupleType>;
	static constexpr bool bIsEnum = std::is_same_v<ULangSemanticType, uLang::CEnumeration>;
	static_assert(bIsClass || bIsModule || bIsTuple || bIsEnum || bIsVoid);

	// Only meaningful when ULangSemanticType is CClass; always false otherwise.
	static bool IsInterfaceKind(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass) { return SemanticType->IsInterface(); }
		else { return false; }
	}

	static const uLang::CDefinition* GetDefinition(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->Definition();
		}
		else if constexpr (bIsModule)
		{
			return SemanticType->GetModule();
		}
		else if constexpr (bIsEnum)
		{
			return SemanticType->Definition();
		}
		else
		{
			static_assert(bIsClass || bIsModule || bIsEnum);
			return nullptr;
		}
	}

	static const uLang::CScope* GetScope(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return &SemanticType->GetParametricTypeScope();
		}
		else if constexpr (bIsModule)
		{
			return SemanticType;
		}
		else if constexpr (bIsEnum)
		{
			return SemanticType;
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum));
			return nullptr;
		}
	}

	static FString GetAssetName(const ULangSemanticType* SemanticType, bool bCurrentCompilationUnitAllowsNative)
	{
		if constexpr (bIsClass || bIsModule || bIsEnum)
		{
			const uLang::UTF8Char ModuleSeparator = bCurrentCompilationUnitAllowsNative ? '_' : '-';
			FString AssetName = FULangConversionUtils::ULangStrToFString(GetScope(SemanticType)->GetScopePath(ModuleSeparator, uLang::CScope::EPathMode::PackageRelative));
			if constexpr (bIsModule)
			{
				if (AssetName.IsEmpty())
				{
					AssetName = Verse::FPackageName::RootModuleClassName;
				}
			}
			return AssetName;
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum));
			return TEXT("");
		}
	}

	static bool IsAbstract(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			// Interfaces are always abstract in the BPVM sense (cannot be instantiated).
			return SemanticType->IsInterface()
				|| SemanticType->IsAbstract();
		}
		else
		{
			return false;
		}
	}

	static bool IsConcrete(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsConcrete();
		}
		else if constexpr (bIsModule)
		{
			return true;
		}
		else
		{
			return false;
		}
	}

	static bool IsCastable(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsCastable();
		}
		else
		{
			return false;
		}
	}

	static bool HasFinalSuperAttribute(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->HasFinalSuperAttribute();
		}
		else
		{
			return false;
		}
	}

	static bool IsPersistable(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsPersistable();
		}
		else
		{
			return false;
		}
	}

	static bool IsParametric(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsParametric();
		}
		else
		{
			return false;
		}
	}

	static bool IsPersonaConstructible(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsPersonaConstructible();
		}
		else if constexpr (bIsTuple)
		{
			return true;
		}
		else
		{
			return false;
		}
	}

	static bool HasVars(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->HasOrInheritsVar();
		}
		else
		{
			return false;
		}
	}

	static const uLang::CAstNode* GetAstNode(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->Definition()->GetIrNode();
		}
		else if constexpr (bIsModule)
		{
			return SemanticType->GetAstNode();
		}
		else if constexpr (bIsEnum)
		{
			return SemanticType->GetIrNode();
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum));
			return nullptr;
		}
	}

	static ECoreRedirectFlags GetRedirectFlags(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return SemanticType->IsStruct() ? ECoreRedirectFlags::Type_Struct : ECoreRedirectFlags::Type_Class;
		}
		else if constexpr (bIsModule)
		{
			return ECoreRedirectFlags::Type_Class;
		}
		else if constexpr (bIsEnum)
		{
			return ECoreRedirectFlags::Type_Enum;
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum));
			return ECoreRedirectFlags::None;
		}
	}

	static const char* WhatAmI(const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			return uLang::ClassKindAsCString(SemanticType->GetClassKind());
		}
		else if constexpr (bIsModule)
		{
			return "module";
		}
		else if constexpr (bIsTuple)
		{
			return "tuple";
		}
		else if constexpr (bIsEnum)
		{
			return "enumeration";
		}
		else if constexpr (bIsVoid)
		{
			return "other";
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum || bIsTuple || bIsVoid));
			return nullptr;
		}
	}

	static const uLang::CExpressionBase* GetNativeExpression(const uLang::CSemanticProgram* SemanticProgram, const ULangSemanticType* SemanticType)
	{
		if constexpr (bIsClass)
		{
			if (SemanticType->IsInterface())
			{
				return SemanticType->IsNative() ? SemanticType->GetIrNode() : nullptr;
			}
			return SemanticType->Definition()->GetNativeSpecifierExpression();
		}
		else if constexpr (bIsEnum)
		{
			return SemanticType->IsNative() ? SemanticType->GetIrNode() : nullptr;
		}
		else if constexpr (bIsModule)
		{
			for (const uLang::CFunction* SemanticFunction : SemanticType->GetModule()->template GetDefinitionsOfKind<uLang::CFunction>())
			{
				if (SemanticFunction->GetPackage() != SemanticType->GetPackage() ||
					SemanticFunction->GetBodyClassDefinitionIr())
				{
					continue;
				}
				if (auto Expr = SemanticFunction->GetAttributes().FindAttributeExpr(SemanticProgram->_nativeClass, *SemanticProgram))
				{
					return Expr;
				}
				if (auto Expr = SemanticFunction->GetAttributes().FindAttributeExpr(SemanticProgram->_nativeCallClass, *SemanticProgram))
				{
					return Expr;
				}
			}
			return nullptr;
		}
		else
		{
			static_assert(!(bIsClass || bIsModule || bIsEnum));
			return nullptr;
		}
	}
};

} // namespace Verse
#endif // WITH_VERSE_COMPILER && WITH_VERSE_BPVM
