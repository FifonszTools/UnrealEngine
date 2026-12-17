// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/TypeFormerAnalysis.h"

#include "Compiler/AccessLevelQueries.h"
#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/FunctionSignatureQueries.h"
#include "Compiler/LookupQueries.h"
#include "Compiler/ParameterDefaultQueries.h"
#include "Compiler/ScopeQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeExpressionQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "Compiler/TypeScopeQueries.h"

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"
#include "Misc/ScopeExit.h"
#include "Templates/Function.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// Where the type formers that are values report and look names up, for what they share with a former in type position
static FTypeExpressionScope MakeTypeFormerScope(FExpressionAnalysis& Analysis)
{
	FTypeExpressionScope TypeScope;
	TypeScope.Scope = Analysis.Scope;
	TypeScope.Function = Analysis.FunctionState;
	TypeScope.Glitches = &Analysis.Glitches;
	return TypeScope;
}

bool MaybeFunctionTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);
	const TQueryHandle<FType> Type = Analysis.Tree.Nodes[Node].ResultType;

	// As CExprCodeBlock::GetResultType: the type of a block is that of its last expression
	int32 TypeNode = Node;
	while (Analysis.Tree.Nodes[TypeNode].GetNodeType() == VerseInc::EAstNodeType::Flow_CodeBlock && !Analysis.Tree.GetChildren(TypeNode).IsEmpty())
	{
		TypeNode = Analysis.Tree.GetChildren(TypeNode).Last();
	}
	const VerseInc::EAstNodeType NodeType = Analysis.Tree.Nodes[TypeNode].GetNodeType();
	if (NodeType == VerseInc::EAstNodeType::Error_ || NodeType == VerseInc::EAstNodeType::Placeholder_)
	{
		// The unknown type, of an error and of a placeholder
		OutTypes = FTypeTypes{ETypeTypesTag::Error, UnknownType, UnknownType};
		return true;
	}
	if (NodeType == VerseInc::EAstNodeType::Definition_Data && Type.IsNullOrEmpty())
	{
		// Data with no value domain has the type of its value (LSA:21979-21989): the unknown type of a value that is an error
		const FAnalyzedDataDefinition& DataDefinition = Analysis.Tree.GetDataDefinition(TypeNode);
		if (DataDefinition.ValueDomain == -1 && DataDefinition.Value != -1 && Analysis.Tree.Nodes[DataDefinition.Value].GetNodeType() == VerseInc::EAstNodeType::Error_)
		{
			OutTypes = FTypeTypes{ETypeTypesTag::Error, UnknownType, UnknownType};
			return true;
		}
	}
	if (Type.IsNullOrEmpty())
	{
		OutTypes = FTypeTypes{ETypeTypesTag::NotFunction, UnknownType, UnknownType};
		return true;
	}
	if (IsUnknownType(Analysis, Type))
	{
		// The type is the positive type of the expression, and may only have the unknown type in it: it is no negative type
		OutTypes = FTypeTypes{ETypeTypesTag::Error, UnknownType, UnknownType};
		return true;
	}
	return MaybeFunctionTypes(Analysis, Type, OutTypes);
}

bool MaybeFunctionTypes(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, FTypeTypes& OutTypes)
{
	IQueryContext& Context = Analysis.Context;
	const TQueryHandle<FType> UnknownType = Context.Execute(GlobalTypeQuery, ETypeKind::Unknown);

	// Check for an immediate type of types
	const TQueryHandle<FType> NormalTypeHandle = GetNormalType(Analysis, Type);
	const FType& NormalType = *NormalTypeHandle.Get();
	if (const FTypeType* TypeType = NormalType.As<FTypeType>())
	{
		// As AssertConstrain(Type, _Program->_typeType), which changes nothing but a flow type of the analysis
		if (MentionsSlotType(Type))
		{
			FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
			const TQueryHandle<FType> AnyTypeType =
				Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::None);
			if (Constrain(Relation, Type, AnyTypeType) != ESubtype::Yes)
			{
				// TODO: a relation that is not handled (TypeRelations.h)
				return false;
			}
		}
		OutTypes = FTypeTypes{ETypeTypesTag::Type, TypeType->NegativeType, TypeType->PositiveType, FEffectSet(), TypeType->Constraints};
		return true;
	}

	// Check for an immediate function type
	if (const FFunctionType* FunctionType = NormalType.As<FFunctionType>())
	{
		// For now, only `<computes><reads><dictates>` functions are supported in type position
		const FEffectSets& EffectSets = Context.Execute(BuiltInTableQuery).Get()->EffectSets;
		if (!FunctionType->bClosed || !(EffectSets.Computes | EffectSets.Reads | EffectSets.Dictates).HasAll(FunctionType->Effects))
		{
			OutTypes = FTypeTypes{ETypeTypesTag::NotFunction, UnknownType, UnknownType};
			return true;
		}
		OutTypes = FTypeTypes{ETypeTypesTag::Function, FunctionType->ParamsType, FunctionType->ReturnType, FunctionType->Effects};
		return true;
	}

	// Otherwise, the subtyping check, of a kind that has no subtype of `type`
	if (IsNoSubtypeOfTypeKind(NormalType.Kind))
	{
		OutTypes = FTypeTypes{ETypeTypesTag::NotFunction, UnknownType, UnknownType};
		return true;
	}

	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const TQueryHandle<FType> AnyTypeType =
		Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::None);
	switch (IsSubtype(Relation, Type, AnyTypeType))
	{
	case ESubtype::No:
		OutTypes = FTypeTypes{ETypeTypesTag::NotFunction, UnknownType, UnknownType};
		return true;
	case ESubtype::Yes:
		break;
	case ESubtype::NotHandled:
	default:
		// TODO: a relation that is not handled (TypeRelations.h)
		return false;
	}

	// A subtype of `type` that is no type of types, as `false`: the types are flow types, which Type constrains
	const TQueryHandle<FType> NegativeFlowType1 = CreateFlowType(Relation, ETypePolarity::Negative);
	const TQueryHandle<FType> PositiveFlowType1 = CreateFlowType(Relation, ETypePolarity::Positive);
	AddFlowEdges(Relation, NegativeFlowType1, PositiveFlowType1);
	const TQueryHandle<FType> NegativeFlowType2 = CreateFlowType(Relation, ETypePolarity::Negative);
	const TQueryHandle<FType> PositiveFlowType2 = CreateFlowType(Relation, ETypePolarity::Positive);
	AddFlowEdges(Relation, NegativeFlowType2, PositiveFlowType2);
	if (Constrain(Relation, Type, Context.Execute(TypeTypeQuery, PositiveFlowType1, NegativeFlowType2, Verse::ETypeConstraintFlags::None)) != ESubtype::Yes)
	{
		// TODO: a relation that is not handled (TypeRelations.h)
		return false;
	}
	OutTypes = FTypeTypes{ETypeTypesTag::Type, NegativeFlowType1, PositiveFlowType2};
	return true;
}

// As AppendExpectedTypeGlitch (LSA:23531-23537) of Node, a node of the tree. False if not handled.
static bool AppendExpectedTypeGlitch(FExpressionAnalysis& Analysis, int32 Node)
{
	const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, Node);
	uLang::CUTF8String ErrorDesc;
	if (GlitchNode == nullptr || !GetErrorDesc(Analysis.Tree, Node, ErrorDesc))
	{
		// TODO: a node with no node to report on, and the description of a class GetErrorDesc does not have
		return false;
	}
	ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_ExpectedType, uLang::CUTF8String("Expected a type, got %s instead.", ErrorDesc.AsCString()));
	return true;
}

bool GetTypeTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes)
{
	if (!MaybeFunctionTypes(Analysis, Node, OutTypes))
	{
		return false;
	}
	return OutTypes.Tag == ETypeTypesTag::Type || OutTypes.Tag == ETypeTypesTag::Error || AppendExpectedTypeGlitch(Analysis, Node);
}

bool GetFunctionTypes(FExpressionAnalysis& Analysis, int32 Node, FTypeTypes& OutTypes)
{
	if (!MaybeFunctionTypes(Analysis, Node, OutTypes))
	{
		return false;
	}
	return OutTypes.Tag != ETypeTypesTag::NotFunction || AppendExpectedTypeGlitch(Analysis, Node);
}

// As ValidateNonAttributeType (LSA:24382-24403) reports nothing of Type: it is no class below the built-in class
// `attribute`. False also where that is not known.
static bool IsNoAttributeType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	const FClassType* ClassType = GetNormalType(Analysis, Type).Get()->As<FClassType>();
	if (ClassType == nullptr)
	{
		return true;
	}

	// TODO: ErrSemantic_Unsupported, "Attributes cannot be used as data types.", of a built-in class, each of which is
	// `attribute` or below it, and of a class of the source that is. And a class whose super types are not known.
	const TQueryHandle<FDefinition>& Class = ClassType->Definition.Declaration;
	if (Class.Identity.IsZero())
	{
		return false;
	}
	const FInheritanceClosure& Closure = *Analysis.Context.Execute(InheritanceClosureQuery, Analysis.Project, Class).Get();
	return !Closure.bCyclic && !Closure.bNotHandled && IsAttributeType(Analysis.Context, Analysis.Project, Class) == ESpecifier::No;
}

static FTypeExpression MakeTypeExpression(const FTypeTypes& Types)
{
	FTypeExpression TypeExpression;
	TypeExpression.Kind = ETypeExpressionKind::IsType;
	TypeExpression.NegativeType = Types.NegativeType;
	TypeExpression.PositiveType = Types.PositiveType;
	return TypeExpression;
}

// As AnalyzeExpressionAst of Operand, an operand of a type former, with WithResultIsUsedAsType. False if not handled.
static bool AnalyzeTypeOperandExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Operand, const FExprCtx& ExprCtx, int32& OutNode)
{
	const FEffectSets& EffectSets = Analysis.Context.Execute(BuiltInTableQuery).Get()->EffectSets;
	return AnalyzeExpression(Analysis, Operand, ExprCtx.WithResultIsUsedAsType(EffectSets, Analysis.UploadedAtFNVersion), OutNode);
}

// What a type former does with an operand that is a type: analyzes it, OutNode, and takes what it denotes (GetTypeTypes),
// which is no attribute class (ValidateNonAttributeType). False if not handled.
static bool AnalyzeTypeOperand(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Operand, const FExprCtx& ExprCtx, int32& OutNode, FTypeExpression& OutTypes)
{
	FTypeTypes Types;
	if (!AnalyzeTypeOperandExpression(Analysis, Operand, ExprCtx, OutNode) || !GetTypeTypes(Analysis, OutNode, Types))
	{
		return false;
	}
	OutTypes = MakeTypeExpression(Types);
	return IsNoAttributeType(Analysis, Types.NegativeType) && IsNoAttributeType(Analysis, Types.PositiveType);
}

// The node of a type former: its type is the type of types of what it denotes (CExprTypeFormer::_TypeType)
static int32 AddTypeFormer(FExpressionAnalysis& Analysis, VerseInc::EAstNodeType Type, const VerseInc::CExpressionBase& Source, const FTypeExpression& Denoted, TConstArrayView<int32> Operands)
{
	const TQueryHandle<FType> TypeType = Analysis.Context.Execute(TypeTypeQuery, Denoted.NegativeType, Denoted.PositiveType, Verse::ETypeConstraintFlags::None);
	return Analysis.Tree.AddAnalyzedNode(Type, GetSourceId(Analysis, Source), IsMapped(Source), TypeType, Operands);
}

// As AnalyzeArrayTypeFormer (LSA:15163-15179). Source: the node the former has the mapping of.
static bool AnalyzeArrayTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& Source, const VerseInc::CExpressionBase& InnerType, const FExprCtx& ExprCtx, int32& OutNode)
{
	// Analyze the inner type expression
	int32 InnerNode = -1;
	FTypeExpression Element;
	if (!AnalyzeTypeOperand(Analysis, InnerType, ExprCtx, InnerNode, Element))
	{
		return false;
	}
	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_ArrayFormer, Source, MakeArrayTypeFormer(Analysis.Context, Element), MakeArrayView(&InnerNode, 1));
	return true;
}

bool AnalyzeArrayTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprArrayTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode)
{
	return AnalyzeArrayTypeFormer(Analysis, Former, *Former.GetInnerTypeAst(), ExprCtx, OutNode);
}

bool AnalyzeMapTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprMapTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeMapTypeFormer (LSA:15288-15325). Produce an error if there is not exactly one key type expression.
	const VerseInc::CExpressionBase* KeyType = GetMapKeyType(Former);
	if (KeyType == nullptr)
	{
		if (!IsMapped(Former))
		{
			// TODO: the legacy analyzer reports a node with no mapping on the nearest node around it that has one
			return false;
		}
		ReportGlitch(Analysis.Glitches, Former, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument, "Map type constructor expects exactly one key type argument");
		OutNode = AddError(Analysis, Former);
		return true;
	}

	// Analyze the key and value type expressions
	int32 OperandNodes[2] = {-1, -1};
	FTypeExpression Key;
	FTypeExpression Value;
	if (!AnalyzeTypeOperandExpression(Analysis, *KeyType, ExprCtx, OperandNodes[0]) || !AnalyzeTypeOperandExpression(Analysis, *Former.ValueTypeAst(), ExprCtx, OperandNodes[1]))
	{
		return false;
	}
	FTypeTypes KeyTypes;
	FTypeTypes ValueTypes;
	if (!GetTypeTypes(Analysis, OperandNodes[0], KeyTypes) || !GetTypeTypes(Analysis, OperandNodes[1], ValueTypes))
	{
		return false;
	}
	if (!IsNoAttributeType(Analysis, KeyTypes.NegativeType) || !IsNoAttributeType(Analysis, KeyTypes.PositiveType) || !IsNoAttributeType(Analysis, ValueTypes.NegativeType)
		|| !IsNoAttributeType(Analysis, ValueTypes.PositiveType))
	{
		return false;
	}

	// The glitch of the key is on the Vst node of the analyzed key
	const VerseInc::CExpressionBase* KeyGlitchNode = Analysis.Tree.Nodes[OperandNodes[0]].bMapped ? FindMappedNode(Analysis, OperandNodes[0]) : nullptr;
	if (KeyGlitchNode == nullptr || !ValidateMapKeyType(Analysis, KeyTypes.NegativeType, *KeyGlitchNode, false))
	{
		return false;
	}

	// Create the map type
	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_MapFormer, Former, MakeMapTypeFormer(Analysis.Context, MakeTypeExpression(KeyTypes), MakeTypeExpression(ValueTypes)),
		MakeArrayView(OperandNodes));
	return true;
}

bool AnalyzeOptionTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprOptionTypeFormer& Former, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeOptionTypeFormer (LSA:15121-15160). Analyze the inner type expression.
	int32 ValueNode = -1;
	FTypeTypes ValueTypes;
	if (!AnalyzeTypeOperandExpression(Analysis, *Former.GetInnerTypeAst(), ExprCtx, ValueNode) || !MaybeFunctionTypes(Analysis, ValueNode, ValueTypes))
	{
		return false;
	}

	if (ValueTypes.Tag != ETypeTypesTag::Type && ValueTypes.Tag != ETypeTypesTag::Error)
	{
		// Could have tried to specify a named parameter - which is also an error since `?` is not needed
		if (Analysis.Tree.Nodes[ValueNode].GetNodeType() == VerseInc::EAstNodeType::Identifier_Data)
		{
			const VerseInc::CExpressionBase* GlitchNode = FindMappedNode(Analysis, ValueNode);
			uLang::CUTF8String Name;
			if (GlitchNode == nullptr || !GetErrorDesc(Analysis.Tree, ValueNode, Name))
			{
				return false;
			}
			ReportGlitch(Analysis.Glitches, *GlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_NamedOrOptNonType,
				uLang::CUTF8String("Either `%s` should be a type or it is mistakenly a `?named` argument without a `:= Value`. Also note that parameters variables do not need to be named with a `?` in their function body.",
					Name.AsCString()));

			// The data takes the place of the former
			OutNode = ValueNode;
			return true;
		}

		if (!AppendExpectedTypeGlitch(Analysis, ValueNode))
		{
			return false;
		}
	}

	if (!IsNoAttributeType(Analysis, ValueTypes.NegativeType) || !IsNoAttributeType(Analysis, ValueTypes.PositiveType))
	{
		return false;
	}
	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_OptionFormer, Former, MakeOptionTypeFormer(Analysis.Context, MakeTypeExpression(ValueTypes)), MakeArrayView(&ValueNode, 1));
	return true;
}

bool AnalyzeArrow(FExpressionAnalysis& Analysis, const VerseInc::CExprArrow& Arrow, const FExprCtx& ExprCtx, int32& OutNode)
{
	// As AnalyzeArrow (LSA:15399-15430). Analyze the domain and range type expressions.
	int32 OperandNodes[2] = {-1, -1};
	if (!AnalyzeTypeOperandExpression(Analysis, *Arrow.Domain(), ExprCtx, OperandNodes[0]) || !AnalyzeTypeOperandExpression(Analysis, *Arrow.Range(), ExprCtx, OperandNodes[1]))
	{
		return false;
	}
	FTypeTypes DomainTypes;
	FTypeTypes RangeTypes;
	if (!GetTypeTypes(Analysis, OperandNodes[0], DomainTypes) || !GetTypeTypes(Analysis, OperandNodes[1], RangeTypes))
	{
		return false;
	}
	if (!IsNoAttributeType(Analysis, DomainTypes.NegativeType) || !IsNoAttributeType(Analysis, DomainTypes.PositiveType) || !IsNoAttributeType(Analysis, RangeTypes.NegativeType)
		|| !IsNoAttributeType(Analysis, RangeTypes.PositiveType))
	{
		return false;
	}

	// Create the function type
	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_Arrow, Arrow, MakeArrow(Analysis.Context, MakeTypeExpression(DomainTypes), MakeTypeExpression(RangeTypes)),
		MakeArrayView(OperandNodes));
	return true;
}

// As AnalyzeTupleType (LSA:15329-15396): the CExprTupleType has the mapping of the invocation
static bool AnalyzeTupleType(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The tuple type is made anyway, to give additional context
	ReportTypeFormerBrackets(MakeTypeFormerScope(Analysis), Invocation, ETypeFormerCall::Tuple);

	// Iterate through the elements
	TArray<int32> ElementNodes;
	TArray<FTypeExpression> Elements;
	for (const VerseInc::CExpressionBase* ElementType : GetTupleTypeElements(Invocation))
	{
		if (!AnalyzeTypeOperand(Analysis, *ElementType, ExprCtx, ElementNodes.AddDefaulted_GetRef(), Elements.AddDefaulted_GetRef()))
		{
			return false;
		}
	}

	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_TupleType, Invocation, MakeTupleType(Analysis.Context, Elements), ElementNodes);
	return true;
}

// As AnalyzeSubtype (LSA:15502-15583): the CExprSubtype has the mapping of the invocation
static bool AnalyzeSubtype(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, ETypeFormerCall TypeFormer, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The subtype is made anyway, to give additional context
	const FTypeExpressionScope TypeScope = MakeTypeFormerScope(Analysis);
	ReportTypeFormerBrackets(TypeScope, Invocation, TypeFormer);
	const Verse::ETypeConstraintFlags ConstraintFlags = GetSubtypeConstraints(TypeFormer);

	// Analyze the inner type expression
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	int32 InnerNode = -1;
	FTypeTypes InnerTypes;
	if (!AnalyzeTypeOperandExpression(Analysis, Argument, ExprCtx, InnerNode) || !GetTypeTypes(Analysis, InnerNode, InnerTypes))
	{
		return false;
	}

	// Check that the argument is a class
	if (InnerTypes.Tag == ETypeTypesTag::Type)
	{
		// TODO: ErrSemantic_IncompatibleArgument, "`subtype` expects its argument to be a class.", of a class below `attribute`
		if (!IsNoAttributeType(Analysis, InnerTypes.NegativeType))
		{
			return false;
		}
		if (ConstraintFlags != Verse::ETypeConstraintFlags::None)
		{
			// A type variable is what it is bounded by (StripTypeVariables)
			const TQueryHandle<FType> NormalInnerType = GetNormalType(Analysis, InnerTypes.NegativeType);
			const TQueryHandle<FType> StrippedType = NormalInnerType.Get()->Kind == ETypeKind::Variable ? StripTypeVariables(Analysis, NormalInnerType) : TQueryHandle<FType>();
			if (!IsMapped(Argument) || MentionsSlotType(InnerTypes.NegativeType) || (!StrippedType.IsNullOrEmpty() && MentionsSlotType(StrippedType)))
			{
				// TODO: an argument with no Vst node of its own, one that is a flow type of the analysis, and a type variable
				// that is bounded by such a flow type
				return false;
			}
			ReportSubtypeArgument(Analysis.Context, TypeScope, Argument, ConstraintFlags, InnerTypes.NegativeType, StrippedType);
		}
	}

	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_Subtype, Invocation, MakeSubtype(Analysis.Context, ConstraintFlags, MakeTypeExpression(InnerTypes)), MakeArrayView(&InnerNode, 1));
	return true;
}

// As AnalyzeGeneratorTypeFormer (LSA:15186-15226): the former has the mapping of the invocation
static bool AnalyzeGeneratorTypeFormer(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, const FExprCtx& ExprCtx, int32& OutNode)
{
	// The former is made anyway, to give additional context
	ReportTypeFormerBrackets(MakeTypeFormerScope(Analysis), Invocation, ETypeFormerCall::Generator);

	// Below the version that has generators, downgrade silently to plain `[]t`
	const VerseInc::CExpressionBase& Argument = *Invocation.GetArgument();
	if (!VerseLegacy::VerseFN::UploadedAtFNVersion::EnableGenerators(Analysis.UploadedAtFNVersion))
	{
		return AnalyzeArrayTypeFormer(Analysis, Invocation, Argument, ExprCtx, OutNode);
	}

	// Analyze the inner type expression
	int32 InnerNode = -1;
	FTypeExpression Element;
	if (!AnalyzeTypeOperand(Analysis, Argument, ExprCtx, InnerNode, Element))
	{
		return false;
	}
	OutNode = AddTypeFormer(Analysis, VerseInc::EAstNodeType::Invoke_GeneratorFormer, Invocation, MakeGeneratorTypeFormer(Analysis.Context, Element), MakeArrayView(&InnerNode, 1));
	return true;
}

ETypeFormerCall GetTypeFormerCall(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation)
{
	const VerseInc::CExpressionBase& Callee = *Invocation.GetCallee();
	const ETypeFormerCall TypeFormer = GetTypeFormerCall(Analysis.Context, Analysis.Project, MakeTypeFormerScope(Analysis), Callee);
	if (GetSubtypeConstraints(TypeFormer) != Verse::ETypeConstraintFlags::None
		&& !Analysis.Tree.FindVisibleLocals(Analysis.CurrentScope, static_cast<const VerseInc::CExprIdentifierUnresolved&>(Callee)._Symbol.GetText()).IsEmpty())
	{
		// A definition of the name in scope wins: a local, which the scope of the root does not have
		return ETypeFormerCall::None;
	}
	return TypeFormer;
}

bool AnalyzeTypeFormerCall(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, ETypeFormerCall TypeFormer, const FExprCtx& ExprCtx, int32& OutNode)
{
	switch (TypeFormer)
	{
	case ETypeFormerCall::Tuple:
		return AnalyzeTupleType(Analysis, Invocation, ExprCtx, OutNode);
	case ETypeFormerCall::Subtype:
	case ETypeFormerCall::CastableSubtype:
	case ETypeFormerCall::ConcreteSubtype:
	case ETypeFormerCall::CastableConcreteSubtype:
		return AnalyzeSubtype(Analysis, Invocation, TypeFormer, ExprCtx, OutNode);
	case ETypeFormerCall::Generator:
		return AnalyzeGeneratorTypeFormer(Analysis, Invocation, ExprCtx, OutNode);
	case ETypeFormerCall::None:
	case ETypeFormerCall::NotHandled:
	default:
		checkNoEntry();
		return false;
	}
}

// Whether a node under Node is an identifier with one of Names
static bool NamesAnyOf(const VerseInc::CAstNode& Node, const TArray<uLang::CUTF8String>& Names)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::Identifier_Unresolved)
	{
		const uLang::CUTF8StringView Name = static_cast<const VerseInc::CExprIdentifierUnresolved&>(Node)._Symbol.GetText();
		if (Names.ContainsByPredicate([&Name](const uLang::CUTF8String& Other) { return Other.ToStringView() == Name; }))
		{
			return true;
		}
	}

	bool bNames = false;
	Node.VisitChildrenLambda([&bNames, &Names](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bNames = bNames || NamesAnyOf(Child, Names);
	});
	return bNames;
}

// The type expressions of Param, a parameter of the function of `type{_(..):t}` or a tuple of them: OutTypes. False where
// a parameter is not `Name:t`, `?Name:t` or `:t`, each with or without a default.
static bool GetParamTypes(const VerseInc::CExpressionBase& Param, TArray<const VerseInc::CExpressionBase*>& OutTypes)
{
	if (Param.HasAttributes())
	{
		return false;
	}
	if (Param.GetNodeType() == VerseInc::EAstNodeType::Invoke_MakeTuple)
	{
		for (const uLang::TSRef<VerseInc::CExpressionBase>& SubExpr : static_cast<const VerseInc::CExprMakeTuple&>(Param).GetSubExprs())
		{
			if (!GetParamTypes(*SubExpr, OutTypes))
			{
				return false;
			}
		}
		return true;
	}
	if (Param.GetNodeType() != VerseInc::EAstNodeType::Definition)
	{
		return false;
	}

	const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(Param);
	const VerseInc::CExpressionBase* Element = Definition.Element().Get();
	if (Element != nullptr)
	{
		if (Element->GetNodeType() != VerseInc::EAstNodeType::Identifier_Unresolved || Element->HasAttributes())
		{
			return false;
		}
		const VerseInc::CExprIdentifierUnresolved& Identifier = static_cast<const VerseInc::CExprIdentifierUnresolved&>(*Element);
		if (Identifier.Context() || Identifier.Qualifier())
		{
			return false;
		}
	}
	if (!Definition.ValueDomain())
	{
		return false;
	}
	OutTypes.Add(Definition.ValueDomain().Get());
	return true;
}

// Whether Node is a literal of a number, a character or a string
static bool IsLiteral(const VerseInc::CExpressionBase& Node)
{
	const VerseInc::EAstNodeType Type = Node.GetNodeType();
	return Type == VerseInc::EAstNodeType::Literal_Number || Type == VerseInc::EAstNodeType::Literal_Char || Type == VerseInc::EAstNodeType::Literal_String;
}

// As the task of AnalyzeParam of the default of a parameter (LSA:9563-9597), of each parameter of the function of a
// `type{_(..):t}`, Definition, which has NumDefaults defaults at and under its parameters: the default is analyzed and
// takes the type of its parameter. False if not handled.
static bool AnalyzeFunctionTypeDefaults(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CExprDefinition& Definition, int32 NumDefaults,
	FGlitchList& OutGlitches)
{
	IQueryContext& Context = Analysis.Context;
	// The types of the parameters: what the signature reports and checks, the type expression has reported and checked
	FTypeExpressionScope SilentScope = TypeScope;
	SilentScope.Glitches = nullptr;
	SilentScope.UseChecks = nullptr;
	SilentScope.Values = nullptr;
	FFunctionSignature Signature;
	AnalyzeFunctionSignature(Context, Analysis.Project, SilentScope, Definition, TQueryHandle<FDefinition>(), Signature);
	if (Signature.Kind != EFunctionSignatureKind::HasSignature)
	{
		return false;
	}

	int32 NumAnalyzed = 0;
	for (const FFunctionParam& Param : Signature.Params)
	{
		const VerseInc::CExpressionBase* ParamNode = Param.Node.Member.IsNullOrEmpty() ? nullptr : Param.Node.Get();
		if (ParamNode == nullptr || ParamNode->GetNodeType() != VerseInc::EAstNodeType::Definition || !static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value())
		{
			continue;
		}
		const VerseInc::CExpressionBase& Default = *static_cast<const VerseInc::CExprDefinition&>(*ParamNode).Value();
		if (!Param.ImplicitParam.IsNullOrEmpty() || !IsLiteral(Default))
		{
			// TODO: a default that is no literal, which is analyzed with the parameter as the data its value is and with
			// the effects of the function the task finds itself in; and the default of an explicit type parameter
			return false;
		}

		// A literal reads nothing of where it is: it is analyzed on its own, with the effects a default has at least, and
		// is no node of the root's tree
		FAnalyzedExpression Tree;
		Tree.Member = Analysis.Owner.Member;
		FExpressionAnalysis DefaultAnalysis{Context, Analysis.Project, Analysis.Owner, Analysis.Scope, Analysis.UploadedAtFNVersion, {}, Tree, OutGlitches};
		const FExprCtx ExprCtx = MakeDefaultExprCtx(Context).WithResultIsUsed(Param.NegativeType);
		int32 ValueNode = -1;
		if (!AnalyzeExpression(DefaultAnalysis, Default, ExprCtx, ValueNode)
			|| !ApplyTypeToExpression(DefaultAnalysis, Param.NegativeType, Param.PositiveType, ValueNode, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				"This parameter expects to have a default of", "this default value", ValueNode))
		{
			return false;
		}
		++NumAnalyzed;
	}

	// TODO: the default of a parameter of a parameter, and of the function of a `type` in the type of a parameter
	return NumAnalyzed == NumDefaults;
}

bool AnalyzeTypeMacroDefaults(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CAstNode& Node, FGlitchList& OutGlitches)
{
	if (Node.GetNodeType() == VerseInc::EAstNodeType::MacroCall)
	{
		const VerseInc::CExpressionBase* Value = GetTypeMacroValue(Analysis.Context, static_cast<const VerseInc::CExprMacroCall&>(Node));
		if (Value != nullptr && Value->GetNodeType() == VerseInc::EAstNodeType::Definition
			&& IsFunctionTypeDefinition(Analysis.Context, TypeScope, static_cast<const VerseInc::CExprDefinition&>(*Value)))
		{
			// Each default at and under the function of the `type`
			const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Value);
			const int32 NumDefaults = CountParameterDefaults(Analysis.Context, *Definition.Element()) + CountParameterDefaults(Analysis.Context, *Definition.ValueDomain());
			return NumDefaults == 0 || AnalyzeFunctionTypeDefaults(Analysis, TypeScope, Definition, NumDefaults, OutGlitches);
		}
	}

	bool bHandled = true;
	Node.VisitChildrenLambda([&Analysis, &TypeScope, &OutGlitches, &bHandled](const VerseInc::SAstVisitor&, const VerseInc::CAstNode& Child)
	{
		bHandled = bHandled && AnalyzeTypeMacroDefaults(Analysis, TypeScope, Child, OutGlitches);
	});
	return bHandled;
}

bool AreTypeMacroUsesHandled(FExpressionAnalysis& Analysis, const FTypeExpressionScope& TypeScope, const VerseInc::CExprMacroCall& MacroCall,
	TFunctionRef<bool(const VerseInc::CAstNode&)> AreUsesHandled)
{
	IQueryContext& Context = Analysis.Context;
	const VerseInc::CExpressionBase* Value = GetTypeMacroValue(Context, MacroCall);
	if (Value == nullptr)
	{
		// TODO: a macro that is no `type{..}` of one expression: the archetype of a class, and every other macro (AnalyzeMacroCall)
		return false;
	}

	if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition && IsFunctionTypeDefinition(Context, TypeScope, static_cast<const VerseInc::CExprDefinition&>(*Value)))
	{
		// As AnalyzeFunctionDefinition of the function of the `type`: its parameters are of a scope of its own
		const VerseInc::CExprDefinition& Definition = static_cast<const VerseInc::CExprDefinition&>(*Value);
		const VerseInc::CExprInvocation& Invocation = static_cast<const VerseInc::CExprInvocation&>(*Definition.Element());
		TArray<const VerseInc::CExpressionBase*> Types;
		if (!GetParamTypes(*Invocation.GetArgument(), Types))
		{
			// TODO: a parameter with a qualifier or that is a `where`, and attributes on one. The defaults are
			// AnalyzeTypeMacroDefaults's.
			return false;
		}
		Types.Add(Definition.ValueDomain().Get());

		TArray<uLang::CUTF8String> ParamNames;
		AddParamNames(*Invocation.GetArgument(), ParamNames);
		for (const VerseInc::CExpressionBase* Type : Types)
		{
			// TODO: a type that names a parameter of the function, which the scope the type expression is analyzed in does not have
			if (NamesAnyOf(*Type, ParamNames) || !AreUsesHandled(*Type))
			{
				return false;
			}
		}
		return true;
	}

	if (Value->GetNodeType() == VerseInc::EAstNodeType::Definition_Where)
	{
		// As AnalyzeWhere: the operands of the comparisons are numbers, `Inf` and the definition
		const VerseInc::CExprDefinition* Definition = GetWhereDefinition(Context, Analysis.Project, TypeScope, static_cast<const VerseInc::CExprWhere&>(*Value));
		return Definition != nullptr && AreUsesHandled(*Definition->ValueDomain());
	}

	// TODO: every other expression, ErrSemantic_Unsupported and an error (AnalyzeMacroCall_Type, LSA:8157-8231)
	return false;
}

bool AnalyzeValueDomainExpression(FExpressionAnalysis& Analysis, const VerseInc::CExpressionBase& ValueDomain, const TQueryHandle<FDefinition>& Definition, const FExprCtx& ExprCtx,
	FTypeTypes& OutTypes, int32& OutNode)
{
	Analysis.DataMembers.Push(Definition);
	ON_SCOPE_EXIT { Analysis.DataMembers.Pop(); };

	if (!AnalyzeTypeOperandExpression(Analysis, ValueDomain, ExprCtx, OutNode) || !GetFunctionTypes(Analysis, OutNode, OutTypes))
	{
		return false;
	}

	// As ValidateNonAttributeType of the positive type
	return IsNoAttributeType(Analysis, OutTypes.PositiveType);
}

bool ListNamedDefinitions(const FAnalyzedExpression& Tree, int32 Node, TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>>& OutDefinitions)
{
	const VerseInc::EAstNodeType Type = Tree.Nodes[Node].GetNodeType();
	if (Type == VerseInc::EAstNodeType::Identifier_OverloadedFunction)
	{
		// TODO: each function of the overloads, and what the type among them names
		return false;
	}
	if (Type == VerseInc::EAstNodeType::Identifier_Class || Type == VerseInc::EAstNodeType::Identifier_Module || Type == VerseInc::EAstNodeType::Identifier_ModuleAlias
		|| Type == VerseInc::EAstNodeType::Identifier_Enum || Type == VerseInc::EAstNodeType::Identifier_Data || Type == VerseInc::EAstNodeType::Identifier_TypeAlias
		|| Type == VerseInc::EAstNodeType::Identifier_Function)
	{
		const TQueryHandle<FDefinition>& Named = Tree.GetIdentifier(Node).Definition;
		if (Named.IsNullOrEmpty() || (Type == VerseInc::EAstNodeType::Identifier_Class && Named.Get()->Kind == EDeclarationKind::Function))
		{
			// TODO: the class of a parametric type, which is as accessible as its function (LSA:1293-1299)
			return false;
		}
		OutDefinitions.AddUnique(Named);
	}
	for (const int32 Child : Tree.GetChildren(Node))
	{
		if (!ListNamedDefinitions(Tree, Child, OutDefinitions))
		{
			return false;
		}
	}
	return true;
}

bool RequireAccessibleValueDomain(FExpressionAnalysis& Analysis, const VerseInc::CExprDefinition& DefinitionNode, const TQueryHandle<FDefinition>& Definition, int32 ValueDomainNode)
{
	IQueryContext& Context = Analysis.Context;
	const FAnalyzedExpression& Tree = Analysis.Tree;
	const TQueryHandle<FType>& DomainType = Tree.Nodes[ValueDomainNode].ResultType;
	if (DomainType.IsNullOrEmpty() || GetNormalType(Analysis, DomainType).Get()->As<FFunctionType>() == nullptr)
	{
		return true;
	}

	TArray<TQueryHandle<FDefinition>, TInlineAllocator<4>> Dependencies;
	if (!ListNamedDefinitions(Tree, ValueDomainNode, Dependencies))
	{
		return false;
	}

	// The definition the local is in: the function, of a local of a body
	const FDefinition& Declaration = *Definition.Get();
	const TQueryHandle<FDefinition> Enclosing = GetEnclosingDefinition(Context, Analysis.Project, Declaration);
	if (Enclosing.Identity.IsZero() || Enclosing.Get()->Kind != EDeclarationKind::Function
		|| (Analysis.CurrentScope == -1 && !static_cast<const VerseInc::CExprDefinition&>(*Enclosing.Get()->Node.Get()).ValueDomain()))
	{
		// TODO: a local that is in no function, and one of the scope of a function that may be a parametric type, where the
		// versions the two are available from are compared (ShouldDetectAvailableMismatch, LSA:1405-1427)
		return false;
	}

	// As GetAccessibilityScope of the local: its level is the default of its scope, `internal`, which constrains to the
	// module it is in, and then the level of each definition around it
	FDefinitionAccessLevel Internal;
	Internal.Kind = EDefinitionAccessLevelKind::HasLevel;
	Internal.Level = EAccessLevel::Internal;
	FAccessibilityScope Accessibility;
	if (!GetAccessibilityScope(Context, Analysis.Project, Enclosing, Internal, GetLogicalScope(Declaration.Scope), Accessibility))
	{
		return false;
	}

	for (const TQueryHandle<FDefinition>& Dependency : Dependencies)
	{
		const FDefinition& Named = *Dependency.Get();
		if (IsFunctionMember(Named))
		{
			// A parameter depends on what its default value names (LSA:1308-1326)
			const VerseInc::CExpressionBase& ParameterNode = *Named.Node.Get();
			if (ParameterNode.GetNodeType() != VerseInc::EAstNodeType::Definition || static_cast<const VerseInc::CExprDefinition&>(ParameterNode).Value())
			{
				// TODO: what the default value of a parameter names
				return false;
			}
			continue;
		}
		if (IsLocal(Named))
		{
			const int32 Local = Tree.FindLocal(Dependency);
			if (Local == -1 || Tree.Locals[Local].Scope == -1)
			{
				// TODO: a local of the scope of the function, which depends on what its value names (LSA:1308-1326)
				return false;
			}

			// A local of a control scope is accessible from where this one is
			continue;
		}

		FAccessibilityScope DependencyAccessibility;
		if (!GetAccessibilityScope(Context, Analysis.Project, Dependency, DependencyAccessibility))
		{
			return false;
		}
		switch (IsSubsetOf(Context, Analysis.Project, Accessibility, DependencyAccessibility, Analysis.UploadedAtFNVersion))
		{
		case EAccessible::NotHandled:
			// TODO: a relation of two types that is not handled (TypeRelations.h)
			return false;

		case EAccessible::No:
		{
			uLang::CUTF8String DependeeText;
			uLang::CUTF8String DependencyText;
			if (!DescribeAccessibilityScope(Context, Accessibility, DependeeText) || !DescribeAccessibilityScope(Context, DependencyAccessibility, DependencyText))
			{
				return false;
			}
			ReportGlitch(Analysis.Glitches, DefinitionNode, VerseLegacy::EDiagnostic::ErrSemantic_Inaccessible,
				uLang::CUTF8String("Definition %s is accessible %s, but depends on %s, which is only accessible %s. "
								   "The definition should be no more accessible than its dependencies.",
					GetQualifiedName(Declaration).AsCString(), DependeeText.AsCString(), GetQualifiedName(Named).AsCString(), DependencyText.AsCString()));
			break;
		}

		case EAccessible::Yes:
			// A local is in no digest, and the versions of a definition in a body are not compared (LSA:1346-1373)
			break;

		default:
			checkNoEntry();
			break;
		}
	}
	return true;
}
