// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Containers/Array.h"
#include "Containers/ArrayView.h"
#include "Containers/UnrealString.h"
#include "Containers/VersePath.h"
#include "CoreTypes.h"
#include "UObject/ObjectMacros.h"

#include "VerseCodeModelType.generated.h"

#define UE_API VERSECODEMODEL_API

namespace UE::VerseCodeModel
{
struct FModelBuilder;
}

/** The forms a declared type takes in the model. */
UENUM(BlueprintType)
enum class EVerseCodeModelTypeKind : uint8
{
	/** A type the model has no form for - a weak map, a function type, `any` - kept as the text the compiler spells. */
	Unsupported,
	Logic,
	Int,
	Float,
	/** `rational`: an exact fraction of two integers. */
	Rational,
	String,
	/** `char`: one UTF-8 code unit. An array of it is String, never Array over Char8. */
	Char8,
	/** `char32`: one Unicode scalar value. */
	Char32,
	/** A definition named by its Verse path: a class, struct, interface, enumeration or type alias. */
	Named,
	Array,
	Option,
	/** `subtype(t)`: a class, as a value, that is t or inherits it. */
	Subtype,
	/** `tuple(a, b)`: a fixed sequence of values, one of each element type. */
	Tuple,
	/** `[k]v`: entries of a key and a value. */
	Map
};

/** A type constructor applied over another type: `[]t` is Array over t, `?t` is Option over t, `subtype(t)` is Subtype over t. */
UENUM()
enum class EVerseCodeModelTypeFormer : uint8
{
	Array,
	Option,
	Subtype
};

/**
 * What a `subtype(t)` adds about the classes it ranges over, as the compiler's constraints say it. Not a type former of
 * its own: `castable_subtype(t)` is the Subtype former over t, constrained.
 */
UENUM(BlueprintType)
enum class EVerseCodeModelSubtypeConstraint : uint8
{
	/** `subtype(t)`: t or any class that inherits it. */
	None,
	/** `castable_subtype(t)`: only castable classes, which a dynamic cast can target: no parametric class. */
	Castable,
	/** `concrete_subtype(t)`: only concrete classes, which `t{}` constructs with every member defaulted. */
	Concrete,
	/** `castable_concrete_subtype(t)`: both. */
	CastableConcrete
};

/**
 * A declared Verse type, as a declaration spells it: what a field, an archetype's member or an array's element
 * slot is declared to hold.
 *
 * Not the type of a value. A field declared `x:base = derived{}` is declared as base while its value is a derived:
 * what is constructed is the value's business, what is named is this.
 */
struct FVerseCodeModelType
{
	/** An invalid type, which no declaration can be written with. */
	FVerseCodeModelType() = default;

	UE_API static FVerseCodeModelType Logic();

	UE_API static FVerseCodeModelType Int();

	UE_API static FVerseCodeModelType Float();

	/** `rational`, an exact fraction, whose values are FVerseCodeModelRationalValue. */
	UE_API static FVerseCodeModelType Rational();

	UE_API static FVerseCodeModelType String();

	/** `char`, one UTF-8 code unit. */
	UE_API static FVerseCodeModelType Char8();

	/** `char32`, one Unicode scalar value. */
	UE_API static FVerseCodeModelType Char32();

	/**
	 * A class, struct, interface, enumeration or type alias by its path, with the type arguments a parametric one is
	 * given: `input_action(logic)`. Invalid for an invalid path or an invalid argument.
	 */
	UE_API static FVerseCodeModelType Named(UE::Core::FVersePath DefinitionVersePath, TArray<FVerseCodeModelType> TypeArguments = {});

	/**
	 * `message`, the type of a localized text. A field declared as one is written `Name<localizes>:message = "text"` and
	 * holds its text as a string value: the compiler turns the text into a message, which the model has no other form for.
	 */
	UE_API static FVerseCodeModelType Message();

	/** String for an array of Char8, as Verse spells `[]char` `string`: the one form the model has for it. */
	UE_API static FVerseCodeModelType ArrayOf(FVerseCodeModelType ElementType);

	UE_API static FVerseCodeModelType OptionOf(FVerseCodeModelType ElementType);

	/**
	 * `tuple(a, b)`: one value of each element type, in order. Named and defaulted elements, which only a function
	 * signature has, have no form here. Invalid for an invalid element type.
	 */
	UE_API static FVerseCodeModelType Tuple(TArray<FVerseCodeModelType> ElementTypes);

	/** `[k]v`, entries of a key of KeyType and a value of ValueType. Invalid for an invalid key or value type. */
	UE_API static FVerseCodeModelType Map(FVerseCodeModelType KeyType, FVerseCodeModelType ValueType);

	/**
	 * `subtype(t)`, whose values name a class that is t or inherits it; with a Constraint, `castable_subtype(t)`,
	 * `concrete_subtype(t)` or `castable_concrete_subtype(t)`, which names only the classes the constraint admits.
	 */
	UE_API static FVerseCodeModelType SubtypeOf(FVerseCodeModelType BoundType, EVerseCodeModelSubtypeConstraint Constraint = EVerseCodeModelSubtypeConstraint::None);

	/** A type kept as text only, written back as it was read. Invalid for empty text. */
	UE_API static FVerseCodeModelType Unsupported(FString Text);

	/** The outermost kind: Array for `[]?int`, Option for `?int`, Subtype for `subtype(t)`, the terminal kind for a type with no former. */
	UE_API EVerseCodeModelTypeKind GetKind() const;

	UE_API bool IsValid() const;

	/** Whether the model has a form for every part of it: an array of maps is not supported, however well the array is. */
	UE_API bool IsSupported() const;

	/** The formers applied over the terminal, outermost first: Array then Option for `[]?int`. Empty for `int`. */
	TConstArrayView<EVerseCodeModelTypeFormer> GetFormers() const { return Formers; }

	/** The kind under every former: Int for `[]?int`. Never Array or Option. */
	EVerseCodeModelTypeKind GetTerminalKind() const { return Kind; }

	/** The definition a Named terminal names, under any formers: color for `[]color`. An invalid path for any other terminal. */
	const UE::Core::FVersePath& GetVersePath() const { return VersePath; }

	/** The arguments a Named terminal gives its parametric definition, in parameter order, under any formers: logic for `[]input_action(logic)`. Empty for any other terminal. */
	TConstArrayView<FVerseCodeModelType> GetTypeArguments() const { return Kind == EVerseCodeModelTypeKind::Named ? TConstArrayView<FVerseCodeModelType>(Operands) : TConstArrayView<FVerseCodeModelType>(); }

	/** The element types of a Tuple terminal, in order, under any formers: int, float for `[]tuple(int, float)`. Empty for any other terminal. */
	TConstArrayView<FVerseCodeModelType> GetElementTypes() const { return Kind == EVerseCodeModelTypeKind::Tuple ? TConstArrayView<FVerseCodeModelType>(Operands) : TConstArrayView<FVerseCodeModelType>(); }

	/** The key type of a Map terminal, under any formers: int for `[][int]string`. An invalid type for any other terminal. */
	UE_API FVerseCodeModelType GetKeyType() const;

	/** The value type of a Map terminal, under any formers: string for `[][int]string`. An invalid type for any other terminal. */
	UE_API FVerseCodeModelType GetValueType() const;

	/** What the Subtype former adds, `castable` for `castable_subtype(t)`; None for a type with no Subtype former. */
	EVerseCodeModelSubtypeConstraint GetSubtypeConstraint() const { return SubtypeConstraint; }

	/** The text an Unsupported terminal keeps; empty for any other terminal. */
	const FString& GetText() const { return Text; }

	/** The macro `subtype(t)` is spelled with under Constraint: `subtype`, `castable_subtype`, `concrete_subtype`, `castable_concrete_subtype`. */
	UE_API static const TCHAR* GetSubtypeMacroName(EVerseCodeModelSubtypeConstraint Constraint);

	/** How a declaration spells it, with a Named type as its simple name: `int`, `[]color`, `?int`, `input_action(logic)`. */
	UE_API FString ToDisplayText() const;

	/** How a declaration spells the terminal alone, with its type arguments: `color` for `[]color`, `input_action(logic)` for `?input_action(logic)`. */
	UE_API FString GetTerminalDisplayText() const;

	UE_API bool operator==(const FVerseCodeModelType& Other) const;

	bool operator!=(const FVerseCodeModelType& Other) const { return !(*this == Other); }

private:
	friend struct UE::VerseCodeModel::FModelBuilder;

	/** Outermost first: `[]?t` is Array, Option over t. */
	TArray<EVerseCodeModelTypeFormer> Formers;

	/** The kind under every former. */
	EVerseCodeModelTypeKind Kind = EVerseCodeModelTypeKind::Unsupported;

	/** What the Subtype former among Formers adds; a type has at most one, as `subtype` takes a class. */
	EVerseCodeModelSubtypeConstraint SubtypeConstraint = EVerseCodeModelSubtypeConstraint::None;

	UE::Core::FVersePath VersePath;

	FString Text;

	/** The types the terminal is formed from: a parametric Named terminal's type arguments, in parameter order; a Tuple's element types; a Map's key type, then its value type. */
	TArray<FVerseCodeModelType> Operands;
};

#undef UE_API
