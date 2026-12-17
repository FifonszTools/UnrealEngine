// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Misc/AutomationTest.h"

#if WITH_DEV_AUTOMATION_TESTS

#include "Chaos/ChaosArchive.h"
#include "Chaos/ImplicitObjectType.h"
#include "Chaos/Sphere.h"
#include "GeometryCollection/ManagedArrayTypes.h"
#include "Serialization/CustomVersion.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "Templates/UniquePtr.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FManagedArrayTypeDeprecatedNotThreadSafeSharedPtrTest, "System.Physics.Chaos.ManagedArrayType.DeprecatedNotThreadSafeSharedPtr",
	EAutomationTestFlags::EngineFilter | EAutomationTestFlags::EditorContext | EAutomationTestFlags::ClientContext |
	EAutomationTestFlags::ServerContext | EAutomationTestFlags::CommandletContext)

// The deprecated not-thread-safe FImplicitObject shared pointer type must keep its EManagedArrayType value, which is
// serialized, and arrays of it must still be created and serialized as that type.
//
// Collection templates like AddAttribute<T> and FindAttributeTyped<T> aren't used here, because they reach the deprecated
// ManagedArrayType<T> specialization from inside a template, where the deprecation warning can't be suppressed by the caller.
bool FManagedArrayTypeDeprecatedNotThreadSafeSharedPtrTest::RunTest(const FString& Parameters)
{
	PRAGMA_DISABLE_DEPRECATION_WARNINGS
	using FNotThreadSafeArray = TManagedArray<Chaos::NotThreadSafeSharedPtr_FImplicitObject>;
	const EManagedArrayType NotThreadSafeType = EManagedArrayType::FFImplicitObject3SharedPointerType;
	const EManagedArrayType DeducedType = ManagedArrayType<Chaos::NotThreadSafeSharedPtr_FImplicitObject>();
	PRAGMA_ENABLE_DEPRECATION_WARNINGS

	TestEqual(TEXT("Serialized EManagedArrayType value"), (int32)NotThreadSafeType, (int32)EManagedArrayType::FFImplicitObject3ThreadSafeSharedPointerType + 1);
	TestTrue(TEXT("ManagedArrayType<NotThreadSafeSharedPtr_FImplicitObject>()"), DeducedType == NotThreadSafeType);
	TestTrue(TEXT("ManagedArrayType<ThreadSafeSharedPtr_FImplicitObject>()"), ManagedArrayType<Chaos::ThreadSafeSharedPtr_FImplicitObject>() != NotThreadSafeType);

	TArray<uint8> Bytes;
	FCustomVersionContainer CustomVersions;
	{
		PRAGMA_DISABLE_DEPRECATION_WARNINGS
		TArray<Chaos::NotThreadSafeSharedPtr_FImplicitObject> Values;
		Values.SetNum(2);
		Values[1] = Chaos::NotThreadSafeSharedPtr_FImplicitObject(new Chaos::TSphere<Chaos::FReal, 3>(Chaos::FVec3(0.0), 2.0));
		PRAGMA_ENABLE_DEPRECATION_WARNINGS

		FNotThreadSafeArray Array(MoveTemp(Values));
		FMemoryWriter Writer(Bytes);
		Chaos::FChaosArchive ChaosWriter(Writer);
		Array.Serialize(ChaosWriter);
		CustomVersions = ChaosWriter.GetCustomVersions();
	}

	// This is how FManagedArrayCollection creates arrays when loading
	TUniquePtr<FManagedArrayBase> LoadedArray(NewManagedTypedArray(NotThreadSafeType));
	if (!TestNotNull(TEXT("NewManagedTypedArray"), LoadedArray.Get()))
	{
		return false;
	}

	{
		FMemoryReader Reader(Bytes);
		Reader.SetCustomVersions(CustomVersions);
		Chaos::FChaosArchive ChaosReader(Reader);
		LoadedArray->Serialize(ChaosReader);
	}

	const FNotThreadSafeArray& LoadedTypedArray = static_cast<const FNotThreadSafeArray&>(*LoadedArray);
	if (!TestEqual(TEXT("Loaded array size"), LoadedTypedArray.Num(), 2))
	{
		return false;
	}

	TestFalse(TEXT("Loaded null element"), LoadedTypedArray[0].IsValid());
	if (TestTrue(TEXT("Loaded sphere element"), LoadedTypedArray[1].IsValid()))
	{
		TestEqual(TEXT("Loaded sphere type"), (int32)LoadedTypedArray[1]->GetType(), (int32)Chaos::ImplicitObjectType::Sphere);
		TestEqual(TEXT("Loaded sphere radius"), LoadedTypedArray[1]->GetRadiusf(), 2.0f);
	}

	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
