// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/DataDefinitionQueries.h"

#include "Compiler/Ast/Expression.h"
#include "Compiler/GlitchQueries.h"
#include "QueryEngine/QueryRegistry.h"

#include "Misc/AssertionMacros.h"
#include "Templates/UnrealTemplate.h"

// 1 - initial version
// 2 - a `var` has pointer types
// 3 - the negative type of an externally writable map has `false` for its value type
// 4 - the value domain is analyzed in the scope the definition is written in
// 5 - a data member of a class, struct or interface is not handled
static constexpr uint32 GDataDefinitionTypeQueryVersion = 5;

struct FDataDefinitionWords
{
	// Name of the class of `<expose_to_web_data_sync_service_writes>` (CSemanticProgram::_expose_to_web_data_sync_service_writes)
	uLang::CUTF8String ExternallyWritableClass;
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
static constexpr uint32 GDataDefinitionValueQueryVersion = 2;

static void RegisterDataDefinitionQueries(IQuerySession& Session)
{
	Session.RegisterQuery(&DataDefinitionTypeQuery, "DataDefinitionTypeQuery")
		.AddVersion(GDataDefinitionTypeQueryVersion)
		.AddData(MakeDataDefinitionWords());

	Session.RegisterQuery(&DataDefinitionValueQuery, "DataDefinitionValueQuery")
		.AddVersion(GDataDefinitionValueQueryVersion);
}
static const FQueryRegistrar GDataDefinitionQueriesRegistrar(&RegisterDataDefinitionQueries);

// As the AnalyzeType task of AnalyzeDataDefinition of the legacy compiler, and the branches for a definition with no value domain
void DataDefinitionTypeQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionType> OutHandle, TQueryHandle<FDesugaredProject> Project, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Data);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExprDefinition& DefinitionNode = static_cast<const VerseInc::CExprDefinition&>(*Node);
	const VerseInc::CExpressionBase* ValueDomain = DefinitionNode.ValueDomain().Get();

	const bool bExtensionField = GetDataMemberName(Declaration) == nullptr;

	FDataDefinitionType Result;
	if (Declaration.Scope.Get()->Kind == EScopeKind::Class)
	{
		// TODO: a data member of a class, struct or interface, which AnalyzeDataDefinition analyzes as one of a module, its
		// value domain from the class's scope, with the checks of one of an interface (LSA:21474): the type of a member of a
		// class, with its `semacompare` facts
	}
	else if (bExtensionField)
	{
		// TODO: `(Lhs).Name:t` is ErrSemantic_Unimplemented and no data member (AnalyzeDataDefinition, LSA:21296-21304)
	}
	else if (ValueDomain == nullptr)
	{
		// Not reached for a module's declaration, which is a type alias with no value domain.
		// TODO: ErrSemantic_MutableMissingType for `var` and `live`, ErrSemantic_ExpectedType in a class or other non-control scope,
		// and inference from the initializer for a local (the branches after AnalyzeType in AnalyzeDataDefinition)
	}
	else
	{
		Result.ValueDomain = Context.Execute(TypeExpressionQuery, Project, Declaration.Scope, MakeAstNodeRef(Declaration.Node, *ValueDomain));
		const FTypeExpression& TypeExpression = *Result.ValueDomain.Get();

		// As IsExternallyWritable(GetPersistenceExternalAccess(..)), which is of the definition's own attributes: nothing can be
		// put in the values of such a map. Before the pointer types of a `var` are made (LSA:21552).
		TQueryHandle<FType> NegativeType = TypeExpression.NegativeType;
		if (TypeExpression.Kind == ETypeExpressionKind::IsType)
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

		if (TypeExpression.Kind != ETypeExpressionKind::IsType)
		{
			// TODO: not handled, or not a type: the unknown type (GetFunctionTypes, GetDefaultUnknownType)
		}
		else if (Declaration.bLive)
		{
			// TODO: `live`: ErrSemantic_Unimplemented, "Module-scoped `live` is not yet implemented", and its pointer types
		}
		else if (Declaration.bVar)
		{
			// TODO: a module's `var` that is no weak map of a key class for one is ErrSemantic_Unimplemented,
			// "Module-scoped `var` must have `weak_map` type." (ValidateModuleScopedVarDef). The types are made anyway.
			// TODO: the reference type of the element (GetOrCreateReferenceType)
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = Context.Execute(PointerTypeQuery, TypeExpression.PositiveType, NegativeType);
			Result.PositiveType = Context.Execute(PointerTypeQuery, NegativeType, TypeExpression.PositiveType);
		}
		else
		{
			// TODO: an attribute class is not a type of data (ValidateNonAttributeType)
			Result.Kind = EDataDefinitionTypeKind::HasType;
			Result.NegativeType = NegativeType;
			Result.PositiveType = TypeExpression.PositiveType;
		}
	}

	OutHandle.Finalize(MoveTemp(Result));
}

// As the AnalyzeValueExpression task of AnalyzeDataDefinition of the legacy compiler (LSA:21550), and AnalyzeNumberLiteral (LSA:12375)
void DataDefinitionValueQuery(IQueryContext& Context, TOutputHandle<FDataDefinitionValue> OutHandle, TQueryHandle<FDefinition> Definition)
{
	const FDefinition& Declaration = *Definition.Get();
	check(Declaration.Kind == EDeclarationKind::Data);

	const VerseInc::CExpressionBase* Node = Declaration.Node.Get();
	check(Node != nullptr && Node->GetNodeType() == VerseInc::EAstNodeType::Definition);
	const VerseInc::CExpressionBase* Value = static_cast<const VerseInc::CExprDefinition&>(*Node).Value().Get();

	// A `-` on a number literal folds into it, and two of them fold away (AnalyzeUnaryArithmetic, LSA:16855)
	bool bNegative = false;
	while (Value != nullptr && Value->GetNodeType() == VerseInc::EAstNodeType::Invoke_UnaryArithmetic)
	{
		const VerseInc::CExprUnaryArithmetic& Negation = static_cast<const VerseInc::CExprUnaryArithmetic&>(*Value);
		check(Negation.Op() == VerseInc::CExprUnaryArithmetic::EOp::Negate);
		bNegative = !bNegative;
		Value = Negation.Operand().Get();
	}

	FDataDefinitionValue Result;
	FGlitchList Glitches;
	if (Value == nullptr)
	{
		// TODO: in a type scope there is no glitch, but ErrSemantic_MissingFinalFieldInitializer for a final data member (LSA:21669-21691)
		ReportGlitch(Glitches, *Node, VerseLegacy::EDiagnostic::ErrSemantic_MissingValueInitializer,
			"Data definitions at this scope must be initialized with a value.");
		Result.Kind = EDataDefinitionValueKind::Error;
	}
	else if (Declaration.bVar || Declaration.bLive)
	{
		// TODO: `var` and `live`: the value is of the pointer's value type and is wrapped in a CExprNewPointer, with a capture scope for `live`
	}
	else if (Value->GetNodeType() != VerseInc::EAstNodeType::Literal_Number)
	{
		// TODO: every other expression (AnalyzeExpressionAst). A `-` on one is a call of the negation operator.
		// TODO: `external{}`, the value of a digest's data: a CExprExternal that the type is not applied to (AnalyzeMacroCall_External,
		// LSA:17468-17483; AnalyzeDataDefinition, LSA:21758-21765)
	}
	else
	{
		const VerseInc::CExprNumber& Number = static_cast<const VerseInc::CExprNumber&>(*Value);
		if (!Number._bIsFloat)
		{
			// Before the range check, as AnalyzeNumberLiteral
			if (Number._bLegacyOctalUsed)
			{
				ReportGlitch(Glitches, Number, VerseLegacy::EDiagnostic::WarnSemantic_DeprecatedOctalLiteral);
			}

			// The negative side has one more
			const uint64 MaxMagnitude = static_cast<uint64>(MAX_int64) + (bNegative ? 1 : 0);
			if (Number._bOverflowed || Number._Magnitude > MaxMagnitude)
			{
				ReportGlitch(Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_IntegerLiteralOutOfRange,
					uLang::CUTF8String("Integer literal must be in the range %lld to %lld.", static_cast<long long>(MIN_int64), static_cast<long long>(MAX_int64)));
				Result.Kind = EDataDefinitionValueKind::Error;
			}
			else
			{
				const FIntBound Bound{true, static_cast<int64>(bNegative ? ~Number._Magnitude + 1 : Number._Magnitude)};
				Result.Kind = EDataDefinitionValueKind::NumberLiteral;
				Result.IntValue = Bound.Value;
				Result.Type = Context.Execute(IntTypeQuery, Bound, Bound);
			}
		}
		else if (Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::F64)
		{
			// AnalyzeNumberLiteral has another message for a float with no format, a rational. The parser makes none.
			check(Number._FloatFormat != VerseInc::CExprNumber::EFloatFormat::Unspecified);
			ReportGlitch(Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_Unsupported,
				"Unsupported float format, only 'f64' is supported");
			Result.Kind = EDataDefinitionValueKind::Error;
		}
		else if (Number._bFloatOutOfRange)
		{
			ReportGlitch(Glitches, Number, VerseLegacy::EDiagnostic::ErrSemantic_FloatLiteralOutOfRange,
				"Float literal must be smaller than 1.7976931348623158e+308.");
			Result.Kind = EDataDefinitionValueKind::Error;
		}
		else
		{
			Result.Kind = EDataDefinitionValueKind::NumberLiteral;
			Result.bFloat = true;
			Result.FloatValue = bNegative ? -Number._FloatValue : Number._FloatValue;
			Result.Type = Context.Execute(FloatTypeQuery, GetFloatTypeBound(Result.FloatValue), GetFloatTypeBound(Result.FloatValue));
		}
	}

	// TODO: the definition's type applied to the value: the constraint and the CExprInvokeType (ApplyTypeToExpression, LSA:21641)
	// TODO: the effects of the value (RequireEffects), ErrSemantic_ExpectedExternal in an external package, ValidateControlFlow

	FinalizeWithGlitches(OutHandle, MoveTemp(Result), MoveTemp(Glitches));
}
