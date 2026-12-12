// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.
#pragma once

#include "AutoRTFM/Defines.h"
#include "Containers/SharedString.h"
#include "Containers/UnrealString.h"
#include "Containers/Utf8String.h"
#include "Delegates/Delegate.h"
#include "Dom/JsonObject.h"
#include "Math/MathFwd.h"
#include "Templates/Function.h"
#include "VerseVM/VVMValue.h"

#include "VVMPersistence.generated.h"

class FJsonValue;
class FJsonObject;
class UClass;

namespace Verse
{
COREUOBJECT_API TOptional<TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>> MapFromPersistentJson(const FJsonObject& JsonObject);

// Persisted /UnrealEngine.com `vector3` values have fields X, Y and Z where /Verse.org `vector3` values have Forward, Left and Up.
// Returns `JsonObject` in the new representation if it is a persisted /UnrealEngine.com `vector3`, otherwise null.
// The value is migrated as a position, which negates the Left axis.
COREUOBJECT_API TSharedPtr<FJsonObject> MigrateVector3AsPositionJson(const FJsonObject& JsonObject);

/** Whether loading a persisted object may construct a persistable subclass of the declared class (`verse.PersistablePolymorphicLoad`). */
COREUOBJECT_API bool IsPersistablePolymorphicLoadEnabled();

/**
 * While alive, caches the class names that saving writes and the classes that loading resolves, which repeat for every
 * object of the same class in a save. Scopes nest: the cache lives until the outermost scope on the thread ends. Classes
 * can't change during one save or load, so nothing in the cache needs invalidating.
 */
class FPersistentClassCacheScope
{
public:
	COREUOBJECT_API FPersistentClassCacheScope();
	COREUOBJECT_API ~FPersistentClassCacheScope();
	UE_NONCOPYABLE(FPersistentClassCacheScope);
};

/**
 * The `$class_name` written for a persisted object of class `Class`: the class's full Verse path, e.g.
 * `/owner@fortnite.com/Project/A/class1`.
 */
COREUOBJECT_API FString GetPersistentClassName(const UClass& Class);

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
struct VNamedType;

/** As GetPersistentClassName, for a VerseVM class. */
COREUOBJECT_API FUtf8String GetPersistentClassName(const VNamedType& Type);
#endif

/**
 * Chooses the class to construct when loading a persisted object into a value whose declared class is `DeclaredClass`.
 *
 * A `$class_name` starting with `/` is a full Verse path (see GetPersistentClassName), matched against `DeclaredClass`
 * and its loaded subclasses; the match is returned when polymorphic loading is enabled. Otherwise returns
 * `DeclaredClass`, including, after a warning, when the full path matches neither. Saves without a full path predate
 * persistable subclasses, so they can only hold the declared class.
 * Returns nullptr, after logging why, when the class to construct is abstract.
 */
COREUOBJECT_API const UClass* ResolvePersistentObjectClass(const FJsonObject& JsonObject, const UClass& DeclaredClass);

template <typename TShortName>
FString ShortNameToFieldName(TShortName&& ShortName)
{
	return "x_" + FString{::Forward<TShortName>(ShortName)};
}

template <typename TArg>
TOptional<TArg> NameToShortName(TArg PropertyName)
{
	int32 Index;
	// Remove everything up to and including the 'x' of "__verse_0x".
	if (!PropertyName.FindChar('x', Index))
	{
		return {};
	}
	PropertyName.RightChopInline(Index + 1);
	// Remove the hash followed by '_' that follows "__verse_0x".
	if (!PropertyName.FindChar('_', Index))
	{
		return {};
	}
	return PropertyName.RightChop(Index + 1);
}

// The persisted short name of a property: the Verse name of a mangled Verse property, or the property name itself for a
// field of a native type that is not a Verse type, such as the X of the FQuat in `/Verse.org/SpatialMath/rotation`.
template <typename TArg>
TArg PropertyNameToShortName(TArg PropertyName)
{
	if (TOptional<TArg> ShortName = NameToShortName(PropertyName))
	{
		return *ShortName;
	}
	return PropertyName;
}

// `/Verse.org/SpatialMath/rotation` has no Verse fields. Both VMs persist it as its native FQuat, in UE's X/Y/Z/W:
// `{"x_Quaternion":{"x_X":0,"x_Y":0,"x_Z":0,"x_W":1}}`. The BPVM writes that by reflection. The VerseVM doesn't depend on
// reflection, so it writes the FQuat at the start of the struct with these, and FVRotation static_asserts that it is there.
COREUOBJECT_API TSharedRef<FJsonObject> RotationToPersistentJson(const FQuat& Quaternion);

// Reads `RotationToPersistentJson`'s form into `Quaternion`. A missing component keeps its value in `Quaternion`.
// Returns false if a component cannot be read.
COREUOBJECT_API bool RotationFromPersistentJson(const FJsonObject& JsonObject, FQuat& Quaternion);

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
struct VNamedType;

// Whether `Type` is `/Verse.org/SpatialMath/rotation`.
AUTORTFM_DISABLE COREUOBJECT_API bool IsRotation(const VNamedType& Type);
#endif

struct VPersistentMap;

struct FUpdatedPersistentPairSave
{
	// Verse path of the update persistent `var` `weak_map`
	FString Path;
	// Package-relative Verse path of the update persistent `var` `weak_map`
	FString RelativePath;
	// Key of the updated value in the map.
	void* Key;
	// Updated value in the map.
	TSharedPtr<FJsonValue> Value;

#if WITH_VERSE_BPVM
	// `FProperty` of the related persistent `var` `weak_map`
	const FMapProperty* MapProperty;
	// Updated value in the map. The structure of the value can be found in
	// `MapProperty->ValueProp`.
	void* RawValue;
#else
	VValue RawValue;
#endif
};

// Represents an update to a persistent `var` `weak_map`. A range of
// `FUpdatedPair`s is broadcast by `Updated`.
struct FUpdatedPersistentPairVM
{
	// Verse path of the update persistent `var` `weak_map`
	FString Path;
	// Package-relative verse path of the update persistent `var` `weak_map`
	FString RelativePath;
#if WITH_VERSE_BPVM
	// `FProperty` of the related persistent `var` `weak_map`
	const FMapProperty* MapProperty;
	// Key of the updated value in the map.
	void* Key;
	// Updated value in the map. The structure of the value can be found in
	// `MapProperty->ValueProp`.
	void* Value;
#else
	// Key of the updated value in the map.
	VValue Key;
	// Updated value in the map.
	VValue Value;
#endif

#if WITH_VERSE_BPVM
	FUpdatedPersistentPairVM(FString Path, FString RelativePath, const FMapProperty* MapProperty, void* Key, void* Value)
		: Path(::MoveTemp(Path))
		, RelativePath(::MoveTemp(RelativePath))
		, MapProperty(MapProperty)
		, Key(Key)
		, Value(Value)
	{
	}
#else
	FUpdatedPersistentPairVM(FString Path, FString RelativePath, VValue Key, VValue Value)
		: Path(::MoveTemp(Path))
		, RelativePath(::MoveTemp(RelativePath))
		, Key(Key)
		, Value(Value)
	{
	}
#endif

	friend bool operator==(const FUpdatedPersistentPairVM& Left, const FUpdatedPersistentPairVM& Right)
	{
#if WITH_VERSE_BPVM
		return Left.Key == Right.Key && FCString::Strcmp(*Left.Path, *Right.Path) == 0;
#else
		return Left.Key.GetEncodedBits() == Right.Key.GetEncodedBits() && FCString::Strcmp(*Left.Path, *Right.Path) == 0;
#endif
	}

	friend uint32 GetTypeHash(const FUpdatedPersistentPairVM& Arg)
	{
		return FCrc::StrCrc32(*Arg.Path);
	}

	friend bool operator<(const FUpdatedPersistentPairVM& Left, const FUpdatedPersistentPairVM& Right)
	{
#if WITH_VERSE_BPVM
		if (Left.Key < Right.Key)
#else
		if (Left.Key.GetEncodedBits() < Right.Key.GetEncodedBits())
#endif
		{
			return true;
		}
#if WITH_VERSE_BPVM
		if (Right.Key < Left.Key)
#else
		if (Right.Key.GetEncodedBits() < Left.Key.GetEncodedBits())
#endif
		{
			return false;
		}
		return FCString::Strcmp(*Left.Path, *Right.Path) < 0;
	}
};

// The enumerator values must match `uLang::CDataDefinition::EPersistenceExternalAccess`.
UENUM()
enum class EPersistenceExternalAccess : uint8
{
	Internal = 0,
	Read = 1 << 0,
	Write = 1 << 1,
	ReadWrite = Read | Write
};

inline bool IsExternallyWritable(EPersistenceExternalAccess Arg)
{
	return static_cast<uint8>(Arg) & static_cast<uint8>(EPersistenceExternalAccess::Write);
}

class IVersePersistence
{
protected:
	virtual ~IVersePersistence() = default;

public:
	using TPersistablePredicateSave = TFunction<bool(const TSharedPtr<FJsonValue>&)>;
#if WITH_VERSE_BPVM
	using TPersistablePredicateVM = TFunction<bool(const FProperty*, void*)>;
#else
	using TPersistablePredicateVM = TFunction<bool(VValue)>;
#endif

	/**
	 * Get the predicate used for `FitsInPlayerMap` intrinsic
	 */
	AUTORTFM_DISABLE_IF(WITH_VERSE_VM)
	virtual const TPersistablePredicateVM GetPersistablePredicate() const = 0;

	/**
	 * Set the predicate used for `FitsInPlayerMap` intrinsic
	 */
	virtual void SetPersistablePredicate(TPersistablePredicateSave) = 0;

	using EExternalAccess = EPersistenceExternalAccess;

#if WITH_VERSE_BPVM
	/**
	 * Notify of the construction of a persistent `var` `weak_map`
	 */
	AUTORTFM_DISABLE virtual void AddPersistentMap(const FString& Path, const FString& RelativePath, EExternalAccess, const FMapProperty*, UObject* Container) = 0;
#endif
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	/**
	 * Notify of the construction of a persistent `var` `weak_map`
	 */
	AUTORTFM_DISABLE virtual void AddPersistentMap(const FString& Path, const FString& RelativePath, EExternalAccess, const FString& MountPointName, VPersistentMap& Map) = 0;
#endif

	/**
	 * Update a set of key-value pairs in a persistent `var` `weak_map`
	 */
	AUTORTFM_DISABLE virtual void UpdatePersistentPairs(const FUpdatedPersistentPairVM*, const FUpdatedPersistentPairVM*) = 0;

	/**
	 * Event indicating when a persistent `var` is constructed (correlating directly with a call to `AddPersistentMap`)
	 */
	DECLARE_EVENT_FourParams(IVersePersistence, FOnPersistentMapConstructed, const FString& Path, const FString& RelativePath, EExternalAccess, const FString& MountPointName);
	virtual FOnPersistentMapConstructed& OnPersistentMapConstructed() = 0;

	DECLARE_EVENT_OneParam(IVersePersistence, FOnPersistentPairsUpdated, const TArray<FUpdatedPersistentPairSave>&);
	virtual FOnPersistentPairsUpdated& OnPersistentPairsUpdated() = 0;

	DECLARE_EVENT(IVersePersistence, FOnPersistentMapsReleased);
	virtual FOnPersistentMapsReleased& OnPersistentMapsReleased() = 0;

	/**
	 * Event indicating when a new module has persistent maps ready to pair.
	 */
	DECLARE_EVENT(IVersePersistence, FOnPersistentMapsPairable);
	virtual FOnPersistentMapsPairable& OnPersistentMapsPairable() = 0;

	/**
	 * Player joined event, triggered when a player logs into the server.
	 *
	 * @param Player the player that joined
	 */
	DECLARE_EVENT_OneParam(IVersePersistence, FOnPlayerJoined, void* /*Player*/);
	virtual FOnPlayerJoined& OnPlayerJoined() = 0;

	/**
	 * Player left event, triggered when a player logs out of the server.
	 *
	 * @param Player the player that left
	 */
	DECLARE_EVENT_OneParam(IVersePersistence, FOnPlayerLeft, void* /*Player*/);
	virtual FOnPlayerLeft& OnPlayerLeft() = 0;

	/**
	 * Load a joining player's persisted key and value into the persistent `var` `weak_map`
	 * with Verse path `Path`. `Key` is the joining player.
	 * Returns false if the map is unregistered or the JSON value can't be deserialized.
	 */
	virtual bool TryAddPlayerOnJoin(const FString& Path, const void* Key, const TSharedRef<const FJsonValue>& Value) = 0;

	/**
	 * This method is for testing only. Production join goes through `TryAddPlayerOnJoin`.
	 */
#if WITH_VERSE_BPVM
	virtual void TestOnly_AddPlayerOnJoin(const FString& Path, const void* Key, const void* Data) = 0;
#else
	AUTORTFM_DISABLE virtual void TestOnly_AddPlayerOnJoin(const FString& Path, const void* Key, VValue Value) = 0;
	AUTORTFM_DISABLE virtual VValue TestOnly_FromPersistentJson(const FString& Path, const FJsonValue& Value) = 0;
#endif

	/**
	 * Remove a leaving player's key from all persistent `var` `weak_map`s
	 */
	AUTORTFM_DISABLE virtual void RemovePlayerOnLeave(const void* Key) = 0;
};
} // namespace Verse
