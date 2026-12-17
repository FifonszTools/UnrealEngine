// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DataDefinitionValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/ClassValidationQueries.h"
#include "Compiler/DataAccessorQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/NativeTypeValidation.h"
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
// 4 - reports a struct that is not native in the type of a member of a native class, struct or interface
// 5 - a member whose name has a call as a specifier is checked: one with accessors as the legacy compiler has it
// 6 - reports the key of the weak map of a `var` of a module, and of a persistent key the value
// 7 - of a module `var` of weak map type whose key is outside the bound of `weak_map` the key is reported
// 8 - data that is live by its value domain is checked as a live definition
// 9 - reports a value domain that is an attribute class
// 10 - reports the limits of the persistent `var`s of a package
// 11 - reports a function as the value domain of a `var` or of live data that is native, has `predicts` or has accessors
// 12 - of a function as the value domain, what it returns is checked to be no attribute class
// 13 - reports a `predicts` member of the class of a parametric type in a package that cannot access `epic_internal` (3502)
static constexpr uint32 GDataDefinitionValidationQueryVersion = 13;

// 1 - initial version
static constexpr uint32 GPersistentVarsQueryVersion = 1;

// As MaxNumNonClassPersistentVars of the legacy compiler
struct FPersistentVarLimits
{
	static constexpr bool bUsesPackedSerializer = true;

	int32 MaxNumNonClassPersistentVars = 3;
};
NESS_REFLECT_STRUCT(, FPersistentVarLimits, void, MaxNumNonClassPersistentVars);

static void RegisterDataDefinitionValidationQueries(IQuerySession& Session)
{
	// For RequireEffects, and with it the accessibility scopes and their relations
	FQueryRegistration& Registration = Session.RegisterQuery(&DataDefinitionValidationQuery, "DataDefinitionValidationQuery")
		.AddVersion(GDataDefinitionValidationQueryVersion)
		.AddData(FPersistentVarLimits());
	AddExpressionAnalysis(Registration);
	AddNativeTypeValidation(Registration);

	// The relations of the types of the `var`s, and the attributes of the classes of their keys
	FQueryRegistration& PersistentVars = Session.RegisterQuery(&PersistentVarsQuery, "PersistentVarsQuery")
		.AddVersion(GPersistentVarsQueryVersion);
	AddExpressionAnalysis(PersistentVars);
}
static const FQueryRegistrar GDataDefinitionValidationQueriesRegistrar(&RegisterDataDefinitionValidationQueries);

namespace
{
enum class EModuleVarKind : uint8
{
	// The type is no weak map
	NoWeakMap,

	// A weak map whose key is no class that can be the key of one of a module
	NoKey,

	Key,

	// The class of the key is persistent
	PersistentKey,

	NotHandled,
};

// What the type of Definition, a `var` of a module, is to ValidateModuleScopedVarDef of the legacy compiler
// (LSA:21403-21443). OutValueType: of a weak map with a key, its value.
EModuleVarKind GetModuleVarKind(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, TQueryHandle<FType>& OutValueType)
{
	const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
	if (Type.Kind != EDataDefinitionTypeKind::HasType)
	{
		return EModuleVarKind::NotHandled;
	}

	// The key and the value of the weak map the type is held against are fresh flow types there, which take every type:
	// `any` on the negative side. What they then hold is read of the type below.
	const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
	const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
	const TQueryHandle<FType> WeakMapType = Context.Execute(MapTypeQuery, FalseType, FalseType, true);
	const TQueryHandle<FType> NegativeWeakMapType = Context.Execute(MapTypeQuery, AnyType, AnyType, true);
	const TQueryHandle<FType> PointerType = Context.Execute(PointerTypeQuery, NegativeWeakMapType, WeakMapType);
	const TQueryHandle<FType> NegativePointerType = Context.Execute(PointerTypeQuery, WeakMapType, NegativeWeakMapType);

	FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(*Definition.Get()->Scope.Get())};
	ESubtype Constrained = Constrain(Relation, Type.PositiveType, NegativePointerType);
	if (Constrained == ESubtype::Yes)
	{
		Constrained = Constrain(Relation, PointerType, Type.NegativeType);
	}
	if (Constrained != ESubtype::Yes)
	{
		// TODO: a relation that is not handled (TypeRelations.h)
		return Constrained == ESubtype::No ? EModuleVarKind::NoWeakMap : EModuleVarKind::NotHandled;
	}

	// What the flow types of the key and of the value hold: the key and the value of the weak map the `var` points to
	const FPointerType* Pointer = GetNormalType(Type.PositiveType).Get()->As<FPointerType>();
	const FMapType* Map = Pointer != nullptr && !Pointer->PositiveValueType.IsNullOrEmpty() ? GetNormalType(Pointer->PositiveValueType).Get()->As<FMapType>() : nullptr;
	if (Map == nullptr || !Map->bWeak || Map->KeyType.IsNullOrEmpty() || Map->ValueType.IsNullOrEmpty())
	{
		// TODO: a subtype of a weak map that is none
		return EModuleVarKind::NotHandled;
	}
	OutValueType = Map->ValueType;

	// As AsModuleScopedVarWeakMapKeyType
	const TQueryHandle<FType> NormalKeyType = GetNormalType(Map->KeyType);
	if (NormalKeyType.Get()->Kind == ETypeKind::Unknown)
	{
		// TODO: the type of an error
		return EModuleVarKind::NotHandled;
	}

	// A key outside the bound of `weak_map`, `subtype(comparable)`, has not flowed into the flow type of the key, which
	// then holds no class
	switch (Constrain(Relation, Map->KeyType, Context.Execute(GlobalTypeQuery, ETypeKind::Comparable)))
	{
	case ESubtype::No:
		return EModuleVarKind::NoKey;
	case ESubtype::Yes:
		break;
	case ESubtype::NotHandled:
	default:
		// TODO: a relation that is not handled (TypeRelations.h)
		return EModuleVarKind::NotHandled;
	}

	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const FClassType* KeyClass = NormalKeyType.Get()->As<FClassType>();
	ESpecifier Key = ESpecifier::No;
	ESpecifier Persistent = ESpecifier::No;
	if (KeyClass != nullptr)
	{
		const TQueryHandle<FDefinition>& Declaration = KeyClass->Definition.Declaration;
		if (Declaration.Identity.IsZero())
		{
			// TODO: a built-in class
			return EModuleVarKind::NotHandled;
		}
		const TConstArrayView<FDefinitionAttribute> Attributes = GetEffectAttributes(Context, Project, Declaration);
		Key = HasAttributeClass(Attributes, Table.AttributeClasses.ModuleScopedVarWeakMapKeyClass);
		Persistent = HasAttributeClass(Attributes, Table.AttributeClasses.PersistentClass);
	}
	if (Key == ESpecifier::No)
	{
		return EModuleVarKind::NoKey;
	}
	if (Key == ESpecifier::NotHandled || Persistent == ESpecifier::NotHandled)
	{
		// TODO: an attribute that is not handled (SpecifierQueries.h)
		return EModuleVarKind::NotHandled;
	}
	return Persistent == ESpecifier::Yes ? EModuleVarKind::PersistentKey : EModuleVarKind::Key;
}

// Whether ValueType, the value of the weak map of a persistent `var`, is a class or interface and no struct, as bIsClassValue of
// ValidateModuleScopedVarDef (LSA:21447-21456)
ESpecifier IsClassValue(IQueryContext& Context, const TQueryHandle<FType>& ValueType)
{
	const FClassType* Class = GetNormalType(ValueType).Get()->As<FClassType>();
	if (Class == nullptr)
	{
		return ESpecifier::No;
	}
	const TQueryHandle<FDefinition>& Declaration = Class->Definition.Declaration;
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (Declaration.Identity.IsZero() || GetClassMacroCall(Context, *Declaration.Get(), ClassKind) == nullptr)
	{
		// TODO: a built-in class
		return ESpecifier::NotHandled;
	}
	return ClassKind == EClassDefinitionKind::Struct ? ESpecifier::No : ESpecifier::Yes;
}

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
		ValidateNonAttributeValueDomain();
		ValidateModuleScopedVar();
		RequireMutableEffects();
		ValidateConstructorAccess();
		ValidatePredictsType();
		ValidateFunctionOfPointer();

		// TODO: ValidateTypeIsNative of the type of a member of a class that has `replicatable`, which is a class of a
		// package (LSA:22383-22390)
		ValidateNativeClassMember();
	}

	// As the task the type task of AnalyzeDataDefinition makes of a function in type position on a `var` or on live data
	// (LSA:21814-21830)
	void ValidateFunctionOfPointer()
	{
		if (!DefinitionNode.ValueDomain())
		{
			return;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		if (Type.ValueDomain.IsNullOrEmpty() || Type.ValueDomain.Get()->Kind != ETypeExpressionKind::IsFunction || !(Self.bVar || IsLive(Self, Type)))
		{
			return;
		}
		const EDataAccessorsKind Accessors = GetDataAccessorsKind(Context, Project, Definition);
		const int32 NumGlitches = Glitches.Glitches.Num();
		switch (IsNativeRepresentation())
		{
		case ESpecifier::Yes:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Functions in type position on natively-represented mutable data is not yet implemented.");
			break;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			break;
		case ESpecifier::No:
		default:
			break;
		}
		if (Accessors == EDataAccessorsKind::Valid)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Functions in type position on mutable data with custom accessors is not yet implemented.");
		}
		else if (Accessors == EDataAccessorsKind::NotHandled)
		{
			Glitches.Glitches.SetNum(NumGlitches);
			bNotHandled = true;
		}
	}

	// As CDataDefinition::IsNativeRepresentation of data whose type is a function, which is no class: the data is native or
	// has `predicts`
	ESpecifier IsNativeRepresentation() const
	{
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
		if (Attributes.bNotHandled)
		{
			return ESpecifier::NotHandled;
		}
		const ESpecifier Native = IsNative(Table, Attributes);
		if (Native != ESpecifier::No)
		{
			return Native;
		}
		const ESpecifier Predicts = HasPredictsAttribute(Context, Project, Definition);
		if (Predicts != ESpecifier::No)
		{
			return Predicts;
		}

		// TODO: `replicated` on the data and `replicatable` on its class, which are classes of a package: an attribute
		// that is a class of the source may be one
		const auto HasSourceClass = [](TConstArrayView<FDefinitionAttribute> List)
		{
			return List.ContainsByPredicate([](const FDefinitionAttribute& Attribute) { return !Attribute.Class.IsNullOrEmpty() && !IsBuiltIn(*Attribute.Class.Get()); });
		};
		if (HasSourceClass(Attributes.Attributes))
		{
			return ESpecifier::NotHandled;
		}
		if (Scope.Kind == EScopeKind::Class)
		{
			const FDefinitionAttributes& ClassAttributes = *Context.Execute(DefinitionAttributesQuery, Project, Scope.Type).Get();
			if (ClassAttributes.bNotHandled || HasSourceClass(ClassAttributes.Attributes))
			{
				return ESpecifier::NotHandled;
			}
		}
		return ESpecifier::No;
	}

	// As the ValidateTypeIsNative of the type of a member of a native class (LSA:22392-22397)
	void ValidateNativeClassMember()
	{
		if (Scope.Kind != EScopeKind::Class)
		{
			return;
		}
		const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
		const ESpecifier ClassNative = IsNativeClass(Table, *Context.Execute(DefinitionAttributesQuery, Project, Scope.Type).Get());
		if (ClassNative == ESpecifier::No)
		{
			return;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		const int32 NumGlitches = Glitches.Glitches.Num();
		if (ClassNative == ESpecifier::NotHandled || Type.Kind != EDataDefinitionTypeKind::HasType
			|| !ValidateTypeIsNative(Context, Project, Table, Type.PositiveType, EValidateTypeIsNativeContext::Member, DefinitionNode, Glitches))
		{
			// TODO: a class whose attributes or a type that is not handled (DefinitionAttributesQuery,
			// DataDefinitionTypeQuery, ValidateTypeIsNative)
			Glitches.Glitches.SetNum(NumGlitches);
			bNotHandled = true;
		}
	}

	// As the ValidateNonAttributeType of the type task of AnalyzeDataDefinition (LSA:21802): what the value domain denotes
	// is no attribute class. Of a function it is what the function returns (GetFunctionTypes, LSA:21789).
	void ValidateNonAttributeValueDomain()
	{
		if (!DefinitionNode.ValueDomain())
		{
			return;
		}
		const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
		if (Type.Kind != EDataDefinitionTypeKind::HasType || Type.ValueDomain.IsNullOrEmpty()
			|| (Type.ValueDomain.Get()->Kind != ETypeExpressionKind::IsType && Type.ValueDomain.Get()->Kind != ETypeExpressionKind::IsFunction)
			|| !ValidateNonAttributeType(Context, Project, Type.ValueDomain.Get()->PositiveType, *DefinitionNode.ValueDomain(), Glitches))
		{
			// TODO: a type that is not handled (DataDefinitionTypeQuery)
			bNotHandled = true;
		}
	}

	// As ValidateModuleScopedVarDef (LSA:21403-21521), the task of a `var` of a module (LSA:21717-21725)
	void ValidateModuleScopedVar()
	{
		if (!Self.bVar || GetLogicalScope(Self.Scope).Get()->Kind != EScopeKind::ModulePart)
		{
			return;
		}

		TQueryHandle<FType> ValueType;
		switch (GetModuleVarKind(Context, Project, Definition, ValueType))
		{
		case EModuleVarKind::NoWeakMap:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Module-scoped `var` must have `weak_map` type.");
			break;
		case EModuleVarKind::NoKey:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Module-scoped `var` `weak_map` type must have `session` or `player` key type.");
			break;
		case EModuleVarKind::Key:
			break;
		case EModuleVarKind::PersistentKey:
			ValidatePersistentVar(ValueType);
			break;
		case EModuleVarKind::NotHandled:
		default:
			bNotHandled = true;
			break;
		}
	}

	// As ValidateModuleScopedVarDef of a `var` whose weak map has a persistent key and ValueType as its value
	// (LSA:21430-21493)
	void ValidatePersistentVar(const TQueryHandle<FType>& ValueType)
	{
		FTypeRelationContext Relation{Context, Project, GetUploadedAtFNVersion(Scope)};
		switch (Constrain(Relation, ValueType, Context.Execute(GlobalTypeQuery, ETypeKind::Persistable)))
		{
		case ESubtype::No:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				"Persistent `var` `weak_map` type must have `persistable` value type.  "
				"`persistable` types include primitive types; array, map, and option types "
				"made up of `persistable` types;  `class`es defined as `class<persistable>`; "
				"and `struct`s defined as `struct<persistable>`.");
			break;
		case ESubtype::Yes:
			break;
		case ESubtype::NotHandled:
			// TODO: a relation that is not handled (TypeRelations.h)
			bNotHandled = true;
			return;
		}

		// The limits, which the legacy analyzer checks once every `var` is counted
		const FPersistentVars& Vars = *Context.Execute(PersistentVarsQuery, Project).Get();
		const TQueryHandle<FDesugaredPackage> Package = Self.Scope.Get()->Package;
		const ESpecifier ClassValue = IsClassValue(Context, ValueType);
		if (Vars.bNotHandled || Package.Identity.IsZero() || ClassValue == ESpecifier::NotHandled)
		{
			bNotHandled = true;
			return;
		}
		int32 NumPersistentVars = 0;
		int32 NumNonClassPersistentVars = 0;
		for (const FPackagePersistentVars& PackageVars : Vars.Packages)
		{
			if (PackageVars.Package == Package)
			{
				NumPersistentVars = PackageVars.NumPersistentVars;
				NumNonClassPersistentVars = PackageVars.NumNonClassPersistentVars;
			}
		}

		const int32 MaxNumPersistentVars = Project.Get()->MaxNumPersistentVars;
		const int32 MaxNumNonClassPersistentVars = Context.GetQueryData<FPersistentVarLimits>()->MaxNumNonClassPersistentVars;
		if (!Vars.bHasPersistentClass && NumPersistentVars == MaxNumPersistentVars)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "If at the limit of allowed persistent `var`s, at least one persistent `var`'s `weak_map` value must be a `class`.");
		}
		else if (NumPersistentVars > MaxNumPersistentVars)
		{
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, uLang::CUTF8String("Only %d persistent `var`s allowed (used %d).", MaxNumPersistentVars, NumPersistentVars));
		}
		else if (ClassValue == ESpecifier::No && NumNonClassPersistentVars > MaxNumNonClassPersistentVars
			&& VerseLegacy::VerseFN::UploadedAtFNVersion::CapNonClassPersistentVars(Package.Get()->UploadedAtFNVersion))
		{
			// Only when neither rule above fired
			Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented,
				uLang::CUTF8String("At most %d persistent `weak_map`s may have a value type that is not a `class`. Use a `class` value type instead: its fields can be extended later, while a `weak_map(player, int)` can only ever hold one int.",
					MaxNumNonClassPersistentVars));
		}
	}

	// As the RequireEffects of a mutable data definition and of a live one (LSA:21726-21731, 21856-21860), against the
	// context AnalyzeMemberDefinitions analyzes the members of the scope with
	void RequireMutableEffects()
	{
		const bool bModule = GetLogicalScope(Self.Scope).Get()->Kind == EScopeKind::ModulePart;
		const bool bVar = Self.bVar && !bModule;
		const bool bLive = DefinitionNode.ValueDomain() && IsLive(Self, *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get());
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

		// A member with accessors is not checked (_OptionalAccessors)
		switch (GetDataAccessorsKind(Context, Project, Definition))
		{
		case EDataAccessorsKind::NotHandled:
			bNotHandled = true;
			return;
		case EDataAccessorsKind::Valid:
			return;
		case EDataAccessorsKind::None:
		case EDataAccessorsKind::Invalid:
		default:
			break;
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

		if (!CanAccessEpicInternal(Context, Self.Scope))
		{
			bool bParametric = false;
			if (!IsDirectMemberOfParametricClass(Context, Project, Self, bParametric))
			{
				bNotHandled = true;
			}
			else if (bParametric)
			{
				Report(VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "<predicts> data members on parametric types are not supported.");
			}
		}

		switch (GetDataAccessorsKind(Context, Project, Definition))
		{
		case EDataAccessorsKind::NotHandled:
			bNotHandled = true;
			return;
		case EDataAccessorsKind::Valid:
			Report(VerseLegacy::EDiagnostic::ErrSemantic_AttributeNotAllowed, "<predicts> cannot be used with <getter(...)><setter(...)>.");
			break;
		case EDataAccessorsKind::None:
		case EDataAccessorsKind::Invalid:
		default:
			break;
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
			if (IsCodeNotHandled(Context, DataType))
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

void PersistentVarsQuery(IQueryContext& Context, TOutputHandle<FPersistentVars> OutHandle, TQueryHandle<FDesugaredProject> Project)
{
	FPersistentVars Result;
	for (const TQueryHandle<FModuleMembers>& Members : GetProgramModuleMembers(Context, Project))
	{
		for (const FModuleMember& Member : Members.Get()->Members)
		{
			for (const TQueryHandle<FDefinition>& Definition : Member.Declarations)
			{
				const FDefinition& Declaration = *Definition.Get();
				if (Declaration.Kind != EDeclarationKind::Data || !Declaration.bVar || GetDataMemberName(Declaration) == nullptr)
				{
					continue;
				}

				// Only those of a package whose role is source are counted (LSA:21445-21463)
				const TQueryHandle<FDesugaredPackage> Package = Declaration.Scope.Get()->Package;
				if (Package.Identity.IsZero() || Package.Get()->Settings.Get()->Settings._Role != VerseLegacy::EPackageRole::Source)
				{
					continue;
				}

				TQueryHandle<FType> ValueType;
				const EModuleVarKind Kind = GetModuleVarKind(Context, Project, Definition, ValueType);
				const ESpecifier ClassValue = Kind == EModuleVarKind::PersistentKey ? IsClassValue(Context, ValueType) : ESpecifier::No;
				if (Kind == EModuleVarKind::NotHandled || ClassValue == ESpecifier::NotHandled)
				{
					Result.bNotHandled = true;
					continue;
				}
				if (Kind != EModuleVarKind::PersistentKey)
				{
					continue;
				}

				FPackagePersistentVars* PackageVars = Result.Packages.FindByPredicate([&Package](const FPackagePersistentVars& Other) { return Other.Package == Package; });
				if (PackageVars == nullptr)
				{
					PackageVars = &Result.Packages.AddDefaulted_GetRef();
					PackageVars->Package = Package;
				}
				++PackageVars->NumPersistentVars;
				if (ClassValue == ESpecifier::Yes)
				{
					Result.bHasPersistentClass = true;
				}
				else
				{
					++PackageVars->NumNonClassPersistentVars;
				}
			}
		}
	}
	OutHandle.Finalize(MoveTemp(Result));
}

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
