// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/Semantics/DeprecatedAttributeUtils.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Text/UTF8String.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/IntegerLiteralParser.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

namespace VerseLegacy
{

CUTF8String MakeQualifiedNameForUsageTelemetry(const CDefinition& Definition)
{
	return CUTF8String(
		"%s/%s",
		Definition._EnclosingScope.GetScopePath('/', CScope::EPathMode::PrefixSeparator).AsCString(),
		Definition.AsNameCString());
}

TOptional<uint64_t> GetDeprecatedAttributeDiscontinuedAtFNVersion(
	const CAttributable& Attributable,
	const CSemanticProgram& Program)
{
	const CClass* DeprecatedClass = Program._deprecatedClass;
	if (!DeprecatedClass)
	{
		return {};
	}

	TOptional<SAttribute> DeprecatedAttr = Attributable.FindAttribute(DeprecatedClass, Program);
	if (!DeprecatedAttr.IsSet())
	{
		return {};
	}

	const CExprArchetypeInstantiation* ArchInst = AsNullable<CExprArchetypeInstantiation>(DeprecatedAttr->_Expression);
	if (!ArchInst)
	{
		return {};
	}

	auto ExtractVersion = [&Program](const CExpressionBase& Expr) -> TOptional<uint64_t>
	{
		const CExprDefinition* Def = AsNullable<CExprDefinition>(&Expr);
		if (!Def)
		{
			return {};
		}

		CSymbol ArgName;
		if (TSPtr<CExprIdentifierData> IdData = AsNullable<CExprIdentifierData>(Def->Element()))
		{
			ArgName = IdData->GetName();
		}
		else if (TSPtr<CExprIdentifierUnresolved> IdUnresolved = AsNullable<CExprIdentifierUnresolved>(Def->Element()))
		{
			ArgName = IdUnresolved->_Symbol;
		}
		if (ArgName != Program._IntrinsicSymbols._DiscontinuedAtFNVersion)
		{
			return {};
		}

		const CExpressionBase* Value = Def->Value().Get();
		if (!Value)
		{
			return {};
		}
		if (const CExprInvokeType* InvokeType = AsNullable<CExprInvokeType>(Value))
		{
			Value = InvokeType->_Argument.Get();
		}
		if (const CExprNumber* NumberExpr = AsNullable<CExprNumber>(Value))
		{
			if (NumberExpr->IsFloat())
			{
				return {};
			}
			// AnalyzeNumberLiteral runs during Deferred_Attributes (via AnalyzeExpressionAst on
			// the archetype instantiation), so the literal is always resolved by the time any
			// of our callers run (validation phases at or after Deferred_Attributes; the
			// telemetry injection at end of SemanticPass_Code). GetIntValue()==0 here means
			// the literal was genuinely DiscontinuedAtFNVersion:=0 or analysis failed (in which
			// case the AST node has been replaced with CExprError and we'd have early-exited).
			// Re-parse the source text only to disambiguate genuine-0 from never-analyzed -
			// even if a future caller fires earlier than analysis, parsing handles it.
			Integer IntValue = NumberExpr->GetIntValue();
			if (IntValue != 0)
			{
				return static_cast<uint64_t>(IntValue);
			}
			const VerseLegacy::Verse::Vst::Node* ValueVstNode = NumberExpr->GetMappedVstNode();
			if (!ValueVstNode || !ValueVstNode->IsA<VerseLegacy::Verse::Vst::IntLiteral>())
			{
				return {};
			}
			const CUTF8StringView SourceText = ValueVstNode->As<VerseLegacy::Verse::Vst::IntLiteral>().GetSourceText();
			// Modern (no-octal) parsing: for any non-zero literal the analyzer's SetIntValue
			// has already run and we returned above; this fallback only sees "0" (or, if a
			// future caller does pre-empt analysis, leading-zero numbers will not match the
			// analyzer's choice for legacy packages - so don't rely on the fallback for that).
			const SParsedIntegerLiteral Parsed = ParseIntegerLiteralSourceText(SourceText, /*bUseLegacyOctal=*/false);
			if (Parsed.bOverflowed)
			{
				return {};
			}
			return Parsed.Magnitude;
		}
		return {};
	};

	for (const TSRef<CExpressionBase>& Argument : ArchInst->Arguments())
	{
		if (TOptional<uint64_t> Result = ExtractVersion(*Argument))
		{
			return Result;
		}
	}
	for (const TSRef<CExpressionBase>& Expr : ArchInst->_BodyAst.Exprs())
	{
		if (TOptional<uint64_t> Result = ExtractVersion(*Expr))
		{
			return Result;
		}
	}
	return {};
}

SDeprecatedUsage ResolveDeprecatedUsage(const CDefinition& Definition, const CSemanticProgram& Program)
{
	// The accessibility root avoids the GetAttributes ensure on parametric instantiations.
	const CDefinition& AttrRoot = Definition.GetDefinitionAccessibilityRoot();
	SDeprecatedUsage Usage;
	AttrRoot.ForEachDeprecatedSource([&Usage, &Program](const CDefinition& Source)
	{
		// Ties and cutoff-less markers keep the nearest source, whose Message is the most specific.
		const TOptional<uint64_t> DiscontinuedAtFNVersion = GetDeprecatedAttributeDiscontinuedAtFNVersion(Source.GetAttributes(), Program);
		const bool bIsEarlierCutoff = DiscontinuedAtFNVersion.IsSet()
			&& (!Usage._DiscontinuedAtFNVersion.IsSet() || DiscontinuedAtFNVersion.GetValue() < Usage._DiscontinuedAtFNVersion.GetValue());
		if (!Usage._Source || bIsEarlierCutoff)
		{
			Usage._Source = &Source;
			Usage._DiscontinuedAtFNVersion = DiscontinuedAtFNVersion;
		}
	});
	return Usage;
}

EDeprecatedUsageStatus ClassifyDeprecatedUsage(const SDeprecatedUsage& Usage, uint64_t ComparisonFNVersion)
{
	if (!Usage.IsDeprecated())
	{
		return EDeprecatedUsageStatus::None;
	}
	const bool bIsAtOrAboveCutoff = Usage._DiscontinuedAtFNVersion.IsSet()
		&& ComparisonFNVersion >= Usage._DiscontinuedAtFNVersion.GetValue();
	return bIsAtOrAboveCutoff ? EDeprecatedUsageStatus::Discontinued : EDeprecatedUsageStatus::Deprecated;
}

} // namespace uLang
