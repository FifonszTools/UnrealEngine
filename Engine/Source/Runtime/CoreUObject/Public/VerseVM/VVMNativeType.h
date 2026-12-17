// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Misc/Optional.h"
#include "Templates/Casts.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/ObjectPtr.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMWriteBarrier.h"

struct FVerseValue;

namespace Verse
{
class FNativeType;
struct FNativeConverter;
template <typename NativeType, typename>
struct TToVValue;
struct VType;
} // namespace Verse

template <>
struct TIsZeroConstructType<Verse::FNativeType>
{
	static constexpr bool Value = true;
};

namespace Verse
{

enum class EDefaultConstructNativeType
{
	UnsafeDoNotUse
}; // So we can construct FNativeTypes

// Every instantiation of a parametric class, interface, or struct shares one runtime type without
// type arguments, so it cannot answer runtime type-membership queries.
inline bool IsParametricType(const UClass* Class)
{
	const UVerseClass* VerseClass = ExactCast<UVerseClass>(Class);
	return UNLIKELY(VerseClass && VerseClass->IsParametric());
}

inline bool IsParametricType(const UStruct* Struct)
{
	if (const UVerseClass* VerseClass = ExactCast<UVerseClass>(Struct))
	{
		return UNLIKELY(VerseClass->IsParametric());
	}
	if (const UVerseStruct* VerseStruct = ExactCast<UVerseStruct>(Struct))
	{
		return UNLIKELY(VerseStruct->IsParametric());
	}
	return false;
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
inline bool IsParametricType(const VType* Type)
{
	if (Type && Type->GetCppClassInfo()->IsA(&VClass::StaticCppClassInfo))
	{
		return UNLIKELY(static_cast<const VClass*>(Type)->IsParametric());
	}
	return false;
}
#endif

#if WITH_VERSE_BPVM
// Opaque wrapper around VM-specific type representation
class FNativeType
{
public:
	FNativeType() = delete;
	FNativeType(EDefaultConstructNativeType) {}

	FNativeType(UStruct* InType)
		: Type(InType)
	{
	}

	bool IsNullUnsafeDoNotUse() const { return !Type; }
	bool IsEqualUnsafeDoNotUse(const FNativeType& Other) const { return Type == Other.Type; }
	bool IsParametric() const { return IsParametricType(Type.Get()); }
	UStruct* AsUEStructNullableUnsafeDoNotUse() const { return Type.Get(); }
	UClass* AsUEClassNullableUnsafeDoNotUse() const { return Cast<UClass>(AsUEStructNullableUnsafeDoNotUse()); }
	UClass* AsUEClassCheckedUnsafeDoNotUse() const { return AsUEClassChecked(); }

protected:
	bool TryInit(UStruct* InType)
	{
		if (!InType)
		{
			return false;
		}
		Type = InType;
		return true;
	}

	UClass* AsUEClassChecked() const
	{
		return CastChecked<UClass>(Type);
	}

	bool IsTypeOf(const UObject* Obj) const
	{
		if (!Obj)
		{
			return false;
		}
		if (const UClass* Class = Cast<const UClass>(Type))
		{
			if (IsParametricType(Class))
			{
				return false;
			}
			return Class->HasAnyClassFlags(CLASS_Interface)
				? Obj->GetClass()->ImplementsInterface(Class)
				: Obj->IsA(Class);
		}
		return false;
	}

private:
	// This class is used via FObjectProperty, so must be a thin wrapper around this pointer.
	TObjectPtr<UStruct> Type;
};
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
// Opaque wrapper around VM-specific type representation
class FNativeType
{
public:
	FNativeType() = delete;
	FNativeType(EDefaultConstructNativeType) {}

#if WITH_VERSE_VM_LAYOUT
	FNativeType(const FNativeType& Other)
	{
		Type.SetTransactionallyIfClosed(FAllocationContextPromise(), Other.Type.Get());
	}
	FNativeType& operator=(const FNativeType& Other)
	{
		Type.SetTransactionallyIfClosed(FAllocationContextPromise(), Other.Type.Get());
		return *this;
	}

	FNativeType(UStruct* InType)
	{
		FAllocationContext Context = FAllocationContextPromise{};
		Type.SetTransactionallyIfClosed(Context, GetType(Context, InType));
	}
#else
	FNativeType(UStruct* InType)
		: Type(InType)
	{
	}
#endif

	bool IsNullUnsafeDoNotUse() const { return !Type; }
	bool IsEqualUnsafeDoNotUse(const FNativeType& Other) const { return Type == Other.Type; }
	bool IsParametric() const { return IsParametricType(Type.Get()); }

	UStruct* AsUEStructNullableUnsafeDoNotUse() const
	{
#if WITH_VERSE_VM_LAYOUT
		if (Type)
		{
			if (VClass* Class = Type->DynamicCast<VClass>())
			{
				return Class->GetUETypeChecked<UStruct>();
			}
		}
		return nullptr;
#else
		return Type.Get();
#endif
	}

	UClass* AsUEClassNullableUnsafeDoNotUse() const
	{
		return Cast<UClass>(AsUEStructNullableUnsafeDoNotUse());
	}

	UClass* AsUEClassCheckedUnsafeDoNotUse() const { return AsUEClassChecked(); }

	VType* GetType(FAllocationContext Context) const
	{
#if WITH_VERSE_VM_LAYOUT
		return Type.Get();
#else
		return GetType(Context, Type.Get());
#endif
	}

	AUTORTFM_DISABLE bool Subsumes(FAllocationContext Context, VCell& Object) const
	{
		return GetType(Context)->Subsumes(Context, Object);
	}

	AUTORTFM_DISABLE TSharedPtr<FJsonValue> ToJSON(
		FRunningContext Context,
		EValueJSONFormat Format,
		TMap<const void*, EVisitState>& VisitedObjects,
		FToJsonCallback Callback,
		uint32 RecursionDepth,
		FJsonObject* Defs) const
	{
		VType* ResolvedType = GetType(Context);
		if (TSharedPtr<FJsonValue> Result = Callback(Context, *ResolvedType, Format, VisitedObjects, RecursionDepth, Defs))
		{
			return Result;
		}
		return ResolvedType->ToJSON(Context, Format, VisitedObjects, Callback, RecursionDepth, Defs);
	}

	AUTORTFM_DISABLE VValue FromJSON(FRunningContext Context, const FJsonValue& JsonValue, EValueJSONFormat Format, FFromJsonCallback Callback) const
	{
		return GetType(Context)->FromJSON(Context, JsonValue, Format, Callback);
	}

	bool IsSubtype(const Verse::VType& InType) const
	{
		return InType.GetCppClassInfo()->IsA(GetType(FAllocationContextPromise{})->GetCppClassInfo());
	}

protected:
	bool TryInit(UStruct* InType)
	{
		if (!InType)
		{
			return false;
		}
		FAllocationContext Context = FAllocationContextPromise{};
		// Even with UE storage, a later GetType must be able to resolve the class.
		VType* ResolvedType = GetType(Context, InType, /*bRequireImport*/ false);
		if (!ResolvedType)
		{
			return false;
		}
#if WITH_VERSE_VM_LAYOUT
		Type.SetTransactionallyIfClosed(Context, ResolvedType);
#else
		Type = InType;
#endif
		return true;
	}

	UClass* AsUEClassChecked() const
	{
		UClass* Result = AsUEClassNullableUnsafeDoNotUse();
		check(Result);
		return Result;
	}

	bool IsTypeOf(const UObject* Obj) const
	{
		if (!Obj || IsParametric())
		{
			return false;
		}
		if (const UClass* Class = AsUEClassNullableUnsafeDoNotUse())
		{
			return Class->HasAnyClassFlags(CLASS_Interface)
				? Obj->GetClass()->ImplementsInterface(Class)
				: Obj->IsA(Class);
		}
		return false;
	}

private:
	friend struct ::FVerseValue;
	friend class ::FVRestValueProperty;
	friend struct Verse::FNativeConverter;
	template <typename NativeType, typename>
	friend struct Verse::TToVValue;

	static VType* GetType(FAllocationContext Context, UStruct* InType, bool bRequireImport = true)
	{
		if (!InType)
		{
			return &GlobalFalse();
		}
		else if (UVerseClass* VerseClass = Cast<UVerseClass>(InType))
		{
			return VerseClass->Class.Get();
		}
		else if (UVerseStruct* VerseStruct = Cast<UVerseStruct>(InType))
		{
			return VerseStruct->Class.Get();
		}
		else
		{
			VNamedType* ImportedType = AutoRTFM::Open([Context, InType] {
				return GlobalProgram ? GlobalProgram->LookupImport(Context, InType) : nullptr;
			});
			if (bRequireImport)
			{
				V_DIE_UNLESS(ImportedType);
			}
			return ImportedType;
		}
	}

#if WITH_VERSE_VM_LAYOUT
	// This class is used via FVRestValueProperty, so must be a thin wrapper around this pointer.
	TWriteBarrier<VType> Type;
#else
	// This class is used via FObjectProperty, so must be a thin wrapper around this pointer.
	TObjectPtr<UStruct> Type;
#endif
};
#endif

template <class T, class BaseType = FNativeType, bool bAllowInvalid = false>
class TNativeSubtype : public BaseType
{
public:
	TNativeSubtype() = delete;
	TNativeSubtype(EDefaultConstructNativeType)
		: BaseType(EDefaultConstructNativeType::UnsafeDoNotUse) {}
	TNativeSubtype(BaseType&& Other)
		: BaseType(MoveTemp(Other)) { CheckValid(); }
	TNativeSubtype(const BaseType& Other)
		: BaseType(Other) { CheckValid(); }
	TNativeSubtype& operator=(BaseType&& Other)
	{
		BaseType::operator=(MoveTemp(Other));
		CheckValid();
		return *this;
	}
	TNativeSubtype& operator=(const BaseType& Other)
	{
		BaseType::operator=(Other);
		CheckValid();
		return *this;
	}

	using BaseType::AsUEClassChecked;
	using BaseType::IsTypeOf;

	TNativeSubtype(UClass* InType)
		: BaseType(InType)
	{
		CheckValid();
	}

	static TOptional<TNativeSubtype> TryCreate(UClass* InType);

	bool IsValid() const;

	bool ValidateOrRaiseRuntimeError() const
	{
		if (!IsValid())
		{
			RAISE_VERSE_RUNTIME_ERROR_CODE(ERuntimeDiagnostic::ErrRuntime_NativeInternal);
			return false;
		}
		return true;
	}

private:
	void CheckValid() const
	{
		if constexpr (!bAllowInvalid)
		{
			check(IsValid());
		}
	}
};

// Support for castable types

class FNativeCastableType : public FNativeType
{
public:
	using FNativeType::FNativeType;
	using FNativeType::IsTypeOf;
};

template <class T>
using TNativeCastableSubtype = TNativeSubtype<T, FNativeCastableType>;

// Support for concrete types

class FNativeConcreteType : public FNativeType
{
public:
	using FNativeType::FNativeType;
	using FNativeType::IsTypeOf;
};

template <class T>
using TNativeConcreteSubtype = TNativeSubtype<T, FNativeConcreteType, true>;

// Support for castable and concrete types

class FNativeCastableConcreteType : public FNativeCastableType
{
public:
	using FNativeCastableType::FNativeCastableType;
};

template <class T>
using TNativeCastableConcreteSubtype = TNativeSubtype<T, FNativeCastableConcreteType, true>;

template <class T, class BaseType, bool bAllowInvalid>
inline TOptional<TNativeSubtype<T, BaseType, bAllowInvalid>> TNativeSubtype<T, BaseType, bAllowInvalid>::TryCreate(UClass* InType)
{
	if (!InType || !InType->IsChildOf(T::StaticClass()))
	{
		return {};
	}
	if constexpr (std::is_base_of_v<FNativeCastableType, BaseType>)
	{
		if (IsParametricType(InType))
		{
			return {};
		}
	}
	TNativeSubtype Result(EDefaultConstructNativeType::UnsafeDoNotUse);
	if (!Result.TryInit(InType) || !Result.IsValid())
	{
		return {};
	}
	return Result;
}

template <class T, class BaseType, bool bAllowInvalid>
inline bool TNativeSubtype<T, BaseType, bAllowInvalid>::IsValid() const
{
	if constexpr (std::is_base_of_v<FNativeCastableType, BaseType>)
	{
		if (this->IsParametric())
		{
			return false;
		}
	}
	UClass* UEClass = this->AsUEClassNullableUnsafeDoNotUse();
	return UEClass && UEClass->IsChildOf(T::StaticClass());
}
} // namespace Verse
