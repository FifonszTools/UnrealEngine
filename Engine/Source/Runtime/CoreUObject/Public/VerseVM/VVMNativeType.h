// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "Templates/Casts.h"
#include "UObject/Class.h"
#include "UObject/Object.h"
#include "UObject/ObjectPtr.h"
#include "VerseVM/VVMFalse.h"
#include "VerseVM/VVMGlobalProgram.h"
#include "VerseVM/VVMRuntimeError.h"
#include "VerseVM/VVMVerseClass.h"
#include "VerseVM/VVMWriteBarrier.h"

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
	UStruct* AsUEStructNullableUnsafeDoNotUse() const { return Type.Get(); }
	UClass* AsUEClassNullableUnsafeDoNotUse() const { return Cast<UClass>(AsUEStructNullableUnsafeDoNotUse()); }
	UClass* AsUEClassCheckedUnsafeDoNotUse() const { return AsUEClassChecked(); }

protected:
	UClass* AsUEClassChecked() const
	{
		return CastChecked<UClass>(Type);
	}

	bool IsTypeOf(const UObject* Obj) const
	{
		if (const UClass* Class = Cast<const UClass>(Type))
		{
			return Obj->IsA(Class);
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
	UClass* AsUEClassChecked() const
	{
		UClass* Result = AsUEClassNullableUnsafeDoNotUse();
		check(Result);
		return Result;
	}

	bool IsTypeOf(const UObject* Obj) const
	{
		return Obj->IsA(AsUEClassNullableUnsafeDoNotUse());
	}

private:
	friend class ::FVRestValueProperty;
	friend struct Verse::FNativeConverter;
	template <typename NativeType, typename>
	friend struct Verse::TToVValue;

	static VType* GetType(FAllocationContext Context, UStruct* InType)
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
				return GlobalProgram->LookupImport(Context, InType);
			});
			V_DIE_UNLESS(ImportedType);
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
	bool IsValid() const;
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

class FNativeCastableConcreteType : public FNativeType
{
public:
	using FNativeType::FNativeType;
	using FNativeType::IsTypeOf;
};

template <class T>
using TNativeCastableConcreteSubtype = TNativeSubtype<T, FNativeCastableConcreteType, true>;

template <class T, class BaseType, bool bAllowInvalid>
inline bool TNativeSubtype<T, BaseType, bAllowInvalid>::IsValid() const
{
	UClass* UEClass = this->AsUEClassNullableUnsafeDoNotUse();
	return UEClass && UEClass->IsChildOf(T::StaticClass());
}
} // namespace Verse
