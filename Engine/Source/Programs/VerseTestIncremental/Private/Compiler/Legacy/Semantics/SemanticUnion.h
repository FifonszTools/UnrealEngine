// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// uLang Compiler Public API

#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Common.h"
#include "uLang/Common/Containers/UniquePointer.h"
#include "uLang/Common/Containers/UniquePointerSet.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/MemberOrigin.h"
#include "Compiler/Legacy/Semantics/ParametricNominalType.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"
#include "Compiler/Legacy/Semantics/SmallDefinitionArray.h"
#include "Compiler/Legacy/Semantics/VisitSet.h"

#define UE_API 

namespace VerseLegacy
{
class CUnion;
class CDataDefinition;
class CExprUnionDefinition;
class CExprUnionVariant;

/**
 * A single variant of a discriminated union.
 **/
class CUnionVariant : public CDefinition
{
public:
    static constexpr CDefinition::EKind StaticDefinitionKind = CDefinition::EKind::UnionVariant;

    CUnion* _Union{nullptr};
    int32_t _TagOrdinal{-1};
    TSPtr<CDataDefinition> _PayloadField;

    // Static type of a first-class reference to this variant; built in Deferred_PropagateAttributes.
    const CFunctionType* _ConstructorType{nullptr};

    UE_API CUnionVariant(CUnion& Union, const CSymbol& Name, int32_t TagOrdinal);

    const TSPtr<CDataDefinition>& GetPayloadField() const { return _PayloadField; }

    UE_API CUTF8String AsCode() const;

    // CDefinition interface.
    UE_API void SetAstNode(CExprUnionVariant* AstNode);
    UE_API CExprUnionVariant* GetAstNode() const;
    UE_API void SetIrNode(CExprUnionVariant* AstNode);
    UE_API CExprUnionVariant* GetIrNode(bool bForce = false) const;
    UE_API virtual void InstantiateDefinition(CScope& InstPositiveScope, CScope& InstNegativeScope, const CNormalType& InstType, const TArray<STypeVariableSubstitution>& Substitutions) const override;
    UE_API virtual void CreateNegativeDefinition(CScope& NegativeScope) const override;
    void SetPrototypeDefinition(const CUnionVariant& PrototypeDefinition) { CDefinition::SetPrototypeDefinition(PrototypeDefinition); }
    UE_API virtual bool IsPersistenceCompatConstraint() const override;
    virtual bool IsEntitlementCompatConstraint() const override { return false; }
};

/**
 * Discriminated union type.
 **/
class CUnion : public CDefinition, public CLogicalScope, public TParametricNominalType<CUnion>
{
public:
    static const ETypeKind StaticTypeKind = ETypeKind::Union;
    static const CDefinition::EKind StaticDefinitionKind = CDefinition::EKind::Union;

    CAttributable _EffectAttributable;

    // Construct a positive union. Automatically creates the negative-polarity counterpart.
    UE_API CUnion(const CSymbol& Name, CScope& EnclosingScope, CUnion* Generalized = nullptr, TArray<STypeVariableSubstitution>&& TypeVariableSubstitutions = {});
    // Construct a negative union from a positive union.
    UE_API explicit CUnion(CUnion* PositiveUnion);

    UE_API CUnionVariant& CreateVariant(const CSymbol& VariantName, int32_t TagOrdinal);
    const TArray<TSRef<CUnionVariant>>& GetVariants() const { return _Variants; }
    UE_API CUnionVariant* FindVariant(const CSymbol& Name) const;
    int32_t GetVariantCount() const { return _Variants.Num(); }

    UE_API CUTF8String AsCode() const;

    // CDefinition interface.
    UE_API void SetAstNode(CExprUnionDefinition* AstNode);
    UE_API CExprUnionDefinition* GetAstNode() const;
    UE_API void SetIrNode(CExprUnionDefinition* AstNode);
    UE_API CExprUnionDefinition* GetIrNode(bool bForce = false) const;
    virtual bool IsPersistenceCompatConstraint() const override { return IsPersistable(); }
    virtual bool IsEntitlementCompatConstraint() const override { return false; }

    // Attributes on the union macro, like "union<open>" (accessed via the generalized type).
    const CAttributable& GetEffectAttributable() const { return _Generalized->_EffectAttributable; }
    // Instantiate this type at the given polarity.
    UE_API CUnion* Instantiate(ETypePolarity Polarity, const TArray<STypeVariableSubstitution>& Substitutions) const;

    // CScope / CLogicalScope.
    virtual CSymbol GetScopeName() const override { return GetName(); }
    virtual CScope* GetNegativeScope() const override { return _Negative; }
    virtual const CTypeBase* ScopeAsType() const override { return this; }
    virtual const CDefinition* ScopeAsDefinition() const override { return this; }
    virtual const CLogicalScope* DefinitionAsLogicalScopeNullable() const override { return this; }
    UE_API virtual SAccessLevel GetDefaultDefinitionAccessLevel() const override;

    // CTypeBase / CNominalType.
    using CTypeBase::GetProgram;
    UE_API virtual SmallDefinitionArray FindTypeMember(const CSymbol& Name, EMemberOrigin Origin, const SQualifier& Qualifier, CVisitSet& VisitSet) const override;
    virtual EComparability GetComparability() const override;
    virtual bool IsPersistable() const override;
    virtual bool CanBeCustomAccessorDataType() const override { return true; }
    virtual bool CanBePredictsVarDataType(const CDataDefinition& DataDefinition) const override { return false; }
    virtual const CDefinition* Definition() const override { return _Generalized; }

    bool IsOpen() const { return GetOpenness() == EUnionOpenness::Open; }
    bool IsClosed() const { return GetOpenness() == EUnionOpenness::Closed; }

    enum class EUnionOpenness
    {
        Closed,
        Open,
        Invalid,
    };

    UE_API EUnionOpenness GetOpenness() const;

    // Unions this one is being compared with by `AreDomainsDistinct` further up the stack, to stop recursive unions.
    mutable TArray<const CUnion*> _DistinctnessComparands;

private:
    mutable bool bIsComparing = false;
    TArray<TSRef<CUnionVariant>> _Variants;
    TMap<CSymbol, CUnionVariant*> _VariantsByName;

};

class CInstantiatedUnion : public CInstantiatedType
{
public:
    CInstantiatedUnion(CSemanticProgram& Program, const CUnion& Union, ETypePolarity Polarity, TArray<STypeVariableSubstitution> Arguments)
        : CInstantiatedType(Program, Polarity, Move(Arguments))
        , _Union(&Union)
    {
    }
    virtual bool CanBeCustomAccessorDataType() const override { return true; }
protected:
    UE_API virtual const CNormalType& CreateNormalType() const override;
private:
    const CUnion* _Union;
};

}

#undef UE_API
