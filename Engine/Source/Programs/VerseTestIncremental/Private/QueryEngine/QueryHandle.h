// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "QueryEngine/NessBlob.h"
#include "QueryEngine/PackedData.h"
#include "QueryEngine/QueryHash.h"

#include "Containers/Array.h"
#include "Containers/UnrealString.h"
#include "HAL/Platform.h"
#include "HAL/UnrealMemory.h"
#include "Memory/MemoryView.h"
#include "Templates/UnrealTemplate.h"

#include <new>
#include <type_traits>

class IQuerySession;
struct FDataItemType;

/** Handles resolve through this. */
extern IQuerySession* GCurrentQuerySession;

template <typename T>
class TQueryHandle;

/** Reads a slot as raw bytes. */
class TQueryHandleUntyped
{
public:
	/** Zero for a null handle. */
	FQueryHash Identity;

	/** The same handle, by identity. Reads nothing: the query does not depend on either value. */
	bool operator==(const TQueryHandleUntyped& Other) const { return Identity == Other.Identity; }

	/** An order by identity: fixed for a given set of handles, but not source order. Reads nothing. */
	bool operator<(const TQueryHandleUntyped& Other) const { return Identity < Other.Identity; }

	/**
	 * The handle of this handle's metadata, null for a null handle. Getting it reads nothing.
	 * It is empty if the handle was finalized with no metadata. TMetadata is the type the metadata was finalized as,
	 * or a declared base of it: reading it as another type asserts.
	 * Not for a handle that is itself metadata, which has none.
	 */
	template <typename TMetadata>
	TQueryHandle<TMetadata> GetMetadataHandle() const;

	/**
	 * Tells the session that the handle is going to be read, so that what fills it in can go ahead. Does not wait:
	 * a query demands each handle it needs, then reads them. Reads nothing, so the query does not depend on the
	 * handle until it reads it. Nothing for a null handle.
	 */
	void Demand() const;

	/** ReaderType is the type the caller reads the value as: the type it was finalized as, or a declared base of it. */
	const void* GetUntyped(const FDataItemType* ReaderType) const;

	/**
	 * Finalized with no value. Not for a null handle.
	 * Waits for the handle, like Get, but the query depends only on whether it is empty, not on its value.
	 */
	bool IsEmpty() const;

	/** Null, or finalized with no value. As IsEmpty unless the handle is null. */
	bool IsNullOrEmpty() const;

	/** No bytes if the handle is empty. */
	FMemoryView GetBytes() const;

	/** Hash of the value, zero if the handle is empty. Reads the handle, like Get. */
	FQueryHash GetContentHash() const;

private:
	// Zero for a null handle
	FQueryHash GetMetadataIdentity() const;
};

/**
 * What the session needs to do with the value in a typed slot. A value is saved with Ness and loaded to be read,
 * unless its type is packed, see CUsesPackedSerializer: then the saved bytes are the value, and are read in place.
 */
struct FDataItemType
{
	void (*Destroy)(void* DataItem);

	TArray64<uint8> (*Save)(const void* DataItem);

	bool (*Resave)(FMemoryView Blob, TArray64<uint8>& OutBlob);

	// A new value from a saved blob, allocated with FMemory::Malloc. Null if the blob does not load.
	// No function if the type is packed.
	void* (*Load)(FMemoryView Blob);

	// Ness name of the type
	FString (*GetTypeName)();

	// See HashNessSchema, and HashPackedSchema if the type is packed. Hashed with that of the declared base, if there is one.
	FQueryHash (*GetSchemaHash)();

	// Type of the struct's declared base, null if it declares none. A value may be read as its declared bases.
	const FDataItemType* (*GetBase)();

	bool IsPacked() const { return Load == nullptr; }
};

/** A struct declares its base with `using Super = FBase;`. The base is then at the same address, and is a handle type too. */
template <typename T>
concept CDeclaresDataItemBase = requires { typename T::Super; };

/** TBase is TDerived's declared base, or a declared base of that. */
template <typename TDerived, typename TBase>
inline constexpr bool TIsDeclaredDataItemBase = false;

template <CDeclaresDataItemBase TDerived, typename TBase>
inline constexpr bool TIsDeclaredDataItemBase<TDerived, TBase> = std::is_same_v<typename TDerived::Super, TBase> || TIsDeclaredDataItemBase<typename TDerived::Super, TBase>;

template <typename T>
void* LoadDataItem(FMemoryView Blob)
{
	T* Loaded = new (FMemory::Malloc(sizeof(T), alignof(T))) T{};
	if (!LoadNessBlob(Blob, *Loaded))
	{
		Loaded->~T();
		FMemory::Free(Loaded);
		return nullptr;
	}
	return Loaded;
}

template <typename T>
inline const FDataItemType TDataItemType = {
	[](void* DataItem) { static_cast<T*>(DataItem)->~T(); },
	[](const void* DataItem)
	{
		if constexpr (CUsesPackedSerializer<T>)
		{
			return PackData(*static_cast<const T*>(DataItem));
		}
		else
		{
			return SaveNessBlob(*static_cast<const T*>(DataItem));
		}
	},
	[](FMemoryView Blob, TArray64<uint8>& OutBlob)
	{
		if constexpr (CUsesPackedSerializer<T>)
		{
			OutBlob = PackData(*ViewPackedData<T>(Blob));
			return true;
		}
		else
		{
			T Scratch{};
			if (!LoadNessBlob(Blob, Scratch))
			{
				return false;
			}
			OutBlob = SaveNessBlob(Scratch);
			return true;
		}
	},
	CUsesPackedSerializer<T> ? nullptr : &LoadDataItem<T>,
	[]() { return GetNessTypeName<T>(); },
	[]()
	{
		static const FQueryHash Hash = []()
		{
			FQueryHash Own;
			if constexpr (CUsesPackedSerializer<T>)
			{
				Own = HashPackedSchema<T>();
			}
			else
			{
				Own = HashNessSchema<T>();
			}

			if constexpr (CDeclaresDataItemBase<T>)
			{
				FQueryHashBuilder Builder;
				Builder.Update(Own);
				Builder.Update(TDataItemType<typename T::Super>.GetSchemaHash());
				return Builder.Finalize();
			}
			else
			{
				return Own;
			}
		}();
		return Hash;
	},
	[]() -> const FDataItemType*
	{
		if constexpr (CDeclaresDataItemBase<T>)
		{
			static_assert(!std::is_same_v<typename T::Super, T> && std::is_base_of_v<typename T::Super, T>, "Super is not a base of the struct.");
			static_assert(!std::is_polymorphic_v<T>, "Handle data has no virtual functions.");
			static_assert(CUsesPackedSerializer<T> == CUsesPackedSerializer<typename T::Super>, "A struct and its declared base are both packed, or neither is.");
			return &TDataItemType<typename T::Super>;
		}
		else
		{
			return nullptr;
		}
	}};


/** Fills a slot with raw bytes. */
class FOutputHandleUntyped : public TQueryHandleUntyped
{
public:
	/** Publishes the bytes as the handle's value, with no metadata. A handle is finalized once. */
	void FinalizeBytes(TArray64<uint8>&& Bytes) const;

	/** Publishes the handle with no value and no metadata. */
	void FinalizeEmpty() const;

	/**
	 * Instead of finalizing: readers of this handle read Target. Target does not need to be finalized.
	 * This handle has no metadata: Target's is not passed on.
	 */
	void FinalizeForward(const TQueryHandleUntyped& Target) const;

	/** As FinalizeForward, and readers of this handle's metadata read Target's. */
	void FinalizeForwardWithMetadata(const TQueryHandleUntyped& Target) const;

protected:
	// Each of these fills in one of the handle's two slots. A public function fills in both.
	// Saved is a value as Type saves it.
	// The metadata of a handle is finalized before the handle is.
	void FinalizeUntyped(TArray64<uint8>&& Saved, const FDataItemType* Type) const;
	void FinalizeForwardUntyped(const TQueryHandleUntyped& Target) const;
	void FinalizeEmptyUntyped() const;
	void FinalizeMetadataUntyped(TArray64<uint8>&& Saved, const FDataItemType* Type) const;
	void FinalizeMetadataEmpty() const;
};

template <typename T>
class TOutputHandle;

template <typename T>
class TQueryHandle : public TQueryHandleUntyped
{
public:
	TQueryHandle() = default;

	TQueryHandle(const TOutputHandle<T>& OutputHandle);

	/**
	 * From a handle of a struct derived from T. The value is read as its T base, which is at the same address.
	 * TDerived must declare the base, see CDeclaresDataItemBase: a read checks the type against the declared bases.
	 */
	template <typename TDerived>
		requires (!std::is_same_v<TDerived, T> && std::is_base_of_v<T, TDerived>)
	TQueryHandle(const TQueryHandle<TDerived>& Other)
	{
		static_assert(!std::is_polymorphic_v<TDerived>, "Handle data has no virtual functions.");
		static_assert(TIsDeclaredDataItemBase<TDerived, T>, "The derived struct does not declare this base: using Super = FBase;");
		Identity = Other.Identity;
	}

	/** Null if the handle is empty. */
	const T* Get() const;

	// The memory holds a T, not bytes that mean anything to a reader.
	FMemoryView GetBytes() const = delete;
};

template <typename T>
class TOutputHandle : public FOutputHandleUntyped
{
public:
	/**
	 * Publishes the value, with no metadata. A handle is finalized once.
	 * T must be reflected for Ness, or have a custom Ness binding. The value is saved and not kept: what a reader
	 * gets is loaded from what was saved, or is the saved bytes if T is packed.
	 */
	void Finalize(const T& Value) const;

	/** As Finalize, and publishes Metadata as the handle's metadata, see GetMetadataHandle. TMetadata as T. */
	template <typename TMetadata>
	void FinalizeWithMetadata(const T& Value, const TMetadata& Metadata) const;

	/** Publishes the handle with no value, and Metadata as its metadata. */
	template <typename TMetadata>
	void FinalizeEmptyWithMetadata(const TMetadata& Metadata) const;

	void FinalizeForward(const TQueryHandle<T>& Target) const;

	void FinalizeForwardWithMetadata(const TQueryHandle<T>& Target) const;

	/** As FinalizeForward, and publishes Metadata as this handle's metadata. Target's is not passed on. */
	template <typename TMetadata>
	void FinalizeForwardWithMetadata(const TQueryHandle<T>& Target, const TMetadata& Metadata) const;

	void FinalizeBytes(TArray64<uint8>&& Bytes) const = delete;
};

template <typename TMetadata>
TQueryHandle<TMetadata> TQueryHandleUntyped::GetMetadataHandle() const
{
	TQueryHandle<TMetadata> Metadata;
	Metadata.Identity = GetMetadataIdentity();
	return Metadata;
}

template <typename T>
TQueryHandle<T>::TQueryHandle(const TOutputHandle<T>& OutputHandle)
{
	Identity = OutputHandle.Identity;
}

// The handle a reader gets for an output handle
template <typename T>
TQueryHandle<T> ToReadHandle(const TOutputHandle<T>& OutputHandle)
{
	return OutputHandle;
}

inline TQueryHandleUntyped ToReadHandle(const FOutputHandleUntyped& OutputHandle)
{
	return OutputHandle;
}

/**
 * A query input that does not hold the query back: it may start before the handle is finalized. The handle is only
 * a dependency, and its producer is only requested, once the query reads it, as with a handle found in a result.
 */
template <typename T>
class TLazyQueryHandle : public TQueryHandle<T>
{
public:
	TLazyQueryHandle() = default;

	TLazyQueryHandle(const TQueryHandle<T>& Handle)
		: TQueryHandle<T>(Handle)
	{
	}

	TLazyQueryHandle(const TOutputHandle<T>& OutputHandle)
		: TQueryHandle<T>(OutputHandle)
	{
	}
};

template <typename T>
inline constexpr bool TIsLazyQueryHandle = false;

template <typename T>
inline constexpr bool TIsLazyQueryHandle<TLazyQueryHandle<T>> = true;

template <typename T>
const T* TQueryHandle<T>::Get() const
{
	return static_cast<const T*>(GetUntyped(&TDataItemType<T>));
}

template <typename T>
void TOutputHandle<T>::FinalizeForward(const TQueryHandle<T>& Target) const
{
	FOutputHandleUntyped::FinalizeForward(Target);
}

template <typename T>
void TOutputHandle<T>::FinalizeForwardWithMetadata(const TQueryHandle<T>& Target) const
{
	FOutputHandleUntyped::FinalizeForwardWithMetadata(Target);
}

template <typename T>
template <typename TMetadata>
void TOutputHandle<T>::FinalizeForwardWithMetadata(const TQueryHandle<T>& Target, const TMetadata& Metadata) const
{
	FinalizeMetadataUntyped(TDataItemType<TMetadata>.Save(&Metadata), &TDataItemType<TMetadata>);
	FinalizeForwardUntyped(Target);
}

template <typename T>
template <typename TMetadata>
void TOutputHandle<T>::FinalizeEmptyWithMetadata(const TMetadata& Metadata) const
{
	FinalizeMetadataUntyped(TDataItemType<TMetadata>.Save(&Metadata), &TDataItemType<TMetadata>);
	FinalizeEmptyUntyped();
}

template <typename T>
void TOutputHandle<T>::Finalize(const T& Value) const
{
	FinalizeMetadataEmpty();
	FinalizeUntyped(TDataItemType<T>.Save(&Value), &TDataItemType<T>);
}

template <typename T>
template <typename TMetadata>
void TOutputHandle<T>::FinalizeWithMetadata(const T& Value, const TMetadata& Metadata) const
{
	FinalizeMetadataUntyped(TDataItemType<TMetadata>.Save(&Metadata), &TDataItemType<TMetadata>);
	FinalizeUntyped(TDataItemType<T>.Save(&Value), &TDataItemType<T>);
}
