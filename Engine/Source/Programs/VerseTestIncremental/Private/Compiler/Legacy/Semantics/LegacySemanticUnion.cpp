// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// uLang Compiler Public API

#include "Compiler/Legacy/Semantics/SemanticUnion.h"
#include "Compiler/Legacy/VerseLegacyPrelude.h"
#include "Compiler/Legacy/Semantics/Expression.h"
#include "Compiler/Legacy/Semantics/MemberOrigin.h"
#include "Compiler/Legacy/Semantics/SemanticProgram.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SmallDefinitionArray.h"
#include "Compiler/Legacy/Semantics/VisitSet.h"

namespace VerseLegacy
{
//=======================================================================================
// CUnionVariant
//=======================================================================================

CUnionVariant::CUnionVariant(CUnion& Union, const CSymbol& Name, int32_t TagOrdinal)
    : CDefinition(StaticDefinitionKind, Union, Name)
    , _Union(&Union)
    , _TagOrdinal(TagOrdinal)
{}

CUTF8String CUnionVariant::AsCode() const
{
    CUTF8StringBuilder Code;
    Code.Append(_Union->AsNameStringView());
    Code.Append(".");
    Code.Append(GetName().AsStringView());
    return Code.MoveToString();
}

void CUnionVariant::SetAstNode(CExprUnionVariant* AstNode) { CDefinition::SetAstNode(AstNode); }
CExprUnionVariant* CUnionVariant::GetAstNode() const { return static_cast<CExprUnionVariant*>(CDefinition::GetAstNode()); }
void CUnionVariant::SetIrNode(CExprUnionVariant* AstNode) { CDefinition::SetIrNode(AstNode); }
CExprUnionVariant* CUnionVariant::GetIrNode(bool bForce) const { return static_cast<CExprUnionVariant*>(CDefinition::GetIrNode(bForce)); }

bool CUnionVariant::IsPersistenceCompatConstraint() const { return _Union->IsPersistable(); }

void CUnionVariant::InstantiateDefinition(CScope& InstPositiveScope, CScope& InstNegativeScope, const CNormalType& InstType, const TArray<STypeVariableSubstitution>& Substitutions) const
{
    CUnion& InstUnion = static_cast<CUnion&>(InstPositiveScope);
    CUnionVariant& InstVariant = InstUnion.CreateVariant(GetName(), _TagOrdinal);
    InstVariant.SetPrototypeDefinition(static_cast<const CUnionVariant&>(*GetPrototypeDefinition()));

    const CDataDefinition& Payload = *_PayloadField;
    TSRef<CDataDefinition> InstPayload = TSRef<CDataDefinition>::New(Payload.GetName(), InstUnion);
    if (const CTypeBase* NegativeType = Payload._NegativeType)
    {
        InstPayload->_NegativeType = SemanticTypeUtils::Substitute(*NegativeType, ETypePolarity::Negative, Substitutions);
    }
    if (const CTypeBase* PositiveType = Payload.GetType())
    {
        InstPayload->SetType(SemanticTypeUtils::Substitute(*PositiveType, ETypePolarity::Positive, Substitutions));
    }
    InstVariant._PayloadField = InstPayload;

    if (_ConstructorType)
    {
        const CTypeBase* InstConstructorType = SemanticTypeUtils::Substitute(*_ConstructorType, ETypePolarity::Positive, Substitutions);
        InstVariant._ConstructorType = &InstConstructorType->GetNormalType().AsChecked<CFunctionType>();
    }

    CreateNegativeDefinition(InstNegativeScope);
}

void CUnionVariant::CreateNegativeDefinition(CScope& NegativeScope) const
{
    CUnion& NegativeUnion = static_cast<CUnion&>(NegativeScope);
    CUnionVariant& NegativeVariant = NegativeUnion.CreateVariant(GetName(), _TagOrdinal);
    NegativeVariant.SetPrototypeDefinition(static_cast<const CUnionVariant&>(*GetPrototypeDefinition()));
    NegativeVariant._PayloadField = TSRef<CDataDefinition>::New(_PayloadField->GetName(), NegativeUnion);
}

//=======================================================================================
// CUnion
//=======================================================================================

CUnion::CUnion(const CSymbol& Name, CScope& EnclosingScope, CUnion* Generalized, TArray<STypeVariableSubstitution>&& TypeVariableSubstitutions)
    : CDefinition(StaticDefinitionKind, EnclosingScope, Name)
    , CLogicalScope(CScope::EKind::Union, &EnclosingScope, EnclosingScope.GetProgram())
    , TParametricNominalType(ETypeKind::Union, EnclosingScope.GetProgram(), Generalized ? Generalized : this, Move(TypeVariableSubstitutions))
{
    _OwnedNegative = TUPtr<CUnion>::New(this);
    _Negative = _OwnedNegative.Get();
}

CUnion::CUnion(CUnion* PositiveUnion)
    : CDefinition(StaticDefinitionKind, PositiveUnion->_EnclosingScope, PositiveUnion->GetName())
    , CLogicalScope(CScope::EKind::Union, PositiveUnion->GetParentScope(), PositiveUnion->GetProgram())
    , TParametricNominalType(ETypeKind::Union, PositiveUnion->GetProgram(), PositiveUnion)
{}

CUnionVariant& CUnion::CreateVariant(const CSymbol& VariantName, int32_t TagOrdinal)
{
    TSRef<CUnionVariant> NewVariant = TSRef<CUnionVariant>::New(*this, VariantName, TagOrdinal);
    CUnionVariant& Variant = *NewVariant;
    _VariantsByName.Insert(VariantName, &Variant);
    _Variants.Add(NewVariant);
    AddDefinitionToLogicalScope(Move(NewVariant));
    return Variant;
}

CUnionVariant* CUnion::FindVariant(const CSymbol& Name) const
{
    if (CUnionVariant* const* Found = _VariantsByName.Find(Name)) { return *Found; }
    return nullptr;
}

CUTF8String CUnion::AsCode() const
{
    return GetName().AsString();
}

void CUnion::SetAstNode(CExprUnionDefinition* AstNode) { CDefinition::SetAstNode(AstNode); }
CExprUnionDefinition* CUnion::GetAstNode() const { return static_cast<CExprUnionDefinition*>(CDefinition::GetAstNode()); }
void CUnion::SetIrNode(CExprUnionDefinition* AstNode) { CDefinition::SetIrNode(AstNode); }
CExprUnionDefinition* CUnion::GetIrNode(bool bForce) const { return static_cast<CExprUnionDefinition*>(CDefinition::GetIrNode(bForce)); }

SAccessLevel CUnion::GetDefaultDefinitionAccessLevel() const { return SAccessLevel::EKind::Public; }

CUnion::EUnionOpenness CUnion::GetOpenness() const
{
    const bool bHasOpen = GetEffectAttributable().HasAttributeClass(GetProgram()._openClass, GetProgram());

    if (bHasOpen)
    {
        const bool bHasClosed = GetEffectAttributable().HasAttributeClass(GetProgram()._closedClass, GetProgram());
        return bHasClosed ? EUnionOpenness::Invalid : EUnionOpenness::Open;
    }

    return EUnionOpenness::Closed;
}

SmallDefinitionArray CUnion::FindTypeMember(const CSymbol& Name, EMemberOrigin Origin, const SQualifier& Qualifier, CVisitSet& VisitSet) const
{
    return CLogicalScope::FindDefinitions(Name, Origin, Qualifier, nullptr, VisitSet);
}

EComparability CUnion::GetComparability() const
{
    if (bIsComparing)
    {
        return EComparability::ComparableAndHashable;
    }
    bIsComparing = true;

    bool bAllPayloadsAreHashable = true;
    for (const TSRef<CUnionVariant>& Variant : _Variants)
    {
        const CTypeBase* PayloadType = Variant->GetPayloadField()->GetType();
        if (PayloadType->GetNormalType().GetKind() == ETypeKind::Void) { continue; }
        switch (Variant->GetPayloadField()->GetType()->GetNormalType().GetComparability())
        {
            case EComparability::Incomparable:          bIsComparing = false; return EComparability::Incomparable;
            case EComparability::Comparable:            bAllPayloadsAreHashable = false; break;
            case EComparability::ComparableAndHashable: break;
            default: ULANG_UNREACHABLE();
        }
    }

    bIsComparing = false;
    return bAllPayloadsAreHashable ? EComparability::ComparableAndHashable : EComparability::Comparable;
}

bool CUnion::IsPersistable() const
{
    return GetEffectAttributable().HasAttributeClassHack(GetProgram()._persistableClass, GetProgram());
}

const CNormalType& CInstantiatedUnion::CreateNormalType() const
{
    if (CUnion* InstUnion = _Union->Instantiate(GetPolarity(), GetSubstitutions()))
    {
        return *InstUnion;
    }
    return *_Union;
}

static CUnion* InstantiatePositiveUnion(const CUnion& Union, const TArray<STypeVariableSubstitution>& Substitutions)
{
    if (Union.GetParentScope()->GetKind() != CScope::EKind::Function)
    {
        return nullptr;
    }

    TArray<STypeVariableSubstitution> InstTypeVariables;
    InstTypeVariables.Reserve(Union._TypeVariableSubstitutions.Num());
    for (const STypeVariableSubstitution& TypeVariable : Union._TypeVariableSubstitutions)
    {
        const CTypeBase* NegativeType = SemanticTypeUtils::Substitute(*TypeVariable._NegativeType, ETypePolarity::Negative, Substitutions);
        const CTypeBase* PositiveType = SemanticTypeUtils::Substitute(*TypeVariable._PositiveType, ETypePolarity::Positive, Substitutions);
        InstTypeVariables.Add({ TypeVariable._TypeVariable, NegativeType, PositiveType });
    }

    CUnion* const Generalized = Union._Generalized;
    if (CUnion* const InstUnion = Generalized->_Instantiations.Find(CUnion::Key{ InstTypeVariables }))
    {
        return InstUnion;
    }

    int32_t I = Generalized->_Instantiations.AddNew(
        Union.GetName(),
        *Union.GetParentScope(),
        Generalized,
        Move(InstTypeVariables));
    CUnion* InstUnion = Generalized->_Instantiations[I];

    Union.InstantiateMembers(*InstUnion, *InstUnion->_Negative, *InstUnion, Substitutions);

    return InstUnion;
}

CUnion* CUnion::Instantiate(ETypePolarity Polarity, const TArray<STypeVariableSubstitution>& Substitutions) const
{
    switch (Polarity)
    {
    case ETypePolarity::Negative:
        if (CUnion* InstUnion = InstantiatePositiveUnion(*_Negative, Substitutions))
        {
            return InstUnion->_Negative;
        }
        return nullptr;
    case ETypePolarity::Positive: return InstantiatePositiveUnion(*this, Substitutions);
    default: ULANG_UNREACHABLE();
    }
}

}