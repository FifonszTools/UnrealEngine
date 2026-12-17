// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/CastAnalysis.h"

#include "Compiler/AnalyzedExpression.h"
#include "Compiler/Ast/Expression.h"
#include "Compiler/BuiltInQueries.h"
#include "Compiler/DeclarationQueries.h"
#include "Compiler/DefinitionTypeQueries.h"
#include "Compiler/EffectSet.h"
#include "Compiler/ExpressionAnalysis.h"
#include "Compiler/GlitchQueries.h"
#include "Compiler/SpecifierQueries.h"
#include "Compiler/TypeDeclarationQueries.h"
#include "Compiler/TypeQueries.h"
#include "Compiler/TypeRelations.h"
#include "QueryEngine/QueryContext.h"
#include "QueryEngine/QueryHandle.h"

#include "HAL/Platform.h"
#include "Misc/AssertionMacros.h"

#include "uLang/Common/Text/UTF8String.h"

#include "Compiler/Legacy/Diagnostics/Glitch.h"
#include "Compiler/Legacy/SourceProject/UploadedAtFNVersion.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As Class.IsStruct() || SemanticTypeUtils::IsAttributeType(&Class) (LSA:15965, 15986), of a class that is a normal type
static ESpecifier IsStructOrAttributeType(FExpressionAnalysis& Analysis, const FClassType& Class)
{
	const TQueryHandle<FDefinition>& Definition = Class.Definition.Declaration;
	if (Definition.Identity.IsZero())
	{
		// A built-in class: each is `attribute` or has it as its super class (FBuiltInDefinition::Super)
		return ESpecifier::Yes;
	}
	EClassDefinitionKind ClassKind = EClassDefinitionKind::Class;
	if (GetClassMacroCall(Analysis.Context, *Definition.Get(), ClassKind) == nullptr)
	{
		// TODO: a class that is written as no class definition
		return ESpecifier::NotHandled;
	}
	if (ClassKind == EClassDefinitionKind::Struct)
	{
		return ESpecifier::Yes;
	}
	return IsAttributeType(Analysis.Context, Analysis.Project, Definition);
}

// The node a glitch of Node, a node of the tree, is on (AppendGlitch, LSA:24165-24183). Null where the legacy analyzer
// reports at no location: a node with no mapping, or mapped to a Vst node no desugared node has.
static const VerseInc::CExpressionBase* GetGlitchNode(const FExpressionAnalysis& Analysis, int32 Node)
{
	const FAnalyzedExpression& Tree = Analysis.Tree;
	return Tree.Nodes[Node].bMapped && Tree.FindVstNode(Node) == nullptr ? Tree.GetSource(Node) : nullptr;
}

// The code of Type as a message prints it (CTypeBase::AsCode). False if not handled.
static bool GetTypeCode(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type, uLang::CUTF8String& OutCode)
{
	const TQueryHandle<FType> PrintedType = GetPrintedType(Analysis, Type);
	if (PrintedType.IsNullOrEmpty())
	{
		// TODO: the code of a type that is not handled (IsCodeNotHandled), as the type of a class that is a value
		return false;
	}
	OutCode = AsCode(Analysis.Context, *PrintedType.Get());
	return true;
}

bool AssertConstrainToTypeType(FExpressionAnalysis& Analysis, const TQueryHandle<FType>& Type)
{
	if (!MentionsSlotType(Type))
	{
		return true;
	}
	IQueryContext& Context = Analysis.Context;
	FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
	const TQueryHandle<FType> AnyTypeType =
		Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::None);

	// TODO: a relation that is not handled (TypeRelations.h)
	return Constrain(Relation, Type, AnyTypeType) == ESubtype::Yes;
}

bool AnalyzeInvokeType(FExpressionAnalysis& Analysis, const VerseInc::CExprInvocation& Invocation, int32 CalleeNode, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType,
	const FExprCtx& ExprCtx, int32& OutNode)
{
	IQueryContext& Context = Analysis.Context;
	FAnalyzedExpression& Tree = Analysis.Tree;

	// A callee that is a `var` is read (DecayReference, LSA:16606-16609)
	CalleeNode = DecayReference(Analysis, CalleeNode);
	const TQueryHandle<FType> CalleeType = Tree.Nodes[CalleeNode].ResultType;

	// Analyze the argument subexpressions
	int32 ArgumentNode = -1;
	if (!AnalyzeExpression(Analysis, *Invocation.GetArgument(), ExprCtx.WithResultIsUsed(TQueryHandle<FType>()), ArgumentNode))
	{
		return false;
	}

	// An error has the unknown type
	const TQueryHandle<FType> ArgumentType =
		Tree.Nodes[ArgumentNode].ResultType.IsNullOrEmpty() ? TQueryHandle<FType>(Context.Execute(GlobalTypeQuery, ETypeKind::Unknown)) : Tree.Nodes[ArgumentNode].ResultType;

	TQueryHandle<FType> InvokeTypeNegativeType = NegativeType;
	FEffectSet Effects;

	const bool bIsFallible = Invocation._CallsiteBracketStyle == VerseInc::CExprInvocation::EBracketingStyle::SquareBrackets;
	if (!bIsFallible)
	{
		// If the invocation is infallible, require that the argument is a subtype of invoked type's domain
		FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
		switch (Constrain(Relation, ArgumentType, NegativeType))
		{
		case ESubtype::Yes:
			break;
		case ESubtype::No:
		{
			// An argument that is a type or a tuple of types has the shape of a parametric type's argument list
			const FType& ArgumentNormalType = *GetNormalType(Analysis, ArgumentType).Get();
			bool bArgumentIsTypes = ArgumentNormalType.Kind == ETypeKind::TypeType;
			if (const FTupleType* ArgumentTupleType = ArgumentNormalType.As<FTupleType>())
			{
				bArgumentIsTypes = ArgumentTupleType->Elements.Num() > 0;
				for (const TQueryHandle<FType>& ElementType : ArgumentTupleType->Elements)
				{
					if (GetNormalType(Analysis, ElementType).Get()->Kind != ETypeKind::TypeType)
					{
						bArgumentIsTypes = false;
						break;
					}
				}
			}
			const FType& NegativeNormalType = *GetNormalType(Analysis, NegativeType).Get();
			const FClassType* NegativeClass = NegativeNormalType.As<FClassType>();
			const FUnionType* NegativeUnion = NegativeNormalType.As<FUnionType>();
			const bool bIsNonParametricType =
				(NegativeClass != nullptr && NegativeClass->TypeVariableSubstitutions.IsEmpty()) || (NegativeUnion != nullptr && NegativeUnion->TypeVariableSubstitutions.IsEmpty());

			uLang::CUTF8String NegativeTypeCode;
			if (!GetTypeCode(Analysis, NegativeType, NegativeTypeCode))
			{
				return false;
			}
			if (bArgumentIsTypes && bIsNonParametricType)
			{
				ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_TypeArgumentsForNonParametricType,
					uLang::CUTF8String("%s is not a parametric type, so it cannot be given type arguments.", NegativeTypeCode.AsCString()));
			}
			else
			{
				uLang::CUTF8String ArgumentTypeCode;
				if (!GetTypeCode(Analysis, ArgumentType, ArgumentTypeCode))
				{
					return false;
				}
				ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
					uLang::CUTF8String("This type predicate expects a value of type %s, but this argument is an incompatible value of type %s.", NegativeTypeCode.AsCString(),
						ArgumentTypeCode.AsCString()));
			}
			break;
		}
		case ESubtype::NotHandled:
		default:
			return false;
		}
	}
	else
	{
		// Don't allow fallible casts outside failure contexts. The node that takes the place of the call has its effects.
		const FEffectSet Decides = Context.Execute(BuiltInTableQuery).Get()->EffectSets.Decides;
		if (!RequireEffects(Analysis, Invocation, Decides, ExprCtx.AllowedEffects, "type invocation", PositiveType))
		{
			return false;
		}
		if (VerseLegacy::VerseFN::UploadedAtFNVersion::EnforceEffects(Analysis.UploadedAtFNVersion))
		{
			Effects = Decides;
		}

		if (IsUnknownType(Analysis, NegativeType) || IsUnknownType(Analysis, PositiveType))
		{
			uLang::CUTF8String NegativeTypeCode;
			if (!GetTypeCode(Analysis, NegativeType, NegativeTypeCode))
			{
				return false;
			}
			ReportGlitch(Analysis.Glitches, Invocation, VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
				uLang::CUTF8String("Dynamic cast must be to a type, instead got: %s.", NegativeTypeCode.AsCString()));
			OutNode = AddError(Analysis, Invocation);
			Tree.Nodes[OutNode].Effects |= Effects;
			return true;
		}

		// Unwrap CTypeVariables
		TQueryHandle<FType> TargetType = PositiveType;
		if (const FTypeVariableType* ContextTypeVariable = GetNormalType(Analysis, PositiveType).Get()->As<FTypeVariableType>())
		{
			if (ContextTypeVariable->PositiveType.IsNullOrEmpty())
			{
				// TODO: a type variable whose bounds are not known
				return false;
			}
			if (const FTypeType* ContextTypeType = GetNormalType(Analysis, ContextTypeVariable->PositiveType).Get()->As<FTypeType>())
			{
				TargetType = ContextTypeType->PositiveType;
			}
		}

		const TQueryHandle<FType> TargetNormalType = GetNormalType(Analysis, TargetType);
		const FType& ArgumentNormalType = *GetNormalType(Analysis, ArgumentType).Get();
		const VerseInc::CExpressionBase* ArgumentGlitchNode = GetGlitchNode(Analysis, ArgumentNode);

		// Each of what is reported below is on the argument, or on the callee
		const auto ReportOnArgument = [&Analysis, ArgumentGlitchNode](VerseLegacy::EDiagnostic Diagnostic, uLang::CUTF8String Message)
		{
			if (ArgumentGlitchNode == nullptr)
			{
				// TODO: the legacy analyzer reports a node with no mapping at no location (AppendGlitch, LSA:24165-24182)
				return false;
			}
			ReportGlitch(Analysis.Glitches, *ArgumentGlitchNode, Diagnostic, MoveTemp(Message));
			return true;
		};

		if (const FClassType* TargetClass = TargetNormalType.Get()->As<FClassType>())
		{
			// As PositiveClass->_Negative: the class of the other polarity
			const TQueryHandle<FType> NegativeClassType =
				Context.Execute(ClassTypeQuery, TargetClass->Definition, !TargetClass->bNegative, FTypeVariableSubstitutionList{TargetClass->TypeVariableSubstitutions});

			// As AssertConstrain(PositiveType, PositiveClass->_Negative), which changes nothing but a flow type of the analysis
			if (MentionsSlotType(TargetType))
			{
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				if (Constrain(Relation, TargetType, NegativeClassType) != ESubtype::Yes)
				{
					// TODO: a relation that is not handled (TypeRelations.h)
					return false;
				}
			}
			InvokeTypeNegativeType = NegativeClassType;

			// Check that the argument is a non-attribute class instance
			const FClassType* ArgumentClass = ArgumentNormalType.As<FClassType>();
			const ESpecifier ArgumentIsNoClass = ArgumentClass == nullptr ? ESpecifier::Yes : IsStructOrAttributeType(Analysis, *ArgumentClass);
			if (ArgumentIsNoClass == ESpecifier::NotHandled)
			{
				return false;
			}
			if (ArgumentIsNoClass == ESpecifier::Yes)
			{
				uLang::CUTF8String ArgumentTypeCode;
				uLang::CUTF8String TargetTypeCode;
				if (!GetTypeCode(Analysis, ArgumentType, ArgumentTypeCode) || !GetTypeCode(Analysis, TargetType, TargetTypeCode)
					|| !ReportOnArgument(VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
						uLang::CUTF8String("Dynamic cast %s to `%s`: argument type `%s` must be a class.", ArgumentTypeCode.AsCString(), TargetTypeCode.AsCString(),
							ArgumentTypeCode.AsCString())))
				{
					return false;
				}
			}

			// Check that the cast type is either an interface or a non-attribute-derived class
			const ESpecifier TargetIsNoClass = IsStructOrAttributeType(Analysis, *TargetClass);
			if (TargetIsNoClass == ESpecifier::NotHandled)
			{
				return false;
			}
			if (TargetIsNoClass == ESpecifier::Yes)
			{
				uLang::CUTF8String TargetTypeCode;
				if (!GetTypeCode(Analysis, TargetType, TargetTypeCode)
					|| !ReportOnArgument(VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
						uLang::CUTF8String("Cast target `%s` must be an interface or a class.", TargetTypeCode.AsCString())))
				{
					return false;
				}
			}
			// The upper bound of the invoked type alone does not suffice to show that the invoked type may be cast to. Require
			// that the invoked type is castable, i.e. a type literal of a castable class, or constrained by `castable_subtype`.
			else if (VerseLegacy::VerseFN::UploadedAtFNVersion::RequireCastableTypeForDynamicCast(Analysis.UploadedAtFNVersion))
			{
				FTypeRelationContext Relation = MakeTypeRelationContext(Analysis);
				const TQueryHandle<FType> CastableType =
					Context.Execute(TypeTypeQuery, Context.Execute(GlobalTypeQuery, ETypeKind::False), Context.Execute(GlobalTypeQuery, ETypeKind::Any), Verse::ETypeConstraintFlags::Castable);
				switch (Constrain(Relation, CalleeType, CastableType))
				{
				case ESubtype::Yes:
					break;
				case ESubtype::No:
				{
					const VerseInc::CExpressionBase* CalleeGlitchNode = GetGlitchNode(Analysis, CalleeNode);
					uLang::CUTF8String CalleeTypeCode;
					if (CalleeGlitchNode == nullptr || !GetTypeCode(Analysis, CalleeType, CalleeTypeCode))
					{
						// TODO: a callee with no mapping, which the legacy analyzer reports at no location (AppendGlitch, LSA:24165-24182)
						return false;
					}
					ReportGlitch(Analysis.Glitches, *CalleeGlitchNode, VerseLegacy::EDiagnostic::ErrSemantic_TypeNotMarkedAsCastable,
						uLang::CUTF8String("Dynamic cast to `%s` is not supported, as it may be a parametric type. Dynamic casting requires a castable type, such as a non-parametric class "
							"or a `castable_subtype`.", CalleeTypeCode.AsCString()));
					break;
				}
				case ESubtype::NotHandled:
				default:
					return false;
				}
			}
		}
		else if (TargetNormalType.Get()->Kind == ETypeKind::Int)
		{
			if (ArgumentNormalType.Kind != ETypeKind::Int)
			{
				uLang::CUTF8String NegativeTypeCode;
				uLang::CUTF8String ArgumentTypeCode;
				if (!GetTypeCode(Analysis, NegativeType, NegativeTypeCode) || !GetTypeCode(Analysis, ArgumentType, ArgumentTypeCode)
					|| !ReportOnArgument(VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
						uLang::CUTF8String("Dynamic cast to `%s` takes an int as its parameter, instead got %s", NegativeTypeCode.AsCString(), ArgumentTypeCode.AsCString())))
				{
					return false;
				}
			}
		}
		else if (TargetNormalType.Get()->Kind == ETypeKind::Float)
		{
			if (ArgumentNormalType.Kind != ETypeKind::Float)
			{
				uLang::CUTF8String NegativeTypeCode;
				uLang::CUTF8String ArgumentTypeCode;
				if (!GetTypeCode(Analysis, NegativeType, NegativeTypeCode) || !GetTypeCode(Analysis, ArgumentType, ArgumentTypeCode)
					|| !ReportOnArgument(VerseLegacy::EDiagnostic::ErrSemantic_IncompatibleArgument,
						uLang::CUTF8String("Dynamic cast to `%s` takes an float as its parameter, instead got %s", NegativeTypeCode.AsCString(), ArgumentTypeCode.AsCString())))
				{
					return false;
				}
			}
		}
		else
		{
			uLang::CUTF8String NegativeTypeCode;
			if (!GetTypeCode(Analysis, NegativeType, NegativeTypeCode)
				|| !ReportOnArgument(VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
					uLang::CUTF8String("Cast target `%s` must be an interface, class, int, or float.", NegativeTypeCode.AsCString())))
			{
				return false;
			}
		}
	}

	// The CExprInvokeType takes the place of the call, with its mapping and its effects
	OutNode = Tree.AddInvokeType(GetSourceId(Analysis, Invocation), true, PositiveType, FAnalyzedInvokeType{InvokeTypeNegativeType, bIsFallible, CalleeNode, ArgumentNode});
	Tree.Nodes[OutNode].Effects |= Effects;
	return true;
}
