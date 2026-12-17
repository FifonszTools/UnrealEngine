// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Compiler/EffectSet.h"
#include "NessCtti.h"
#include "QueryEngine/OffsetPtr.h"
#include "QueryEngine/QueryContext.h"

#include "Containers/Array.h"
#include "HAL/Platform.h"
#include "Misc/VerseTypeConstraintFlags.h"

#include "uLang/Common/Text/UTF8String.h"

// LSA: Legacy/SemanticAnalyzer/LegacySemanticAnalyzer.cpp

// As ETypeKind of the legacy compiler, in its order. TypeType is its Type, a name the reflection macro cannot take.
// Alias is not one of its kinds: it is of FAliasType, which is not a normal type (CAliasType). Nor is Slot: it is of
// FSlotType, a flow type that can still change (CFlowType).
enum class ETypeKind : uint8
{
	Unknown,
	False,
	True,
	Void,
	Any,
	Comparable,
	Logic,
	Int,
	Rational,
	Float,
	Char8,
	Char32,
	Path,
	Range,
	TypeType,
	Class,
	Module,
	Enumeration,
	Array,
	Generator,
	Map,
	Pointer,
	Reference,
	Option,
	Tuple,
	Function,
	Variable,
	Named,
	Persistable,
	Union,
	Object,
	Alias,
	Slot,
};
NESS_REFLECT_ENUM(, ETypeKind, Unknown, False, True, Void, Any, Comparable, Logic, Int, Rational, Float, Char8, Char32, Path, Range, TypeType, Class, Module, Enumeration, Array, Generator, Map, Pointer, Reference, Option, Tuple, Function, Variable, Named, Persistable, Union, Object, Alias, Slot);

namespace Verse
{
NESS_REFLECT_ENUM(Verse, ETypeConstraintFlags, None, Castable, Concrete, All);
}

// As ETypeStringFlag of the legacy compiler
enum class ETypeStringFlag : uint8
{
	Simple,
	Qualified,
};

// As ETypePolarity of the legacy compiler
enum class ETypePolarity : uint8
{
	Negative,
	Positive,
};

ETypePolarity FlipPolarity(ETypePolarity Polarity);

// One end of the range of an int type
struct FIntBound
{
	static constexpr bool bUsesPackedSerializer = true;

	// If not, there is no bound at this end
	bool bFinite = false;

	// Inclusive. Zero if not finite.
	int64 Value = 0;
};
NESS_REFLECT_STRUCT(, FIntBound, void, bFinite, Value);

// A type: the base of the struct of each kind, and by itself a type that its kind alone says.
// Its handle is its identity, as the pointer is in the legacy compiler. Make one with the query of the kind.
struct FType
{
	static constexpr bool bUsesPackedSerializer = true;

	ETypeKind Kind = ETypeKind::Unknown;

	template <typename T>
	bool IsA() const { return Kind == T::StaticKind; }

	// Null if it is not a T
	template <typename T>
	const T* As() const { return IsA<T>() ? static_cast<const T*>(this) : nullptr; }
};
NESS_REFLECT_STRUCT(, FType, void, Kind);

struct FTypeList
{
	static constexpr bool bUsesPackedSerializer = true;

	// Types in order
	TOffsetArray<TQueryHandle<FType>> Types;
};
NESS_REFLECT_STRUCT(, FTypeList, void, Types);

// Ness reflection has no base structs, so each derived struct lists Kind with its own members.

// As CIntType of the legacy compiler
struct FIntType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Int;

	FIntType() { Kind = StaticKind; }

	FIntBound Min;
	FIntBound Max;
};
NESS_REFLECT_STRUCT(, FIntType, void, Kind, Min, Max);

// As CFloatType of the legacy compiler
struct FFloatType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Float;

	FFloatType() { Kind = StaticKind; }

	// Inclusive. `float` is negative infinity to NaN, as in the legacy compiler.
	double Min = 0.0;
	double Max = 0.0;
};
NESS_REFLECT_STRUCT(, FFloatType, void, Kind, Min, Max);

// As CTypeType of the legacy compiler: the types from NegativeType to PositiveType that satisfy Constraints
struct FTypeType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::TypeType;

	FTypeType() { Kind = StaticKind; }

	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
	Verse::ETypeConstraintFlags Constraints = Verse::ETypeConstraintFlags::None;
};
NESS_REFLECT_STRUCT(, FTypeType, void, Kind, NegativeType, PositiveType, Constraints);

// As CArrayType of the legacy compiler
struct FArrayType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Array;

	FArrayType() { Kind = StaticKind; }

	TQueryHandle<FType> InnerType;
};
NESS_REFLECT_STRUCT(, FArrayType, void, Kind, InnerType);

// As CGeneratorType of the legacy compiler
struct FGeneratorType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Generator;

	FGeneratorType() { Kind = StaticKind; }

	TQueryHandle<FType> InnerType;
};
NESS_REFLECT_STRUCT(, FGeneratorType, void, Kind, InnerType);

// As CMapType of the legacy compiler
struct FMapType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Map;

	FMapType() { Kind = StaticKind; }

	TQueryHandle<FType> KeyType;
	TQueryHandle<FType> ValueType;
	bool bWeak = false;
};
NESS_REFLECT_STRUCT(, FMapType, void, Kind, KeyType, ValueType, bWeak);

// As CPointerType of the legacy compiler: the type of a `var`
struct FPointerType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Pointer;

	FPointerType() { Kind = StaticKind; }

	TQueryHandle<FType> NegativeValueType;
	TQueryHandle<FType> PositiveValueType;
};
NESS_REFLECT_STRUCT(, FPointerType, void, Kind, NegativeValueType, PositiveValueType);

// As CReferenceType of the legacy compiler
struct FReferenceType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Reference;

	FReferenceType() { Kind = StaticKind; }

	TQueryHandle<FType> NegativeValueType;
	TQueryHandle<FType> PositiveValueType;
};
NESS_REFLECT_STRUCT(, FReferenceType, void, Kind, NegativeValueType, PositiveValueType);

// As COptionType of the legacy compiler
struct FOptionType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Option;

	FOptionType() { Kind = StaticKind; }

	TQueryHandle<FType> ValueType;
};
NESS_REFLECT_STRUCT(, FOptionType, void, Kind, ValueType);

// As CTupleType of the legacy compiler
struct FTupleType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Tuple;

	FTupleType() { Kind = StaticKind; }

	TOffsetArray<TQueryHandle<FType>> Elements;

	// The elements from here on are named types. The number of elements if none is.
	int32 FirstNamedIndex = 0;
};
NESS_REFLECT_STRUCT(, FTupleType, void, Kind, Elements, FirstNamedIndex);

// As CNamedType of the legacy compiler: a `?Name:t` parameter
struct FNamedType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Named;

	FNamedType() { Kind = StaticKind; }

	FOffsetString Name;
	TQueryHandle<FType> ValueType;
	bool bHasValue = false;
};
NESS_REFLECT_STRUCT(, FNamedType, void, Kind, Name, ValueType, bHasValue);

// As CTypeVariable of the legacy compiler. It is a definition, so its handle is not of a query of its parts:
// the query of what owns it makes the handle, with a key (IQueryContext::CreateHandle).
struct FTypeVariableType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Variable;

	FTypeVariableType() { Kind = StaticKind; }

	FOffsetString Name;

	// The bounds. A bound may be of this variable or of another of its owner.
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;

	// Of a variable of an explicit type parameter (`t:type`): the variable the parameter is known by, which may be this one
	// (_ExplicitParam->_ImplicitParam). Null if it is of none.
	// TODO: the parameter's data definition itself (_ExplicitParam)
	TQueryHandle<FTypeVariableType> ExplicitParamVariable;

	// As _NegativeTypeVariable. Null if it has none.
	TQueryHandle<FTypeVariableType> NegativeTypeVariable;
};
NESS_REFLECT_STRUCT(, FTypeVariableType, void, Kind, Name, NegativeType, PositiveType, ExplicitParamVariable, NegativeTypeVariable);

struct FTypeVariableList
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<TQueryHandle<FTypeVariableType>> Variables;
};
NESS_REFLECT_STRUCT(, FTypeVariableList, void, Variables);

// As CFunctionType of the legacy compiler
struct FFunctionType : FType
{
	static constexpr bool bUsesPackedSerializer = true;

	using Super = FType;

	static constexpr ETypeKind StaticKind = ETypeKind::Function;

	FFunctionType() { Kind = StaticKind; }

	// Of one parameter its type, else a tuple of them
	TQueryHandle<FType> ParamsType;
	TQueryHandle<FType> ReturnType;
	FEffectSet Effects;
	TOffsetArray<TQueryHandle<FTypeVariableType>> TypeVariables;
	bool bImplicitlySpecialized = false;
	bool bClosed = false;
};
NESS_REFLECT_STRUCT(, FFunctionType, void, Kind, ParamsType, ReturnType, Effects, TypeVariables, bImplicitlySpecialized, bClosed);

// As STypeVariableSubstitution of the legacy compiler
struct FTypeVariableSubstitution
{
	static constexpr bool bUsesPackedSerializer = true;

	TQueryHandle<FTypeVariableType> TypeVariable;
	TQueryHandle<FType> NegativeType;
	TQueryHandle<FType> PositiveType;
};
NESS_REFLECT_STRUCT(, FTypeVariableSubstitution, void, TypeVariable, NegativeType, PositiveType);

struct FTypeVariableSubstitutionList
{
	static constexpr bool bUsesPackedSerializer = true;

	TOffsetArray<FTypeVariableSubstitution> Substitutions;
};
NESS_REFLECT_STRUCT(, FTypeVariableSubstitutionList, void, Substitutions);

// A type that its kind alone says: Unknown, False, True, Void, Any, Comparable, Logic, Rational, Char8, Char32, Path, Range, Persistable or Object.
// Unknown is _DefaultUnknownType alone: the CUnknownType the legacy compiler makes per unresolved identifier is not modelled.
void GlobalTypeQuery(IQueryContext& Context, TOutputHandle<FType> OutHandle, ETypeKind Kind);

// The ints from Min to Max. `int` has neither bound.
void IntTypeQuery(IQueryContext& Context, TOutputHandle<FIntType> OutHandle, FIntBound Min, FIntBound Max);

// The floats from Min to Max. `float` is negative infinity to NaN.
// The bounds are as GetFloatTypeBound gives them, so that bounds the legacy compiler ranks the same are one type.
void FloatTypeQuery(IQueryContext& Context, TOutputHandle<FFloatType> OutHandle, double Min, double Max);

// A NaN as the one NaN, and negative zero as zero (CMath::FloatRanking, CMath::Extensionalize)
double GetFloatTypeBound(double Value);

// The types from NegativeType to PositiveType that satisfy Constraints. `type` is false to any.
void TypeTypeQuery(IQueryContext& Context, TOutputHandle<FTypeType> OutHandle, TLazyQueryHandle<FType> NegativeType, TLazyQueryHandle<FType> PositiveType, Verse::ETypeConstraintFlags Constraints);

void ArrayTypeQuery(IQueryContext& Context, TOutputHandle<FArrayType> OutHandle, TLazyQueryHandle<FType> InnerType);

void GeneratorTypeQuery(IQueryContext& Context, TOutputHandle<FGeneratorType> OutHandle, TLazyQueryHandle<FType> InnerType);

void MapTypeQuery(IQueryContext& Context, TOutputHandle<FMapType> OutHandle, TLazyQueryHandle<FType> KeyType, TLazyQueryHandle<FType> ValueType, bool bWeak);

void PointerTypeQuery(IQueryContext& Context, TOutputHandle<FPointerType> OutHandle, TLazyQueryHandle<FType> NegativeValueType, TLazyQueryHandle<FType> PositiveValueType);

void ReferenceTypeQuery(IQueryContext& Context, TOutputHandle<FReferenceType> OutHandle, TLazyQueryHandle<FType> NegativeValueType, TLazyQueryHandle<FType> PositiveValueType);

void OptionTypeQuery(IQueryContext& Context, TOutputHandle<FOptionType> OutHandle, TLazyQueryHandle<FType> ValueType);

// The elements come in a struct, as a query argument that is an array cannot be loaded
void TupleTypeQuery(IQueryContext& Context, TOutputHandle<FTupleType> OutHandle, FTypeList Elements, int32 FirstNamedIndex);

void NamedTypeQuery(IQueryContext& Context, TOutputHandle<FNamedType> OutHandle, uLang::CUTF8String Name, TLazyQueryHandle<FType> ValueType, bool bHasValue);

void FunctionTypeQuery(IQueryContext& Context, TOutputHandle<FFunctionType> OutHandle, TLazyQueryHandle<FType> ParamsType, TLazyQueryHandle<FType> ReturnType, FEffectSet Effects,
	FTypeVariableList TypeVariables, bool bImplicitlySpecialized, bool bClosed);

// As CFunctionType::GetOrCreateParamType: of one parameter its type, else the tuple of them
TQueryHandle<FType> GetOrCreateParamType(IQueryContext& Context, FTypeList ParamTypes);
TQueryHandle<FType> GetOrCreateParamType(IQueryContext& Context, FTypeList ParamTypes, int32 FirstNamedIndex);

// As CTypeBase::GetNormalType of the legacy compiler: the type itself, or what the alias it is names. Asserts on a slot
// type, whose normal type is its child's: a type that may be one is read with the table of its analysis (TypeRelations.h).
TQueryHandle<FType> GetNormalType(const TQueryHandle<FType>& Type);

// As SemanticTypeUtils::IsUnknownType: whether Type is the unknown type or has it in it. A null handle is. Asserts on a
// slot type, as GetNormalType.
bool IsUnknownType(const TQueryHandle<FType>& Type);

// As SemanticTypeUtils::AsPositive of the legacy compiler, with no instantiated type variables. Of no slot type.
TQueryHandle<FType> AsPositive(IQueryContext& Context, const TQueryHandle<FType>& Type);

// As Transform of the legacy compiler: Type made anew from its parts, each as F gives it, where null is the part as it is.
// Null if no part changes, and of a type with no parts and of a class.
TQueryHandle<FType> TransformType(IQueryContext& Context, const TQueryHandle<FType>& Type, ETypePolarity TypePolarity,
	TFunctionRef<TQueryHandle<FType>(const TQueryHandle<FType>&, ETypePolarity)> F);

// As SemanticTypeUtils::PositiveTypeConstraints of a normal type that is no class and no slot type
Verse::ETypeConstraintFlags PositiveTypeConstraints(const FType& NormalType);

// Whether Type is a slot type or has one in it, in every part ReplaceFlowTypes goes into. No type of the output of a query does.
bool MentionsSlotType(const TQueryHandle<FType>& Type);

// As SemanticTypeUtils::IsSingleType of the legacy compiler, of two normal types
bool IsSingleType(IQueryContext& Context, const TQueryHandle<FType>& NegativeType, const TQueryHandle<FType>& PositiveType);

// As GetConstraintTypeAsCString of the legacy compiler: "subtype", "castable_subtype"; "type", "castable_type" if not bSubtype
const char* GetConstraintTypeName(Verse::ETypeConstraintFlags Constraints, bool bSubtype);

// As CTypeBase::AsCode of the legacy compiler: "int", "type{10}". Makes the types SemanticTypeUtils::AsPositive does.
uLang::CUTF8String AsCode(IQueryContext& Context, const FType& Type, ETypeStringFlag Flag = ETypeStringFlag::Simple);

// As CTypeBase::AsParamsCode of the legacy compiler, of the parameters' type of a function: ":int,:float"
uLang::CUTF8String AsParamsCode(IQueryContext& Context, const FType& Type, ETypeStringFlag Flag = ETypeStringFlag::Simple);

// Whether AsCode of Type is not handled, so that a message that prints the type is not: Type is, or has in it, the type of
// a class alone that has constraints, which prints as the class if the class satisfies them (IsTypeLiteralType), where
// what the class satisfies is not handled (GetClassTypeConstraints), a slot type, which prints as its child, or the
// positive class of a scoped access level whose modules are not handled. A null handle is.
bool IsCodeNotHandled(IQueryContext& Context, const TQueryHandle<FType>& Type);

// As FormatParameterList of the legacy analyzer (LSA:12774-12792) of the parameter types of ParamsType, the parameters'
// type of a function: ":int,:float". False if the code of a type is not handled: OutList then has ".." for that type,
// for a message that is reported all the same.
bool FormatParameterList(IQueryContext& Context, const TQueryHandle<FType>& ParamsType, uLang::CUTF8String& OutList);

// Every part of the type that is its identity, which AsCode does not print: "Alias((/Verse.org/Verse:)int, Int(-inf..inf))".
// "null" of a null handle. For comparing with the legacy compiler.
// bSortNamedElements: the named elements of a tuple in the order of their names. Those of a join or meet are in the order of
// their names here, and of their symbols in the legacy compiler.
uLang::CUTF8String DumpType(const TQueryHandle<FType>& Type, bool bSortNamedElements = false);
