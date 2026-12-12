// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
// uLang Compiler Public API

#pragma once
#include "Compiler/Legacy/VerseLegacyPrelude.h"

#include "uLang/Common/Containers/Array.h"
#include "uLang/Common/Containers/UniquePointer.h"
#include "uLang/Common/Containers/UniquePointerSet.h"
#include "Compiler/Legacy/Semantics/SemanticTypes.h"

namespace VerseLegacy
{
/**
 * State shared by nominal types that may be parametric: classes (including structs and interfaces) and unions.
 * The generalized type owns its instantiations, and each positive type owns its negative-polarity counterpart.
 **/
template <typename TDerived>
class TParametricNominalType : public CNominalType
{
public:
    TDerived* _Generalized;

    TArray<STypeVariableSubstitution> _TypeVariableSubstitutions;

    struct Key final
    {
        const TArray<STypeVariableSubstitution>& _TypeVariableSubstitutions;

        friend bool operator==(const Key& Left, const Key& Right) { return Left._TypeVariableSubstitutions == Right._TypeVariableSubstitutions; }
        friend bool operator!=(const Key& Left, const Key& Right) { return Left._TypeVariableSubstitutions != Right._TypeVariableSubstitutions; }
        friend bool operator<(const Key& Left, const Key& Right)  { return Left._TypeVariableSubstitutions < Right._TypeVariableSubstitutions; }
    };

    operator Key() const { return { _TypeVariableSubstitutions }; }

    TURefSet<TDerived, Key> _Instantiations;

    TUPtr<TDerived> _OwnedNegative;

    TDerived* _Negative{nullptr};

    bool IsPositiveType() const { return !!_OwnedNegative; }

    bool IsParametric() const
    {
        return !!(IsPositiveType() ? _TypeVariableSubstitutions : _Negative->_TypeVariableSubstitutions).Num();
    }

protected:
    // Positive type. The derived constructor creates the negative counterpart once it is fully constructed.
    TParametricNominalType(ETypeKind Kind, CSemanticProgram& Program, TDerived* Generalized, TArray<STypeVariableSubstitution>&& TypeVariableSubstitutions)
        : CNominalType(Kind, Program)
        , _Generalized(Generalized)
        , _TypeVariableSubstitutions(Move(TypeVariableSubstitutions))
    {
    }

    // Negative counterpart of Positive.
    TParametricNominalType(ETypeKind Kind, CSemanticProgram& Program, TDerived* Positive)
        : CNominalType(Kind, Program)
        , _Generalized(Positive->_Generalized)
        , _Negative(Positive)
    {
    }
};
}
