// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DataDefinitionValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/OverrideLinkQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - reports a `predicts` member of a type that cannot be one, and a `var` of a module whose type is no weak map
// 3 - a data member with no value is checked against a constructor that is not public too (GetConstructorAccessibilityScope)
static constexpr uint32 GDataDefinitionValidationQueryVersion = 3;

static void RegisterDataDefinitionValidationQueries(IQuerySession& Session)
{
	// For RequireEffects, and with it the accessibility scopes and their relations
	AddExpressionAnalysis(Session.RegisterQuery(&DataDefinitionValidationQuery, "DataDefinitionValidationQuery")
		.AddVersion(GDataDefinitionValidationQueryVersion));
}
static const FQueryRegistrar GDataDefinitionValidationQueriesRegistrar(&RegisterDataDefinitionValidationQueries);

namespace
{
struct FDataDefinitionValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Self;
	const VerseInc::CExprDefinition& DefinitionNode;
	const FScope& Scope;

	FGlitchList Glitches;

	// Something a check reads is not handled: that check reports nothing
	bool bNotHandled = false;

	// As AppendGlitch on the CExprDataDefinition, which has the mapping of the definition
	void Report(VerseLegacy::EDiagnostic Id, uLang::CUTF8String Message = uLang::CUTF8String())
	{
		ReportGlitch(Glitches, DefinitionNode, Id, MoveTemp(Message));
	}

	// As _Context._Scope->AsClass(): the kind of the class the definition is a member of. False of a member of a module.
	bool GetClassKind(EClassDefinitionKind& OutKind) const
	{
		return Scope.Kind == EScopeKind::Class && GetClassMacroCall(Context, *Scope.Type.Get(), OutKind) != nullptr;
	}

	void Validate()
	{
		ValidateModuleScopedVar();
		RequireMutableEffects();
		ValidateConstructorAccess();
		ValidatePredictsType();

		// TODO: ValidateTypeIsNative of the type of a member of a class that is native or has `replicatable`
		// (LSA:22382-22398): with the types that have a native representation
	}

	// As ValidateModuleScopedVarDef (LSA:21403-21521), the task of a `var` of a module (LSA:21717-21725)
	void ValidateModuleScopedVar()
	{
		if (!Self.bVar || GetLogicalScope(Self.Scope).Get()->Kind != EScopeKind::ModulePart)
		{
			return;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType)
		{
			bNotHandled = true;
			return;
		}

		// The key and the value of the weak map the type is held against are fresh flow types there, which take every type:
		// `any` on the negative side. What they then hold is read below, where this is not handled.
		const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
		const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
		const TQueryHandle<FType> WeakMapType = Context.Execute(MapTypeQuery, FalseType, FalseType, true);
		const TQueryHandle<FType> NegativeWeakMapType = Context.Execute(MapTypeQuery, AnyType, AnyType, true);
		const TQueryHandle<FType> PointerType = Context.Execute(PointerTypeQuery, NegativeWeakMapType, WeakMapType);
		const TQueryHandle<FType> NegativePointerType = Context.Execute(PointerTypeQuery, WeakMapType, NegativeWeakMapType);

		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(Scope)};
		ESubtype Constrained = Constrain(Relation, Type.PositiveType, NegativePointerType);
		if (Constrained == ESubtype::Yes)
		{
			Constrained = Constrain(Relation, PointerType, Type.NegativeType);
		}
		switch (Constrained)
		{
		case ESubtype::No:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Module-scoped `var` must have `weak_map` type.");
			break;
		case ESubtype::Yes:
			// TODO: a weak map: ErrSemantic_Unimplemented unless its key is a class with `module_scoped_var_weak_map_key`
			// (AsModuleScopedVarWeakMapKeyType), and of a persistent key class unless its value is persistable and the
			// package has no more persistent `var`s than it may (LSA:21430-21520). With `weak_map(k, v)` in a type
			// position, which is not handled, so no weak map comes here yet.
			bNotHandled = true;
			break;
		case ESubtype::NotHandled:
			// TODO: a relation that is not handled (TypeRelations.h)
			bNotHandled = true;
			break;
		}
	}

	// As the RequireEffects of a mutable data definition and of a live one (LSA:21726-21731, 21856-21860), against the
	// context AnalyzeMemberDefinitions analyzes the members of the scope with
	void RequireMutableEffects()
	{
		const bool bModule = GetLogicalScope(Self.Scope).Get()->Kind == EScopeKind::ModulePart;
		const bool bVar = Self.bVar && !bModule;
		const bool bLive = Self.bLive && DefinitionNode.ValueDomain();
		if (!bVar && !bLive)
		{
			return;
		}

		FExprCtx ExprCtx;
		TQueryHandle<FDefinition> Class;
		if (!GetMemberContext(Context, Project, Self.Scope, ExprCtx, Class))
		{
			bNotHandled = true;
			return;
		}

		// No node is analyzed: the tree stays empty
		FAnalyzedExpression Tree;
		FExpressionAnalysis Analysis{Context, Project, Self.Node, Self.Scope, GetUploadedAtFNVersion(Scope), {Definition}, Tree, Glitches};
		const FEffectSet RequiredEffects(EVerseEffect::Allocates);
		if (bVar && !RequireEffects(Analysis, DefinitionNode, RequiredEffects, ExprCtx.AllowedEffects, "mutable data definition"))
		{
			// TODO: the effects of a class's constructor that are not known (ClassSpecifiersQuery)
			bNotHandled = true;
		}
		if (bLive && !RequireEffects(Analysis, DefinitionNode, RequiredEffects, ExprCtx.AllowedEffects, "live data definition"))
		{
			bNotHandled = true;
		}
	}

	// As the check of a data member with no value against the constructor of its class (LSA:22297-22331)
	void ValidateConstructorAccess()
	{
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (DefinitionNode.Value() || !GetClassKind(ClassKind))
		{
			return;
		}
		const uint32 UploadedAtFNVersion = GetUploadedAtFNVersion(Scope);
		if (ClassKind == EClassDefinitionKind::Interface && !VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceInterfaceDataMustBeInitializedOrAccessible(UploadedAtFNVersion))
		{
			return;
		}

		FAccessibilityScope ConstructorScope;
		FAccessibilityScope DataMemberScope;
		if (!GetConstructorAccessibilityScope(Context, Project, Scope.Type, ConstructorScope) || !GetAccessibilityScope(Context, Project, Definition, DataMemberScope))
		{
			// TODO: a constructor level or an accessibility scope that is not handled (GetConstructorAccessibilityScope,
			// GetAccessibilityScope, LSA:22305, 22315)
			bNotHandled = true;
			return;
		}

		// As IsMoreAccessibleThan: the constructor is accessible from somewhere the data member is not
		switch (IsSubsetOf(Context, Project, ConstructorScope, DataMemberScope, UploadedAtFNVersion))
		{
		case EAccessible::Yes:
			return;
		case EAccessible::No:
			break;
		case EAccessible::NotHandled:
			bNotHandled = true;
			return;
		}

		for (const VerseInc::SAttribute& Attribute : GetDataMemberName(Self)->_Attributes)
		{
			if (Attribute._Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				// TODO: a member with accessors is not checked (_OptionalAccessors): with calls
				bNotHandled = true;
				return;
			}
		}

		uLang::CUTF8String DataMemberText;
		uLang::CUTF8String ConstructorText;
		if (!DescribeAccessibilityScope(Context, DataMemberScope, DataMemberText) || !DescribeAccessibilityScope(Context, ConstructorScope, ConstructorText))
		{
			bNotHandled = true;
			return;
		}
		Report(VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
			uLang::CUTF8String("Data member '%s', as accessible %s, which is less accessible than the constructor, which is accessible %s. Scopes that have access to the constructor but not the data member will be unable to create an instance of the class.",
				Self.Name.AsCString(), DataMemberText.AsCString(), ConstructorText.AsCString()));
	}

	// As CClass::IsStruct of Class
	ESpecifier IsStruct(const FClassType& Class) const
	{
		// A built-in class is no struct
		const TQueryHandle<FDefinition>& Declaration = Class.Definition.Declaration;
		if (Declaration.Identity.IsZero())
		{
			return ESpecifier::No;
		}
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Declaration.Get(), ClassKind) == nullptr)
		{
			return ESpecifier::NotHandled;
		}
		return ClassKind == EClassDefinitionKind::Struct ? ESpecifier::Yes : ESpecifier::No;
	}

	// As CNormalType::CanBePredictsVarDataType of the normal type of Type, for the definition: bEpicInternal is
	// CanAccessEpicInternal of its scope
	ESpecifier CanBePredictsVarDataType(const TQueryHandle<FType>& Type, bool bEpicInternal) const
	{
		if (Type.IsNullOrEmpty())
		{
			return ESpecifier::NotHandled;
		}
		const TQueryHandle<FType> NormalType = GetNormalType(Type);
		const FType& Normal = *NormalType.Get();
		switch (Normal.Kind)
		{
		case ETypeKind::Unknown:
			// TODO: the type of an error
			return ESpecifier::NotHandled;
		case ETypeKind::Logic:
		case ETypeKind::Int:
		case ETypeKind::Float:
		case ETypeKind::Enumeration:
			return ESpecifier::Yes;
		case ETypeKind::Class:
			// TODO: a struct, by the types of its `predicts` members (LegacySemanticClass.cpp:734-762): with the data
			// members of a struct and of an instance of one as the checks of a class list them
			return IsStruct(*Normal.As<FClassType>()) == ESpecifier::No ? ESpecifier::Yes : ESpecifier::NotHandled;
		case ETypeKind::TypeType:
		{
			const TQueryHandle<FType>& PositiveType = Normal.As<FTypeType>()->PositiveType;
			const FClassType* Class = PositiveType.IsNullOrEmpty() ? nullptr : GetNormalType(PositiveType).Get()->As<FClassType>();
			if (!bEpicInternal || Class == nullptr)
			{
				return ESpecifier::No;
			}
			const ESpecifier Struct = IsStruct(*Class);
			return Struct == ESpecifier::NotHandled ? Struct : Struct == ESpecifier::No ? ESpecifier::Yes : ESpecifier::No;
		}
		case ETypeKind::Array:
		{
			// As IsStringType: an array of `char8`
			const TQueryHandle<FType>& ElementType = Normal.As<FArrayType>()->InnerType;
			if (!bEpicInternal)
			{
				return ESpecifier::No;
			}
			return GetNormalType(ElementType).Get()->Kind == ETypeKind::Char8 ? ESpecifier::Yes : CanBePredictsVarDataType(ElementType, bEpicInternal);
		}
		case ETypeKind::Map:
		{
			const FMapType& Map = *Normal.As<FMapType>();
			if (Map.bWeak || !bEpicInternal)
			{
				return ESpecifier::No;
			}
			const ESpecifier Key = CanBePredictsVarDataType(Map.KeyType, bEpicInternal);
			return Key != ESpecifier::Yes ? Key : CanBePredictsVarDataType(Map.ValueType, bEpicInternal);
		}
		case ETypeKind::Option:
			return CanBePredictsVarDataType(Normal.As<FOptionType>()->ValueType, bEpicInternal);
		case ETypeKind::False:
		case ETypeKind::True:
		case ETypeKind::Void:
		case ETypeKind::Any:
		case ETypeKind::Comparable:
		case ETypeKind::Rational:
		case ETypeKind::Char8:
		case ETypeKind::Char32:
		case ETypeKind::Path:
		case ETypeKind::Range:
		case ETypeKind::Module:
		case ETypeKind::Generator:
		case ETypeKind::Pointer:
		case ETypeKind::Reference:
		case ETypeKind::Tuple:
		case ETypeKind::Function:
		case ETypeKind::Variable:
		case ETypeKind::Named:
		case ETypeKind::Persistable:
		case ETypeKind::Union:
		case ETypeKind::Object:
			return ESpecifier::No;
		case ETypeKind::Slot:
			// No output of a query has one
			checkNoEntry();
			return ESpecifier::NotHandled;
		case ETypeKind::Alias:
		default:
			// No normal type is an alias
			return ESpecifier::NotHandled;
		}
	}

	// As the checks of a data member that has `predicts`, its own or that of the member it overrides (LSA:22359-22380)
	void ValidatePredictsType()
	{
		const ESpecifier Predicts = HasPredictsAttribute(Context, Project, Definition);
		if (Predicts == ESpecifier::No)
		{
			return;
		}
		if (Predicts == ESpecifier::NotHandled)
		{
			bNotHandled = true;
			return;
		}

		for (const VerseInc::SAttribute& Attribute : GetDataMemberName(Self)->_Attributes)
		{
			if (Attribute._Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				// TODO: ErrSemantic_AttributeNotAllowed, "<predicts> cannot be used with <getter(...)><setter(...)>.", of a
				// member with accessors (_OptionalAccessors): with calls
				bNotHandled = true;
				return;
			}
		}

		// As RemovePointer of the member's type
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType)
		{
			bNotHandled = true;
			return;
		}
		TQueryHandle<FType> DataType = Type.PositiveType;
		if (const FPointerType* Pointer = GetNormalType(DataType).Get()->As<FPointerType>())
		{
			DataType = Pointer->PositiveValueType;
		}
		switch (CanBePredictsVarDataType(DataType, CanAccessEpicInternal(Context, Self.Scope)))
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::No:
			if (IsCodeNotHandled(DataType))
			{
				bNotHandled = true;
				break;
			}
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				uLang::CUTF8String("<predicts> data members of type `%s` are not supported yet.", AsCode(Context, *DataType.Get()).AsCString()));
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		}
	}
};
} // namespace

void DataDefinitionValidationQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Self = *Definition.Get();
	check(IsSourceMember(Self) && Self.Kind == EDeclarationKind::Data);

	FDefinitionValidation Result;
	if (GetDataMemberName(Self) == nullptr)
	{
		// An extension field is an error and no data member (LSA:21645-21653)
		OutHandle.Finalize(MoveTemp(Result));
		return;
	}

	const VerseInc::CExpressionBase* Node = Self.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	FDataDefinitionValidation Validation{Context, Project, Definition, Self, static_cast<const VerseInc::CExprDefinition&>(*Node), *Self.Scope.Get()};
	Validation.Validate();
	Result.bNotHandled = Validation.bNotHandled;
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}
