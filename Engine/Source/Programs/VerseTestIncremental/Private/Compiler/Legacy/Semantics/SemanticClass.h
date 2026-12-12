// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// uLang Compiler Public API

#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "Compiler/Legacy/Semantics/ClassKind.h"
#include "uLang/Common/Containers/UniquePointer.h"
#include "uLang/Common/Containers/UniquePointerArray.h"
#include "uLang/Common/Containers/UniquePointerSet.h"
#include "Compiler/Legacy/Semantics/Definition.h"
#include "Compiler/Legacy/Semantics/Effects.h"
#include "Compiler/Legacy/Semantics/ParametricNominalType.h"
#include "Compiler/Legacy/Semantics/Attributable.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"
#include "Compiler/Legacy/Semantics/SemanticScope.h"
#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Containers/Map.h"
#include "uLang/Common/Containers/RangeView.h"

#include "Containers/ArrayView.h"

#define UE_API 

namespace VerseLegacy
{
class CClass;
class CExprCodeBlock;
class CExprClassDefinition;
class CSemanticProgram;
class CVisitSet;

/**
 *  Unified representation of a class, interface, or struct; distinguished by _ClassKind.
 **/
class CClass : public CDefinition, public TParametricNominalType<CClass>, public CLogicalScope
{
public:
    static const ETypeKind StaticTypeKind = ETypeKind::Class;
    static const CDefinition::EKind StaticDefinitionKind = CDefinition::EKind::Class;

    //~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
    // Public data
    const EClassKind _ClassKind;
    CClass* _Superclass{nullptr};

    TArray<CClass*> _SuperInterfaces;

    // Struct containing a class and the version the class is available at from the perspective of this enclosing class
    struct SClassAtVersion
    {
        CClass* _Class;

        // The lowest UploadedAtFNVersion where the class is visible.
        // Computed as the maximum version along each unique inheritance chain then
        // accumulated as a minimum across all paths for each unique type. This resolves
        // diamond inheritance of super types that are exposed under different versions as
        // the earliest version for each unique type.
        uint64_t _AvailableAtVersion;
    };

    // Analysis of a class's inheritance closure: the class itself, followed by every class and interface it transitively inherits
    // (through the superclass chain and super-interface edges).
    // If the inheritance was cyclic through the original CClass, _bCyclic=true and _OriginalAndInherited holds only the class itself.
    struct SInheritanceClosure
    {
        // This CClass first (version 0), then all transitively inherited classes and interfaces,
        // sorted in ascending order by _AvailableAtVersion such that views into the inheritance chain at a given
        // version are simply a slice of the array.
        TArray<SClassAtVersion> _OriginalAndInherited;
        bool _bCyclic = false;                 // Whether a cycle back through the analyzed class was found while building the closure.
    };

    SEffectSet _ConstructorEffects;

    // Attributes on the class macro, like "class<unique>" (accessed via the generalized type).
    CAttributable _EffectAttributable;
    TOptional<SAccessLevel> _ConstructorAccessLevel;

    // Kept alive via IrNode's (CExprClassDefinition) Members field.
    // We don't hold a shared reference to this because the Ir tree has to be
    // destroyed before the AST.
    TArray<CExprCodeBlock*> _IrBlockClauses;

    // Specific versions that this class's direct super-types are available for as defined by
    // @available attributes on the super-type expression.
    //
    // Keyed on the super type's generalized class. Queries to this map are normlalized through
    // the queried class's generalized type such that both both polarities are covered by one entry.
    // Absent classes are assumed unconditionally available.
    TMap<const CClass*, uint64_t> _SuperTypeAvailableAtVersions;

    //~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
    // Methods

    // Construct a positive class. Automatically creates the negative-polarity counterpart.
    UE_API CClass(
        EClassKind ClassKind,
        CScope& EnclosingScope,
        const CSymbol& Name,
        CClass* Superclass,
        TArray<CClass*>&& SuperInterfaces,
        SEffectSet ConstructorEffects,
        CClass* Generalized,
        TArray<STypeVariableSubstitution>&& TypeVariableSubstitutions = {});

    // Construct a negative class from a positive class
    UE_API explicit CClass(CClass* PositiveClass);

    using CTypeBase::GetProgram;

    UE_API const CTypeType* GetTypeType(const CScope* ReferencingScope = nullptr) const;

    void SetSuperclass(CClass* Superclass)
    {
        ULANG_ASSERTF(!Superclass || IsClass(), "Only classes may have a superclass");
        _Superclass = Superclass;
    }

    /// Is this type the same as or a subtype of the given type (through its superclass chain
    /// and the interfaces it implements)?
    UE_API bool IsSubtypeOf(const CClass& Type) const;

    // The inheritance closure, computed from the direct super edges on first use and cached. Asserts
    // if queried before this class and every class it inherits have initialized inheritance
    // (SetInheritanceInitialized) -- only then are all the super edges it walks final, so the cache
    // stays correct.
    UE_API const SInheritanceClosure& GetOrComputeInheritanceClosure() const;

    // Mark this class's direct super edges (_Superclass/_SuperInterfaces) as final. A subtype query
    // (which builds and caches the inheritance closure) must not run before this.  Kept by the
    // generalized class alone, whose instantiations substitute their super edges from it.
    UE_API void SetInheritanceInitialized();
    bool IsInheritanceInitialized() const
    {
        ULANG_ASSERT(_Generalized == this);
        return _bInheritanceInitialized;
    }

    // Mark the override links of this class's members (see
    // `CDefinition::GetOverriddenDefinition`) as final.  The semantic
    // analyzer's `LinkOverrides` does so after linking the classes this class
    // inherits.  Kept by the generalized class alone, whose instantiations
    // copy their links from it.
    UE_API void SetOverridesLinked() const;
    bool AreOverridesLinked() const
    {
        ULANG_ASSERT(_Generalized == this);
        return _bOverridesLinked;
    }

    // Mark the members of this class as all registered.  Whoever creates the
    // class does so once it has added them.  Kept by the generalized class
    // alone, whose instantiations copy their members from it.
    UE_API void SetMembersAdded() const;
    bool AreMembersAdded() const
    {
        ULANG_ASSERT(_Generalized == this);
        return _bMembersAdded;
    }

    // Mark the effect attributes of this class, e.g. `abstract`, as analyzed.
    // Until then, one is recognized by its plain name alone (see
    // `HasAttributeClassHack`).  Whoever creates the class does so once they
    // are, the semantic analyzer at `Deferred_AttributeClassAttributes`.
    // Kept by the generalized class alone, whose instantiations share them.
    UE_API void SetEffectAttributesAnalyzed() const;
    bool AreEffectAttributesAnalyzed() const
    {
        ULANG_ASSERT(_Generalized == this);
        return _bEffectAttributesAnalyzed;
    }

    // The interfaces this type satisfies -- the interface entries of the inheritance closure, i.e. this
    // type itself if it is an interface, plus every transitively inherited interface.
    UE_API TArray<CClass*> GetImplementedInterfaces() const;

    // Retrieve an array of the unique set of super-types for this class at the specified version.
    // Always returns this class plus any super-class and interface reachable through references to
    // super-types that are available at UploadedAtFNVersion.
    UE_API TArrayView<const SClassAtVersion> GetInheritanceClosureAtVersion(uint64_t UploadedAtFNVersion) const;

    // Version-aware variant of GetImplementedInterfaces that returns only the interfaces retrieved from
    // GetInheritanceClosureAtVersion.
    UE_API TArray<CClass*> GetImplementedInterfaces(uint64_t UploadedAtFNVersion) const;

    // Record that this class's reference to the direct super-type SuperType only exists for packages
    // uploaded at Version or later.
    UE_API void SetSuperTypeAvailableAtVersion(const CClass& SuperType, uint64_t Version);

    // Retrieve the version at which the specified super-type becomes available (0 if it is always available).
    // SuperType must be a direct super-type of this class.
    UE_API uint64_t GetSuperTypeAvailableAtVersion(const CClass& SuperType) const;

    // Check whether SuperType is visible as a direct super-type to this class at the given version.
    UE_API bool IsSuperTypeAvailable(const CClass& SuperType, uint64_t UploadedAtFNVersion) const;

    // Retrieve this class's super class if it is visible to the specified version, null otherwise.
    UE_API CClass* GetAvailableSuperclass(uint64_t UploadedAtFNVersion) const;

    // Is this a class (rather than an interface or struct)?
    bool IsClass() const { return _ClassKind == EClassKind::Class; }

    // Is this an interface?
    bool IsInterface() const { return _ClassKind == EClassKind::Interface; }

    /// Is this class a struct?
    bool IsStruct() const { return _ClassKind == EClassKind::Struct; }

    EClassKind GetClassKind() const { return _ClassKind; }

    bool IsNative() const { return _Generalized->CDefinition::IsNative(); }

    bool IsNativeRepresentation() const;

    UE_API bool IsAbstract() const;

    UE_API bool IsPersistent() const;

    UE_API bool IsModuleScopedVarWeakMapKey() const;

    /// Does this class itself carry @predicts_compatible? Not inherited: each <native> class must opt in.
    UE_API bool IsPredictsCompatible() const;

    UE_API bool IsUnique() const;

    UE_API bool HasOrInheritsVar() const;

    /// Does this class hold a concrete attribute?  Note that this plays no role
    /// in the type system (see `ETypeConstraintFlags::Concrete`).
    UE_API bool HasConcreteAttribute() const;

    /// Does this class hold the effect attribute `AttributeClass`?  Until its
    /// effect attributes are analyzed (see `AreEffectAttributesAnalyzed`),
    /// one is recognized by its plain name alone (see
    /// `HasAttributeClassHack`), and one named otherwise, e.g. qualified or
    /// through an alias, goes unnoticed.
    UE_API bool HasEffectAttributeClass(const CClass* AttributeClass) const;

    /// Is this class concrete (see `IsConcrete`), and marked so, itself or
    /// through a class it inherits holding a concrete attribute?
    UE_API bool IsMarkedConcrete() const;

    /// May this class be constructed as `t{}`?  It may if it is not an
    /// interface, not abstract, and every data member (including inherited
    /// ones and those of implemented interfaces) has an initializer.  Not
    /// concrete until the inheritance of this class and every class it
    /// inherits is initialized and their members are all registered (see
    /// `AreMembersAdded`), nor until this class's effect attributes are
    /// analyzed (see `AreEffectAttributesAnalyzed`), before which an
    /// `abstract` named otherwise than plainly may yet go unnoticed.  A
    /// negative result is provisional until the overrides of the classes are
    /// linked (see `AreOverridesLinked`), before which an uninitialized data
    /// member overridden by an initialized one may yet go unnoticed.  The
    /// result is cached once final.
    UE_API bool IsConcrete() const;

    /// May this class be the target of a dynamic cast?  It may if it is a
    /// class or interface (not a struct or an attribute) that is not
    /// parametric, as type arguments are not available at runtime.  Only
    /// meaningful once the class's superclasses are known.
    UE_API bool IsCastable() const;

    /// Does this class hold a castable attribute?  Note that this plays no role
    /// in the type system (see `ETypeConstraintFlags::Castable`).
    UE_API bool HasCastableAttribute() const;

    /// Does this class hold a <final_super_base> attribute?
    UE_API bool HasFinalSuperBaseAttribute() const;
    
    /// Does this class hold a <final_super> attribute?
    UE_API bool HasFinalSuperAttribute() const;

    // CScope interface
    virtual CSymbol GetScopeName() const override { return CNamed::GetName(); }
    virtual const CTypeBase* ScopeAsType() const override { return this; }
    virtual const CDefinition* ScopeAsDefinition() const override { return this; }
    UE_API virtual SAccessLevel GetDefaultDefinitionAccessLevel() const override;
    virtual CScope* GetNegativeScope() const override { return _Negative; }

    // CLogicalScope interface.
    UE_API virtual SmallDefinitionArray FindDefinitions(
        const CSymbol& Name,
        EMemberOrigin Origin,
        const SQualifier& Qualifier,
        const CAstPackage* ContextPackage,
        CVisitSet& VisitSet) const override;

    UE_API virtual void ForAllDefinitions(
        EMemberOrigin Origin,
        const TFunction<void(const CDefinition&)>& Functor,
        CVisitSet& VisitSet) const override;

    // CTypeBase interface.
    UE_API virtual CUTF8String AsCodeRecursive(ETypeSyntaxPrecedence OuterPrecedence, TArray<const CFlowType*>& VisitedFlowTypes, bool bLinkable, ETypeStringFlag Flag) const override;
    UE_API virtual SmallDefinitionArray FindInstanceMember(const CSymbol& Name, EMemberOrigin Origin, const SQualifier& Qualifier, const CAstPackage* ContextPackage, CVisitSet& VisitSet) const override;
    UE_API virtual EComparability GetComparability() const override;
    UE_API EComparability GetComparability(CVisitSet&) const;
    UE_API bool IsPersistable() const override;
    UE_API virtual void SetRevision(SemanticRevision Revision) override;
    virtual bool CanBeCustomAccessorDataType() const override { return true; }
    UE_API virtual bool CanBePredictsVarDataType(const CDataDefinition& DataDefinition) const override;

    // CNominalType interface.
    virtual const CDefinition* Definition() const override { return _Generalized; }

    const CAttributable& GetAttributes() const { return Definition()->CDefinition::GetAttributes(); }
    CAttributable& GetAttributes() { return const_cast<CDefinition*>(Definition())->CDefinition::GetAttributes(); }

    const CAttributable& GetEffectAttributable() const { return _Generalized->_EffectAttributable; }

    const CClass* GetSuperClass() const { return _Superclass; }

    UE_API bool IsPersonaConstructible() const;

    /// May this class be instantiated from `Scope`?
    UE_API bool IsConstructorAccessibleFrom(const CScope& Scope) const;

    SAccessLevel DerivedConstructorAccessLevel() const
    {
        return _Generalized->_ConstructorAccessLevel.Get(SAccessLevel::EKind::Public);
    }

    // CDefinition interface.
    UE_API void SetAstNode(CExprClassDefinition* AstNode);
    UE_API CExprClassDefinition* GetAstNode() const;

    UE_API void SetIrNode(CExprClassDefinition* AstNode);
    UE_API CExprClassDefinition* GetIrNode(bool bForce = false) const;

    virtual const CLogicalScope* DefinitionAsLogicalScopeNullable() const override { return this; }

    UE_API TArray<TSRef<CExpressionBase>> FindMembersWithPredictsAttribute(bool bIncludeSupers = false) const;

    bool IsPersistenceCompatConstraint() const override { return _bPersistenceCompatConstraint; }

    UE_API void MarkPersistenceCompatConstraint() const;

    bool IsEntitlementCompatConstraint() const override { return _bEntitlementCompatConstraint; }

    UE_API void MarkEntitlementCompatConstraint() const;

    // Instantiate this type at the given polarity.
    UE_API CClass* Instantiate(ETypePolarity Polarity, const TArray<STypeVariableSubstitution>& Substitutions) const;

private:
    mutable TOptional<SInheritanceClosure> _InheritanceClosure;

    // Whether this class's direct super edges (_Superclass/_SuperInterfaces) are final and won't
    // change. Set via SetInheritanceInitialized on the generalized class alone.
    bool _bInheritanceInitialized{false};

    // Whether the override links of this class's members are final.  Set via
    // SetOverridesLinked on the generalized class alone.
    mutable bool _bOverridesLinked{false};

    // Whether the members of this class are all registered.  Set via
    // SetMembersAdded on the generalized class alone.
    mutable bool _bMembersAdded{false};

    // Whether the effect attributes of this class are analyzed.  Set via
    // SetEffectAttributesAnalyzed on the generalized class alone.
    mutable bool _bEffectAttributesAnalyzed{false};

    // `IsConcrete`, once final (see there).
    mutable TOptional<bool> _bConcrete;

    mutable bool _bPersistenceCompatConstraint{false};
    mutable bool _bEntitlementCompatConstraint{false};

    // Set while GetComparability or CanBePredictsVarDataType visits the data members of this struct, so that a
    // struct that contains itself, such as `s := struct{ A:[]s }`, is visited once. Such a struct is rejected, but these
    // can be called before the error is reported.
    mutable bool _bComparabilityInProgress{false};
    mutable bool _bPredictsVarDataTypeInProgress{false};
};

class CInstantiatedClass : public CInstantiatedType
{
public:
    CInstantiatedClass(CSemanticProgram& Program, const CClass& Class, ETypePolarity Polarity, TArray<STypeVariableSubstitution> Arguments)
        : CInstantiatedType(Program, Polarity, Move(Arguments))
        , _Class(&Class)
    {
    }

    virtual bool CanBeCustomAccessorDataType() const override { return !_Class->IsInterface(); };

protected:
    UE_API virtual const CNormalType& CreateNormalType() const override;

private:
    const CClass* _Class;
};

}  // namespace uLang

#undef UE_API
