// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/VersePath.h"
#include "Misc/GeneratedEnumeratorCount.h"
#include "NessBindCpp.h"
#include "NessBindUECore.h"
#include "NessCtti.h"
#include "NessTypename.h"
#include "Nodes/VerseCodeModelBlockClause.h"
#include "Nodes/VerseCodeModelClass.h"
#include "Nodes/VerseCodeModelField.h"
#include "Nodes/VerseCodeModelFunction.h"
#include "Nodes/VerseCodeModelValue.h"
#include "Nodes/VerseCodeModelVerseModule.h"
#include "Templates/SharedPointer.h"

#include <string_view>

namespace Ness
{

template <> struct TTypename< ::UE::Core::FVersePath> { inline static constexpr std::string_view DeclName = "VersePath"; };
template <> struct TTypename<TSharedRef<FVerseCodeModelField>> { inline static constexpr std::string_view DeclName = "FieldRef"; };
template <> struct TTypename<TSharedRef<FVerseCodeModelFunction>> { inline static constexpr std::string_view DeclName = "FunctionRef"; };
template <> struct TTypename<TSharedRef<FVerseCodeModelBlockClause>> { inline static constexpr std::string_view DeclName = "BlockClauseRef"; };
template <> struct TTypename<TSharedRef<FVerseCodeModelValue>> { inline static constexpr std::string_view DeclName = "ValueRef"; };
template <> struct TTypename<TSharedPtr<FVerseCodeModelValue>> { inline static constexpr std::string_view DeclName = "ValuePtr"; };
template <> struct TTypename<TSharedRef<const FVerseCodeModelValue>> { inline static constexpr std::string_view DeclName = "ConstValueRef"; };
template <> struct TTypename<TSharedPtr<const FVerseCodeModelValue>> { inline static constexpr std::string_view DeclName = "ConstValuePtr"; };
template <> struct TTypename<FVerseCodeModelArchetypeValue::FChild> { inline static constexpr std::string_view DeclName = "ArchetypeChild"; };
template <> struct TTypename<FVerseCodeModelMapValue::FEntry> { inline static constexpr std::string_view DeclName = "MapEntry"; };
template <> struct TTypename<FVerseCodeModelArrayValue::FElement> { inline static constexpr std::string_view DeclName = "ArrayElement"; };
template <> struct TTypename<FVerseCodeModelModulePath> { inline static constexpr std::string_view DeclName = "VerseCodeModelModulePath"; };
template <> struct TTypename<FVerseCodeModelAccessSpecifier> { inline static constexpr std::string_view DeclName = "VerseCodeModelAccessSpecifier"; };
template <> struct TTypename<FVerseCodeModelAccess> { inline static constexpr std::string_view DeclName = "VerseCodeModelAccess"; };
template <> struct TTypename<FVerseCodeModelEffectSet> { inline static constexpr std::string_view DeclName = "VerseCodeModelEffectSet"; };
template <> struct TTypename<FVerseCodeModelType> { inline static constexpr std::string_view DeclName = "VerseCodeModelType"; };
template <> struct TTypename<FVerseCodeModelClass> { inline static constexpr std::string_view DeclName = "VerseCodeModelClass"; };
template <> struct TTypename<FVerseCodeModelVerseModule> { inline static constexpr std::string_view DeclName = "VerseCodeModelVerseModule"; };
template <> struct TTypename<FVerseCodeModelField> { inline static constexpr std::string_view DeclName = "VerseCodeModelField"; };
template <> struct TTypename<FVerseCodeModelFunction> { inline static constexpr std::string_view DeclName = "VerseCodeModelFunction"; };
template <> struct TTypename<FVerseCodeModelBlockClause> { inline static constexpr std::string_view DeclName = "VerseCodeModelBlockClause"; };
template <> struct TTypename<FVerseCodeModelValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelValue"; };
template <> struct TTypename<FVerseCodeModelDefaultValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelDefaultValue"; };
template <> struct TTypename<FVerseCodeModelLogicValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelLogicValue"; };
template <> struct TTypename<FVerseCodeModelIntValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelIntValue"; };
template <> struct TTypename<FVerseCodeModelFloatValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelFloatValue"; };
template <> struct TTypename<FVerseCodeModelRational> { inline static constexpr std::string_view DeclName = "VerseCodeModelRational"; };
template <> struct TTypename<FVerseCodeModelRationalValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelRationalValue"; };
template <> struct TTypename<FVerseCodeModelChar8Value> { inline static constexpr std::string_view DeclName = "VerseCodeModelChar8Value"; };
template <> struct TTypename<FVerseCodeModelChar32Value> { inline static constexpr std::string_view DeclName = "VerseCodeModelChar32Value"; };
template <> struct TTypename<FVerseCodeModelStringValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelStringValue"; };
template <> struct TTypename<FVerseCodeModelArchetypeValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelArchetypeValue"; };
template <> struct TTypename<FVerseCodeModelArrayValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelArrayValue"; };
template <> struct TTypename<FVerseCodeModelOptionValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelOptionValue"; };
template <> struct TTypename<FVerseCodeModelTupleValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelTupleValue"; };
template <> struct TTypename<FVerseCodeModelMapValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelMapValue"; };
template <> struct TTypename<FVerseCodeModelAssetValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelAssetValue"; };
template <> struct TTypename<FVerseCodeModelReferenceValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelReferenceValue"; };
template <> struct TTypename<FVerseCodeModelExpressionValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelExpressionValue"; };
template <> struct TTypename<FVerseCodeModelUnsupportedValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelUnsupportedValue"; };
template <> struct TTypename<FVerseCodeModelUnknownDefaultValue> { inline static constexpr std::string_view DeclName = "VerseCodeModelUnknownDefaultValue"; };

} // namespace Ness

NESS_REFLECT_ENUM(, EVerseCodeModelClassKind, Class, Interface, Struct);
static_assert(EVerseCodeModelClassKind_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelClassKind>, "EVerseCodeModelClassKind gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelClassAuthorship, Authored, Generated);
static_assert(EVerseCodeModelClassAuthorship_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelClassAuthorship>, "EVerseCodeModelClassAuthorship gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelClassSpecifier, Abstract, Unique, Final, FinalSuper, FinalSuperBase, Concrete, Castable, Persistable, Count);
static_assert(EVerseCodeModelClassSpecifier_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelClassSpecifier>, "EVerseCodeModelClassSpecifier gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelEffect, Computes, Transacts, Reads, Writes, Allocates, Decides, Suspends, Predicts, Count);
static_assert(EVerseCodeModelEffect_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelEffect>, "EVerseCodeModelEffect gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelMemberOrigin, Declared, Override);
static_assert(EVerseCodeModelMemberOrigin_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelMemberOrigin>, "EVerseCodeModelMemberOrigin gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelMemberSpecifier, Final, Count);
static_assert(EVerseCodeModelMemberSpecifier_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelMemberSpecifier>, "EVerseCodeModelMemberSpecifier gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelAccess, Public, Internal, Protected, Private, Scoped, EpicInternal, Count);
static_assert(EVerseCodeModelAccess_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelAccess>, "EVerseCodeModelAccess gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelWriteIntent, Keep, Insert, Remove, Rewrite);
static_assert(EVerseCodeModelWriteIntent_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelWriteIntent>, "EVerseCodeModelWriteIntent gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelFieldStorage, Value, Var);
static_assert(EVerseCodeModelFieldStorage_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelFieldStorage>, "EVerseCodeModelFieldStorage gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelFieldInitializer, Declared, Missing);
static_assert(EVerseCodeModelFieldInitializer_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelFieldInitializer>, "EVerseCodeModelFieldInitializer gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelTypeKind, Unsupported, Logic, Int, Float, Rational, String, Char8, Char32, Named, Array, Option, Subtype, Tuple, Map);
static_assert(EVerseCodeModelTypeKind_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelTypeKind>, "EVerseCodeModelTypeKind gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelTypeFormer, Array, Option, Subtype);
static_assert(EVerseCodeModelTypeFormer_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelTypeFormer>, "EVerseCodeModelTypeFormer gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelSubtypeConstraint, None, Castable, Concrete, CastableConcrete);
static_assert(EVerseCodeModelSubtypeConstraint_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelSubtypeConstraint>, "EVerseCodeModelSubtypeConstraint gained an enumerator: list it in the reflection above.");

NESS_REFLECT_ENUM(, EVerseCodeModelFunctionImplementation, Declared, Missing, Native);
static_assert(EVerseCodeModelFunctionImplementation_Ctti::NumEnumerators == UE::GeneratedEnumeratorCount<EVerseCodeModelFunctionImplementation>, "EVerseCodeModelFunctionImplementation gained an enumerator: list it in the reflection above.");

NESS_REFLECT_STRUCT(, FVerseCodeModelRational, void, Numerator, Denominator);
static_assert(sizeof(FVerseCodeModelRational) == 16 && alignof(FVerseCodeModelRational) == 8, "FVerseCodeModelRational changed layout: reflect any member it gained above, then update this size and bump Framing::Version.");

NESS_REFLECT_STRUCT(, FVerseCodeModelSupertype, void, Type, WriteIntent);
static_assert(sizeof(FVerseCodeModelSupertype) == 80 && alignof(FVerseCodeModelSupertype) == 8, "FVerseCodeModelSupertype changed layout: reflect any member it gained above, then update this size and bump Framing::Version.");

NESS_REFLECT_STRUCT(, FVerseCodeModelAttribute, void, VersePath, ClassVersePath, Argument, Value, bReplacesSource);
static_assert(sizeof(FVerseCodeModelAttribute) == 72 && alignof(FVerseCodeModelAttribute) == 8, "FVerseCodeModelAttribute changed layout: reflect any member it gained above, then update this size and bump Framing::Version.");

NESS_REFLECT_STRUCT(, FVerseCodeModelFunctionParameter, void, Name, Type);
static_assert(sizeof(FVerseCodeModelFunctionParameter) == 88 && alignof(FVerseCodeModelFunctionParameter) == 8, "FVerseCodeModelFunctionParameter changed layout: reflect any member it gained above, then update this size and bump Framing::Version.");

NESS_REFLECT_STRUCT(, FVerseCodeModelParsedDeclaration, void, ParametersText, Parameters, ReturnTypeText, CallSpecifiers, BodyText);
static_assert(sizeof(FVerseCodeModelParsedDeclaration) == 80 && alignof(FVerseCodeModelParsedDeclaration) == 8, "FVerseCodeModelParsedDeclaration changed layout: reflect any member it gained above, then update this size and bump Framing::Version.");

