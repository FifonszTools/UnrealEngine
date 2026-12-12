// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VerseVM/VVMPersistence.h"
#include "Containers/VersePath.h"
#include "Dom/JsonObject.h"
#include "Dom/JsonValue.h"
#include "Math/Quat.h"
#include "HAL/IConsoleManager.h"
#include "UObject/Class.h"
#include "UObject/UObjectHash.h"
#include "VerseVM/VVMJson.h"
#include "VerseVM/VVMLog.h"
#include "VerseVM/VVMVerseClass.h"
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
#include "Misc/StringBuilder.h"
#include "VerseVM/VVMNamedType.h"
#include "VerseVM/VVMNames.h"
#endif

namespace Verse
{

static TAutoConsoleVariable<bool> CVarPersistablePolymorphicLoad(
	TEXT("verse.PersistablePolymorphicLoad"),
	true,
	TEXT("When true, loading a persisted object constructs the persistable subclass named by its `$class_name` instead of always constructing the declared class."
	"WARNING: This cvar cannot be safely set to false after real shipping persistence data has been written.  That data would be loaded incorrectly."),
	ECVF_Default);

TOptional<TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>> MapFromPersistentJson(const FJsonObject& JsonObject)
{
	TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>> JsonValues;
	for (auto&& [FieldKey, FieldJsonValue] : JsonObject.Values)
	{
		// Ignore dummy padding field, package name field, and class name field.
		int32 Index;
		const FStringView FieldKeyView(FieldKey);
		if (FieldKeyView.FindChar('$', Index))
		{
			continue;
		}
		TOptional<FStringView> ShortName = NameToShortName(FieldKeyView);
		if (!ShortName)
		{
			return {};
		}
		JsonValues.Emplace(FString(*ShortName), FieldJsonValue);
	}
	return JsonValues;
}

TSharedPtr<FJsonObject> MigrateVector3AsPositionJson(const FJsonObject& JsonObject)
{
	TOptional<TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>> JsonValues = MapFromPersistentJson(JsonObject);
	if (!JsonValues)
	{
		return nullptr;
	}
	// Reads the number in the field `FieldName` of `InJsonValues`. Fails if there is no such field or it is not a number.
	auto FindNumber = [](const TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>& InJsonValues, const TCHAR* FieldName, double& OutValue)
	{
		const TSharedPtr<FJsonValue>* JsonValue = InJsonValues.Find(FieldName);
		return JsonValue && (*JsonValue)->TryGetNumber(OutValue);
	};

	double Forward, Left, Up;
	if (!FindNumber(*JsonValues, TEXT("X"), Forward) || !FindNumber(*JsonValues, TEXT("Y"), Left) || !FindNumber(*JsonValues, TEXT("Z"), Up))
	{
		return nullptr;
	}
	if (Left != 0.0)
	{
		Left = -Left;
	}

	TSharedRef<FJsonObject> Migrated = MakeShared<FJsonObject>();
	Migrated->SetField(ShortNameToFieldName(TEXT("Forward")), MakeShared<FJsonValueNumber>(Forward));
	Migrated->SetField(ShortNameToFieldName(TEXT("Left")), MakeShared<FJsonValueNumber>(Left));
	Migrated->SetField(ShortNameToFieldName(TEXT("Up")), MakeShared<FJsonValueNumber>(Up));
	return Migrated;
}

TSharedRef<FJsonObject> RotationToPersistentJson(const FQuat& Quaternion)
{
	TSharedRef<FJsonObject> QuaternionJsonObject = MakeShared<FJsonObject>();
	QuaternionJsonObject->SetField(ShortNameToFieldName(TEXT("X")), MakeShared<FJsonValueNumber>(Quaternion.X));
	QuaternionJsonObject->SetField(ShortNameToFieldName(TEXT("Y")), MakeShared<FJsonValueNumber>(Quaternion.Y));
	QuaternionJsonObject->SetField(ShortNameToFieldName(TEXT("Z")), MakeShared<FJsonValueNumber>(Quaternion.Z));
	QuaternionJsonObject->SetField(ShortNameToFieldName(TEXT("W")), MakeShared<FJsonValueNumber>(Quaternion.W));
	TSharedRef<FJsonObject> JsonObject = MakeShared<FJsonObject>();
	JsonObject->SetField(ShortNameToFieldName(TEXT("Quaternion")), MakeShared<FJsonValueObject>(MoveTemp(QuaternionJsonObject)));
	return JsonObject;
}

bool RotationFromPersistentJson(const FJsonObject& JsonObject, FQuat& Quaternion)
{
	TOptional<TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>> JsonValues = MapFromPersistentJson(JsonObject);
	if (!JsonValues)
	{
		return false;
	}
	const TSharedPtr<FJsonValue>* QuaternionJsonValue = JsonValues->Find(TEXT("Quaternion"));
	if (!QuaternionJsonValue)
	{
		return true;
	}
	const TSharedPtr<FJsonObject>* QuaternionJsonObject;
	if (!(*QuaternionJsonValue)->TryGetObject(QuaternionJsonObject))
	{
		return false;
	}
	TOptional<TMap<FJsonObject::FStringType, TSharedPtr<FJsonValue>>> ComponentJsonValues = MapFromPersistentJson(**QuaternionJsonObject);
	if (!ComponentJsonValues)
	{
		return false;
	}
	// A missing component keeps its value, as a missing field of any other struct does.
	auto ReadComponent = [&ComponentJsonValues](const TCHAR* ComponentName, double& OutComponent)
	{
		const TSharedPtr<FJsonValue>* ComponentJsonValue = ComponentJsonValues->Find(ComponentName);
		return !ComponentJsonValue || (*ComponentJsonValue)->TryGetNumber(OutComponent);
	};
	return ReadComponent(TEXT("X"), Quaternion.X)
		&& ReadComponent(TEXT("Y"), Quaternion.Y)
		&& ReadComponent(TEXT("Z"), Quaternion.Z)
		&& ReadComponent(TEXT("W"), Quaternion.W);
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
bool IsRotation(const VNamedType& Type)
{
	TUtf8StringBuilder<64> ScopeName;
	Type.AppendScopeName(ScopeName);
	return ScopeName.ToView() == "/Verse.org/SpatialMath/rotation";
}
#endif

bool IsPersistablePolymorphicLoadEnabled()
{
	return CVarPersistablePolymorphicLoad.GetValueOnAnyThread();
}

namespace
{
struct FPersistentClassCache
{
	TMap<const UClass*, FString> ClassNames;
#if WITH_VERSE_VM || defined(__INTELLISENSE__)
	TMap<const VNamedType*, FUtf8String> VMClassNames;
#endif
	// Declared class to `$class_name`'s key string (FVersePath::MakeKeyString) to the class it resolves to, or null if none.
	// The outer "Field's Declared Class mapping level makes this into a map of verse paths
	// that are allowed to load into this field type, aka the type itself and subclasses.  Essentially 
	// baking a 'is child of' test into the cache.  
	TMap<const UClass*, TMap<FString, const UClass*>> ClassesByVersePath;
};

thread_local int32 PersistentClassCacheScopeDepth = 0;
thread_local FPersistentClassCache* PersistentClassCache = nullptr;

// The cache is made on first use, so scopes cost nothing when no class is named, e.g. for other JSON formats.
FPersistentClassCache* GetPersistentClassCache()
{
	if (PersistentClassCacheScopeDepth == 0)
	{
		return nullptr;
	}
	if (!PersistentClassCache)
	{
		PersistentClassCache = new FPersistentClassCache;
	}
	return PersistentClassCache;
}
} // namespace

FPersistentClassCacheScope::FPersistentClassCacheScope()
{
	++PersistentClassCacheScopeDepth;
}

FPersistentClassCacheScope::~FPersistentClassCacheScope()
{
	if (--PersistentClassCacheScopeDepth == 0)
	{
		delete PersistentClassCache;
		PersistentClassCache = nullptr;
	}
}

static const UClass* RequireConstructible(const UClass& Class, FStringView ClassName)
{
	if (Class.HasAnyClassFlags(CLASS_Abstract))
	{
		UE_LOGF(LogVerseVM, Error, "Persisted object names abstract class `%ls` (`$class_name` \"%.*ls\"); it can't be constructed.",
			*Class.GetPathName(), ClassName.Len(), ClassName.GetData());
		return nullptr;
	}
	return &Class;
}

static FString MakePersistentClassName(const UClass& Class)
{
	if (const UVerseClass* VerseClass = Cast<UVerseClass>(&Class))
	{
		UE::Core::FVersePath VersePath = VerseClass->GetVersePath();
		if (VersePath.IsValid())
		{
			return ::MoveTemp(VersePath).ToString();
		}
	}
	// Only Verse classes are persistable, so this is unexpected; fall back to the pre-Verse-path format.
	ensureMsgf(false, TEXT("Persisting an object of class `%s`, which has no Verse path."), *Class.GetPathName());
	return Class.GetName();
}

FString GetPersistentClassName(const UClass& Class)
{
	FPersistentClassCache* Cache = GetPersistentClassCache();
	if (!Cache)
	{
		return MakePersistentClassName(Class);
	}
	if (const FString* ClassName = Cache->ClassNames.Find(&Class))
	{
		return *ClassName;
	}
	return Cache->ClassNames.Add(&Class, MakePersistentClassName(Class));
}

#if WITH_VERSE_VM || defined(__INTELLISENSE__)
static FUtf8String MakePersistentClassName(const VNamedType& Type)
{
	TUtf8StringBuilder<Names::DefaultNameLength> ClassName;
	Type.AppendScopeName(ClassName);
	return FUtf8String{ClassName.ToView()};
}

FUtf8String GetPersistentClassName(const VNamedType& Type)
{
	FPersistentClassCache* Cache = GetPersistentClassCache();
	if (!Cache)
	{
		return MakePersistentClassName(Type);
	}
	if (const FUtf8String* ClassName = Cache->VMClassNames.Find(&Type))
	{
		return *ClassName;
	}
	return Cache->VMClassNames.Add(&Type, MakePersistentClassName(Type));
}
#endif

// Finds `DeclaredClass` or a loaded subclass whose Verse path has the key string `ClassKey` (see FVersePath::MakeKeyString),
// so the Verse domain matches case-insensitively, as FVersePath compares it.
static const UClass* FindClassByVersePath(FStringView ClassKey, const UClass& DeclaredClass)
{
	auto HasVersePath = [ClassKey](const UClass& Class)
	{
		const UVerseClass* VerseClass = Cast<UVerseClass>(&Class);
		return VerseClass && ClassKey.Equals(VerseClass->GetVersePath().ToKeyString(), ESearchCase::CaseSensitive);
	};
	if (HasVersePath(DeclaredClass))
	{
		return &DeclaredClass;
	}
	TArray<UClass*> Subclasses;
	GetDerivedClasses(&DeclaredClass, Subclasses);
	for (const UClass* Subclass : Subclasses)
	{
		if (HasVersePath(*Subclass))
		{
			return Subclass;
		}
	}
	return nullptr;
}

static const UClass* FindClassByVersePathCached(const FString& ClassName, const UClass& DeclaredClass)
{
	FString ClassKey = UE::Core::FVersePath::MakeKeyString(ClassName);
	FPersistentClassCache* Cache = GetPersistentClassCache();
	if (!Cache)
	{
		return FindClassByVersePath(ClassKey, DeclaredClass);
	}
	TMap<FString, const UClass*>& Classes = Cache->ClassesByVersePath.FindOrAdd(&DeclaredClass);
	if (const UClass* const* Class = Classes.Find(ClassKey))
	{
		return *Class;
	}
	const UClass* Class = FindClassByVersePath(ClassKey, DeclaredClass);
	return Classes.Add(::MoveTemp(ClassKey), Class);
}

const UClass* ResolvePersistentObjectClass(const FJsonObject& JsonObject, const UClass& DeclaredClass)
{
	// Only saves written since persistable classes could have subclasses name the class by its full Verse path. Older
	// saves name it relative to its package, or not at all, and can only hold the declared class.
	FString ClassName;
	if (!IsPersistablePolymorphicLoadEnabled()
		|| !JsonObject.TryGetStringField(Persistence::ClassNameKey, ClassName)
		|| !ClassName.StartsWith(TEXT("/"), ESearchCase::CaseSensitive))
	{
		return RequireConstructible(DeclaredClass, ClassName);
	}

	const UClass* NamedClass = FindClassByVersePathCached(ClassName, DeclaredClass);
	if (!NamedClass)
	{
		UE_LOGF(LogVerseVM, Warning, "Persisted object names class `%ls`, which isn't `%ls` or a loaded subclass of it; loading it as `%ls`.",
			*ClassName, *DeclaredClass.GetPathName(), *DeclaredClass.GetPathName());
		return RequireConstructible(DeclaredClass, ClassName);
	}
	return RequireConstructible(*NamedClass, ClassName);
}

} // namespace Verse
