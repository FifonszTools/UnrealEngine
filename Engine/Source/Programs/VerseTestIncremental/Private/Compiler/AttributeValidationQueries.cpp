// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/AttributeValidationQueries.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/Ast/Attributable.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/AttributeArgumentQueries.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DataDefinitionQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/DefinitionUseChecks.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ModuleQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/UsingQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Templates/UnrealTemplate.h"

#include "uLang/Common/Text/UTF8String.h"
#include "uLang/Common/Text/UTF8StringBuilder.h"
#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - reports `predicts`, `predicts_extern` and `native` on a data definition where it may not have them
// 3 - reports `native`, `native_callable` and `constructor` on a function where it may not have them
// 4 - an attribute whose class is a class of the source below the built-in `attribute` is checked; reports a class that
//     may not be accessed from where the attribute is written, or is of a package the definition's does not depend on
// 5 - each attribute and each rule over several is a part, and one that is not handled leaves the others reported; reports
//     an attribute that is a definition, a name of no class, a type former or a literal, attributes on the macro of a type
//     or module definition where it may have none, and `open` or `closed` twice or together on an enumeration; reports
//     nothing of the name of an `import`, `enum` or `scoped` definition that is an error, or of a type outside a module
// 6 - the use of the name of an attribute is checked by the one function of each rule (DefinitionUseChecks.h): reports
//     also a class or a type alias that is deprecated, discontinued or experimental, and each name of the qualifier and
//     of the left of the dot of the name
// 7 - an attribute with arguments that AttributeArgumentsQuery analyzes is checked as the class its name means, with what
//     its arguments report
// 8 - an attribute with arguments is of the class its analyzed archetype is of, and of none where it is an error; what
//     its analysis reports stays where its part is not handled; the output lists each one that is analyzed; a use in an
//     attribute is in the definition the legacy analyzer has around it
static constexpr uint32 GDefinitionAttributeGlitchesQueryVersion = 8;

// 1 - initial version
// 2 - an attribute with arguments, as DefinitionAttributeGlitchesQuery has it
// 3 - as version 8 of DefinitionAttributeGlitchesQuery
// 4 - its output is whether a part is not handled alone
static constexpr uint32 GUsingAttributeGlitchesQueryVersion = 4;

static void RegisterAttributeValidationQueries(IQuerySession& Session)
{
	FQueryRegistration& Registration = Session.RegisterQuery(&DefinitionAttributeGlitchesQuery, "DefinitionAttributeGlitchesQuery")
		.AddVersion(GDefinitionAttributeGlitchesQueryVersion);

	// For IsTypeMacroCall, and for IsConstructorFunctionBody, the lookups, the attributes (AddAttributeAnalysis) and the
	// checks of a use (AddDefinitionUseChecks), which it adds
	AddTypeExpressionAnalysis(Registration);

	// The checks of an attribute are those of DefinitionAttributeGlitchesQuery
	FQueryRegistration& Using = Session.RegisterQuery(&UsingAttributeGlitchesQuery, "UsingAttributeGlitchesQuery")
		.AddVersion(GUsingAttributeGlitchesQueryVersion)
		.AddVersion(GDefinitionAttributeGlitchesQueryVersion);
	AddTypeExpressionAnalysis(Using);
}
static const FQueryRegistrar GAttributeValidationQueriesRegistrar(&RegisterAttributeValidationQueries);

namespace
{
using VerseLegacy::EDiagnostic;
using EAttributableScope = VerseInc::CAttributable::EAttributableScope;

// As EAttributeSource of the legacy analyzer (LSA:10419-10433): where an attribute is written. Those of a definition: the
// others are of an expression in a body, of a `union`, of an invocation and of a super type.
enum class EAttributeSource : uint8
{
	Name,
	ClassEffect,
	StructEffect,
	InterfaceEffect,
	EnumEffect,
	Definition,
	Var,
};

// As GetClassEffectAttributeSource (LSA:10446-10455)
EAttributeSource GetClassEffectAttributeSource(EClassDefinitionKind ClassKind)
{
	switch (ClassKind)
	{
	case EClassDefinitionKind::Class:
		return EAttributeSource::ClassEffect;
	case EClassDefinitionKind::Interface:
		return EAttributeSource::InterfaceEffect;
	case EClassDefinitionKind::Struct:
		break;
	}
	return EAttributeSource::StructEffect;
}

struct FAttributeValidation
{
	IQueryContext& Context;
	const TQueryHandle<FDesugaredProject>& Project;
	const FBuiltInTable& Table;

	// The definition whose attributes are checked
	const TQueryHandle<FDefinition>& Definition;
	const FDefinition& Declaration;

	// As _Context._Package->_UploadedAtFNVersion
	uint32 UploadedAtFNVersion = 0;

	// Of the parts that were made
	FGlitchList Glitches;

	// Something the part that is being made reads is not handled
	bool bNotHandled = false;

	// A part was not made
	bool bPartNotHandled = false;

	// The definition is of a form no part is made of: nothing is reported
	bool bAllNotHandled = false;

	// The attributes DefinitionAttributesQuery has no class of that a part found to be an error or a type that is no class
	TArray<uint64> NoClassAttributes;

	// The attributes with arguments that are analyzed, and what their analysis reports: no part drops it
	TArray<FAttributeWithArguments> WithArguments;
	FGlitchList ArgumentGlitches;

	// Makes one part of the check: one attribute, or a rule that reads several. A part that is not handled reports nothing,
	// and the other parts are made.
	template <typename PartType>
	void MakePart(PartType&& Part)
	{
		const int32 NumGlitches = Glitches.Glitches.Num();
		bNotHandled = false;
		Part();
		if (bNotHandled)
		{
			Glitches.Glitches.SetNum(NumGlitches);
			bPartNotHandled = true;
		}
		bNotHandled = false;
	}

	// As AttrClass->GetAttributes().HasAttributeClass(ScopeClass) of the class Attribute is. `scoped{..}` is a class with the
	// attributes of every access level (CreateNewScopedAttributeClass, LSA:8238-8244).
	// False, and not handled, where the attributes of the class are not.
	bool Has(const FDefinitionAttribute& Attribute, const TQueryHandle<FBuiltInDefinition>& ScopeClass)
	{
		switch (HasClassAttribute(Context, Project, Table, Attribute.bScoped ? FindLookupDefinition(Table, Table.PublicClass) : Attribute.Class, ScopeClass))
		{
		case ESpecifier::Yes:
			return true;
		case ESpecifier::No:
			return false;
		case ESpecifier::NotHandled:
			break;
		}
		bNotHandled = true;
		return false;
	}

	// As SemanticTypeUtils::IsAttributeType of the type GetAttributeType gives Attribute (LSA:10975-11014)
	ESpecifier IsAttributeType(const FDefinitionAttribute& Attribute)
	{
		if (Attribute.bScoped)
		{
			// Its super class is `scoped` (LegacyScopedAccessLevelType.cpp:22-27)
			return ESpecifier::Yes;
		}

		if (IsScopedLevelDefinition(Context, *Attribute.Class.Get()))
		{
			// As a `scoped{..}`
			return ESpecifier::Yes;
		}
		return ::IsAttributeType(Context, Project, Attribute.Class);
	}

	// As AttrClass->AsCode() of the class Attribute is: its name, and of a scoped level its modules
	uLang::CUTF8String GetClassCode(const FDefinitionAttribute& Attribute)
	{
		if (Attribute.bScoped)
		{
			return GetScopedLevelCode(Attribute.Scopes, Attribute.UnresolvedScopePaths);
		}

		const FDefinition& Class = *Attribute.Class.Get();
		if (IsBuiltIn(Class))
		{
			return Class.BuiltIn.Get()->Name;
		}
		if (IsScopedLevelDefinition(Context, Class))
		{
			const FScopedAccessLevelDefinition& Level = *Context.Execute(ScopedAccessLevelDefinitionQuery, Project, Attribute.Class).Get();
			if (Level.Scopes.IsEmpty() && Level.UnresolvedScopePaths.IsEmpty())
			{
				// TODO: a scoped level whose modules are not handled (ScopedAccessLevelDefinitionQuery)
				bNotHandled = true;
			}
			return GetScopedLevelCode(Level.Scopes, Level.UnresolvedScopePaths);
		}
		return Class.Name;
	}

	// As GetAttributableClassScope (LSA:5353-5365) of the class, struct or interface that Class defines. False, and not
	// handled, where whether the class is an attribute class is not.
	bool GetAttributableClassScope(const TQueryHandle<FDefinition>& Class, EClassDefinitionKind ClassKind, EAttributableScope& OutScope)
	{
		switch (ClassKind)
		{
		case EClassDefinitionKind::Class:
			break;
		case EClassDefinitionKind::Interface:
			// An interface and a struct inherit from no class
			OutScope = EAttributableScope::Interface;
			return true;
		case EClassDefinitionKind::Struct:
			OutScope = EAttributableScope::Struct;
			return true;
		}

		switch (::IsAttributeType(Context, Project, Class))
		{
		case ESpecifier::Yes:
			OutScope = EAttributableScope::AttributeClass;
			return true;
		case ESpecifier::No:
			OutScope = EAttributableScope::Class;
			return true;
		case ESpecifier::NotHandled:
			break;
		}

		// TODO: a class whose super class list is not handled, as one whose super class is an instance of a parametric class
		// (SuperTypesQuery)
		bNotHandled = true;
		return false;
	}

	// Where and how DefinitionAttributesQuery looks up the name of an attribute of this kind of node: as _Context._Scope
	// where AnalyzeAttributes analyzes it
	TQueryHandle<FScope> GetLookupScope(EAttributableScope AttributedExprType, EAttributeSource AttributeSource, FLookupNameFunction& LookupNameFunction)
	{
		// Those of the enumeration's macro and of `var`: as any use, from where the definition's are
		TQueryHandle<FScope> Scope = Declaration.Scope;
		LookupNameFunction = &LookupName;
		switch (AttributeSource)
		{
		case EAttributeSource::Name:
		case EAttributeSource::Definition:
			if (AttributedExprType == EAttributableScope::Enumerator)
			{
				// From the scope the enumeration is in
				Scope = Scope.Get()->Parent;
			}
			else
			{
				// Each of these names is an access attribute of the definition
				LookupNameFunction = GetAccessAttributes(Context, Definition).LookupNameFunction;
			}
			break;
		case EAttributeSource::ClassEffect:
		case EAttributeSource::StructEffect:
		case EAttributeSource::InterfaceEffect:
			// From the function's scope of a parametric type, as an access attribute of the class's constructor
			if (Declaration.Kind == EDeclarationKind::Function)
			{
				Scope = GetFunctionScope(Context, Declaration.Node, Declaration.Scope);
			}
			LookupNameFunction = &LookupNameWithNoAccessFilter;
			break;
		case EAttributeSource::EnumEffect:
		case EAttributeSource::Var:
			break;
		}
		return GetAttributeScope(Context, Scope);
	}

	// As the definition _Context._EnclosingDefinitions has last where the attributes of the definition are analyzed: the
	// definition (LSA:5477, 6912, 9862, 21698, 22709, 22826), of an enumerator its enumeration (LSA:6912, 6985), and none of
	// a module (LSA:5243-5246), of a scoped level (LSA:8390) and of a `using`
	TQueryHandle<FDefinition> GetEnclosingDefinition()
	{
		if (Declaration.Kind == EDeclarationKind::Enumerator)
		{
			return Declaration.Scope.Get()->Type;
		}
		if (Declaration.Kind == EDeclarationKind::Using || Declaration.Kind == EDeclarationKind::Module || IsScopedLevelDefinition(Context, Declaration))
		{
			return TQueryHandle<FDefinition>();
		}
		return Definition;
	}

	// As DeferredRequireAccessible and ValidateDefinitionUseOrOverride of the name of an attribute (LSA:13763-13769), from
	// Scope, the scope the name is looked up in: the legacy compiler analyzes the name as any identifier (LSA:11016-11067)
	void ValidateUse(const VerseInc::CExpressionBase& AttributeExpr, const FDefinitionAttribute& Attribute, const TQueryHandle<FScope>& Scope)
	{
		if (Attribute.bScoped)
		{
			// A macro, and no name
			return;
		}

		// The definition the name means: the class, or the type alias that names it
		const TQueryHandle<FDefinition>& Used = Attribute.bAlias ? Attribute.Resolved.Definition : Attribute.Class;
		if (Used.IsNullOrEmpty() || (Attribute.bAlias && Attribute.Resolved.Kind != EResolvedKind::Definition))
		{
			bNotHandled = true;
			return;
		}

		FDefinitionUse Use{Context, Project, Scope, &Glitches};
		const TQueryHandle<FDefinition> EnclosingDefinition = GetEnclosingDefinition();
		if (!EnclosingDefinition.Identity.IsZero())
		{
			Use.EnclosingDefinitions.Add(EnclosingDefinition);
		}
		if (AttributeExpr.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// Each name of the qualifier and of the left of the dot is a use too
			const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(AttributeExpr);
			if ((Identifier.Qualifier() && !RequireUsableNames(Use, *Identifier.Qualifier())) || (Identifier.Context() && !RequireUsableNames(Use, *Identifier.Context())))
			{
				bNotHandled = true;
			}
		}
		if (!RequireUsable(Use, AttributeExpr, Used))
		{
			bNotHandled = true;
		}
	}

	void Report(const VerseInc::CExpressionBase& Node, EDiagnostic Id, uLang::CUTF8String Message)
	{
		ReportGlitch(Glitches, Node, Id, MoveTemp(Message));
	}

	// What GetAttributeType gives of an attribute (LSA:10975-11014)
	enum class EAttributeType : uint8
	{
		NotHandled,

		// An error, or a value whose type is no class: the unknown type, and the legacy compiler skips the attribute
		Unknown,

		// A type that is no class
		NoClass,

		// The class DefinitionAttributesQuery has of it
		Class,
	};

	// As TryAnalyzeDefinitionLhs and AnalyzeDefinition of a definition that is an attribute (LSA:22903-23004, 21277-21290): it
	// is made an error. False if not handled.
	bool AnalyzeDefinitionAttribute(const VerseInc::CExprDefinition& DefinitionAst)
	{
		const VerseInc::CExpressionBase* ResidualElement = DefinitionAst.Element().Get();
		if (ResidualElement == nullptr)
		{
			// TODO: AppendExpectedDefinitionError of a definition with no left side (LSA:22986-22989)
			return false;
		}
		if (ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Definition_Var || ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Definition_Live)
		{
			ResidualElement = static_cast<const VerseInc::CExprUnaryOp&>(*ResidualElement).Operand().Get();
		}
		if (ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
		{
			const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*ResidualElement);
			ResidualElement = Invocation.GetCallee().Get();
			if (Invocation.HasAttributes() || Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets
				|| (ResidualElement->GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved && static_cast<const VerseInc::CExprIdentifierUnresolved&>(*ResidualElement).Context()))
			{
				// TODO: what TryAnalyzeDefinitionLhs reports of the left side before the definition is made an error: the effects
				// of the invocation, which it analyzes as attributes (LSA:22996-23004), ErrSemantic_SquareBracketFuncDefsDisallowed
				// (LSA:22991-22994), and of an extension method the name of its operator and ErrSyntax_Unimplemented of a tuple
				// context (LSA:22946-22981)
				return false;
			}
		}
		if (ResidualElement->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// TODO: a left side that is no name, ErrSemantic_LhsNotDefineable (LSA:20917-20939), and `set M[K]:false`
			// (LSA:20870-20912)
			return false;
		}
		Report(DefinitionAst, EDiagnostic::ErrSemantic_InvalidAttribute, "Definitions are not allowed directly in attribute expressions.");
		return true;
	}

	// As AnalyzeExpressionAst of an attribute that is a name, a type former or a literal, and GetAttributeType of it
	// (LSA:10975-11014), where DefinitionAttributesQuery has no class of it: what the expression reports as one where a type
	// is written (AnalyzeTypeTypes), with ErrSemantic_ExpectedType of one that is no type. Scope: where the attribute's names
	// are looked up from. OutCode: of a type, as its AsCode.
	// TODO: goes, with FTypeExpressionScope::bAttribute, when AttributeArgumentsQuery, which analyzes an attribute as an
	// expression root as AnalyzeAttributes does (LSA:11016-11067), takes these too: the expression analysis has no type
	// former and no built-in class yet
	EAttributeType AnalyzeTypeAttribute(const VerseInc::CExpressionBase& AttributeExpr, const FDefinitionAttribute& Attribute, const TQueryHandle<FScope>& Scope, uLang::CUTF8String& OutCode)
	{
		// As GetTypePositiveType: of what is no type the type is unknown. What the analysis reports before it finds something
		// that is not handled is dropped with the part.
		FTypeExpressionScope ExpressionScope{Scope, Declaration.Node};
		ExpressionScope.bAttribute = true;
		ExpressionScope.Glitches = &Glitches;
		FTypeExpression Type;
		AnalyzeTypeTypes(Context, Project, ExpressionScope, AttributeExpr, Type);
		if (Type.Kind == ETypeExpressionKind::NotHandled)
		{
			return EAttributeType::NotHandled;
		}

		if (AttributeExpr.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
		{
			// A name means what DefinitionAttributesQuery found it to mean: both look it up as any use, from the same scope.
			// The definition of a name that is no type is not kept.
			check(Type.Definition.IsNullOrEmpty() || Type.Definition == Attribute.Resolved.Definition);

			if (Attribute.Resolved.Kind == EResolvedKind::Definition && IsSourceMember(*Attribute.Resolved.Definition.Get())
				&& Attribute.Resolved.Definition.Get()->Kind == EDeclarationKind::Data)
			{
				// Data, whose type the analysis asked for. The rules over the attributes of a definition read the class of a
				// value's type (IsAttributeClassImpl, LegacyAttributable.cpp:142-156): an attribute class, which each class
				// those rules ask for is.
				const FDataDefinitionType& ValueType = *Context.Execute(DataDefinitionTypeQuery, Project, Attribute.Resolved.Definition).Get();
				const FClassType* ValueClass = ValueType.Kind == EDataDefinitionTypeKind::HasType ? GetNormalType(ValueType.PositiveType).Get()->As<FClassType>() : nullptr;
				if (ValueType.Kind != EDataDefinitionTypeKind::HasType
					|| (ValueClass != nullptr && (ValueClass->Definition.Declaration.IsNullOrEmpty() || ::IsAttributeType(Context, Project, ValueClass->Definition.Declaration) != ESpecifier::No)))
				{
					// TODO: a value whose type is an attribute class, an attribute of that class to those rules, and one whose
					// class is not known to be none
					return EAttributeType::NotHandled;
				}
			}
		}

		// As SemanticTypeUtils::IsUnknownType: a type with the unknown type in it, as `[]nope`, too
		if (IsUnknownType(Type.PositiveType))
		{
			return EAttributeType::Unknown;
		}
		if (GetNormalType(Type.PositiveType).Get()->Kind == ETypeKind::Class || IsCodeNotHandled(Type.PositiveType))
		{
			// TODO: a class DefinitionAttributesQuery does not say, as an instance of a parametric class, which is an attribute
			// class by its super types (SemanticTypeUtils::IsAttributeType, LSA:11079-11091, and the rules of LSA:11093-11459)
			return EAttributeType::NotHandled;
		}
		OutCode = AsCode(Context, *Type.PositiveType.Get());
		return EAttributeType::NoClass;
	}

	// As GetAttributeType of an attribute that is a macro call (LSA:10995-11001), as AttributeArgumentsQuery analyzes it
	// from Scope: the class of an archetype, which OutAttribute then has, and the unknown type of an error. What the
	// analysis reports is kept whatever the part does.
	EAttributeType AnalyzeAttributeWithArguments(const VerseInc::CExpressionBase& AttributeExpr, const TQueryHandle<FScope>& Scope, FDefinitionAttribute& OutAttribute)
	{
		const SAstNodeRef Node = MakeAstNodeRef(Declaration.Node, AttributeExpr);
		const TQueryHandle<FAttributeArguments> Arguments = Context.Execute(AttributeArgumentsQuery, Project, Scope, Node, GetEnclosingDefinition());
		const FAttributeArguments& Analyzed = *Arguments.Get();
		if (Analyzed.Kind != EAttributeArgumentsKind::Analyzed)
		{
			// TODO: an attribute AttributeArgumentsQuery does not handle, and a `scoped{..}` that is not handled
			return EAttributeType::NotHandled;
		}
		const FAnalyzedExpression& Tree = Analyzed.Expression;
		const VerseInc::EAstNodeType RootType = Tree.Nodes[Tree.Root].GetNodeType();
		if (RootType != VerseInc::EAstNodeType::Invoke_ArchetypeInstantiation && RootType != VerseInc::EAstNodeType::Error_)
		{
			// TODO: a macro call that is analyzed to another node, as `logic{..}`, of which GetAttributeType reports that it
			// is no type (LSA:11003-11010)
			return EAttributeType::NotHandled;
		}
		const FClassType* ClassType = RootType == VerseInc::EAstNodeType::Error_ ? nullptr : GetNormalType(Tree.Nodes[Tree.Root].ResultType).Get()->As<FClassType>();
		if (RootType != VerseInc::EAstNodeType::Error_ && (ClassType == nullptr || ClassType->Definition.Declaration.IsNullOrEmpty() || !ClassType->Definition.ClassName.IsEmpty()))
		{
			// TODO: the archetype of a class that is no definition of the source, as the instance of a parametric class
			// (SemanticTypeUtils::IsAttributeType, LSA:11079-11091)
			return EAttributeType::NotHandled;
		}
		if (!WithArguments.ContainsByPredicate([&Node](const FAttributeWithArguments& Other) { return Other.Node.Hash == Node.Id.Hash; }))
		{
			WithArguments.Add(FAttributeWithArguments{Node.Id, Arguments});
			if (const FGlitchList* List = Arguments.GetMetadataHandle<FGlitchList>().Get())
			{
				ArgumentGlitches.Glitches.Append(List->Glitches);
			}
		}

		if (RootType == VerseInc::EAstNodeType::Error_)
		{
			// A macro call that is an error: no type, and nothing more is reported (GetTypeTypes, LSA:23627-23635)
			return EAttributeType::Unknown;
		}
		OutAttribute.Class = ClassType->Definition.Declaration;
		OutAttribute.bNotHandled = false;
		return EAttributeType::Class;
	}

	// The type of an attribute DefinitionAttributesQuery has no class of, with what the analysis of the attribute reports:
	// one the legacy compiler finds of no class, and one with arguments, whose class OutAttribute then has. Scope: where its
	// names are looked up from.
	EAttributeType AnalyzeNoClassAttribute(const VerseInc::CExpressionBase& AttributeExpr, const FDefinitionAttribute& Attribute, const TQueryHandle<FScope>& Scope,
		FDefinitionAttribute& OutAttribute, uLang::CUTF8String& OutCode)
	{
		PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
		switch (AttributeExpr.GetNodeType())
		{
		case VerseInc::EAstNodeType::Definition:
			return AnalyzeDefinitionAttribute(static_cast<const VerseInc::CExprDefinition&>(AttributeExpr)) ? EAttributeType::Unknown : EAttributeType::NotHandled;

		case VerseInc::EAstNodeType::Identifier_Unresolved:
		{
			if (!Attribute.bName || Attribute.LookupKind != EIdentifierLookupKind::Scope)
			{
				// TODO: a name DefinitionAttributesQuery does not look up as any use: one the legacy compiler takes before any
				// lookup, one whose lookup reads an override link or is not handled, and one SeparateAccessAttributes does not
				// say is an access attribute or not, as a dotted name on a definition that is no data (LSA:8307-8369)
				return EAttributeType::NotHandled;
			}
			if (Attribute.Resolved.Kind == EResolvedKind::Definition)
			{
				const FDefinition& Resolved = *Attribute.Resolved.Definition.Get();
				if (IsSourceMember(Resolved) && !IsLocal(Resolved) && Resolved.Scope.Get()->Kind == EScopeKind::Class)
				{
					// TODO: a member of a class, of which the legacy compiler reports another glitch where no type is written
					// (LSA:15080-15110)
					return EAttributeType::NotHandled;
				}
			}
			return AnalyzeTypeAttribute(AttributeExpr, Attribute, Scope, OutCode);
		}

		case VerseInc::EAstNodeType::Invoke_ArrayFormer:
		case VerseInc::EAstNodeType::Invoke_MapFormer:
		case VerseInc::EAstNodeType::Invoke_OptionFormer:
		case VerseInc::EAstNodeType::Literal_Number:
		case VerseInc::EAstNodeType::Literal_Char:
		case VerseInc::EAstNodeType::Literal_String:
			return AnalyzeTypeAttribute(AttributeExpr, Attribute, Scope, OutCode);

		case VerseInc::EAstNodeType::MacroCall:
			return AnalyzeAttributeWithArguments(AttributeExpr, Scope, OutAttribute);

		default:
			// TODO: a call, as `@f(..)`: the type of its callee (GetAttributeType, LSA:10982-10998) and what its analysis
			// reports; any other expression, of which the legacy compiler reports what its analysis does and then
			// ErrSemantic_ExpectedType
			return EAttributeType::NotHandled;
		}
		PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	}

	// As AnalyzeAttributes of one attribute (LSA:11016-11067) and GetAttributeType of it: what its expression reports, the
	// checks of the use of its name, and what it is. Listed as DefinitionAttributesQuery or AnalyzeUseAttribute analyzed
	// it, Scope and LookupNameFunction where and how its names are looked up. OutAttribute: Listed, with the class of one
	// with arguments. OutCode: of a type that is no class, as its AsCode.
	EAttributeType AnalyzeAttributeUse(const VerseInc::CExpressionBase& AttributeExpr, const FDefinitionAttribute& Listed, const TQueryHandle<FScope>& Scope,
		FLookupNameFunction LookupNameFunction, FDefinitionAttribute& OutAttribute, uLang::CUTF8String& OutCode)
	{
		OutAttribute = Listed;
		const FDefinitionAttribute& Attribute = OutAttribute;
		if (Listed.bNotHandled)
		{
			// The uses in an attribute with arguments are checked where it is analyzed
			const EAttributeType Type = AnalyzeNoClassAttribute(AttributeExpr, Listed, Scope, OutAttribute, OutCode);
			bNotHandled |= Type == EAttributeType::NotHandled;
			return Type;
		}

		if (!Attribute.bScoped && FindAccessSpecifierClass(Table, AttributeExpr) != nullptr && !MeansAccessSpecifierClass(Context, Scope, AttributeExpr, LookupNameFunction))
		{
			// TODO: read the class the attribute resolves to, once a query answers it. DefinitionAttributesQuery has the class
			// of these names with no lookup, and the legacy compiler reports what the lookup says and skips an attribute of
			// unknown type (LSA:11083).
			bNotHandled = true;
			return EAttributeType::NotHandled;
		}

		const VerseInc::CExpressionBase* Name = &AttributeExpr;
		if (AttributeExpr.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
		{
			const VerseInc::CExprMacroCall& MacroCall = static_cast<const VerseInc::CExprMacroCall&>(AttributeExpr);
			if (Attribute.bScoped)
			{
				// As AnalyzeExpressionAstImpl and AnalyzeMacroCall of `scoped{..}` (LSA:11568-11571, 20455-20458)
				ValidateMacroAttributes(MacroCall, false);
			}
			else if (MacroCall.HasAttributes() || MacroCall.Name()->HasAttributes())
			{
				// TODO: attributes on `available{..}` and on its name, which is a class (MaybeAppendAttributesNotAllowedError,
				// LSA:11568-11571, 13778, 20407)
				bNotHandled = true;
				return EAttributeType::NotHandled;
			}

			// Of `available{..}` the name is the macro's
			Name = MacroCall.Name().Get();
		}

		// The checks of the use of the name, which are tasks of their own
		ValidateUse(*Name, Attribute, Scope);
		return bNotHandled ? EAttributeType::NotHandled : EAttributeType::Class;
	}

	// Attributes with none of those a part found to be an error or a type that is no class: what a rule over all the
	// attributes of a definition reads, as IsAttributeClassImpl of the legacy compiler finds no class of such an attribute
	// (LegacyAttributable.cpp:142-156)
	FDefinitionAttributes DropNoClassAttributes(const FDefinitionAttributes& Attributes) const
	{
		FDefinitionAttributes Result = Attributes;
		for (TArray<FDefinitionAttribute>* List : {&Result.Attributes, &Result.MacroAttributes, &Result.VarAttributes, &Result.MovedAttributes})
		{
			List->RemoveAll([this](const FDefinitionAttribute& Attribute) { return Attribute.bNotHandled && NoClassAttributes.Contains(Attribute.Node.Hash); });
		}
		return Result;
	}

	// As the tasks DeferredValidateAndPropagateAttributes makes for one attribute (LSA:11070-11459): Syntax as it is written,
	// Attribute as it is analyzed
	void ValidateAttribute(const VerseInc::SAttribute& Syntax, const FDefinitionAttribute& Listed, EAttributableScope AttributedExprType, EAttributeSource AttributeSource)
	{
		const VerseInc::CExpressionBase& AttributeExpr = *Syntax._Expression;
		const FBuiltInAttributeClasses& Classes = Table.AttributeClasses;
		const FBuiltInAttributeScopes& Scopes = Classes.Scopes;

		FLookupNameFunction LookupNameFunction = nullptr;
		const TQueryHandle<FScope> LookupScope = GetLookupScope(AttributedExprType, AttributeSource, LookupNameFunction);

		FDefinitionAttribute Attribute;
		uLang::CUTF8String TypeCode;
		switch (AnalyzeAttributeUse(AttributeExpr, Listed, LookupScope, LookupNameFunction, Attribute, TypeCode))
		{
		case EAttributeType::NotHandled:
			return;
		case EAttributeType::Unknown:
			NoClassAttributes.Add(Attribute.Node.Hash);
			return;
		case EAttributeType::NoClass:
			// The task of Deferred_Type (LSA:11079-11091)
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttribute,
				uLang::CUTF8String("Incompatible attribute expression result - expected subclass of type `attribute` and got `%s`.", TypeCode.AsCString()));
			NoClassAttributes.Add(Attribute.Node.Hash);
			return;
		case EAttributeType::Class:
			break;
		}

		// The task of Deferred_Type: what is no attribute class (LSA:11079-11091)
		switch (IsAttributeType(Attribute))
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::No:
			// Of a name that means a type alias, the class the alias names
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttribute,
				uLang::CUTF8String("Incompatible attribute expression result - expected subclass of type `attribute` and got `%s`.", GetClassCode(Attribute).AsCString()));
			return;
		case ESpecifier::NotHandled:
			// TODO: a class of the source whose super class list is not handled (IsAttributeType)
			bNotHandled = true;
			return;
		}

		// The task of Deferred_ValidateAttributes (LSA:11093-11459)
		const uLang::CUTF8String ClassCode = GetClassCode(Attribute);
		const char* AttrClass = ClassCode.AsCString();

		// Call out cases of deprecated <varies>
		if (IsAttributeClass(Attribute, Classes.VariesClassDeprecated))
		{
			if (VerseLegacy::VerseFN::UploadedAtFNVersion::DeprecateVariesEffect(UploadedAtFNVersion))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidEffectDeclaration,
					uLang::CUTF8String("The `<%s>` effect has been removed. It can be replaced with `<reads><allocates>`.", AttrClass));
			}
			else
			{
				Report(AttributeExpr, EDiagnostic::WarnSemantic_UseOfDeprecatedDefinition,
					uLang::CUTF8String("The `<%s>` effect has been deprecated. It can be replaced with `<reads><allocates>`.", AttrClass));
			}
		}

		// Check some cases separately in order to give good error messages.
		if (AttributeSource != EAttributeSource::ClassEffect
			&& AttributedExprType == EAttributableScope::Class
			&& Has(Attribute, Scopes.ClassMacro)
			&& !Has(Attribute, Scopes.Name))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				uLang::CUTF8String("Attribute %s should be used on the class macro name, like `c := class<%s> ...`.", AttrClass, AttrClass));
			return;
		}
		if (AttributeSource != EAttributeSource::StructEffect
			&& AttributedExprType == EAttributableScope::Struct
			&& Has(Attribute, Scopes.StructMacro)
			&& !Has(Attribute, Scopes.Name))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				uLang::CUTF8String("Attribute %s should be used on the struct macro name, like `s := struct<%s> ...`.", AttrClass, AttrClass));
			return;
		}
		if (AttributeSource != EAttributeSource::InterfaceEffect
			&& AttributedExprType == EAttributableScope::Interface
			&& Has(Attribute, Scopes.InterfaceMacro)
			&& !Has(Attribute, Scopes.Name))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				uLang::CUTF8String("Attribute %s should be used on the interface macro name, like `i := interface<%s> ...`.", AttrClass, AttrClass));
			return;
		}
		if (AttributeSource != EAttributeSource::EnumEffect
			&& AttributedExprType == EAttributableScope::Enum
			&& Has(Attribute, Scopes.EnumMacro)
			&& !Has(Attribute, Scopes.Name))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				uLang::CUTF8String("Attribute %s should be used on the enum macro name, like `e := enum<%s> ...`.", AttrClass, AttrClass));
			return;
		}

		if (IsAttributeClass(Attribute, Table.FinalClass)
			&& AttributeSource == EAttributeSource::Name
			&& (AttributedExprType == EAttributableScope::Class || AttributedExprType == EAttributableScope::AttributeClass)
			&& VerseLegacy::VerseFN::UploadedAtFNVersion::RejectFinalOnClassName(UploadedAtFNVersion))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				uLang::CUTF8String("Attribute %s should be used on the class macro name, like `c := class<%s> ...`. On the class's own name it has no effect.", AttrClass, AttrClass));
			return;
		}

		if (AttributedExprType == EAttributableScope::Function && IsAttributeClass(Attribute, Table.AbstractClass))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				"Attribute abstract is disallowed on functions; a function is abstract iff it lacks a body.");
			return;
		}

		if (AttributedExprType == EAttributableScope::Function
			&& AttributeSource == EAttributeSource::Name
			&& IsAttributeClass(Attribute, Table.PredictsClass))
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope,
				"`<predicts>` cannot be used with a function's name; to write a <predicts> function, "
				"add `<predicts>` to the function's list of effects instead.");
			return;
		}

		// The function of a parametric type lets through what its class may have. _Context._Function is the function whose
		// attributes these are (LSA:10153-10157).
		EAttributableScope NewAttributedExprType = AttributedExprType;
		if (AttributedExprType == EAttributableScope::Function && AttributeSource == EAttributeSource::Definition)
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (GetClassMacroCall(Context, Declaration, ClassKind) != nullptr)
			{
				EAttributableScope ClassScope = EAttributableScope::Class;
				if (!GetAttributableClassScope(Definition, ClassKind, ClassScope))
				{
					return;
				}
				NewAttributedExprType = ClassScope == EAttributableScope::Interface ? EAttributableScope::InterfaceTypeFunction
					: ClassScope == EAttributableScope::AttributeClass ? EAttributableScope::AttributeClassTypeFunction
					: EAttributableScope::ClassTypeFunction;
			}
		}

		// Map the attributed expression scope to the attribute class that is used to tag attribute classes as valid for this scope.
		const char* AttributedExprTypeDesc = "unknown";
		bool bHasRequiredAttributeScope = false;
		switch (NewAttributedExprType)
		{
		case EAttributableScope::Module:
			AttributedExprTypeDesc = "modules";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Module);
			break;
		case EAttributableScope::Class:
			AttributedExprTypeDesc = "classes";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Class);
			break;
		case EAttributableScope::Struct:
			AttributedExprTypeDesc = "structs";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Struct);
			break;
		case EAttributableScope::Data:
			AttributedExprTypeDesc = "data members";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Data);
			break;
		case EAttributableScope::Function:
			AttributedExprTypeDesc = "functions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Function);
			break;
		case EAttributableScope::Enum:
			AttributedExprTypeDesc = "enums";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Enum);
			break;
		case EAttributableScope::Union:
			AttributedExprTypeDesc = "unions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Union);
			break;
		case EAttributableScope::Enumerator:
			AttributedExprTypeDesc = "enumerator";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Enumerator);
			break;
		case EAttributableScope::AttributeClass:
			AttributedExprTypeDesc = "attribute classes";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Class) || Has(Attribute, Scopes.AttributeClass);
			break;
		case EAttributableScope::Interface:
			AttributedExprTypeDesc = "interfaces";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Interface);
			break;
		case EAttributableScope::Expression:
			AttributedExprTypeDesc = "expressions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Expression);
			break;
		case EAttributableScope::TypeDefinition:
			AttributedExprTypeDesc = "type definition";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.TypeDefinition);
			break;
		case EAttributableScope::ScopedAccessLevel:
			AttributedExprTypeDesc = "scoped definition";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.ScopedDefinition);
			break;
		case EAttributableScope::InterfaceTypeFunction:
			AttributedExprTypeDesc = "interface functions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Function) || Has(Attribute, Scopes.Interface);
			break;
		case EAttributableScope::ClassTypeFunction:
			AttributedExprTypeDesc = "class functions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Function) || Has(Attribute, Scopes.Class);
			break;
		case EAttributableScope::AttributeClassTypeFunction:
			AttributedExprTypeDesc = "attribute class functions";
			bHasRequiredAttributeScope = Has(Attribute, Scopes.Function) || Has(Attribute, Scopes.Class) || Has(Attribute, Scopes.AttributeClass);
			break;
		}

		// Check that the attribute class has the attribute class that tags it as valid for this scope.
		if (!bHasRequiredAttributeScope)
		{
			Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used with %s.", AttrClass, AttributedExprTypeDesc));
			return;
		}

		// Check that attributes can only be used as prefix attributes, and specifiers can only be used as suffix specifiers
		if (Has(Attribute, Scopes.Specifier))
		{
			if (Attribute.Type != VerseInc::SAttribute::EType::Specifier)
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s can only be used as a <specifier>.", AttrClass));
				return;
			}
		}
		else if (Has(Attribute, Scopes.Attribute))
		{
			if (Attribute.Type != VerseInc::SAttribute::EType::Attribute)
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s can only be used as an @attribute.", AttrClass));
				return;
			}
		}

		switch (AttributeSource)
		{
		case EAttributeSource::Name:
			if (!Has(Attribute, Scopes.Name))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used with names.", AttrClass));
			}
			break;
		case EAttributeSource::ClassEffect:
			if (!Has(Attribute, Scopes.Effect) && !Has(Attribute, Scopes.ClassMacro))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used as a `class` effect.", AttrClass));
			}
			break;
		case EAttributeSource::StructEffect:
			if (!Has(Attribute, Scopes.Effect) && !Has(Attribute, Scopes.StructMacro))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used as a `struct` effect.", AttrClass));
			}
			break;
		case EAttributeSource::InterfaceEffect:
			if (!Has(Attribute, Scopes.Effect) && !Has(Attribute, Scopes.InterfaceMacro))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used as an `interface` effect.", AttrClass));
			}
			break;
		case EAttributeSource::EnumEffect:
			if (!Has(Attribute, Scopes.EnumMacro))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used as an `enum` effect.", AttrClass));
			}
			break;
		case EAttributeSource::Definition:
			if (Has(Attribute, Scopes.Name))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s can only be used with names.", AttrClass));
			}
			if (Has(Attribute, Scopes.Effect))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s can only be used as an effect.", AttrClass));
			}
			break;
		case EAttributeSource::Var:
			if (!Has(Attribute, Scopes.Var))
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttributeScope, uLang::CUTF8String("Attribute %s cannot be used with var.", AttrClass));
			}
			break;
		}

		// Check for disallowed native attribute. As CAstPackage::_bAllowNative (LegacyDesugarer.cpp:169).
		if (IsAttributeClass(Attribute, Table.NativeClass) || IsAttributeClass(Attribute, Classes.NativeCallClass))
		{
			const FPackageSettings& Package = *Declaration.Scope.Get()->Package.Get()->Settings.Get();
			if (!Package.Settings._VniDestDir.IsSet())
			{
				Report(AttributeExpr, EDiagnostic::ErrSemantic_InvalidAttribute, uLang::CUTF8String("Native attributes are not allowed for package %s.", *Package.Name));
				return;
			}
		}

		// `localizes` on a definition of a control scope (ErrSemantic_AttributeNotAllowedOnLocalVars, LSA:11446-11458) is of a
		// definition in a body, which is not asked
	}

	// Each attribute written on Attributed, with what Analyzed, a list of DefinitionAttributesQuery, has of it. Each is a
	// part: the legacy compiler validates each in a task of its own, which reads no other attribute.
	void ValidateAttributes(const VerseInc::CExpressionBase& Attributed, TConstArrayView<FDefinitionAttribute> Analyzed, TConstArrayView<FDefinitionAttribute> Moved,
		EAttributableScope AttributedExprType, EAttributeSource AttributeSource)
	{
		for (const VerseInc::SAttribute& Syntax : Attributed._Attributes)
		{
			MakePart([&]
			{
				const uint64 Id = MakeAstNodeRef(Declaration.Node, *Syntax._Expression).Id.Hash;
				const auto IsOfNode = [Id](const FDefinitionAttribute& Candidate) { return Candidate.Node.Hash == Id; };
				const FDefinitionAttribute* Attribute = Analyzed.FindByPredicate(IsOfNode);
				if (Attribute == nullptr)
				{
					Attribute = Moved.FindByPredicate(IsOfNode);
				}
				if (Attribute == nullptr)
				{
					// TODO: an attribute DefinitionAttributesQuery does not list: those of a `module{..}` definition after the
					// first explicit one of its module, which the legacy compiler validates and drops (LSA:5275-5311), and a
					// `native` after the first on the function of a parametric type
					bNotHandled = true;
					return;
				}
				ValidateAttribute(Syntax, *Attribute, AttributedExprType, AttributeSource);
			});
		}
	}

	// As AppendAttributesNotAllowedError (LSA:24224-24230)
	void AppendAttributesNotAllowedError(const VerseInc::CExpressionBase& ExpressionAst, const uLang::CUTF8String& ErrorDesc)
	{
		Report(ExpressionAst, EDiagnostic::ErrSemantic_AttributeNotAllowed, uLang::CUTF8String("Attributes are not allowed on %s expressions.", ErrorDesc.AsCString()));
	}

	// As MaybeAppendAttributesNotAllowedError of the macro that is the value of a type or module definition, a definition of a
	// module or snippet: of the macro itself, which may have no attributes (AnalyzeTypeDefinition, LSA:22663-22665, and
	// AnalyzeExpressionAstImpl of the value of a type alias, LSA:11568-11571), and of its name, which may have them only of
	// `class`, `struct`, `interface`, `enum` and `union` (AnalyzeMacroCall, LSA:20455-20458). The definition is analyzed all
	// the same. bNameMayHaveAttributes: the macro is one of those.
	void ValidateMacroAttributes(const VerseInc::CExprMacroCall& MacroCall, bool bNameMayHaveAttributes)
	{
		if (MacroCall.HasAttributes())
		{
			// As GetErrorDesc of a CExprMacroCall
			AppendAttributesNotAllowedError(MacroCall, static_cast<const VerseInc::CExpressionBase&>(MacroCall).GetErrorDesc());
		}

		const VerseInc::CExpressionBase& MacroName = *MacroCall.Name();
		if (!bNameMayHaveAttributes && MacroName.HasAttributes())
		{
			// As GetErrorDesc of a CExprIdentifierBuiltInMacro: the macro's name
			check(MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
			AppendAttributesNotAllowedError(MacroName, uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol.GetText()));
		}
	}

	// As AnalyzeMacroCall of the name of `using` (LSA:20455-20458) and AnalyzeUsingAttributes (LSA:13273-13316), of Using, the
	// macro of the `using` that is the definition
	void ValidateUsingAttributes(const VerseInc::CExprMacroCall& Using)
	{
		// The name of the macro may have no attributes, and the `using` is analyzed all the same
		const VerseInc::CExpressionBase& MacroName = *Using.Name();
		if (MacroName.HasAttributes())
		{
			check(MacroName.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved);
			AppendAttributesNotAllowedError(MacroName, uLang::CUTF8String(static_cast<const VerseInc::CExprIdentifierUnresolved&>(MacroName)._Symbol.GetText()));
		}

		// The attributes of a `using` that is an error are not analyzed (AnalyzeMacroCall_Using, LSA:7721-7733)
		EModuleReferenceKind OperandKind = EModuleReferenceKind::NotHandled;
		if (!Using.HasAttributes() || GetUsingOperand(Using, OperandKind) == nullptr)
		{
			return;
		}

		// Each is analyzed as any use, from the scope the `using` is in. One whose analysis is an error or whose type is unknown
		// is skipped, and each other one is `@deprecated` or not.
		const TQueryHandle<FScope> Scope = GetAttributeScope(Context, Declaration.Scope);
		bool bHasOtherAttribute = false;
		bool bHasDeprecated = false;
		bool bAttributeNotHandled = false;
		for (const VerseInc::SAttribute& Syntax : Using._Attributes)
		{
			MakePart([&]
			{
				const VerseInc::CExpressionBase& AttributeExpr = *Syntax._Expression;
				const FDefinitionAttribute Listed = AnalyzeUseAttribute(Context, Project, Declaration.Node, Scope, Syntax, Glitches);
				FDefinitionAttribute Attribute;
				uLang::CUTF8String TypeCode;
				switch (AnalyzeAttributeUse(AttributeExpr, Listed, Scope, &LookupName, Attribute, TypeCode))
				{
				case EAttributeType::NotHandled:
					bAttributeNotHandled = true;
					return;
				case EAttributeType::Unknown:
					return;
				case EAttributeType::NoClass:
					bHasOtherAttribute = true;
					return;
				case EAttributeType::Class:
					break;
				}

				if (Syntax._Type == VerseInc::SAttribute::EType::Attribute && IsAttributeClass(Attribute, Table.DeprecatedClass))
				{
					bHasDeprecated = true;
				}
				else
				{
					bHasOtherAttribute = true;
				}
			});
		}

		// The rule over all of them
		MakePart([&]
		{
			if (bHasOtherAttribute)
			{
				Report(Using, EDiagnostic::ErrSemantic_AttributeNotAllowed, "Only `@deprecated` is allowed on a `using`, to acknowledge importing a deprecated module.");
				return;
			}
			if (bAttributeNotHandled)
			{
				bNotHandled = true;
				return;
			}

			// Only Epic code can acknowledge a deprecation
			if (!bHasDeprecated || !CanAccessEpicInternal(Context, Declaration.Scope))
			{
				return;
			}
			const EModuleReferenceKind UsedKind = Context.Execute(UsingQuery, Context.Execute(ScopeQuery, MakeScopeSeenFromKey(Declaration.Scope, Declaration.Node)), Declaration.Node).Get()->Kind;
			if (UsedKind != EModuleReferenceKind::Nothing)
			{
				// TODO: WarnSemantic_DeprecatedUsingOfLiveModule of a module that is not deprecated, and of one that is the
				// `using` whose warning is acknowledged (LSA:13306-13316): CModule::IsDeprecatedIncludingEnclosing, with the
				// warnings of the use of a deprecated definition (ValidateDefinitionUseOrOverride)
				bNotHandled = true;
			}
		});
	}

	// As the Deferred_ValidateAttributes task of AnalyzeMacroCall_Enum (LSA:7052-7060), of the attributes of the macro's name:
	// a rule over all of them
	void ValidateEnumOpenness(const VerseInc::CExprMacroCall& EnumMacro, const FDefinitionAttributes& Attributes)
	{
		// As GetAttributeClassCount (LegacyAttributable.cpp:100-114)
		int32 NumOpen = 0;
		int32 NumClosed = 0;
		for (const FDefinitionAttribute& Attribute : Attributes.MacroAttributes)
		{
			if (Attribute.bNotHandled)
			{
				bNotHandled = true;
				return;
			}
			NumOpen += IsAttributeClass(Attribute, Table.OpenClass) ? 1 : 0;
			NumClosed += IsAttributeClass(Attribute, Table.ClosedClass) ? 1 : 0;
		}

		// As RequireNonDuplicateAttributes (LSA:6869-6880). The enumeration's code is its name.
		const auto RequireNonDuplicateAttributes = [this, &EnumMacro](int32 Count, const TQueryHandle<FBuiltInDefinition>& AttributeClass)
		{
			if (Count > 1)
			{
				Report(EnumMacro, EDiagnostic::ErrSemantic_DuplicateAttributeNotAllowed,
					uLang::CUTF8String("Enumeration `%s` can only have one `%s` attribute.", Declaration.Name.AsCString(), AttributeClass.Get()->Name.AsCString()));
			}
		};
		RequireNonDuplicateAttributes(NumOpen, Table.OpenClass);
		RequireNonDuplicateAttributes(NumClosed, Table.ClosedClass);

		// As CEnumeration::GetOpenness of EEnumOpenness::Invalid
		if (NumOpen > 0 && NumClosed > 0)
		{
			Report(EnumMacro, EDiagnostic::ErrSemantic_AttributeNotAllowed, uLang::CUTF8String("Using both <open> and <closed> on enum `%s` is not allowed.", Declaration.Name.AsCString()));
		}
	}

	// As AnalyzeFinalAttribute (LSA:11479-11492), of a function and of data: AstNode is what it is reported on
	void AnalyzeFinalAttribute(const VerseInc::CExpressionBase& AstNode, const FDefinitionAttributes& Attributes, bool bFunction)
	{
		const FScope& Scope = *Declaration.Scope.Get();

		// As CDefinition::IsInstanceMember
		if (Scope.Kind == EScopeKind::Class)
		{
			return;
		}

		switch (IsFinal(Table, Attributes))
		{
		case ESpecifier::Yes:
			break;
		case ESpecifier::No:
			return;
		case ESpecifier::NotHandled:
			bNotHandled = true;
			return;
		}

		if ((IsModuleOrSnippet(Scope) && bFunction) || VerseLegacy::VerseFN::UploadedAtFNVersion::EnableFinalSpecifierFixes(UploadedAtFNVersion))
		{
			Report(AstNode, EDiagnostic::ErrSemantic_FinalNonFieldDefinition,
				uLang::CUTF8String("Definition '%s' has the final specifier, but 'final' is only meaningful for fields of classes and structs.", Declaration.Name.AsCString()));
		}
	}

	// As the checks of `predicts`, `predicts_extern` and `native` on a data definition, in the order of its attributes task
	// (AnalyzeDataDefinition, LSA:22128-22172, 22263-22288): a check that returns ends it
	void ValidateDataAttributes(const VerseInc::CExprDefinition& DefinitionNode, const VerseInc::CExprIdentifierUnresolved& Name, const FDefinitionAttributes& Attributes)
	{
		for (const VerseInc::SAttribute& Attribute : Name._Attributes)
		{
			if (Attribute._Expression->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation)
			{
				// TODO: a call as a specifier of the name may be `getter(..)` or `setter(..)`, and what AnalyzeAccessorFunctions
				// reports ends the task (FindAccessorFunctions, LSA:22128-22135): with calls
				bNotHandled = true;
				return;
			}
		}

		// As SelfHasPredictsAttribute, SelfHasPredictsExternAttribute and IsNative: a definition of the source is its own prototype
		const ESpecifier Predicts = HasAttributeClass(Attributes.Attributes, Table.PredictsClass);
		const ESpecifier PredictsExtern = HasAttributeClass(Attributes.Attributes, Table.AttributeClasses.PredictsExternClass);
		const ESpecifier Native = IsNative(Table, Attributes);
		if (Predicts == ESpecifier::NotHandled || PredictsExtern == ESpecifier::NotHandled || Native == ESpecifier::NotHandled)
		{
			bNotHandled = true;
			return;
		}

		// As _EnclosingScope.GetKind() == CScope::EKind::Class, and AsClass(): a class, a struct or an interface
		const FScope& Scope = *Declaration.Scope.Get();
		const bool bClass = Scope.Kind == EScopeKind::Class;
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (bClass && GetClassMacroCall(Context, *Scope.Type.Get(), ClassKind) == nullptr)
		{
			bNotHandled = true;
			return;
		}

		if (Predicts == ESpecifier::Yes && !bClass)
		{
			// TODO: AppendPredictsVarDefinition, a count of the build's statistics (LSA:22139-22143)
			Report(DefinitionNode, EDiagnostic::ErrSemantic_AttributeNotAllowed,
				"The <predicts> attribute cannot be used with this data field; it can only be used with data fields that are class or struct members.");
			return;
		}
		if (PredictsExtern == ESpecifier::Yes && Predicts == ESpecifier::No)
		{
			Report(DefinitionNode, EDiagnostic::ErrSemantic_AttributeNotAllowed, "@predicts_extern requires <predicts> on the same data member.");
		}
		if (PredictsExtern == ESpecifier::Yes && bClass && ClassKind == EClassDefinitionKind::Struct)
		{
			Report(DefinitionNode, EDiagnostic::ErrSemantic_AttributeNotAllowed, "@predicts_extern cannot be used with struct members.");
		}

		// TODO: `editable`, `editable_non_concrete` and `replicated`, which are classes of a package (LSA:22174-22261): with
		// the attribute classes of the source

		if (Native != ESpecifier::Yes)
		{
			return;
		}
		if (bClass)
		{
			ValidateNativeMember(DefinitionNode, Scope);

			// TODO: ValidateTypeIsNative of the member's type (LSA:22278): with the types that have a native representation
		}
		else if (IsModuleOrSnippet(Scope))
		{
			Report(DefinitionNode, EDiagnostic::ErrSemantic_Unimplemented, "Module data definitions cannot be marked as `<native>`.");
		}
		// Else a definition in a body, ErrSemantic_AttributeNotAllowed, which is not asked
	}

	// As the test of a native member's class (LSA:22270-22276, 9912-9918), Scope the scope of that class. As
	// CClass::IsNative: of the attributes of the class's definition, and of the class of a parametric type the `native` its
	// function gave it (LSA:10188-10213).
	void ValidateNativeMember(const VerseInc::CExprDefinition& DefinitionNode, const FScope& Scope)
	{
		const ESpecifier ClassNative = IsNativeClass(Table, *Context.Execute(DefinitionAttributesQuery, Project, Scope.Type).Get());
		if (ClassNative == ESpecifier::NotHandled)
		{
			bNotHandled = true;
		}
		else if (ClassNative == ESpecifier::No)
		{
			Report(DefinitionNode, EDiagnostic::ErrSemantic_NativeMemberOfNonNativeClass, uLang::CUTF8String());
		}
	}

	// As the checks of `native`, `native_callable` and `constructor` on a function by where it is written, of the
	// Deferred_ValidateAttributes task of AnalyzeFunctionDefinition (LSA:9893-9921, 9945-9967). What that task reports of the
	// function's effects and of its body is FunctionDefinitionValidationQuery's.
	void ValidateFunctionAttributes(const VerseInc::CExprDefinition& DefinitionNode, const FDefinitionAttributes& Attributes)
	{
		// As CFunction::IsNative, and HasAttributeClass of `native_callable` and of `constructor`
		const ESpecifier Native = IsNative(Table, Attributes);
		const ESpecifier NativeCall = HasAttributeClass(Attributes.Attributes, Table.AttributeClasses.NativeCallClass);
		const ESpecifier Constructor = IsConstructor(Table, Attributes);
		if (Native == ESpecifier::NotHandled || NativeCall == ESpecifier::NotHandled || Constructor == ESpecifier::NotHandled)
		{
			bNotHandled = true;
			return;
		}
		if (Native == ESpecifier::No && NativeCall == ESpecifier::No && Constructor == ESpecifier::No)
		{
			return;
		}

		const FScope& Scope = *Declaration.Scope.Get();
		if (Scope.Kind == EScopeKind::Class)
		{
			EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
			if (GetClassMacroCall(Context, *Scope.Type.Get(), ClassKind) == nullptr || IsConstructorFunctionBody(Context, *Scope.Type.Get()))
			{
				// A class in a class, which is an error
				// TODO: a method of a class that is the body of a function marked `constructor`. The legacy compiler analyzes
				// that class as a definition in the function's body (ValidateConstructorFunctionBody), and reports none of
				// these of its methods.
				bNotHandled = true;
				return;
			}
			if (ClassKind == EClassDefinitionKind::Interface)
			{
				if (Native == ESpecifier::Yes)
				{
					Report(DefinitionNode, EDiagnostic::ErrSemantic_Unimplemented, "Interface functions cannot be marked as `<native>`.");
				}
			}
			else if (Native == ESpecifier::Yes || NativeCall == ESpecifier::Yes)
			{
				ValidateNativeMember(DefinitionNode, Scope);
			}
		}

		if (Constructor == ESpecifier::Yes)
		{
			if (NativeCall == ESpecifier::Yes)
			{
				Report(DefinitionNode, EDiagnostic::ErrSemantic_AttributeNotAllowed, "Constructor functions cannot be marked `<native_callable>`.");
			}
			if (!IsModuleOrSnippet(Scope))
			{
				Report(DefinitionNode, EDiagnostic::ErrSemantic_AttributeNotAllowed, "Only module functions may be marked <constructor>.");
			}
		}
	}
};
} // namespace

void DefinitionAttributeGlitchesQuery(IQueryContext& Context, TOutputHandle<FAttributeValidationResult> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(IsSourceMember(Declaration) && !IsLocal(Declaration));

	FAttributeValidationResult Result;
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	if (Node == nullptr || IsFunctionMember(Declaration))
	{
		// The attributes of a parameter are never analyzed: ErrSemantic_AttributesNotAllowed is the signature's (LSA:9108-9118)
		FinalizeWithGlitches(OutHandle, MoveTemp(Result), FGlitchList());
		return;
	}

	const FDefinitionAttributes& Attributes = *Context.Execute(DefinitionAttributesQuery, Project, Definition).Get();
	const FScope& Scope = *Declaration.Scope.Get();
	FAttributeValidation Validation{Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Definition, Declaration, GetUploadedAtFNVersion(Scope)};

	using EAttributableScope = VerseInc::CAttributable::EAttributableScope;
	EDefinitionKind Kind = EDefinitionKind::Data;
	if (Attributes.bNotHandled)
	{
		// TODO: a `union` (AnalyzeMacroCall_Union, LSA:7272-7342), with RequireNonDuplicateAttributes of its macro and
		// MaybeAppendAttributesNotAllowedError of its variants (LSA:7172-7173, 7279-7288), and the forms
		// DefinitionAttributesQuery does not handle
		Validation.bAllNotHandled = true;
	}
	else if (Scope.Kind == EScopeKind::Enumeration)
	{
		// As AnalyzeMacroCall_Enum of each enumerator (LSA:6982-6992)
		Validation.ValidateAttributes(*Node, Attributes.Attributes, {}, EAttributableScope::Enumerator, EAttributeSource::Definition);
	}
	else if (Node->GetNodeType() != VerseInc::EAstNodeType::Definition || !GetDefinitionKind(Context, Declaration, Kind))
	{
		Validation.bAllNotHandled = true;
	}
	else if (Kind != EDefinitionKind::Data && Kind != EDefinitionKind::Function && !IsModuleOrSnippet(Scope))
	{
		// A type, a module or an `import` outside a module or snippet is an error, and its attributes are not analyzed
		// (AnalyzeTypeDefinition, LSA:22636-22641, AnalyzeImport, LSA:22796-22800)
		Validation.bAllNotHandled = true;
	}
	else
	{
		const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
		const VerseInc::CExprIdentifierUnresolved* Name = GetDefinedName(DefinitionNode);

		// The macro that is the value of a type or module definition of a module or snippet: one in a class is an error before
		// the macro is analyzed (AnalyzeTypeDefinition, LSA:22636-22641)
		if (const VerseInc::CExprMacroCall* TypeMacro = IsModuleOrSnippet(Scope) ? GetTypeMacroCall(Declaration) : nullptr)
		{
			const EDefinitionMacro DefinitionMacro = GetDefinitionMacro(Context, *TypeMacro);
			if (DefinitionMacro != EDefinitionMacro::None || IsScopedLevelDefinition(Context, Declaration) || IsTypeMacroCall(Context, *TypeMacro))
			{
				Validation.ValidateMacroAttributes(*TypeMacro, DefinitionMacro != EDefinitionMacro::None && DefinitionMacro != EDefinitionMacro::Module);
			}
			else if (TypeMacro->HasAttributes() || TypeMacro->Name()->HasAttributes())
			{
				// TODO: a macro of another name, as the value of a type alias: of a name that is a type or a function the legacy
				// compiler reports more than this, and of another built-in macro what its analysis does (AnalyzeMacroCall,
				// LSA:20396-20446)
				Validation.bPartNotHandled = true;
			}
		}

		// The attributes of the name and of the definition, each validated with the scope and the source its kind gives them
		const auto ValidateNameAndDefinition = [&](EAttributableScope AttributedExprType, EAttributeSource DefinitionSource)
		{
			if (Name != nullptr)
			{
				Validation.ValidateAttributes(*Name, Attributes.Attributes, Attributes.MovedAttributes, AttributedExprType, EAttributeSource::Name);
			}
			Validation.ValidateAttributes(*Node, Attributes.Attributes, Attributes.MovedAttributes, AttributedExprType, DefinitionSource);
		};

		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		const VerseInc::CExprMacroCall* ClassMacro = GetClassMacroCall(Context, Declaration, ClassKind);

		PRAGMA_DISABLE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
		switch (Kind)
		{
		case EDefinitionKind::Data:
		{
			// As AnalyzeNameAndDefAttributes of AnalyzeDataDefinition, of the access attributes and of the others
			// (LSA:22056, 22084)
			ValidateNameAndDefinition(EAttributableScope::Data, EAttributeSource::Definition);
			Validation.MakePart([&] { Validation.AnalyzeFinalAttribute(*Node, Validation.DropNoClassAttributes(Attributes), false); });

			// Those of `var` (LSA:22091-22124)
			for (const VerseInc::CExpressionBase* Element = DefinitionNode.Element().Get(); Element != nullptr;
				Element = static_cast<const VerseInc::CExprUnaryOp&>(*Element).Operand().Get())
			{
				if (Element->GetNodeType() == VerseInc::EAstNodeType::Definition_Var)
				{
					if (Element->_Attributes.Num() == 0)
					{
						break;
					}

					EAttributableScope AttributableScope = EAttributableScope::Module;
					if (Scope.Kind == EScopeKind::Class)
					{
						EClassDefinitionKind EnclosingKind = EClassDefinitionKind::Class;
						if (GetClassMacroCall(Context, *Scope.Type.Get(), EnclosingKind) == nullptr)
						{
							Validation.bPartNotHandled = true;
							break;
						}
						AttributableScope = EnclosingKind == EClassDefinitionKind::Interface ? EAttributableScope::Interface : EAttributableScope::Class;
					}
					else if (!IsModuleOrSnippet(Scope))
					{
						// ErrSemantic_VarAttributeMustBeInClassOrModule is of a definition in a body, which is not asked
						Validation.bPartNotHandled = true;
						break;
					}
					Validation.ValidateAttributes(*Element, Attributes.VarAttributes, {}, AttributableScope, EAttributeSource::Var);
					break;
				}
				if (Element->GetNodeType() != VerseInc::EAstNodeType::Definition_Live)
				{
					break;
				}
			}

			// An extension field is no Data
			check(Name != nullptr);
			Validation.MakePart([&] { Validation.ValidateDataAttributes(DefinitionNode, *Name, Validation.DropNoClassAttributes(Attributes)); });
			break;
		}

		case EDefinitionKind::Module:
			// As AnalyzeMacroCall_Module (LSA:5241-5251, 5275-5311)
			ValidateNameAndDefinition(EAttributableScope::Module, EAttributeSource::Definition);
			break;

		case EDefinitionKind::Class:
			if (IsScopedLevelDefinition(Context, Declaration))
			{
				// A `scoped` whose macro is not of one clause or has no module is an error, and the attributes of its name are
				// not analyzed (AnalyzeMacroCall_Scoped, LSA:8425-8434). Those on its macro were reported before.
				const VerseInc::CExprMacroCall& ScopedMacro = *GetTypeMacroCall(Declaration);
				if (!VerseInc::ValidateMacroForm(ScopedMacro, VerseInc::ESimpleMacroForm::m1) || ScopedMacro.Clauses()[0].Exprs().Num() == 0)
				{
					Validation.bPartNotHandled = true;
				}
				else if (Name != nullptr)
				{
					// As AnalyzeScopedAccessLevelDefinition, of those of its name alone (LSA:8380-8397)
					Validation.ValidateAttributes(*Name, Attributes.Attributes, {}, EAttributableScope::ScopedAccessLevel, EAttributeSource::Name);
				}
			}
			else if (ClassMacro != nullptr)
			{
				// As AnalyzeMacroCall_Class (LSA:5522-5625). Whether the class is an attribute class is asked where it has an
				// attribute alone.
				const bool bHasAttributes = (Name != nullptr && Name->_Attributes.Num() > 0) || Node->_Attributes.Num() > 0 || ClassMacro->Name()->_Attributes.Num() > 0;
				EAttributableScope ClassScope = EAttributableScope::Class;
				bool bHasClassScope = false;
				Validation.MakePart([&] { bHasClassScope = bHasAttributes && Validation.GetAttributableClassScope(Definition, ClassKind, ClassScope); });
				if (bHasClassScope)
				{
					ValidateNameAndDefinition(ClassScope, EAttributeSource::Definition);
					Validation.ValidateAttributes(*ClassMacro->Name(), Attributes.MacroAttributes, {}, ClassScope, GetClassEffectAttributeSource(ClassKind));
				}

				// TODO: ErrSemantic_ConflictingAttributeScope, of a class with `attribscope_name` and `attribscope_effect`
				// (LSA:5628-5637). The legacy compiler stops on a source that has one ("Expected valid whence", LSA:24181), so
				// there is nothing to compare it with.
				// TODO: the attributes of its super types (LSA:6283-6296)
			}
			else
			{
				Validation.bAllNotHandled = true;
			}
			break;

		case EDefinitionKind::Function:
			// As AnalyzeFunctionDefinition (LSA:10147-10159)
			// TODO: the effects, which are the attributes of the invocation (LSA:22996-23004), with the `varies` they have.
			// No query has their classes.
			ValidateNameAndDefinition(EAttributableScope::Function, EAttributeSource::Definition);
			if (DefinitionNode.Element())
			{
				Validation.MakePart([&] { Validation.AnalyzeFinalAttribute(*DefinitionNode.Element(), Validation.DropNoClassAttributes(Attributes), true); });
			}
			Validation.MakePart([&] { Validation.ValidateFunctionAttributes(DefinitionNode, Validation.DropNoClassAttributes(Attributes)); });

			if (ClassMacro != nullptr)
			{
				// As AnalyzeExpressionAstImpl of the body of the function of a parametric type (LSA:11568-11571)
				Validation.ValidateMacroAttributes(*ClassMacro, true);
			}
			if (ClassMacro != nullptr && ClassMacro->Name()->_Attributes.Num() > 0)
			{
				// The class of a parametric type has the attributes of its macro alone (LSA:5544-5590)
				EAttributableScope ClassScope = EAttributableScope::Class;
				bool bHasClassScope = false;
				Validation.MakePart([&] { bHasClassScope = Validation.GetAttributableClassScope(Definition, ClassKind, ClassScope); });
				if (bHasClassScope)
				{
					Validation.ValidateAttributes(*ClassMacro->Name(), Attributes.MacroAttributes, {}, ClassScope, GetClassEffectAttributeSource(ClassKind));
				}
			}
			break;

		case EDefinitionKind::Enumeration:
			if (const VerseInc::CExprMacroCall* EnumMacro = GetEnumMacroCall(Context, Declaration))
			{
				// As AnalyzeMacroCall_Enum (LSA:7009-7037)
				ValidateNameAndDefinition(EAttributableScope::Enum, EAttributeSource::Definition);
				Validation.ValidateAttributes(*EnumMacro->Name(), Attributes.MacroAttributes, {}, EAttributableScope::Enum, EAttributeSource::EnumEffect);
				Validation.MakePart([&] { Validation.ValidateEnumOpenness(*EnumMacro, Validation.DropNoClassAttributes(Attributes)); });
			}
			else
			{
				// An `enum` whose macro is not of one clause is an error, and the attributes of its name and of the definition
				// are not analyzed (LSA:6886-6889). Those on its macro were reported before.
				Validation.bPartNotHandled = true;
			}
			break;

		case EDefinitionKind::TypeAlias:
			// As AnalyzeTypeAlias (LSA:22718-22729)
			ValidateNameAndDefinition(EAttributableScope::TypeDefinition, EAttributeSource::Definition);
			break;

		case EDefinitionKind::ModuleAlias:
		{
			// An `import` that can fail or whose argument is no path is an error, and the attributes of its name and of the
			// definition are not analyzed (AnalyzeImport, LSA:22808-22821)
			check(DefinitionNode.Value() && DefinitionNode.Value()->GetNodeType() == VerseInc::EAstNodeType::Invoke_Invocation);
			const VerseInc::CExprInvocation& Import = static_cast<const VerseInc::CExprInvocation&>(*DefinitionNode.Value());
			if (Import.CanFail(nullptr) || !Import.GetArgument() || Import.GetArgument()->GetNodeType() != VerseInc::EAstNodeType::Literal_Path)
			{
				Validation.bPartNotHandled = true;
				break;
			}

			// As AnalyzeImport, which validates those of the definition as those of the name (LSA:22853-22864)
			ValidateNameAndDefinition(EAttributableScope::Module, EAttributeSource::Name);
			break;
		}

		default:
			Validation.bAllNotHandled = true;
			break;
		}
		PRAGMA_RESTORE_SWITCH_UNHANDLED_ENUM_CASE_WARNINGS
	}

	Result.bNotHandled = Validation.bAllNotHandled || Validation.bPartNotHandled;
	if (Validation.bAllNotHandled)
	{
		Validation.Glitches.Glitches.Reset();
	}
	else
	{
		Result.WithArguments = MoveTemp(Validation.WithArguments);
		Validation.Glitches.Glitches.Append(MoveTemp(Validation.ArgumentGlitches.Glitches));
	}
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}

void UsingAttributeGlitchesQuery(IQueryContext& Context, TOutputHandle<FDefinitionValidation> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Using)
{
	// TODO: a `using` in the body of a class, struct or interface, of which no query is asked: attributes on the macro's name
	// are an error (AnalyzeMacroCall, LSA:20455-20458), and then the `using` is, with its attributes not analyzed
	// (ErrSemantic_InvalidContextForUsing, LSA:7736-7740)
	const FDefinition& Declaration = *Using.Get();
	const FScope& Scope = *Declaration.Scope.Get();
	check(Declaration.Kind == EDeclarationKind::Using && IsModuleOrSnippet(Scope));
	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::MacroCall);

	FAttributeValidation Validation{Context, Project, *Context.Execute(BuiltInTableQuery).Get(), Using, Declaration, GetUploadedAtFNVersion(Scope)};
	Validation.ValidateUsingAttributes(static_cast<const VerseInc::CExprMacroCall&>(*Node));

	FDefinitionValidation Result;
	Result.bNotHandled = Validation.bPartNotHandled;
	Validation.Glitches.Glitches.Append(MoveTemp(Validation.ArgumentGlitches.Glitches));
	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Validation.Glitches));
}
