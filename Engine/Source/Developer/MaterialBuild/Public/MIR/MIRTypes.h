// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "Containers/UnrealString.h"
#include "Containers/StringView.h"
#include "MIR/MIRCommon.h"
#include "Misc/Optional.h"
#include "Shader/ShaderTypes.h"

#if WITH_EDITOR

#define UE_API MATERIALBUILD_API

namespace MIR
{

// Represents the top-level kind of a type.
enum class ETypeKind : uint8
{
	Poison, 	// An invalid or error type.
	Void,  		// The void type, representing no value.
	Primitive, 	// A numeric, vector, or matrix type (e.g. float, float4, float4x4).
	Aggregate,	// An aggregate declared in the module (see FAggregate).
	Tuple,		// An ordered list of elements recorded in the module (see FTupleType).
	UserType,	// A user-defined type.
	String,		// Only read while the module is built (e.g. a name); has no value in generated code.

	// Opaque Objects
	
	Texture2D,						// A 2D texture object.
	TextureCube,					// A cube texture object.
	Texture2DArray,					// A 2D texture array object.
	TextureCubeArray,				// A cube texture array object.
	Texture3D,						// A 3D (volume) texture object.
	TextureExternal,				// An external texture
	SparseVolumeTexture,			// A sparse volume texture object (USparseVolumeTexture).
	TextureCollection,				// A texture collection object (UTextureCollection).
};

// Returns the string representation of a ETypeKind.
UE_API const TCHAR* TypeKindToString(ETypeKind Kind);

// Primitive types of a single scalar.
// Note: These are listed in precision order. Converting one to the other is then simply performed taking the max EScalarKind.
enum class EScalarKind : uint8
{
	Boolean,	// Boolean type (true/false).
	Integer,	// 32-bit signed integer type.
	Float,		// 32-bit floating-point type.
	Double,		// Large World Coordinates type.
};

// Returns the larger scalar kind between A and B.
static inline constexpr EScalarKind GetCommonScalarKind(EScalarKind A, EScalarKind B)
{
	return FMath::Max(A, B);
}

// Returns whether the specified scalar kind supports arithmetic operators (plus, minus, etc).
UE_API bool ScalarKindIsArithmetic(EScalarKind Kind);

// Returns whether the specified scalar kind is a floating point type (float, LWC).
UE_API bool ScalarKindIsAnyFloat(EScalarKind Kind);

// Returns the string representation of specified scalar kind.
UE_API const TCHAR* ScalarKindToString(EScalarKind Kind);

// Describes a primitive type (scalar, vector, or matrix).
struct FPrimitive
{
	// The underlying scalar data type (e.g. Bool, Int, Float).
	EScalarKind ScalarKind;

	// Number of rows. For a vector, this is the number of elements. For a scalar, this is 1.
	int8 NumRows;
	
	// Number of columns. For a vector or scalar, this is 1. For a matrix, this is > 1.
	int8 NumColumns;

	// If true, this represents an LWC inverse matrix. Only supported for EScalarKind::LWC and 4x4 dimensions.
	bool bIsLWCInverseMatrix;

	// Returns whether this primitive type is arithmetic (it supports arithmetic operations like addition).
	bool IsArithmetic() const { return ScalarKindIsArithmetic(ScalarKind); }
	
	// Returns whether this type is a primitive scalar (1x1).
	bool IsScalar() const { return NumComponents() == 1; }
	
	// Returns whether this primitive type is a row vector (rows = 1, columns > 1).
	bool IsRowVector() const { return NumRows == 1 && NumColumns > 1; }

	// Returns whether this primitive type is a column vector  (rows > 1, columns = 1).
	bool IsColumnVector() const { return NumRows > 1 && NumColumns == 1; }
	
	// Returns whether this primitive type is a matrix (rows > 1, columns > 1).
	bool IsMatrix() const { return NumRows > 1 && NumColumns > 1; }
	
	// Returns whether this is a boolean primitive type (of any dimension).
	bool IsBoolean() const { return ScalarKind == EScalarKind::Boolean; }
	
	// Returns whether this is a single boolean scalar.
	bool IsBoolScalar() const { return IsBoolean() && IsScalar(); }

	// Returns whether this is an integer primitive type (of any dimension).
	bool IsInteger() const { return ScalarKind == EScalarKind::Integer; }
	
	// Returns whether this is a float primitive type (of any dimension).
	bool IsFloat() const { return ScalarKind == EScalarKind::Float; }

	// Returns whether this is an LWC primitive type (of any dimension).
	bool IsDouble() const { return ScalarKind == EScalarKind::Double; }
	
	// Returns whether this is any floating point primitive type (e.g. float, LWC).
	bool IsAnyFloat() const { return ScalarKindIsAnyFloat(ScalarKind); }

	// Returns the total number of scalar components in this primitive type.
	int32 NumComponents() const { return NumRows * NumColumns; }

	// Returns a new FType with the same dimensions but a different scalar kind.
	UE_API FType ToScalarKind(EScalarKind InScalarKind) const;
	
	// Returns the scalar FType corresponding to this primitive's scalar kind.
	UE_API FType ToScalar() const;
	
	// Returns a vector FType with the given number of rows and this primitive's scalar kind.
	UE_API FType ToVector(int NumColumns) const;

	bool operator==(const FPrimitive& Other) const = default;
	bool operator!=(const FPrimitive& Other) const = default;
};

// Describes a user-defined type. The descriptor must outlive every FType that references it.
// Its address identifies the type, allowing independent types to share the same target spelling.
struct FUserType
{
	// Diagnostic spelling, evaluated only when needed for debugging or error reporting.
	virtual FString GetSpelling() const = 0;

	// Target spelling used in generated HLSL declarations. Types without one must always be inlined.
	virtual FStringView GetHLSLSpelling() const
	{
		checkf(false, TEXT("User type '%s' has no HLSL spelling; values of this type must be inlined."), *GetSpelling());
		return {};
	}

	// Identifies the concrete descriptor for checked casts, independently of its spelling.
	virtual uint64 GetConcreteTypeToken() const = 0;

	// Returns the descriptor only when T is its concrete C++ type.
	template <typename T>
	const T* As() const
	{
		return GetConcreteTypeToken() == GetTypeToken<T>() ? static_cast<const T*>(this) : nullptr;
	}
};

// Derive from TUserType<T> with the concrete descriptor type T to supply its cast identity.
template <typename T>
struct TUserType : FUserType
{
	virtual uint64 GetConcreteTypeToken() const final override
	{
		return MIR::GetTypeToken<T>();
	}
};

// User type whose diagnostic and HLSL spellings are the same fixed name. The spelling storage must outlive the descriptor.
struct FNamedUserType final : TUserType<FNamedUserType>
{
	explicit FNamedUserType(FStringView InSpelling)
		: Spelling(InSpelling)
	{
	}

	virtual FString GetSpelling() const override
	{
		return FString(Spelling);
	}

	virtual FStringView GetHLSLSpelling() const override
	{
		return Spelling;
	}

private:
	FStringView Spelling;
};

// Describes a complete type within the material IR. This can be a primitive, an aggregate
// (struct), an opaque object (e.g., a texture), or a special type like Poison or Void.
// Note: This struct is lightweight and intended to be passed by value.
struct FType
{
	// Returns the FType corresponding to a given UE::Shader::FType.
	UE_API static FType FromShaderType(const UE::Shader::FType& InShaderType);
	
	// Returns the poison type, which represents an error or invalid type.
	UE_API static FType MakePoison();
	
	// Returns the void type, which represents the absence of a value.
	UE_API static FType MakeVoid();

	// Returns a scalar type of the given scalar kind.
	static FType MakeScalar(EScalarKind InScalarKind) { return MakePrimitive(InScalarKind, 1, 1); }

	// Returns a scalar type representing a boolean value.
	static FType MakeBoolScalar() { return MakeScalar(EScalarKind::Boolean); }

	// Returns a scalar type representing a integer value.
	static FType MakeIntScalar() { return MakeScalar(EScalarKind::Integer); }

	// Returns a scalar type representing a single precision floating point value.
	static FType MakeFloatScalar() { return MakeScalar(EScalarKind::Float); }

	// Returns a scalar type representing a double precision floating point value.
	static FType MakeDoubleScalar() { return MakeScalar(EScalarKind::Double); }

	// Returns a row-major vector type of the given scalar kind and number of columns.
	static FType MakeVector(EScalarKind InScalarKind, int NumColumns) { return MakePrimitive(InScalarKind, 1, NumColumns); }

	// Returns a row-major vector type of boolean values with the specified number of columns.
	static FType MakeBoolVector(int NumColumns) { return MakeVector(EScalarKind::Boolean, NumColumns); }

	// Returns a row-major vector type of integer values with the specified number of columns.
	static FType MakeIntVector(int NumColumns) { return MakeVector(EScalarKind::Integer, NumColumns); }

	// Returns a row-major vector type of single precision floating point values with the specified number of columns.
	static FType MakeFloatVector(int NumColumns) { return MakeVector(EScalarKind::Float, NumColumns); }

	// Returns a row-major vector type of double precision floating point values with the specified number of columns.
	static FType MakeDoubleVector(int NumColumns) { return MakeVector(EScalarKind::Double, NumColumns); }
	
	// Creates an integer primitive type with given dimensions.
	static FType MakeInt(int NumRows, int NumColumns) { return MakePrimitive(EScalarKind::Integer, NumRows, NumColumns); }

	// Creates a single precision float primitive type with given dimensions.
	static FType MakeFloat(int NumRows, int NumColumns) { return MakePrimitive(EScalarKind::Float, NumRows, NumColumns); }

	// Creates a double precision float primitive type with given dimensions.
	static FType MakeDouble(int NumRows, int NumColumns) { return MakePrimitive(EScalarKind::Double, NumRows, NumColumns); }

	// Returns a primitive type with the given kind and dimensions.
	// Double inverse matrix flag is only supported for EScalarKind::Double and 4x4 dimensions.
	UE_API static FType MakePrimitive(EScalarKind InScalarKind, int NumRows, int NumColumns, bool bIsDoubleInverseMatrix = false);

	// Returns the aggregate type associated with the given aggregate declaration.
	UE_API static FType MakeAggregate(const FAggregate* Aggregate);

	// Returns the tuple type associated with the given tuple descriptor, which must be recorded in the module (see FModule::FindOrAddTupleType).
	UE_API static FType MakeTuple(const FTupleType* TupleType);

	// Returns the user-defined type associated with the given descriptor.
	UE_API static FType MakeUserType(const FUserType* UserType);

	// Returns the Texture2D object type.
	UE_API static FType MakeTexture2D();

	// Returns the TextureCube object type.
	UE_API static FType MakeTextureCube();

	// Returns the Texture2DArray object type.
	UE_API static FType MakeTexture2DArray();

	// Returns the TextureCubeArray object type.
	UE_API static FType MakeTextureCubeArray();

	// Returns the Texture3D object type.
	UE_API static FType MakeTexture3D();

	// Returns the texture external object type.
	UE_API static FType MakeTextureExternal();

	// Returns the SparseVolumeTexture object type.
	UE_API static FType MakeSparseVolumeTexture();

	// Returns the TextureCollection object type.
	UE_API static FType MakeTextureCollection();

	// Returns the string type.
	UE_API static FType MakeString();
	
	// Returns the this type name spelling (e.g. float4x4).
	UE_API FString GetSpelling() const;
	
	// Checks if this type is of the specified kind.
	bool Is(ETypeKind InKind) const { return Kind == InKind; }

	// Returns the high-level kind of this type.
	ETypeKind GetKind() const { return Kind; }

	// Returns whether this is the poison type, indicating an error.
	bool IsPoison() const { return Kind == ETypeKind::Poison; }
	
	// Returns whether this is the void type.
	bool IsVoid() const { return Kind == ETypeKind::Void; }

	// Returns whether this is a user-defined type.
	bool IsUserType() const
	{
		return Kind == ETypeKind::UserType;
	}

	// Returns true if the given type is a primitive that supports arithmetic operations.
	bool IsPrimitive() const { return Is(ETypeKind::Primitive); }

	// Returns whether a local can hold values of this type: a primitive, an aggregate or a tuple. Only these can be merged
	// across dynamic branches, carried by loops and be elements of tuples, unlike opaque objects (e.g. textures).
	bool IsStorable() const
	{
		return IsPrimitive() || IsCompound();
	}

	// Returns whether this is an aggregate or a tuple: a type whose components are separate values of their own type,
	// each tracked independently by live analysis.
	bool IsCompound() const
	{
		return Is(ETypeKind::Aggregate) || Is(ETypeKind::Tuple);
	}

	// Returns true if the given type is a primitive that supports arithmetic operations.
	bool IsArithmetic() const { return Is(ETypeKind::Primitive) && Primitive.IsArithmetic(); }

	// Returns true if the given type is a primitive with a boolean scalar kind.
	bool IsBoolean() const { return Is(ETypeKind::Primitive) && Primitive.IsBoolean(); }

	// Returns true if the given type is a primitive with an integer scalar kind.
	bool IsInteger() const { return Is(ETypeKind::Primitive) && Primitive.IsInteger(); }

	// Returns true if the given type is a primitive with a float scalar kind.
	bool IsFloat() const { return Is(ETypeKind::Primitive) && Primitive.IsFloat(); }

	// Returns true if the given type is a primitive with an LWC scalar kind.
	bool IsDouble() const { return IsPrimitive() && Primitive.IsDouble(); }

	// Returns true if the given type is a primitive with any float-based scalar kind (e.g. float, LWC).
	bool IsAnyFloat() const { return Is(ETypeKind::Primitive) && Primitive.IsAnyFloat(); }

	// Returns true if the given type is a scalar primitive.
	bool IsScalar() const { return Is(ETypeKind::Primitive) && Primitive.IsScalar(); }

	// Returns true if the given type is a boolean scalar primitive.
	bool IsBoolScalar() const { return Is(ETypeKind::Primitive) && Primitive.IsBoolScalar(); }

	// Returns true if the given type is a vector primitive.
	bool IsVector() const { return Is(ETypeKind::Primitive) && Primitive.IsRowVector(); }

	// Returns true if the given type is a vector primitive of given components.
	bool IsVector(int32 NumComponents) const { return Is(ETypeKind::Primitive) && Primitive.IsRowVector() && Primitive.NumComponents() == NumComponents; }

	// Returns true if the given type is a matrix primitive.
	bool IsMatrix() const { return Is(ETypeKind::Primitive) && Primitive.IsMatrix(); }

	// Returns whether this type is a built-in texture object stored in FTextureUniformRef.
	bool IsTexture() const
	{
		return Kind == ETypeKind::Texture2D || Kind == ETypeKind::TextureCube || Kind == ETypeKind::Texture2DArray || Kind == ETypeKind::TextureCubeArray || Kind == ETypeKind::Texture3D || Kind == ETypeKind::TextureExternal;
	}

	// Returns whether this type is a SparseVolumeTexture object.
	bool IsSparseVolumeTexture() const { return Kind == ETypeKind::SparseVolumeTexture; }

	// Returns whether this type is a TextureCollection object.
	bool IsTextureCollection() const { return Kind == ETypeKind::TextureCollection; }

	// Returns whether this is the string type.
	bool IsString() const { return Kind == ETypeKind::String; }

	// Returns the primitive type information. It asserts that this type is primitive.
	FPrimitive GetPrimitive() const { check(Is(ETypeKind::Primitive)); return Primitive; }
	
	// If this is a primitive type, returns its primitive info. Otherwise, returns None.
	TOptional<FPrimitive> AsPrimitive() const { return IsPrimitive() ? Primitive : TOptional<FPrimitive>{}; }

	// If this is a scalar type, returns its primitive info. Otherwise, returns None.
	TOptional<FPrimitive> AsScalar() const { return IsScalar() ? Primitive : TOptional<FPrimitive>{}; }

	// If this is a vector type, returns its primitive info. Otherwise, returns None.
	TOptional<FPrimitive> AsVector() const { return IsVector() ? Primitive : TOptional<FPrimitive>{}; }

	// If this is a matrix type, returns its primitive info. Otherwise, returns None.
	TOptional<FPrimitive> AsMatrix() const { return IsMatrix() ? Primitive : TOptional<FPrimitive>{}; }

	// If this is an aggregate type, returns its declaration. Otherwise, returns nullptr.
	const FAggregate* AsAggregate() const { return Is(ETypeKind::Aggregate) ? Aggregate : nullptr; }

	// If this is a tuple type, returns its descriptor. Otherwise, returns nullptr.
	const FTupleType* AsTuple() const
	{
		return Is(ETypeKind::Tuple) ? Tuple : nullptr;
	}

	// Returns the number of components of a primitive, aggregate or tuple type. Other types have no components and return zero.
	UE_API int32 GetNumComponents() const;

	// Returns the number of leaf components of this type. Never less than one.
	//
	// A leaf component is a component that holds no component of its own, the unit live analysis tracks: a lane of a
	// vector, an entry of a matrix, or an attribute or element that isn't an aggregate or a tuple itself, however deeply
	// it is nested. Such an attribute or element is tracked whole, even when it is a vector. Any other type is a single
	// leaf component.
	//
	// Leaf components are numbered depth first across the whole type, so those of a nested aggregate or tuple follow
	// each other: tuple<float2, Pair>, with Pair { float A; float3 B; }, has leaf components 0 (the float2), 1 (A) and
	// 2 (B).
	UE_API int32 GetNumLeafComponents() const;

	// Returns the type of the component at ComponentIndex of an aggregate or tuple type: an attribute or an element.
	UE_API FType GetComponentType(int32 ComponentIndex) const;

	// Returns the index of the first leaf component of the component at ComponentIndex among the leaf components of
	// this type (see GetNumLeafComponents). Forwards to the aggregate or tuple, which lay out the leaf components of
	// their components when declared (see FAggregate::GetAttributeFirstLeafComponent and
	// FTupleType::GetElementFirstLeafComponent). A primitive component is its own leaf component.
	UE_API int32 GetFirstLeafComponentIn(int32 ComponentIndex) const;

	// Returns the number of leaf components of the component at ComponentIndex, which start at GetFirstLeafComponentIn.
	// Forwards to the aggregate or tuple (see FAggregate::GetAttributeNumLeafComponents and
	// FTupleType::GetElementNumLeafComponents). A primitive component is a single leaf component.
	UE_API int32 GetNumLeafComponentsIn(int32 ComponentIndex) const;

	// If this is a user type, returns its descriptor. Otherwise, returns nullptr.
	const FUserType* AsUserType() const
	{
		return IsUserType() ? UserType : nullptr;
	}

	// If this is a user type with payload T, returns that payload. Otherwise, returns nullptr.
	template <typename T>
	const T* AsUserType() const
	{
		const FUserType* Type = AsUserType();
		return Type ? Type->As<T>() : nullptr;
	}

	// Converts this type to a corresponding UE::Shader::EValueType.
	UE_API UE::Shader::EValueType ToValueType() const;

	UE_API bool operator==(FType Other) const;
	bool operator!=(FType Other) const { return !operator==(Other); }

	UE_API friend uint32 GetTypeHash(const FType& T);

private:
	union
	{
		// The primitive type information.
		FPrimitive Primitive;

		// Pointer to the aggregate declaration (see FAggregate).
		const FAggregate* Aggregate;

		// Pointer to the module-owned tuple descriptor (see FTupleType).
		const FTupleType* Tuple;

		// Pointer to the user-owned type descriptor.
		const FUserType* UserType;
	};

	// Identifies the high-level kind of this type.
	ETypeKind Kind : 8;
};

// To avoid the compiler adding automatic padding, we must make sure that its size is a multiple of maximum alignment.
static_assert(sizeof(MIR::FType) % alignof(void*) == 0);
static_assert(sizeof(MIR::FType) == 16);
static_assert(std::is_trivially_destructible_v<MIR::FType>);

enum class EAggregateAttributeFlags : uint8
{
	None = 0,

	// Branches over the aggregate select this attribute in a branch of its own rather than fusing it with the other
	// attributes, so that it can be evaluated without pulling in the rest of the arms.
	BranchSeparately = 1 << 0,

	// Prefer half precision. Reads of the attribute resolve to half and its field is declared at material float precision.
	// Without HalfPrecision or FullPrecision, the analyzer's default precision rules apply.
	HalfPrecision = 1 << 1,

	// Force full precision. Mutually exclusive with HalfPrecision.
	FullPrecision = 1 << 2,

	// The attribute is unset (null) unless explicitly assigned: constructing the aggregate does not default it.
	Optional = 1 << 3,
};

ENUM_CLASS_FLAGS(EAggregateAttributeFlags);

// Describes an attribute of an aggregate.
struct FAggregateAttribute
{
	// The attribute name. Must be unique within the aggregate.
	FName Name;

	// The attribute type.
	FType Type;

	// Additional attribute flags.
	EAggregateAttributeFlags Flags = EAggregateAttributeFlags::None;

	// Index of the first leaf component of this attribute among the leaf components of its aggregate (see
	// FType::GetNumLeafComponents). Set by FAggregate::Declare.
	int32 FirstLeafComponent = 0;
};

// Emits the value of the non-optional attribute at AttributeIndex when an aggregate is constructed without it. Returning
// null gives its zero value (zero for primitives, default constructed for nested aggregates). User type attributes have
// no zero value, so the constructor must provide one. State is read from FAggregate::ConstructorContext.
using FAggregateConstructor = FValueRef (*)(FEmitter& Emitter, const FAggregate& Aggregate, int32 AttributeIndex);

// An aggregate (a struct of named attributes). Its address identifies the type. The user owns it and must keep it, and
// the attributes it views, alive as long as any module referencing it. Aggregates are made with Declare.
struct FAggregate
{
	// Declares an aggregate with the given attributes, laying out their leaf components so that the leaf components of
	// any attribute are found in constant time. Aggregates nested in the attributes must be declared first. The layout
	// is written to the attributes, which must not be shared with another aggregate. Asserts that the aggregate is well
	// formed (see Validate).
	[[nodiscard]] UE_API static FAggregate Declare(FName Name, TArrayView<FAggregateAttribute> Attributes, FAggregateConstructor Constructor = nullptr, const void* ConstructorContext = nullptr);

	// The aggregate name, used in diagnostics and as its type name in generated code.
	FName Name;

	// The aggregate attributes in declaration order.
	TConstArrayView<FAggregateAttribute> Attributes;

	// Optional. Emits the values of unassigned attributes; when null, they get their zero value.
	FAggregateConstructor Constructor = nullptr;

	// Optional. State Constructor reads, e.g. attribute defaults. User owned, must outlive the aggregate.
	const void* ConstructorContext = nullptr;

	// Total number of leaf components of the attributes (see FType::GetNumLeafComponents). Set by Declare.
	int32 NumLeafComponents = 0;

	// Returns the index of the first leaf component of the attribute at AttributeIndex among the leaf components of the
	// aggregate.
	int32 GetAttributeFirstLeafComponent(int32 AttributeIndex) const
	{
		return Attributes[AttributeIndex].FirstLeafComponent;
	}

	// Returns the number of leaf components of the attribute at AttributeIndex: those of a nested aggregate, and one
	// for any other attribute, which is tracked whole.
	UE_API int32 GetAttributeNumLeafComponents(int32 AttributeIndex) const;

	// Asserts that the aggregate is well formed: attribute types are primitive, user types or aggregate, and no
	// attribute is both half and full precision. Attribute names are not checked, as they come from user content.
	UE_API void Validate() const;

	// Returns the index of the attribute with given name, or INDEX_NONE if not found.
	UE_API int32 FindAttributeIndex(FName AttributeName) const;

	// Returns whether all specified flags are set on the attribute at AttributeIndex.
	bool HasAttributeFlags(int32 AttributeIndex, EAggregateAttributeFlags InFlags) const { return EnumHasAllFlags(Attributes[AttributeIndex].Flags, InFlags); }
};

// Describes a tuple: an ordered list of element types. Tuples are recorded and deduplicated by the module
// (see FModule::FindOrAddTupleType), so two tuple types are equal exactly when their descriptors are the same object.
// The module owns the descriptor and its elements, which live as long as the module.
struct FTupleType
{
	// The element types in order. Each is storable (see FType::IsStorable) and not a column vector.
	TConstArrayView<FType> Elements;

	// Index of the first leaf component of each element among the leaf components of the tuple (see
	// FType::GetNumLeafComponents).
	TConstArrayView<int32> FirstLeafComponents;

	// Total number of leaf components of the elements.
	int32 NumLeafComponents = 0;

	// Returns the index of the first leaf component of the element at ElementIndex among the leaf components of the tuple.
	int32 GetElementFirstLeafComponent(int32 ElementIndex) const
	{
		return FirstLeafComponents[ElementIndex];
	}

	// Returns the number of leaf components of the element at ElementIndex: those of a nested aggregate or tuple, and
	// one for any other element.
	UE_API int32 GetElementNumLeafComponents(int32 ElementIndex) const;
};

} // namespace MIR

#undef UE_API

#endif // #if WITH_EDITOR
