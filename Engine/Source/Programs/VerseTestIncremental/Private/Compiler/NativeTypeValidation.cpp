// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/NativeTypeValidation.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Misc/AssertionMacros.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp
// LST: Legacy/Semantics/LegacySemanticTypes.cpp

// 1 - initial version
// 2 - a type variable whose bounds lead back to it is walked once
static constexpr uint32 GNativeTypeValidationVersion = 2;

void AddNativeTypeValidation(FQueryRegistration& Registration)
{
	Registration.AddVersion(GNativeTypeValidationVersion);
}

namespace
{
struct FNativeTypeValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;
	EValidateTypeIsNativeContext NativeContext;
	const VerseInc::CExpressionBase& DefineeAst;
	FGlitchList& Glitches;

	bool bNotHandled = false;

	// The type variables Validate is in the bounds of
	TArray<TQueryHandle<FType>, TInlineAllocator<4>> VariablesInProgress;

	// The definition of Class, as a lookup gives it
	TQueryHandle<FDefinition> GetDefinition(const FClassType& Class) const
	{
		return Class.Definition.Declaration.IsNullOrEmpty() ? FindLookupDefinition(Table, Class.Definition.BuiltIn) : Class.Definition.Declaration;
	}

	// As CClass::IsNative of Class, a definition
	ESpecifier IsNative(const TQueryHandle<FDefinition>& Class) const
	{
		if (IsBuiltIn(*Class.Get()))
		{
			return HasClassAttribute(Context, Project, Table, Class, Table.NativeClass);
		}
		return IsNativeClass(Table, *Context.Execute(DefinitionAttributesQuery, Project, Class).Get());
	}

	// As CClass::IsNativeRepresentation (LegacySemanticClass.cpp:298-308): the class or a class up its super class chain is native
	ESpecifier IsNativeRepresentation(const TQueryHandle<FDefinition>& Class) const
	{
		TArray<TQueryHandle<FDefinition>, TInlineAllocator<16>> Visited;
		for (TQueryHandle<FDefinition> Current = Class; !Current.Identity.IsZero() && !Visited.Contains(Current);)
		{
			const ESpecifier Native = IsNative(Current);
			if (Native != ESpecifier::No)
			{
				return Native;
			}
			if (IsBuiltIn(*Current.Get()))
			{
				const TQueryHandle<FBuiltInDefinition>& Super = Current.Get()->BuiltIn.Get()->Super;
				Current = Super.IsNullOrEmpty() ? TQueryHandle<FDefinition>() : FindLookupDefinition(Table, Super);
				continue;
			}
			const FSuperTypes& SuperTypes = *Context.Execute(SuperTypesQuery, Project, Current).Get();
			if (SuperTypes.Kind == ESuperTypesKind::NotHandled)
			{
				// TODO: a super class list that is not handled (SuperTypesQuery)
				return ESpecifier::NotHandled;
			}
			Visited.Add(Current);
			Current = SuperTypes.SuperClass.Definition;
		}
		return ESpecifier::No;
	}

	// As ClassKindAsCString of GetClassKind and AsNameCString of Class. False if not handled.
	bool Describe(const TQueryHandle<FDefinition>& Class, EClassDefinitionKind& OutKind, const char*& OutKindString, uLang::CUTF8String& OutName) const
	{
		OutKind = EClassDefinitionKind::Class;
		if (IsBuiltIn(*Class.Get()))
		{
			// A built-in class is no struct and no interface
			OutName = Class.Get()->BuiltIn.Get()->Name;
		}
		else if (GetClassMacroCall(Context, *Class.Get(), OutKind) == nullptr || !GetClassName(Context, Project, Class, OutName))
		{
			return false;
		}
		OutKindString = OutKind == EClassDefinitionKind::Class ? "class" : OutKind == EClassDefinitionKind::Struct ? "struct" : "interface";
		return true;
	}

	// As ValidateTypeIsNative of a class (LSA:4639-4682)
	void ValidateClass(const FClassType& DataClass)
	{
		const TQueryHandle<FDefinition> Class = GetDefinition(DataClass);
		EClassDefinitionKind Kind = EClassDefinitionKind::Class;
		const char* KindString = nullptr;
		uLang::CUTF8String Name;
		if (Class.Identity.IsZero() || !Describe(Class, Kind, KindString, Name))
		{
			bNotHandled = true;
			return;
		}

		ESpecifier Native = ESpecifier::Yes;
		VerseLegacy::EDiagnostic Diagnostic = VerseLegacy::EDiagnostic::ErrSemantic_NonNativeStructInNativeFunction;
		uLang::CUTF8String Message;
		switch (NativeContext)
		{
		case EValidateTypeIsNativeContext::Parameter:
			Native = IsNative(Class);
			Message = uLang::CUTF8String("`%s %s used as a parameter/result in a native function must also be native.", KindString, Name.AsCString());
			break;
		case EValidateTypeIsNativeContext::Member:
			Native = Kind == EClassDefinitionKind::Struct ? IsNative(Class) : ESpecifier::Yes;
			Diagnostic = VerseLegacy::EDiagnostic::ErrSemantic_NonNativeStructInNativeClass;
			Message = uLang::CUTF8String("`%s %s contained as a member in a native type must also be native.", KindString, Name.AsCString());
			break;
		case EValidateTypeIsNativeContext::NativeMember:
			Native = IsNativeRepresentation(Class);
			Diagnostic = VerseLegacy::EDiagnostic::ErrSemantic_NonNativeTypeInNativeMember;
			Message = uLang::CUTF8String("`%s %s` contained in a native member must have a native representation.", KindString, Name.AsCString());
			break;
		default:
			checkNoEntry();
			break;
		}
		if (Native == ESpecifier::NotHandled)
		{
			bNotHandled = true;
		}
		else if (Native == ESpecifier::No)
		{
			ReportGlitch(Glitches, DefineeAst, Diagnostic, MoveTemp(Message));
		}
	}

	// As ValidateTypeIsNative of the normal type of what Canonicalize makes of Type (LSA:4629-4716, LST:1429-1486)
	void Validate(const TQueryHandle<FType>& Type)
	{
		if (Type.IsNullOrEmpty())
		{
			bNotHandled = true;
			return;
		}
		const TQueryHandle<FType> NormalType = GetNormalType(Type);
		const FType& Normal = *NormalType.Get();
		switch (Normal.Kind)
		{
		case ETypeKind::Unknown:
			// TODO: the type of an error
			bNotHandled = true;
			break;
		case ETypeKind::Class:
			// Canonicalize makes an instance of a parametric class its class, which the definition is of both
			ValidateClass(static_cast<const FClassType&>(Normal));
			break;
		case ETypeKind::Variable:
		{
			// Canonicalize makes a type variable its upper bound, or `any`
			const TQueryHandle<FType>& PositiveType = static_cast<const FTypeVariableType&>(Normal).PositiveType;
			if (PositiveType.IsNullOrEmpty())
			{
				bNotHandled = true;
				break;
			}
			// Variables that bound each other, `t:subtype(u), u:subtype(t)`: the legacy compiler never ends there
			if (VariablesInProgress.Contains(NormalType))
			{
				break;
			}
			if (const FTypeType* TypeType = GetNormalType(PositiveType).Get()->As<FTypeType>())
			{
				VariablesInProgress.Add(NormalType);
				Validate(TypeType->PositiveType);
				VariablesInProgress.Pop(EAllowShrinking::No);
			}
			break;
		}
		case ETypeKind::Array:
			Validate(static_cast<const FArrayType&>(Normal).InnerType);
			break;
		case ETypeKind::Generator:
			Validate(static_cast<const FGeneratorType&>(Normal).InnerType);
			break;
		case ETypeKind::Map:
			Validate(static_cast<const FMapType&>(Normal).KeyType);
			Validate(static_cast<const FMapType&>(Normal).ValueType);
			break;
		case ETypeKind::Pointer:
			Validate(static_cast<const FPointerType&>(Normal).PositiveValueType);
			break;
		case ETypeKind::Option:
			Validate(static_cast<const FOptionType&>(Normal).ValueType);
			break;
		case ETypeKind::Tuple:
			for (const TQueryHandle<FType>& Element : static_cast<const FTupleType&>(Normal).Elements)
			{
				Validate(Element);
			}
			break;
		case ETypeKind::Union:
			// TODO: Canonicalize of a `union`, whose payload types Transform walks: no query makes a union type
			bNotHandled = true;
			break;
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Rational:
		case ETypeKind::Float:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::TypeType:
		case ETypeKind::Module:
		case ETypeKind::Enumeration:
		case ETypeKind::Reference:
		case ETypeKind::Function:
		case ETypeKind::Named:
		case ETypeKind::Persistable:
		case ETypeKind::Object:
			break;
		case ETypeKind::Alias:
		case ETypeKind::Slot:
		default:
			// GetNormalType gives no alias, and no output of a query has a slot
			checkNoEntry();
			break;
		}
	}
};
} // namespace

bool ValidateTypeIsNative(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const FBuiltInTable& Table, const TQueryHandle<FType>& Type,
	EValidateTypeIsNativeContext NativeContext, const VerseInc::CExpressionBase& DefineeAst, FGlitchList& Glitches)
{
	FNativeTypeValidation Validation{Context, Project, Table, NativeContext, DefineeAst, Glitches};
	Validation.Validate(Type);
	return !Validation.bNotHandled;
}
