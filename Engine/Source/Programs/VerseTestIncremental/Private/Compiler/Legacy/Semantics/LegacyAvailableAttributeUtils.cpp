// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Compiler/Legacy/Semantics/AvailableAttributeUtils.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Common.h"
#include "uLang/Common/Text/Symbol.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/IntegerLiteralParser.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"
#include "Compiler/Legacy/Syntax/VstNode.h"

namespace VerseLegacy
{
namespace
{
TOptional<uint64_t> GetIntegerDefinitionValue(const CExprNumber& NumberExpr)
{
    if (NumberExpr.IsFloat())
    {
        return {};
    }
    Integer IntValue = NumberExpr.GetIntValue();
    if (IntValue != 0)
    {
        return IntValue;
    }
    const VerseLegacy::Verse::Vst::Node* VstNode = NumberExpr.GetMappedVstNode();
    if (!VstNode || !VstNode->IsA<VerseLegacy::Verse::Vst::IntLiteral>())
    {
        return {};
    }
    // Source-text fallback for the IntValue==0 case. Shares the Verse-literal parsing rules
    // with SemanticAnalyzer's AnalyzeNumberLiteral so the value here matches what the analyzer
    // would produce for the same literal. See ParseIntegerLiteralSourceText for details.
    const SParsedIntegerLiteral Parsed = ParseIntegerLiteralSourceText(VstNode->As<VerseLegacy::Verse::Vst::IntLiteral>().GetSourceText(), /*bUseLegacyOctal=*/false);
    if (Parsed.bOverflowed)
    {
        return {};
    }
    return Parsed.Magnitude;
}

TOptional<uint64_t> GetIntegerDefinitionValue(const CExprDefinition& ExprDefinition, const CSemanticProgram& SemanticProgram)
{
    if (TSPtr<CExprInvokeType> ValueInvokeExpr = AsNullable<CExprInvokeType>(ExprDefinition.Value()))
    {
        if (TSPtr<CExprNumber> NumberExpr = AsNullable<CExprNumber>(ValueInvokeExpr->_Argument))
        {
            return GetIntegerDefinitionValue(*NumberExpr);
        }
        return {};
    }
    if (TSPtr<CExprNumber> NumberExpr = AsNullable<CExprNumber>(ExprDefinition.Value()))
    {
        return GetIntegerDefinitionValue(*NumberExpr);
    }
    return {};
}

CSymbol GetArgumentName(const CExprDefinition& ExprDefinition)
{
    TSPtr<CExpressionBase> ElementExpr = ExprDefinition.Element();
    if (TSPtr<CExprIdentifierData> IdentifierData = AsNullable<CExprIdentifierData>(ElementExpr))
    {
        return IdentifierData->GetName();
    }
    if (TSPtr<CExprIdentifierUnresolved> IdentifierUnresolved = AsNullable<CExprIdentifierUnresolved>(ElementExpr))
    {
        return IdentifierUnresolved->_Symbol;
    }
    return {};
}

TOptional<uint64_t> GetAvailableAttributeVersion(const CExpressionBase& Expression, const CSemanticProgram& SemanticProgram) {
    const CExprDefinition* Definition = AsNullable<CExprDefinition>(&Expression);
    if (!Definition)
    {
        return {};
    }
    CSymbol ArgumentName = GetArgumentName(*Definition);
    if (ArgumentName != SemanticProgram._IntrinsicSymbols._MinUploadedAtFNVersion)
    {
        return {};
    }
    return GetIntegerDefinitionValue(*Definition, SemanticProgram);
    };
} // namespace anonymous

TOptional<uint64_t> GetAvailableAttributeVersion(const SAttribute& AvailableAttribute, const CSemanticProgram& SemanticProgram)
{
    if (const CExprArchetypeInstantiation* AvailableArchInst = AsNullable<CExprArchetypeInstantiation>(AvailableAttribute._Expression))
    {
        for (const TSRef<CExpressionBase>& Argument : AvailableArchInst->Arguments())
        {
            if (auto Version = GetAvailableAttributeVersion(*Argument, SemanticProgram))
            {
                return Version;
            }
        }
        for (const TSRef<CExpressionBase>& Expr : AvailableArchInst->_BodyAst.Exprs())
        {
            if (auto Version = GetAvailableAttributeVersion(*Expr, SemanticProgram))
            {
                return Version;
            }
        }
    }
    else if (const CExprMacroCall* AvailableMacroCall = AsNullable<CExprMacroCall>(AvailableAttribute._Expression))
    {
        for (const CExprMacroCall::CClause& Clause : AvailableMacroCall->Clauses())
        {
            for (const TSRef<CExpressionBase>& Expr : Clause.Exprs())
            {
                if (auto Version = GetAvailableAttributeVersion(*Expr, SemanticProgram))
                {
                    return Version;
                }
            }
        }
    }
    // @available attribute is malformed
    return {};
}

TOptional<uint64_t> GetAvailableAttributeVersion(const CDefinition& Definition, const CSemanticProgram& SemanticProgram)
{
    ULANG_ASSERTF(SemanticProgram._availableClass, "Available class definition not found");

    if (const CClass* AvailableClass = SemanticProgram._availableClass)
    {
        if (TOptional<SAttribute> AvailableAttribute = Definition.GetPrototypeDefinition()->GetAttributes().FindAttributeHack(AvailableClass, SemanticProgram))
        {
            return GetAvailableAttributeVersion(*AvailableAttribute, SemanticProgram);
        }
    }

    if (const CModule* Module = Definition.AsNullable<CModule>())
    {
        // A module can be looked up before its attributes have been analyzed and attached - see
        // CModule::GetEarlyAvailableVersion.
        return Module->GetEarlyAvailableVersion();
    }

    // No @available attribute
    return TOptional<uint64_t>{};
}

// Combine the available-attribute version with any available-attributes found on the parent scopes.
// A likely case: 
//    @available{MinUploadedAtFNVersion:=3000} 
//    C := class { Value:int=42 }
// The combined available-version for Value is 3000 given it's parent context. This also applies if there
// are multiple versions at different containing scopes - the final applicable version is the most-restrictive one.
TOptional<uint64_t> CalculateCombinedAvailableAttributeVersion(const CDefinition& Definition, const CSemanticProgram& SemanticProgram)
{
    auto CombineResultsHelper = [&SemanticProgram](const CDefinition* Definition, const TOptional<uint64_t>& CurrentResult) -> TOptional<uint64_t> {
        TOptional<uint64_t> Result = CurrentResult;
        if (TOptional<uint64_t> AttributeValue = GetAvailableAttributeVersion(*Definition, SemanticProgram))
        {
            Result = CMath::Max(CurrentResult.Get(0), AttributeValue.GetValue());
        }
        return Result;
    };

    TOptional<uint64_t> CombinedResult = CombineResultsHelper(&Definition, TOptional<uint64_t>());

    // TODO: @available isn't applied to CModulePart correctly - CModuleParts cannot themselves hold attributes, so this snippet becomes a problem:
    // 
    // @available{ MinUploadedAtFNVersion: = 3000 }
    // M<public>: = module {...}
    //
    // @available{ MinUploadedAtFNVersion: = 4000 }
    // M<public>: = module {...}
    //
    // The first module-M gets an available version of 3000. The second @available attribute is processed, but isn't applied to the CModule type. 
    // This kind of attribute should be held on the CModulePart instead.
    const CScope* Scope = &Definition._EnclosingScope;
    while (Scope != nullptr)
    {
        if (const CDefinition* ScopeDefinition = Scope->ScopeAsDefinition())
        {
            CombinedResult = CombineResultsHelper(ScopeDefinition, CombinedResult.Get(0));
        }
        Scope = Scope->GetParentScope();
    }
    return CombinedResult;
}

// The lookup view. A member without its own @available takes the gate of the nearest enclosing class or
// interface that has one, so a member added to a gated type is hidden from older uploads however they
// reach it. An explicit gate on the member wins even when lower: that is how a member of a gated type is
// exposed through a subtype that older uploads can name. Enclosing modules gate everything inside them.
TOptional<uint64_t> CalculateLookupAvailableAttributeVersion(const CDefinition& Definition, const CSemanticProgram& SemanticProgram)
{
    TOptional<uint64_t> Result = GetAvailableAttributeVersion(Definition, SemanticProgram);
    for (const CScope* Scope = &Definition._EnclosingScope; Scope != nullptr; Scope = Scope->GetParentScope())
    {
        const CDefinition* ScopeDefinition = Scope->ScopeAsDefinition();
        if (!ScopeDefinition)
        {
            continue;
        }
        TOptional<uint64_t> ScopeVersion = GetAvailableAttributeVersion(*ScopeDefinition, SemanticProgram);
        if (!ScopeVersion)
        {
            continue;
        }
        if (Scope->GetKind() == CScope::EKind::Class)
        {
            if (!Result)
            {
                Result = ScopeVersion;
            }
        }
        else
        {
            Result = CMath::Max(Result.Get(0), ScopeVersion.GetValue());
        }
    }
    return Result;
}

bool IsDefinitionAvailableAtVersion(const CDefinition& Definition, uint64_t Version, const CSemanticProgram& SemanticProgram)
{
    if (TOptional<uint64_t> AttributeVersion = CalculateLookupAvailableAttributeVersion(Definition, SemanticProgram))
    {
        return AttributeVersion.GetValue() <= Version;
    }
    // Not version-filtered
    return true;
}

bool IsDefinitionVisibleFromPackage(const CDefinition& Definition, const CAstPackage& Package, const CSemanticProgram& SemanticProgram)
{
    // API packages see every definition, availability restricts user packages alone.
    if (IsAPIScope(Package._VerseScope))
    {
        return true;
    }
    // A package sees its own definitions whatever their gate, so a gated function reaches its parameters and
    // same-named definitions are still compared.
    if (Definition._EnclosingScope.GetPackage() == &Package)
    {
        return true;
    }
    return IsDefinitionAvailableAtVersion(Definition, Package._UploadedAtFNVersion, SemanticProgram);
}

} // namespace uLang
