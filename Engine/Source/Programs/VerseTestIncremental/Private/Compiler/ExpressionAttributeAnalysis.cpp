// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/ExpressionAttributeAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeValidationQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeScopeQueries.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As the scope AnalyzeAttributes analyzes an attribute in (LSA:11024-11053), of the attributes of each of AttributedList
// that is not null: attributes cannot see the instance of the class they are in. False if not handled.
static bool SetAttributeScope(FExpressionAnalysis& Analysis, TConstArrayView<const VerseInc::CExpressionBase*> AttributedList, FDefinitionUse& Use)
{
	Use.Scope = GetAttributeScope(Analysis.Context, Analysis.Scope);
	if (Use.Scope == Analysis.Scope)
	{
		for (const VerseInc::CExpressionBase* Attributed : AttributedList)
		{
			if (Attributed == nullptr)
			{
				continue;
			}
			for (const VerseInc::SAttribute& Attribute : Attributed->_Attributes)
			{
				if (NamesVisibleLocal(Analysis, *Attribute._Expression))
				{
					// TODO: an attribute that names a local, which is looked up from the control scope the expression is in
					return false;
				}
			}
		}
	}
	else
	{
		// The scope the class is in: the class and the function are around the use, and are no scope of it. Of a root that
		// is the value of a member, the member is around the use as the function is.
		Use.bControlScope = false;
		for (TQueryHandle<FScope> Step = Analysis.Scope; !(Step == Use.Scope); Step = Step.Get()->Parent)
		{
			if (Step.Get()->Kind == EScopeKind::Class)
			{
				Use.EnclosingDefinitions.Add(Step.Get()->Type);
			}
		}
		if (!Analysis.Function.IsNullOrEmpty())
		{
			Use.EnclosingDefinitions.Add(Analysis.Function);
		}
	}
	return true;
}

// The definition a local of the root is written in: the function whose body the root is, the data definition whose
// value it is, or the class a `block` clause of which it is. Null of any other root.
static TQueryHandle<FDefinition> GetLocalOwner(const FExpressionAnalysis& Analysis)
{
	if (!Analysis.Function.IsNullOrEmpty())
	{
		return Analysis.Function;
	}
	if (Analysis.DataMembers.Num() > 0)
	{
		return !IsFunctionMember(*Analysis.DataMembers[0].Get()) ? Analysis.DataMembers[0] : TQueryHandle<FDefinition>();
	}
	return Analysis.Scope.Get()->Kind == EScopeKind::Class ? Analysis.Self : TQueryHandle<FDefinition>();
}

bool AnalyzeExpressionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Attributed, int32 Node)
{
	if (!Attributed.HasAttributes())
	{
		return true;
	}
	if (Analysis.Function.IsNullOrEmpty())
	{
		// TODO: an attribute on an expression of a root that is the body of no function
		return false;
	}

	FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (!SetAttributeScope(Analysis, {&Attributed}, Use))
	{
		return false;
	}

	TArray<FDefinitionAttribute> Attributes;
	if (!ValidateBodyAttributes(Use, Analysis.Function, Attributed, EBodyAttributeSource::Expression, Attributes))
	{
		return false;
	}
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		if (!Attribute.Class.Identity.IsZero())
		{
			Analysis.Tree.AddAttribute(Node, Attribute.Class);
		}
	}
	return true;
}

bool AnalyzeFunctionIdentifierAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprIdentifierUnresolved& Identifier, bool& bOutConstructor)
{
	bOutConstructor = false;
	if (Analysis.Function.IsNullOrEmpty())
	{
		// TODO: an attribute on an identifier of a root that is the body of no function
		return false;
	}

	FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (!SetAttributeScope(Analysis, {&Identifier}, Use))
	{
		return false;
	}

	TArray<FDefinitionAttribute> Attributes;
	if (!ValidateBodyAttributes(Use, Analysis.Function, Identifier, EBodyAttributeSource::FunctionIdentifier, Attributes))
	{
		return false;
	}
	const FBuiltInTable& Table = *Analysis.Context.Execute(BuiltInTableQuery).Get();
	bOutConstructor = Attributes.ContainsByPredicate([&Table](const FDefinitionAttribute& Attribute) { return IsAttributeClass(Attribute, Table.ConstructorClass); });
	return true;
}

// As HasAccessLevelAttribute (LSA:1736-1744)
static bool HasAccessLevelAttribute(IQueryContext& Context, const FBuiltInTable& Table, TConstArrayView<FDefinitionAttribute> Attributes)
{
	return Attributes.ContainsByPredicate([&Context, &Table](const FDefinitionAttribute& Attribute)
	{
		// A subclass of `scoped` is a `scoped{..}` or a definition of one: a class of the source below `scoped` is not handled
		// before this is asked
		return Attribute.bScoped || IsAttributeClass(Attribute, Table.PublicClass) || IsAttributeClass(Attribute, Table.ProtectedClass) || IsAttributeClass(Attribute, Table.PrivateClass)
			|| IsAttributeClass(Attribute, Table.InternalClass) || IsAttributeClass(Attribute, Table.EpicInternalClass)
			|| (!Attribute.Class.IsNullOrEmpty() && IsSourceMember(*Attribute.Class.Get()) && IsScopedLevelDefinition(Context, *Attribute.Class.Get()));
	});
}

// As GetAccessLevelFromAttributes reads the scope of a local, which is a control scope or the scope of its function: a
// scope of the package that is no class and no struct. The root of a value of a member and of a `block` clause starts in
// the scope of the class.
static TQueryHandle<FScope> GetLocalLevelScope(const FExpressionAnalysis& Analysis)
{
	TQueryHandle<FScope> Scope = Analysis.Scope;
	while (Scope.Get()->Kind == EScopeKind::Class)
	{
		Scope = Scope.Get()->Parent;
	}
	return Scope;
}

// The level leaves every use in the root the local is of accessible, as CScope::CanAccess answers of a use and a
// definition of one root (Legacy/Semantics/LegacySemanticScope.cpp:724-838): none stated, `public`, `internal`, and
// `scoped{..}`, whose test of the modules the module of the root passes. `private` and `protected` on a local are reported
// and count as `public`.
static bool IsLocalLevelHandled(const FDefinitionAccessLevel& Level)
{
	if (Level.Kind != EDefinitionAccessLevelKind::HasLevel)
	{
		return false;
	}
	if (!Level.bStated)
	{
		return true;
	}
	switch (Level.Level)
	{
	case EAccessLevel::Public:
	case EAccessLevel::Internal:
	case EAccessLevel::Scoped:
		return true;
	case EAccessLevel::Protected:
	case EAccessLevel::Private:
	case EAccessLevel::EpicInternal:
	default:
		// TODO: `epic_internal` on a local, which a use in a scope that is not Epic's does not reach
		return false;
	}
}

bool AnalyzeLocalDefinitionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Identifier,
	const VerseInc::CExprVar* Var, const FDefinition& Declaration, const FTypeExpression& TypeExpression)
{
	const bool bVarAttributes = Var != nullptr && Var->HasAttributes();
	if (!DefinitionNode.HasAttributes() && !Identifier.HasAttributes() && !bVarAttributes)
	{
		// The level is the default of the scope, `internal`, and nothing more is read of a local with no attribute
		return true;
	}

	IQueryContext& Context = Analysis.Context;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	bool bPublic = false;
	bool bAccessLevel = false;
	const VerseInc::CExpressionBase* Specifier = !DefinitionNode.HasAttributes() && !bVarAttributes && Identifier._Attributes.Num() == 1
			&& Identifier._Attributes[0]._Type == VerseInc::SAttribute::EType::Specifier
		? Identifier._Attributes[0]._Expression.Get()
		: nullptr;
	const TQueryHandle<FBuiltInDefinition>* AccessClass = Specifier != nullptr && Specifier->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !Specifier->HasAttributes()
		? FindAccessSpecifierClass(Table, *Specifier)
		: nullptr;
	if (AccessClass != nullptr && (*AccessClass == Table.PublicClass || *AccessClass == Table.InternalClass))
	{
		// The name of a built-in access class is that class, whatever else has the name (FindAccessSpecifierClass): the one
		// specifier `<public>` or `<internal>` on the name reports nothing
		bPublic = *AccessClass == Table.PublicClass;
		bAccessLevel = true;
	}
	else
	{
		const TQueryHandle<FDefinition> Owner = GetLocalOwner(Analysis);
		if (Owner.IsNullOrEmpty())
		{
			// TODO: the attributes of a local of a root that is no body of a function and no value of a data definition
			return false;
		}
		FDefinitionUse Use = MakeDefinitionUse(Analysis);
		if (!SetAttributeScope(Analysis, {&Identifier, &DefinitionNode, Var}, Use))
		{
			return false;
		}

		// As AnalyzeNameAndDefAttributes of the access attributes and of the others (LSA:22047-22056, 22080-22084)
		TArray<FDefinitionAttribute> Attributes;
		if (!ValidateBodyAttributes(Use, Owner, Identifier, EBodyAttributeSource::LocalName, Attributes)
			|| !ValidateBodyAttributes(Use, Owner, DefinitionNode, EBodyAttributeSource::LocalDefinition, Attributes))
		{
			return false;
		}
		bool bFinal = false;
		bool bExperimental = false;
		for (const FDefinitionAttribute& Attribute : Attributes)
		{
			if (IsAttributeClass(Attribute, Table.FinalClass))
			{
				bFinal = true;
			}
			else if (IsAttributeClass(Attribute, Table.ExperimentalClass))
			{
				bExperimental = true;
			}
			else if (IsAttributeClass(Attribute, Table.LocalizesClass))
			{
				// Nothing more is read of `localizes` on a local: it is reported where it is validated
			}
			else if (!Attribute.Class.IsNullOrEmpty() && IsSourceMember(*Attribute.Class.Get()) && !IsScopedLevelDefinition(Context, *Attribute.Class.Get())
				&& IsSubtypeOf(Context, Analysis.Project, Attribute.Class, FindLookupDefinition(Table, Table.ScopedClass)) == ESubtype::No)
			{
				// Nothing more is read of a class of the source that is no level: each attribute a data definition is asked
				// for is asked by its own class (CAttributable::HasAttributeClass), a built-in one (LSA:22126-22289)
			}
			else if (!HasAccessLevelAttribute(Context, Table, MakeArrayView(&Attribute, 1)))
			{
				// TODO: every other attribute of a local, with what each reports and means: `predicts`, `editable`, `native`,
				// `deprecated` and the accessors (LSA:22126-22289), and a class of the source below `scoped`: with the
				// attributes of a definition
				return false;
			}
		}

		// As GetAccessLevelFromAttributes on the definition (LSA:22057). The scope of a local is no class.
		const TQueryHandle<FScope> LevelScope = GetLocalLevelScope(Analysis);
		const FDefinitionAccessLevel Level = GetAttributesAccessLevel(Context, Analysis.Project, Attributes, *LevelScope.Get(), false, &Analysis.Glitches, &DefinitionNode);
		if (!IsLocalLevelHandled(Level))
		{
			return false;
		}
		bPublic = Level.bStated && Level.Level == EAccessLevel::Public;
		bAccessLevel = HasAccessLevelAttribute(Context, Table, Attributes);

		// As ValidateExperimentalAttribute (LSA:13489-13503): a local overrides nothing, and its scope is a control scope
		// or its function's
		if (bExperimental)
		{
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_InvalidAttribute, "The @experimental attribute cannot be used on local definitions.");
		}

		// As AnalyzeFinalAttribute (LSA:11479-11492): a local is no instance member, and no function of a module
		if (bFinal && VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(Analysis.UploadedAtFNVersion))
		{
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_FinalNonFieldDefinition,
				uLang::CUTF8String("Definition '%s' has the final specifier, but 'final' is only meaningful for fields of classes and structs.", Declaration.Name.AsCString()));
		}

		if (bVarAttributes)
		{
			// As the attributes of `var` of data of a function or of a control scope (LSA:22090-22121)
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_VarAttributeMustBeInClassOrModule);
			TArray<FDefinitionAttribute> VarAttributes;
			if (!ValidateBodyAttributes(Use, Owner, *Var, EBodyAttributeSource::LocalVar, VarAttributes))
			{
				return false;
			}
			if (!IsLocalLevelHandled(GetAttributesAccessLevel(Context, Analysis.Project, VarAttributes, *LevelScope.Get(), false, &Analysis.Glitches, Var)))
			{
				return false;
			}
		}
	}

	if (bPublic && (TypeExpression.Definition.Identity.IsZero() || !IsBuiltIn(*TypeExpression.Definition.Get())))
	{
		// TODO: a public definition whose type has a definition that is less accessible (DetectInaccessibleTypeDependencies,
		// LSA:1606-1637, 22399-22404): the type is here a built-in definition alone. With the access checks of a type.
		return false;
	}

	// As ValidateLocalAccessLevelAttributes (LSA:21620-21638): disallow access level attributes on function local
	// definitions, those of a control scope. The scope of a function is none.
	if (bAccessLevel && Analysis.CurrentScope != -1)
	{
		ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_AccessSpecifierNotAllowedOnLocal,
			uLang::CUTF8String("Function-local definition '%s' is not allowed to use access level attributes (e.g. <public>, <internal>)", Declaration.Name.AsCString()));
	}
	return true;
}

bool AnalyzeLocalFunctionAttributes(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Identifier,
	bool& bOutPublic, bool& bOutAccessLevel)
{
	bOutPublic = false;
	bOutAccessLevel = false;
	if (!DefinitionNode.HasAttributes() && !Identifier.HasAttributes())
	{
		return true;
	}

	IQueryContext& Context = Analysis.Context;
	const FBuiltInTable& Table = *Context.Execute(BuiltInTableQuery).Get();
	const VerseInc::CExpressionBase* Specifier = !DefinitionNode.HasAttributes() && Identifier._Attributes.Num() == 1 && Identifier._Attributes[0]._Type == VerseInc::SAttribute::EType::Specifier
		? Identifier._Attributes[0]._Expression.Get()
		: nullptr;
	const TQueryHandle<FBuiltInDefinition>* AccessClass = Specifier != nullptr && Specifier->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && !Specifier->HasAttributes()
		? FindAccessSpecifierClass(Table, *Specifier)
		: nullptr;
	if (AccessClass != nullptr && (*AccessClass == Table.PublicClass || *AccessClass == Table.InternalClass))
	{
		// The one specifier `<public>` or `<internal>` on the name reports nothing, as on the name of data of a body
		bOutPublic = *AccessClass == Table.PublicClass;
		bOutAccessLevel = true;
		return true;
	}

	if (DefinitionNode.HasAttributes() || Analysis.Function.IsNullOrEmpty() || IsLocal(*Analysis.Function.Get()))
	{
		// TODO: the attributes of the definition, and those of a function of a root that is the body of no function or
		// of a function that is written in a body itself
		return false;
	}
	FDefinitionUse Use = MakeDefinitionUse(Analysis);
	if (!SetAttributeScope(Analysis, {&Identifier}, Use))
	{
		return false;
	}

	TArray<FDefinitionAttribute> Attributes;
	if (!ValidateBodyAttributes(Use, Analysis.Function, Identifier, EBodyAttributeSource::LocalFunctionName, Attributes))
	{
		return false;
	}
	for (const FDefinitionAttribute& Attribute : Attributes)
	{
		// Nothing more is read of `localizes` on a function of a body: it is reported where it is validated
		if (!IsAttributeClass(Attribute, Table.LocalizesClass) && !HasAccessLevelAttribute(Context, Table, MakeArrayView(&Attribute, 1)))
		{
			// TODO: every other attribute of the name, with what each reports and means (LSA:9888-9981, 10163-10256)
			return false;
		}
	}

	// As GetAccessLevelFromAttributes on the definition (LSA:10162-10164). The scope of a local is no class.
	const TQueryHandle<FScope> LevelScope = GetLocalLevelScope(Analysis);
	const FDefinitionAccessLevel Level = GetAttributesAccessLevel(Context, Analysis.Project, Attributes, *LevelScope.Get(), false, &Analysis.Glitches, &DefinitionNode);
	if (!IsLocalLevelHandled(Level))
	{
		return false;
	}
	bOutPublic = Level.bStated && Level.Level == EAccessLevel::Public;
	bOutAccessLevel = HasAccessLevelAttribute(Context, Table, Attributes);
	return true;
}
