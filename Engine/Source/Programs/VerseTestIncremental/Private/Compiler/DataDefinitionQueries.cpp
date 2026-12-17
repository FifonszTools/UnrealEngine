// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DataDefinitionQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/DataAccessorQueries.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/ProjectQueries.h"
#include "Compiler/ReactiveAnalysis.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// 1 - initial version
// 2 - a `var` has pointer types
// 3 - the negative type of an externally writable map has `false` for its value type
// 4 - the value domain is analyzed in the scope the definition is written in
// 5 - a data member of a class, struct or interface is not handled
// 6 - a data member of a class, struct or interface has the type of its value domain, a `var` pointer types
// 7 - a value domain that is analyzed and is no type is reported: the glitch is the metadata of the output
// 8 - a definition whose value domain is no type has the unknown type; a data member of a class with no value domain is
//     reported and has the unknown type
// 9 - reports an extension field, `live` in a class and in a module, a `var` and a `live` with no value domain, whose
//     pointer types are of `any` and `false`, and a `var` of a parametric interface. `live` has pointer types, and so
//     has a `var` of a module.
// 10 - a function in type position as the value domain: the types are those of its parameters and of what it returns, and
//      the output has its effects
// 11 - a function with `reads` as the value domain of data that is no `var` is reported; the data is live, with pointer types
// 12 - a function as the value domain of a `var` or `live` with no attributes, in no class with attributes
// 13 - a function as the value domain of any `var` or `live`
static constexpr uint32 GDataDefinitionTypeQueryVersion = 13;

struct FDataDefinitionWords
{
	static constexpr bool bUsesPackedSerializer = true;

	// Name of the class of `<expose_to_web_data_sync_service_writes>` (CSemanticProgram::_expose_to_web_data_sync_service_writes)
	FOffsetString ExternallyWritableClass;
};
NESS_REFLECT_STRUCT(, FDataDefinitionWords, void, ExternallyWritableClass);

static FDataDefinitionWords MakeDataDefinitionWords()
{
	FDataDefinitionWords Words;
	Words.ExternallyWritableClass = "expose_to_web_data_sync_service_writes";
	return Words;
}

// 1 - initial version
// 2 - reports the glitches of a number literal and of a definition with no value, in a glitch list that is the output's metadata.
//     A value it reports an error of has the kind Error.
// 3 - the number literal of a `var`
// 4 - takes the project. Outputs the analyzed tree: the number with the definition's type applied to it, of a `var` in the
//     pointer made of that. Reports a value whose type the definition's does not take. An error in the value is a node of
//     the tree, and the kind Error is of a definition with no value. Not handled in an external package and of a
//     definition whose type is a class.
// 5 - the value of a definition whose type is a class, but a macro call. Not handled where the value domain is no type,
//     and of a data member with no value, which it reported.
// 6 - in an external package the value is `external{}`, which no type is applied to, and any other value is reported. Not
//     handled of a definition whose name has a call as a specifier.
// 7 - the value is analyzed in the nested control scope of a default initializer
// 8 - not handled of a `var` of a module. A macro call is analyzed as the value of a definition whose type is a class that
//     is no leaderboard.
// 9 - passes the definition as the data member being initialized
// 10 - the value is analyzed with the allowed effects of a default initializer of its scope, and with the class of a member
// 11 - the value is analyzed as that of any data definition (AnalyzeDataDefinitionValue), in a control scope of the tree
// 12 - the value of a definition whose value domain is no type is analyzed: its type is the unknown type. So is the value
//      of a data member of a class with no value domain.
// 13 - an extension field has no value, and reports none that is missing. The value of a `var` of a module is analyzed.
// 14 - no type of the tree names a flow type of the analysis: each is the type with the child of the flow type
// 15 - the value of a `live` definition is analyzed, in the pointer made of it
// 16 - the value of a definition whose name has a call as a specifier; one with accessors takes `external{}`
// 17 - the effects of a function that is the value domain are held against those the value may have
// 18 - the value of data that is live by its value domain is analyzed as that of a live definition, in the pointer made
//      of it
static constexpr uint32 GDataDefinitionValueQueryVersion = 18;

static void RegisterDataDefinitionQueries(IQuerySession& Session)
{
	FQueryRegistration& Type = Session.RegisterQuery(&DataDefinitionTypeQuery, "DataDefinitionTypeQuery")
		.AddVersion(GDataDefinitionTypeQueryVersion)
		.AddData(MakeDataDefinitionWords());
	AddTypeDeclarationWords(Type);

	AddExpressionAnalysis(Session.RegisterQuery(&DataDefinitionValueQuery, "DataDefinitionValueQuery")
		.AddVersion(GDataDefinitionValueQueryVersion));
}
static const FQueryRegistrar GDataDefinitionQueriesRegistrar(&RegisterDataDefinitionQueries);

// As AnalyzeDataDefinition of the legacy compiler up to its AnalyzeType task (LSA:21641-21890), of a definition that is no local
void DataDefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Data);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get();

	FDataDefinitionType Result;
	FGlitchList Glitches;
	if (GetDataMemberName(Declaration) == nullptr)
	{
		// Don't allow extension data members: `(Lhs).Name:t` is an error and no data member (LSA:21645-21653)
		ReportGlitch(Glitches, *GetDefinedName(DefinitionNode), VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Data member extension fields are not yet implemented.");
		FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
		return;
	}

	const EScopeKind ScopeKind = Declaration.Scope.Get()->Kind;
	const bool bModule = GetLogicalScope(Declaration.Scope).Get()->Kind == EScopeKind::ModulePart;
	if (Declaration.bLive)
	{
		// As LSA:21666-21681
		if (!IsReactiveProgrammingEnabled(Context))
		{
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_UnknownIdentifier, "Unknown identifier `live`.");
		}
		if (ScopeKind == EScopeKind::Class)
		{
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "`live` is not supported on `class` definitions.");
		}
		if (bModule)
		{
			// As LSA:21749-21758
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Module-scoped `live` is not yet implemented.");
		}
	}

	if (Declaration.bVar && ScopeKind == EScopeKind::Class)
	{
		// As LSA:21732-21745: a `var` of an interface that is the class of a parametric type. `allocates` required of the
		// context (LSA:21730-21731) is DataDefinitionValidationQuery's.
		const FScope& Scope = *Declaration.Scope.Get();
		EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
		if (GetClassMacroCall(Context, *Scope.Type.Get(), ClassKind) != nullptr && ClassKind == EClassDefinitionKind::Interface && Scope.Parent.Get()->Kind == EScopeKind::Function
			&& VerseLegacy::VerseFN::UploadedAtFNVersion::DisallowMutableFieldsInParameterInterfaces(GetUploadedAtFNVersion(Scope)))
		{
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_Unimplemented, "Mutable members in parametric interfaces are not yet implemented.");
		}
	}

	// A data member of a class, struct or interface is analyzed as one of a module, its value domain from the class's scope
	// (AnalyzeMemberDefinitions, LSA:4778-4789). The test of an interface's field with `<override>` (LSA:21686-21695) reads
	// the attributes before the definition has them, and never holds.
	const bool bPointer = Declaration.bVar || Declaration.bLive;
	if (ValueDomain == nullptr)
	{
		// Not reached for a module's declaration, which is a type alias with no value domain. A local's type is its value's.
		// TODO: `var M := 0` and `live M := 0` of a module, a type alias no query analyzes (GetDefinitionKind): the legacy
		// compiler reports ErrSemantic_ExpectedType of the value (AnalyzeTypeAlias)
		if (bPointer)
		{
			// The pointer of a `var` with no type takes any value and gives none (LSA:21865-21874)
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_MutableMissingType);
			const TQueryHandle<FType> FalseType = Context.Execute(GlobalTypeQuery, ETypeKind::False);
			const TQueryHandle<FType> AnyType = Context.Execute(GlobalTypeQuery, ETypeKind::Any);
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = Context.Execute(PointerTypeQuery, FalseType, AnyType);
			Result.PositiveType = Context.Execute(PointerTypeQuery, AnyType, FalseType);
		}
		else if (ScopeKind == EScopeKind::Class)
		{
			// As LSA:21875-21889, of a data member of a class, `X := v`: only a local takes the type of its value
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedType,
				uLang::CUTF8String("Data definition %s at class scope must specify a value domain.", Declaration.Name.AsCString()));
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
			Result.PositiveType = Result.NegativeType;
		}
	}
	else
	{
		Result.ValueDomain = Context.Execute(TypeExpressionQuery, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, *ValueDomain));
		const FTypeExpression& TypeExpression = *Result.ValueDomain.Get();

		// As GetFunctionTypes (LSA:21789): what is no type is reported, and the types are the unknown type. Of a function
		// they are the type of its parameters and what it returns.
		const bool bFunction = TypeExpression.Kind == ETypeExpressionKind::IsFunction;
		bool bIsType = TypeExpression.Kind == ETypeExpressionKind::IsType || bFunction;
		TQueryHandle<FType> NegativeType = TypeExpression.NegativeType;
		TQueryHandle<FType> PositiveType = TypeExpression.PositiveType;
		if (TypeExpression.Kind == ETypeExpressionKind::NotType)
		{
			ReportExpectedType(Glitches, *ValueDomain, TypeExpression);
			bIsType = true;
			NegativeType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
			PositiveType = NegativeType;
		}

		// As IsExternallyWritable(GetPersistenceExternalAccess(..)), which is of the definition's own attributes: nothing can be
		// put in the values of such a map. Before the pointer types of a `var` are made (LSA:21552).
		if (bIsType)
		{
			bool bExternallyWritable = false;
			for (const VerseInc::SAttribute& Attribute : DefinitionNode._Attributes)
			{
				bExternallyWritable |= IsAttributeHack(Attribute, Context.GetQueryData<FDataDefinitionWords>()->ExternallyWritableClass);
			}
			const FMapType* NegativeMapType = GetNormalType(NegativeType).Get()->As<FMapType>();
			if (bExternallyWritable && NegativeMapType != nullptr)
			{
				// TODO: the glitch of AssertConstrain if the key type is not constrained by `false`
				NegativeType = Context.Execute(MapTypeQuery, NegativeMapType->KeyType, Context.Execute(GlobalTypeQuery, ETypeKind::False), NegativeMapType->bWeak);
			}
		}

		// An attribute class is not a type of data, ErrSemantic_Unsupported (ValidateNonAttributeType, LSA:21802):
		// DataDefinitionValidationQuery's.
		// TODO: a built-in class as a type (the type identifier of TypeExpressionQueries.cpp)
		if (!bIsType)
		{
			// TODO: not handled
		}
		else if (bPointer || TypeExpression.Effects[EVerseEffect::Reads])
		{
			// What a function in type position reports of data that is native or has accessors (LSA:21814-21830) is
			// DataDefinitionValidationQuery's
			if (!bPointer)
			{
				// A function with `reads` makes the data live (CDataDefinition::IsLive): of data that is no `var` and has
				// no `live` on its left side (LSA:21803-21810)
				ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported, "Functions with `reads` effect may only be used in type position on mutable data.");
			}
			if (bFunction)
			{
				Result.ValueDomainEffects = TypeExpression.Effects;
			}

			// TODO: the reference type of the element (GetOrCreateReferenceType)
			// The weak map a `var` of a module must be (LSA:21717-21725) is DataDefinitionValidationQuery's
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = Context.Execute(PointerTypeQuery, PositiveType, NegativeType);
			Result.PositiveType = Context.Execute(PointerTypeQuery, NegativeType, PositiveType);
		}
		else
		{
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = NegativeType;
			Result.PositiveType = PositiveType;
			Result.ValueDomainEffects = TypeExpression.Effects;
		}
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}

// The value of Definition, whose node DefinitionNode has one, into Tree. False if not handled: Tree and Glitches are then
// no answer.
static bool AnalyzeValue(IQueryContext& Context, const TQueryHandle<FDesugaredProject>& Project, const TQueryHandle<FDefinition>& Definition, const VerseInc::CExprDefinition& DefinitionNode,
	FAnalyzedExpression& Tree, FGlitchList& Glitches)
{
	const FDefinition& Declaration = *Definition.Get();
	const FScope& Scope = *Declaration.Scope.Get();
	const FDataDefinitionType& Type = *Context.Execute(DataDefinitionTypeQuery, Project, Definition).Get();
	if (Type.Kind != EDataDefinitionTypeKind::HasType)
	{
		// TODO: a definition with no value domain has the type of its value (LSA:21979-21989), and one whose type is an error
		// has the unknown type, which takes the value's type as a suggestion
		return false;
	}
	if (!Type.ValueDomain.IsNullOrEmpty() && Type.ValueDomain.Get()->Kind == ETypeExpressionKind::NotHandled)
	{
		// The effects of the value domain are not known
		return false;
	}
	const VerseInc::CExprIdentifierUnresolved* Name = GetDataMemberName(Declaration);
	check(Name != nullptr);
	// A definition with accessors takes `external{}` in any package (LSA:21918-21923)
	const EDataAccessorsKind Accessors = GetDataAccessorsKind(Context, Project, Definition);
	if (Accessors == EDataAccessorsKind::NotHandled)
	{
		return false;
	}

	// The types of the value: of a `var` and of a `live` what its pointer holds
	TQueryHandle<FType> NegativeValueType = Type.NegativeType;
	TQueryHandle<FType> PositiveValueType = Type.PositiveType;
	const TQueryHandle<FType> PointerType = GetNormalType(Type.PositiveType);
	const bool bPointer = Declaration.bVar || IsLive(Declaration, Type);
	if (bPointer)
	{
		const FPointerType* Pointer = PointerType.Get()->As<FPointerType>();
		check(Pointer != nullptr);
		NegativeValueType = Pointer->NegativeValueType;
		PositiveValueType = Pointer->PositiveValueType;
	}

	// The definition is the data member the root is the value of (LSA:21902)
	Tree.Member = Declaration.Node.Member;
	FExpressionAnalysis Analysis{Context, Project, Declaration.Node, Declaration.Scope, GetUploadedAtFNVersion(Scope), {Definition}, Tree, Glitches};

	// The context the definition is analyzed in, as a member of its scope
	FExprCtx ExprCtx;
	if (!GetMemberContext(Context, Project, Declaration.Scope, ExprCtx, Analysis.Self))
	{
		return false;
	}

	ExprCtx.bAllowExternalMacroCallInNonExternalRole = Accessors == EDataAccessorsKind::Valid;

	CollectLocals(Analysis, DefinitionNode);
	int32 ValueNode = -1;
	if (!AnalyzeDataDefinitionValue(Analysis, DefinitionNode, *DefinitionNode.Value(), NegativeValueType, PositiveValueType, bPointer ? PointerType : TQueryHandle<FType>(), IsLive(Declaration, Type),
			Type.ValueDomainEffects, ExprCtx, ValueNode)
		|| !CheckLocals(Analysis))
	{
		return false;
	}

	Tree.Root = ValueNode;
	return ReplaceFlowTypes(Analysis);
}

// As the AnalyzeValueExpression task of AnalyzeDataDefinition of the legacy compiler (LSA:21894-22016)
void DataDefinitionValueQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionValue> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Data);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExpressionBase* Value = DefinitionNode.Value().Get();

	FDataDefinitionValue Result;
	FGlitchList Glitches;
	if (GetDataMemberName(Declaration) == nullptr)
	{
		// An extension field is no data member, and nothing of it is analyzed (LSA:21645-21653)
	}
	else if (Value == nullptr)
	{
		if (IsModuleOrSnippet(*Declaration.Scope.Get()))
		{
			ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_MissingValueInitializer,
				"Data definitions at this scope must be initialized with a value.");
			Result.Kind = EDataDefinitionValueKind::Error;
		}

		// TODO: a data member needs no value, but ErrSemantic_MissingFinalFieldInitializer for one that is final (LSA:22025-22040)
	}
	else if (AnalyzeValue(Context, Project, Definition, DefinitionNode, Result.Value, Glitches))
	{
		Result.Kind = EDataDefinitionValueKind::Analyzed;
	}
	else
	{
		DiscardRoot(Result.Value, Glitches);
	}

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
