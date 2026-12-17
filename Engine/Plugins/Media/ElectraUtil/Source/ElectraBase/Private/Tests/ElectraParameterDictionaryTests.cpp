// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "CoreMinimal.h"
#include "Misc/AutomationTest.h"
#include "Misc/FrameRate.h"
#include "Misc/Variant.h"
#include "Templates/SharedPointer.h"
#include "ParameterDictionary.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace ElectraParameterDictionaryTests
{
	constexpr EAutomationTestFlags TestFlags = EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter;

	struct FSharedPayload
	{
		int32 Value = 0;
	};
}

/*
	A variant that holds a thread safe shared pointer keeps a reference to the object, a copy of the variant adds one
	more reference to the same object, and clearing or destroying the variants releases those references.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraParamDictSharedPointerOwnershipTest, "Media.ElectraCodecs.Contract.ParamDict.SharedPointerValueKeepsOwnership", ElectraParameterDictionaryTests::TestFlags)
bool FElectraParamDictSharedPointerOwnershipTest::RunTest(const FString& Parameters)
{
	using namespace Electra;
	using FPayload = ElectraParameterDictionaryTests::FSharedPayload;

	TSharedPtr<FPayload, ESPMode::ThreadSafe> Payload = MakeShared<FPayload, ESPMode::ThreadSafe>();
	Payload->Value = 42;
	{
		FVariantValue Original(Payload);
		TestEqual(TEXT("Variant holds one more reference"), Payload.GetSharedReferenceCount(), 2);

		FVariantValue Copy(Original);
		TestEqual(TEXT("Copy adds its own reference"), Payload.GetSharedReferenceCount(), 3);

		TSharedPtr<FPayload, ESPMode::ThreadSafe> FromCopy = Copy.GetSharedPointer<FPayload>();
		TestTrue(TEXT("Copy returns the same object"), FromCopy.Get() == Payload.Get());
		TestEqual(TEXT("Object value is reachable through the copy"), FromCopy.IsValid() ? FromCopy->Value : -1, 42);
		FromCopy.Reset();

		// Replacing the copy with a different type must release the reference it held.
		Copy.Set((int64)7);
		TestEqual(TEXT("Overwriting the copy releases its reference"), Payload.GetSharedReferenceCount(), 2);
		TestEqual(TEXT("Overwritten copy holds the new value"), Copy.SafeGetInt64(-1), (int64)7);

		// Assignment from a shared pointer variant into an existing variant goes through the same copy path.
		FVariantValue Assigned(FString(TEXT("text")));
		Assigned = Original;
		TestEqual(TEXT("Assignment adds a reference"), Payload.GetSharedReferenceCount(), 3);
		TestTrue(TEXT("Assigned variant returns the same object"), Assigned.GetSharedPointer<FPayload>().Get() == Payload.Get());
	}
	TestEqual(TEXT("Destroying the variants releases all their references"), Payload.GetSharedReferenceCount(), 1);
	return true;
}

/*
	The thread safe dictionary copies by value: copies made by the copy constructor, by assignment from another thread
	safe dictionary, by assignment from a plain dictionary and by GetDictionary() do not change when the source changes.
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraParamDictThreadSafeCopiesTest, "Media.ElectraCodecs.Contract.ParamDict.ThreadSafeCopiesAreIndependent", ElectraParameterDictionaryTests::TestFlags)
bool FElectraParamDictThreadSafeCopiesTest::RunTest(const FString& Parameters)
{
	using namespace Electra;

	const FName KeyA(TEXT("pdtest_copy_alpha"));
	const FName KeyB(TEXT("pdtest_copy_beta"));
	const FName KeyC(TEXT("pdtest_copy_gamma"));

	FParamDictTS Source;
	const FVariantValue ValueA((int64)11);
	Source.Set(KeyA, ValueA);
	Source.Set(KeyB, FVariantValue(FString(TEXT("bee"))));

	TArray<FName> Keys;
	Source.GetKeys(Keys);
	TestEqual(TEXT("Source has two keys"), Keys.Num(), 2);
	TestTrue(TEXT("Source keys hold alpha"), Keys.Contains(KeyA));
	TestTrue(TEXT("Source keys hold beta"), Keys.Contains(KeyB));

	// Setting an existing key with a const reference replaces the value.
	const FVariantValue NewValueA((int64)12);
	Source.Set(KeyA, NewValueA);
	TestEqual(TEXT("Set replaces the value of an existing key"), Source.GetValue(KeyA).SafeGetInt64(-1), (int64)12);

	FParamDictTS CopyConstructed(Source);
	FParamDictTS Assigned;
	Assigned.Set(KeyC, FVariantValue(true));
	Assigned = Source;
	TestFalse(TEXT("Assignment replaces the previous content"), Assigned.HaveKey(KeyC));

	FParamDict Snapshot = Source.GetDictionary();

	FParamDict Plain;
	Plain.Set(KeyC, FVariantValue(2.5));
	FParamDictTS FromPlain;
	FromPlain.Set(KeyA, FVariantValue((int64)99));
	FromPlain = Plain;
	TestFalse(TEXT("Assignment from a plain dictionary replaces the previous content"), FromPlain.HaveKey(KeyA));
	TestEqual(TEXT("Assignment from a plain dictionary copies its values"), FromPlain.GetValue(KeyC).SafeGetDouble(-1.0), 2.5);

	// Self assignment keeps the content.
	FParamDictTS& SourceRef = Source;
	Source = SourceRef;
	TestEqual(TEXT("Self assignment keeps the value"), Source.GetValue(KeyA).SafeGetInt64(-1), (int64)12);

	// Change the source in every way and check that no copy follows.
	Source.Remove(KeyB);
	TestFalse(TEXT("Removed key is gone from the source"), Source.HaveKey(KeyB));
	TestTrue(TEXT("Removed key has no value in the source"), !Source.GetValue(KeyB).IsValid());
	Source.Set(KeyA, FVariantValue((int64)13));
	Plain.Set(KeyC, FVariantValue(7.5));

	TestEqual(TEXT("Copy constructed dictionary keeps the old value"), CopyConstructed.GetValue(KeyA).SafeGetInt64(-1), (int64)12);
	TestTrue(TEXT("Copy constructed dictionary keeps the removed key"), CopyConstructed.HaveKey(KeyB));
	TestEqual(TEXT("Assigned dictionary keeps the old value"), Assigned.GetValue(KeyA).SafeGetInt64(-1), (int64)12);
	TestEqual(TEXT("Assigned dictionary keeps the removed key"), Assigned.GetValue(KeyB).SafeGetFString(), FString(TEXT("bee")));
	TestEqual(TEXT("Snapshot keeps the old value"), Snapshot.GetValue(KeyA).SafeGetInt64(-1), (int64)12);
	TestTrue(TEXT("Snapshot keeps the removed key"), Snapshot.HaveKey(KeyB));
	TestEqual(TEXT("Dictionary assigned from a plain one does not follow it"), FromPlain.GetValue(KeyC).SafeGetDouble(-1.0), 2.5);

	Source.Clear();
	Keys.Reset();
	Source.GetKeys(Keys);
	TestEqual(TEXT("Clear removes every key"), Keys.Num(), 0);
	TestTrue(TEXT("Copies survive clearing the source"), CopyConstructed.HaveKey(KeyA) && Assigned.HaveKey(KeyA) && Snapshot.HaveKey(KeyA));
	return true;
}

/*
	SetValueFrom() copies a value only when the other dictionary has the key and reports whether it did.
	ConvertTo() / ConvertKeysStartingWithTo() export the convertible values with the given key prefix added, keep only keys
	that start with the given text (case sensitive) and leave out values that have no FVariant form (frame rates).
*/
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FElectraParamDictThreadSafeCopyAndConvertTest, "Media.ElectraCodecs.Contract.ParamDict.ThreadSafeSetValueFromAndConvert", ElectraParameterDictionaryTests::TestFlags)
bool FElectraParamDictThreadSafeCopyAndConvertTest::RunTest(const FString& Parameters)
{
	using namespace Electra;

	const FName KeyMin(TEXT("pdtest_abr_min"));
	const FName KeyMax(TEXT("pdtest_abr_max"));
	const FName KeyRate(TEXT("pdtest_abr_rate"));
	const FName KeyHost(TEXT("pdtest_net_host"));
	const FName KeyMissing(TEXT("pdtest_missing"));

	FParamDict Other;
	Other.Set(KeyMin, FVariantValue((int64)5));
	Other.Set(KeyMax, FVariantValue(2.5));

	FParamDictTS Dict;
	TestFalse(TEXT("SetValueFrom reports a missing key"), Dict.SetValueFrom(KeyMissing, Other));
	TestFalse(TEXT("SetValueFrom does not create a missing key"), Dict.HaveKey(KeyMissing));
	TestTrue(TEXT("SetValueFrom reports a copied key"), Dict.SetValueFrom(KeyMin, Other));
	TestTrue(TEXT("SetValueFrom keeps the value type"), Dict.GetValue(KeyMin).IsType(FVariantValue::EDataType::TypeInt64));
	TestEqual(TEXT("SetValueFrom copies the value"), Dict.GetValue(KeyMin).SafeGetInt64(-1), (int64)5);
	TestTrue(TEXT("SetValueFrom copies the second key"), Dict.SetValueFrom(KeyMax, Other));

	Dict.Set(KeyRate, FVariantValue(FFrameRate(30, 1)));
	Dict.Set(KeyHost, FVariantValue(FString(TEXT("localhost"))));

	TMap<FString, FVariant> Filtered;
	Dict.ConvertKeysStartingWithTo(Filtered, TEXT("pdtest_abr_"), TEXT("x:"));
	TestEqual(TEXT("Only convertible keys with the prefix are exported"), Filtered.Num(), 2);
	const FVariant* MinValue = Filtered.Find(TEXT("x:pdtest_abr_min"));
	const FVariant* MaxValue = Filtered.Find(TEXT("x:pdtest_abr_max"));
	TestTrue(TEXT("Integer exported with the added prefix"), MinValue != nullptr && MinValue->GetType() == EVariantTypes::Int64 && MinValue->GetValue<int64>() == 5);
	TestTrue(TEXT("Double exported with the added prefix"), MaxValue != nullptr && MaxValue->GetType() == EVariantTypes::Double && MaxValue->GetValue<double>() == 2.5);
	TestFalse(TEXT("Frame rate has no FVariant form and is left out"), Filtered.Contains(TEXT("x:pdtest_abr_rate")));
	TestFalse(TEXT("Key without the prefix is left out"), Filtered.Contains(TEXT("x:pdtest_net_host")));

	TMap<FString, FVariant> CaseMismatch;
	Dict.ConvertKeysStartingWithTo(CaseMismatch, TEXT("PDTEST_ABR_"), FString());
	TestEqual(TEXT("Key prefix match is case sensitive"), CaseMismatch.Num(), 0);

	TMap<FString, FVariant> All;
	Dict.ConvertTo(All, FString());
	TestEqual(TEXT("ConvertTo exports every convertible key"), All.Num(), 3);
	const FVariant* HostValue = All.Find(TEXT("pdtest_net_host"));
	TestTrue(TEXT("String exported without a prefix"), HostValue != nullptr && HostValue->GetType() == EVariantTypes::String && HostValue->GetValue<FString>() == TEXT("localhost"));
	TestFalse(TEXT("Frame rate is left out by ConvertTo"), All.Contains(TEXT("pdtest_abr_rate")));
	return true;
}

#endif // WITH_DEV_AUTOMATION_TESTS
