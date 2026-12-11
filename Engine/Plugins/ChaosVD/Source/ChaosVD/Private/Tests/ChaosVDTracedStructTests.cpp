// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "ChaosVDTracedStructTestTypes.h"

#include "ChaosVisualDebugger/ChaosVDMemWriterReader.h"
#include "ChaosVisualDebugger/ChaosVDParticleExtraData.h"
#include "ChaosVisualDebugger/ChaosVDTracedStruct.h"
#include "ChaosVisualDebugger/ChaosVisualDebuggerTrace.h"
#include "Math/RandomStream.h"
#include "Misc/AutomationTest.h"
#include "Misc/ScopedCVar.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"
#include "UObject/Package.h"
#include "UObject/StructOnScope.h"

#if WITH_DEV_AUTOMATION_TESTS && WITH_CHAOS_VISUAL_DEBUGGER

namespace Chaos::VisualDebugger::TracedStructTests
{
	FChaosVDTracedStructTestAllKinds MakeFilledAllKinds()
	{
		FChaosVDTracedStructTestAllKinds Data;
		Data.SmallInt = -7;
		Data.UnsignedShort = 60000;
		Data.BigInt = -1234567890123ll;
		Data.Precise = 3.25;
		Data.bNativeBool = true;
		Data.bBitA = false;
		Data.bBitB = true;
		Data.Enum = EChaosVDTracedStructTestEnum::Third;
		Data.Name = FName(TEXT("TracedName"), 4);
		Data.String = TEXT("Traced string");
		Data.Inner.Count = 11;
		Data.Inner.Weight = 0.5f;
		Data.Inner.Location = FVector(1.0, 2.0, 3.0);
		Data.Inner.Label = TEXT("Inner label");
		Data.Fixed[0] = 1;
		Data.Fixed[1] = 2;
		Data.Fixed[2] = 3;
		Data.Ints = { 4, 5, 6, 7 };
		Data.Vectors = { FVector(1.0, 0.0, 0.0), FVector(0.0, 1.0, 0.0) };
		Data.Inners.AddDefaulted_GetRef().Label = TEXT("First");
		Data.Inners.AddDefaulted_GetRef().Count = 22;
		Data.Strings = { TEXT("A"), TEXT(""), TEXT("Longer string") };

		FChaosVDTracedStructTestInner InstancedInner;
		InstancedInner.Count = 99;
		InstancedInner.Label = TEXT("Instanced");
		Data.Instanced.InitializeAs<FChaosVDTracedStructTestInner>(InstancedInner);

		FChaosVDTracedStructTestUnregistered Unregistered;
		Unregistered.Value = 5;
		Data.InstancedUnregistered.InitializeAs<FChaosVDTracedStructTestUnregistered>(Unregistered);

		Data.Object = GetTransientPackage();
		Data.Map.Add(1, 2);
		Data.Map.Add(-3, 4);
		Data.InnerMap.Add(FName(TEXT("Key"))).Label = TEXT("Mapped");
		Data.NameSet = { FName(TEXT("A")), FName(TEXT("B"), 2) };
		Data.OptionalVector = FVector(4.0, 5.0, 6.0);
		return Data;
	}

	/** Writes Data the way CVD_TRACE_PARTICLE_EXTRA_DATA does. */
	template<typename StructType>
	FChaosVDExtraDataStructEntry MakeEntry(const StructType& Data)
	{
		FChaosVDExtraDataCategory Category;
		Category.AddEntry(StructType::StaticStruct(), &Data);
		check(Category.Entries.Num() == 1);
		return MoveTemp(Category.Entries[0]);
	}

	template<typename StructType>
	bool ReadBytes(const TArray<uint8>& Bytes, StructType& OutData)
	{
		FChaosVDExtraDataStructEntry Entry;
		Entry.Bytes = Bytes;
		return Entry.ReadInto(*StructType::StaticStruct(), &OutData, FChaosVisualDebuggerTrace::GetNameTableInstance());
	}

	TArray<uint8> WriteBytes(const UScriptStruct& Struct, const void* Data)
	{
		TArray<uint8> Bytes;
		FChaosVDMemoryWriter Writer(Bytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
		WriteStruct(Writer, Struct, Data);
		return Bytes;
	}

	TArray<uint8> WriteDescription(const UScriptStruct& Struct)
	{
		TArray<uint8> Bytes;
		FMemoryWriter Writer(Bytes);
		WriteTracedStructDescription(Writer, Struct);
		return Bytes;
	}

	/** Loads the description of a struct, the way CVD does when a recording holds it. */
	bool LoadDescription(const TArray<uint8>& Bytes)
	{
		FMemoryReader Reader(Bytes);
		return LoadTracedStructDescription(Reader);
	}

	const UScriptStruct* FindType(FName TypePath, const TArray<uint8>& Bytes = {})
	{
		FMemoryReader Reader(Bytes);
		return FindRecordedStructType(TypePath, Reader);
	}

	/** The value of a field found by name, which is how the fields of a bag are found. */
	template<typename ValueType>
	const ValueType* FindValue(const UStruct& Struct, const void* Data, const TCHAR* Name)
	{
		const FProperty* Property = Struct.FindPropertyByName(FName(Name));
		return Property ? Property->ContainerPtrToValuePtr<ValueType>(Data) : nullptr;
	}
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructRoundTripTest, "System.ChaosVD.TracedStruct.RoundTrip",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructRoundTripTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	const FChaosVDTracedStructTestAllKinds Written = MakeFilledAllKinds();
	const FChaosVDExtraDataStructEntry Entry = MakeEntry(Written);
	TestEqual(TEXT("The entry names its struct"), Entry.StructTypePath, FName(*FChaosVDTracedStructTestAllKinds::StaticStruct()->GetPathName()));

	FChaosVDTracedStructTestAllKinds Read;
	Read.UnsetOptional = 3;
	if (!TestTrue(TEXT("The entry reads back whole"), Entry.ReadInto(*FChaosVDTracedStructTestAllKinds::StaticStruct(), &Read, FChaosVisualDebuggerTrace::GetNameTableInstance())))
	{
		return false;
	}

	TestEqual(TEXT("int8"), Read.SmallInt, Written.SmallInt);
	TestEqual(TEXT("uint16"), Read.UnsignedShort, Written.UnsignedShort);
	TestEqual(TEXT("int64"), Read.BigInt, Written.BigInt);
	TestEqual(TEXT("double"), Read.Precise, Written.Precise);
	TestTrue(TEXT("bool"), Read.bNativeBool);
	TestFalse(TEXT("first bitfield bool"), !!Read.bBitA);
	TestTrue(TEXT("second bitfield bool"), !!Read.bBitB);
	TestEqual(TEXT("enum"), Read.Enum, Written.Enum);
	TestEqual(TEXT("name, with its number"), Read.Name, Written.Name);
	TestEqual(TEXT("string"), Read.String, Written.String);
	TestEqual(TEXT("nested struct int"), Read.Inner.Count, Written.Inner.Count);
	TestEqual(TEXT("nested struct float"), Read.Inner.Weight, Written.Inner.Weight);
	TestEqual(TEXT("nested struct vector"), Read.Inner.Location, Written.Inner.Location);
	TestEqual(TEXT("nested struct string"), Read.Inner.Label, Written.Inner.Label);
	TestEqual(TEXT("fixed array"), Read.Fixed[2], Written.Fixed[2]);
	TestEqual(TEXT("int array"), Read.Ints, Written.Ints);
	TestEqual(TEXT("vector array"), Read.Vectors, Written.Vectors);
	if (TestEqual(TEXT("struct array size"), Read.Inners.Num(), 2))
	{
		TestEqual(TEXT("struct array element string"), Read.Inners[0].Label, Written.Inners[0].Label);
		TestEqual(TEXT("struct array element int"), Read.Inners[1].Count, Written.Inners[1].Count);
	}
	TestEqual(TEXT("string array"), Read.Strings, Written.Strings);

	const FChaosVDTracedStructTestInner* Instanced = Read.Instanced.GetPtr<FChaosVDTracedStructTestInner>();
	if (TestNotNull(TEXT("An instanced struct allowed by its BaseStruct is created"), Instanced))
	{
		TestEqual(TEXT("instanced int"), Instanced->Count, 99);
		TestEqual(TEXT("instanced string"), Instanced->Label, FString(TEXT("Instanced")));
	}
	TestNull(TEXT("An instanced struct of a type CVD wasn't told about isn't created"), Read.InstancedUnregistered.GetPtr<FChaosVDTracedStructTestUnregistered>());
	TestNull(TEXT("Object references read back as null"), Read.Object.Get());
	TestTrue(TEXT("map"), Read.Map.OrderIndependentCompareEqual(Written.Map));
	const FChaosVDTracedStructTestInner* Mapped = Read.InnerMap.Find(FName(TEXT("Key")));
	TestTrue(TEXT("map of structs, found by its key"), Mapped && Mapped->Label == TEXT("Mapped"));
	TestTrue(TEXT("set, found by its elements"), Read.NameSet.Num() == 2 && Read.NameSet.Contains(FName(TEXT("B"), 2)));
	TestTrue(TEXT("set optional"), Read.OptionalVector.IsSet() && Read.OptionalVector.GetValue() == FVector(4.0, 5.0, 6.0));
	TestFalse(TEXT("unset optional"), Read.UnsetOptional.IsSet());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructRejectsBadBytesTest, "System.ChaosVD.TracedStruct.RejectsBadBytes",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructRejectsBadBytesTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	const TArray<uint8> Bytes = MakeEntry(MakeFilledAllKinds()).Bytes;

	TArray<uint8> WrongHash = Bytes;
	WrongHash[0] ^= 0xFF;
	FChaosVDTracedStructTestAllKinds Read;
	TestFalse(TEXT("Bytes written for another version of the struct don't read"), ReadBytes(WrongHash, Read));

	int32 TruncatedReads = 0;
	for (int32 Length = 0; Length < Bytes.Num(); ++Length)
	{
		FChaosVDTracedStructTestAllKinds Truncated;
		TruncatedReads += ReadBytes(TArray<uint8>(Bytes.GetData(), Length), Truncated) ? 1 : 0;
	}
	TestEqual(TEXT("No truncated entry reads"), TruncatedReads, 0);

	// Random corruption must never crash or allocate without bound. Whether it reads doesn't matter.
	FRandomStream Random(1234);
	for (int32 Iteration = 0; Iteration < 2000; ++Iteration)
	{
		TArray<uint8> Corrupted = Bytes;
		const int32 NumChanges = Random.RandRange(1, 8);
		for (int32 Change = 0; Change < NumChanges; ++Change)
		{
			// Keep the hash most of the time, so the corruption reaches the fields.
			const int32 Index = Random.RandRange(Iteration % 10 == 0 ? 0 : 4, Corrupted.Num() - 1);
			Corrupted[Index] = static_cast<uint8>(Random.RandRange(0, 255));
		}
		FChaosVDTracedStructTestAllKinds Fuzzed;
		ReadBytes(Corrupted, Fuzzed);
	}

	// An array or string that claims more elements than there are bytes left is refused before anything is allocated.
	{
		FChaosVDTracedStructTestArrayOnly ArrayOnly;
		ArrayOnly.Ints = { 1, 2 };
		const TArray<uint8> ArrayBytes = WriteBytes(*FChaosVDTracedStructTestArrayOnly::StaticStruct(), &ArrayOnly);
		for (const int32 Count : { MAX_int32, MAX_int32 / 4, 3, -1, MIN_int32 })
		{
			TArray<uint8> Huge = ArrayBytes;
			FMemory::Memcpy(&Huge[sizeof(uint32)], &Count, sizeof(Count));
			FChaosVDTracedStructTestArrayOnly ArrayRead;
			TestFalse(FString::Printf(TEXT("An array claiming %d elements doesn't read"), Count), ReadBytes(Huge, ArrayRead));
		}
	}
	{
		FChaosVDTracedStructTestStringOnly StringOnly;
		StringOnly.String = TEXT("Short");
		const TArray<uint8> StringBytes = WriteBytes(*FChaosVDTracedStructTestStringOnly::StaticStruct(), &StringOnly);
		for (const int32 Count : { MAX_int32, MAX_int32 / 4, 100, -MAX_int32 })
		{
			TArray<uint8> Huge = StringBytes;
			FMemory::Memcpy(&Huge[sizeof(uint32)], &Count, sizeof(Count));
			FChaosVDTracedStructTestStringOnly StringRead;
			TestFalse(FString::Printf(TEXT("A string claiming %d characters doesn't read"), Count), ReadBytes(Huge, StringRead));
		}
	}

	// Small elements on the wire can be large in memory, so what a read allocates is limited too.
	{
		const FChaosVDTracedStructTestLargeOptionals Empty;
		const TArray<uint8> EmptyBytes = WriteBytes(*FChaosVDTracedStructTestLargeOptionals::StaticStruct(), &Empty);
		for (const int32 Count : { 1000, 300000 })
		{
			// Each unset optional is a zero byte.
			TArray<uint8> Unset = EmptyBytes;
			FMemory::Memcpy(&Unset[sizeof(uint32)], &Count, sizeof(Count));
			Unset.AddZeroed(Count);
			FChaosVDTracedStructTestLargeOptionals LargeRead;
			const bool bRead = ReadBytes(Unset, LargeRead);
			TestEqual(FString::Printf(TEXT("%d unset optionals of 1 KB each read only when they fit in the budget"), Count), bRead, Count == 1000);
		}
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructNestingTest, "System.ChaosVD.TracedStruct.Nesting",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructNestingTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	const auto MakeChain = [](int32 Length)
	{
		FChaosVDTracedStructTestNested Head;
		Head.Depth = Length;
		for (int32 Depth = Length - 1; Depth >= 0; --Depth)
		{
			FChaosVDTracedStructTestNested Link;
			Link.Depth = Depth;
			Link.Next = MoveTemp(Head.Next);
			Head.Next.InitializeAs<FChaosVDTracedStructTestNested>(MoveTemp(Link));
		}
		return Head;
	};

	const FChaosVDTracedStructTestNested Shallow = MakeChain(4);
	FChaosVDTracedStructTestNested ShallowRead;
	if (TestTrue(TEXT("A few nested instanced structs read"), ReadBytes(WriteBytes(*FChaosVDTracedStructTestNested::StaticStruct(), &Shallow), ShallowRead)))
	{
		int32 Links = 0;
		for (const FChaosVDTracedStructTestNested* Link = &ShallowRead; Link; Link = Link->Next.GetPtr<FChaosVDTracedStructTestNested>())
		{
			++Links;
		}
		TestEqual(TEXT("with every link"), Links, 5);
	}

	const FChaosVDTracedStructTestNested Deep = MakeChain(64);
	FChaosVDTracedStructTestNested DeepRead;
	TestFalse(TEXT("Instanced structs nested deeper than the limit don't read"), ReadBytes(WriteBytes(*FChaosVDTracedStructTestNested::StaticStruct(), &Deep), DeepRead));

	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructAllowedTypesTest, "System.ChaosVD.TracedStruct.AllowedTypes",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructAllowedTypesTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	// A typed AddEntry anywhere in a loaded module is what allows a struct.
	MakeEntry(FChaosVDTracedStructTestAllKinds());

	const auto PathOf = [](const UScriptStruct* Struct) { return FName(*Struct->GetPathName()); };
	TestTrue(TEXT("A struct traced with a typed AddEntry is allowed"), FindType(PathOf(FChaosVDTracedStructTestAllKinds::StaticStruct())) == FChaosVDTracedStructTestAllKinds::StaticStruct());
	TestNull(TEXT("An engine struct with its own serializer is refused"), FindType(PathOf(FInstancedStruct::StaticStruct())));
	TestNull(TEXT("No type is refused"), FindType(NAME_None));
	TestNull(TEXT("A type that doesn't exist is refused"), FindType(FName(TEXT("/Script/ChaosVD.ChaosVDTracedStructTestDoesNotExist"))));

	// A native struct CVD wasn't told about is never created. When the recording describes it, it shows as a bag of its fields.
	FChaosVDTracedStructTestUnregistered Unregistered;
	Unregistered.Value = 42;
	const TArray<uint8> UnregisteredBytes = WriteBytes(*FChaosVDTracedStructTestUnregistered::StaticStruct(), &Unregistered);
	TestTrue(TEXT("Its description loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestUnregistered::StaticStruct())));

	const UScriptStruct* Bag = FindType(PathOf(FChaosVDTracedStructTestUnregistered::StaticStruct()), UnregisteredBytes);
	if (TestTrue(TEXT("A described struct CVD wasn't told about is read into a bag, not into itself"), Bag && Bag != FChaosVDTracedStructTestUnregistered::StaticStruct() && IsRecordedStructBag(*Bag)))
	{
		CA_ASSUME(Bag);
		FStructOnScope Instance(Bag);
		FChaosVDMemoryReader Reader(UnregisteredBytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
		TestTrue(TEXT("The bag reads"), ReadStruct(Reader, *Bag, Instance.GetStructMemory()));
		const int32* Value = FindValue<int32>(*Bag, Instance.GetStructMemory(), TEXT("Value"));
		TestTrue(TEXT("with the recorded value"), Value && *Value == 42);
	}

	// The cvar shows every struct as a bag, the way a recording from another project shows.
	FChaosVDTracedStructTestInner Inner;
	Inner.Count = 7;
	Inner.Label = TEXT("Forced");
	const TArray<uint8> InnerBytes = MakeEntry(Inner).Bytes;
	const FName InnerPath = PathOf(FChaosVDTracedStructTestInner::StaticStruct());
	TestTrue(TEXT("The description of an allowed struct loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestInner::StaticStruct())));
	TestTrue(TEXT("A described allowed struct is created"), FindType(InnerPath, InnerBytes) == FChaosVDTracedStructTestInner::StaticStruct());
	{
		FScopedCVar<bool> ShowAsBags(TEXT("p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags"), /* Value = */ true);
		const UScriptStruct* InnerBag = FindType(InnerPath, InnerBytes);
		if (TestTrue(TEXT("but shows as a bag when the cvar is on"), InnerBag && IsRecordedStructBag(*InnerBag)))
		{
			CA_ASSUME(InnerBag);
			FStructOnScope Instance(InnerBag);
			FChaosVDMemoryReader Reader(InnerBytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
			TestTrue(TEXT("The bag reads"), ReadStruct(Reader, *InnerBag, Instance.GetStructMemory()) && Reader.Tell() == InnerBytes.Num());
			const int32* Count = FindValue<int32>(*InnerBag, Instance.GetStructMemory(), TEXT("Count"));
			TestTrue(TEXT("bag int"), Count && *Count == 7);
			const FString* Label = FindValue<FString>(*InnerBag, Instance.GetStructMemory(), TEXT("Label"));
			TestTrue(TEXT("bag string"), Label && *Label == Inner.Label);
		}
	}
	TestTrue(TEXT("The struct is created again once the cvar is off"), FindType(InnerPath, InnerBytes) == FChaosVDTracedStructTestInner::StaticStruct());
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructChangedStructTest, "System.ChaosVD.TracedStruct.ChangedStruct",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructChangedStructTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	FChaosVDTracedStructTestOld Old;
	Old.Speed = 2.5f;
	Old.Count = -12;
	Old.Label = TEXT("Recorded");
	Old.Removed = FName(TEXT("Gone"));
	Old.Values = { -3, 4, 30000 };
	Old.Inner.Count = 5;
	Old.Inner.Location = FVector(1.0, 2.0, 3.0);
	Old.Inner.Label = TEXT("Inner");
	Old.bFlag = true;
	Old.Enum = EChaosVDTracedStructTestEnum::Third;
	Old.Direction = FVector(0.0, 1.0, 0.0);
	Old.Scores = { { FName(TEXT("A")), 1 }, { FName(TEXT("B")), -2 } };
	Old.Ids = { 3, 4 };
	Old.Limit = 1.5f;
	const TArray<uint8> OldBytes = WriteBytes(*FChaosVDTracedStructTestOld::StaticStruct(), &Old);

	TestTrue(TEXT("The description of the old version loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestOld::StaticStruct())));

	FChaosVDTracedStructTestNew New;
	if (TestTrue(TEXT("Bytes of an old version of a struct read into the new one"), ReadBytes(OldBytes, New)))
	{
		TestEqual(TEXT("float to double"), New.Speed, 2.5);
		TestEqual(TEXT("int32 to int64"), New.Count, int64(-12));
		TestEqual(TEXT("string"), New.Label, Old.Label);
		TestEqual(TEXT("An added field keeps its value"), New.Added, 7);
		TestEqual(TEXT("array of int16 to array of int32"), New.Values, TArray<int32>({ -3, 4, 30000 }));
		TestEqual(TEXT("A moved nested struct"), New.Inner.Location, Old.Inner.Location);
		TestEqual(TEXT("and its string"), New.Inner.Label, Old.Inner.Label);
		TestTrue(TEXT("bool"), New.bFlag);
		TestEqual(TEXT("enum"), New.Enum, Old.Enum);
		const int64* Score = New.Scores.Find(FName(TEXT("B")));
		TestTrue(TEXT("map of int32 to map of int64"), New.Scores.Num() == 2 && Score && *Score == -2);
		TestTrue(TEXT("set of int32 to set of int64"), New.Ids.Num() == 2 && New.Ids.Contains(4));
		TestTrue(TEXT("optional float to optional double"), New.Limit.IsSet() && New.Limit.GetValue() == 1.5);
	}

	TArray<uint8> Undescribed = OldBytes;
	Undescribed[0] ^= 0xFF;
	TestFalse(TEXT("Bytes of a version the recording doesn't describe don't read"), ReadBytes(Undescribed, New));

	// A traced struct that changed since the recording shows the recorded fields, including the ones it no longer has.
	MakeEntry(FChaosVDTracedStructTestNew());
	const FName NewPath(*FChaosVDTracedStructTestNew::StaticStruct()->GetPathName());
	const UScriptStruct* ChangedBag = FindType(NewPath, OldBytes);
	if (TestTrue(TEXT("A traced struct that changed since the recording shows as a bag"), ChangedBag && IsRecordedStructBag(*ChangedBag)))
	{
		CA_ASSUME(ChangedBag);
		FStructOnScope Instance(ChangedBag);
		FChaosVDMemoryReader Reader(OldBytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
		TestTrue(TEXT("The changed struct bag reads"), ReadStruct(Reader, *ChangedBag, Instance.GetStructMemory()) && Reader.Tell() == OldBytes.Num());

		const void* Data = Instance.GetStructMemory();
		const FName* Removed = FindValue<FName>(*ChangedBag, Data, TEXT("Removed"));
		TestTrue(TEXT("with a field the struct no longer has"), Removed && *Removed == Old.Removed);
		const float* Speed = FindValue<float>(*ChangedBag, Data, TEXT("Speed"));
		TestTrue(TEXT("with the recorded type of a field"), Speed && *Speed == 2.5f);
		TestNull(TEXT("and without a field added since"), ChangedBag->FindPropertyByName(TEXT("Added")));
	}
	TestTrue(TEXT("Bytes of the current version create the struct itself"),
		FindType(NewPath, WriteBytes(*FChaosVDTracedStructTestNew::StaticStruct(), &New)) == FChaosVDTracedStructTestNew::StaticStruct());
	TestTrue(TEXT("A changed struct the recording doesn't describe falls back to the struct itself"), FindType(NewPath, Undescribed) == FChaosVDTracedStructTestNew::StaticStruct());

	// A struct CVD doesn't have, like a licensee's, reads into a bag of the recorded fields.
	const FName MissingPath(TEXT("/Script/LicenseeGame.LicenseeStruct"));
	const UScriptStruct* Bag = FindType(MissingPath, OldBytes);
	if (TestTrue(TEXT("A described struct that isn't loaded reads into a bag"), Bag && IsRecordedStructBag(*Bag)))
	{
		CA_ASSUME(Bag);
		FStructOnScope Instance(Bag);
		FChaosVDMemoryReader Reader(OldBytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
		TestTrue(TEXT("The bag reads"), ReadStruct(Reader, *Bag, Instance.GetStructMemory()) && Reader.Tell() == OldBytes.Num());

		const void* Data = Instance.GetStructMemory();
		const float* Speed = FindValue<float>(*Bag, Data, TEXT("Speed"));
		TestTrue(TEXT("bag float"), Speed && *Speed == 2.5f);
		const FString* Label = FindValue<FString>(*Bag, Data, TEXT("Label"));
		TestTrue(TEXT("bag string"), Label && *Label == Old.Label);
		const FName* Removed = FindValue<FName>(*Bag, Data, TEXT("Removed"));
		TestTrue(TEXT("bag name"), Removed && *Removed == Old.Removed);
		const TArray<int16>* Values = FindValue<TArray<int16>>(*Bag, Data, TEXT("Values"));
		TestTrue(TEXT("bag array"), Values && *Values == Old.Values);
		const TMap<FName, int32>* Scores = FindValue<TMap<FName, int32>>(*Bag, Data, TEXT("Scores"));
		TestTrue(TEXT("bag map"), Scores && Scores->OrderIndependentCompareEqual(Old.Scores));
		const TSet<int32>* Ids = FindValue<TSet<int32>>(*Bag, Data, TEXT("Ids"));
		TestTrue(TEXT("bag set"), Ids && Ids->Num() == 2 && Ids->Contains(3));
		const float* Limit = FindValue<float>(*Bag, Data, TEXT("Limit"));
		TestTrue(TEXT("A bag shows the value of an optional"), Limit && *Limit == 1.5f);

		const FStructProperty* DirectionProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Direction")));
		if (TestTrue(TEXT("A core type shows as itself"), DirectionProperty && DirectionProperty->Struct == TBaseStructure<FVector>::Get()))
		{
			CA_ASSUME(DirectionProperty);
			TestEqual(TEXT("with its value"), *DirectionProperty->ContainerPtrToValuePtr<FVector>(Data), Old.Direction);
		}

		const FStructProperty* InnerProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Inner")));
		if (TestTrue(TEXT("A nested struct CVD has, with the recorded fields, shows as itself"), InnerProperty && InnerProperty->Struct == FChaosVDTracedStructTestInner::StaticStruct()))
		{
			CA_ASSUME(InnerProperty);
			const int32* InnerCount = FindValue<int32>(*InnerProperty->Struct, InnerProperty->ContainerPtrToValuePtr<void>(Data), TEXT("Count"));
			TestTrue(TEXT("with its fields"), InnerCount && *InnerCount == 5);
		}
		TestTrue(TEXT("The same description gives the same bag"), FindType(MissingPath, OldBytes) == Bag);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructEnumValuesTest, "System.ChaosVD.TracedStruct.EnumValues",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructEnumValuesTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	FChaosVDTracedStructTestEnums Valid;
	Valid.Enum = EChaosVDTracedStructTestEnum::Second;
	Valid.Counted = EChaosVDTracedStructTestCountedEnum::B;
	Valid.Flags = EChaosVDTracedStructTestFlags::B;
	Valid.Enums = { EChaosVDTracedStructTestEnum::Third, EChaosVDTracedStructTestEnum::Second };
	const TArray<uint8> ValidBytes = MakeEntry(Valid).Bytes;

	FChaosVDTracedStructTestEnums Read;
	if (TestTrue(TEXT("Valid enum values read"), ReadBytes(ValidBytes, Read)))
	{
		TestTrue(TEXT("and keep their values"), Read.Enum == Valid.Enum && Read.Counted == Valid.Counted && Read.Flags == Valid.Flags && Read.Enums == Valid.Enums);
	}

	FChaosVDTracedStructTestNamedMax NamedMax;
	NamedMax.Mode = EChaosVDTracedStructTestNamedMax::Max;
	FChaosVDTracedStructTestNamedMax NamedMaxRead;
	if (TestTrue(TEXT("An enum with an entry named Max reads"), ReadBytes(MakeEntry(NamedMax).Bytes, NamedMaxRead)))
	{
		TestEqual(TEXT("and keeps Max, which is a value"), NamedMaxRead.Mode, EChaosVDTracedStructTestNamedMax::Max);
	}
	NamedMax.Mode = EChaosVDTracedStructTestNamedMax::X_MAX;
	if (TestTrue(TEXT("An enum with an entry ending in _MAX reads"), ReadBytes(MakeEntry(NamedMax).Bytes, NamedMaxRead)))
	{
		TestEqual(TEXT("and keeps it, since it isn't the last entry"), NamedMaxRead.Mode, EChaosVDTracedStructTestNamedMax::X_MAX);
	}

	const auto TestSanitized = [this](const TCHAR* What, const FChaosVDTracedStructTestEnums& Data)
	{
		TestEqual(FString::Printf(TEXT("%s: a value the enum doesn't have becomes its first value"), What), Data.Enum, EChaosVDTracedStructTestEnum::First);
		TestEqual(FString::Printf(TEXT("%s: so does the _MAX entry"), What), Data.Counted, EChaosVDTracedStructTestCountedEnum::A);
		TestEqual(FString::Printf(TEXT("%s: a flags enum keeps only its own flags"), What), Data.Flags, EChaosVDTracedStructTestFlags::A | EChaosVDTracedStructTestFlags::B);
		TestTrue(FString::Printf(TEXT("%s: enums in an array are replaced too"), What), Data.Enums.Num() == 2 && Data.Enums[0] == EChaosVDTracedStructTestEnum::First && Data.Enums[1] == EChaosVDTracedStructTestEnum::Second);
	};

	// As recorded: the hash, the three enums as one run of bytes, then the array count and its elements.
	TArray<uint8> Patched = ValidBytes;
	constexpr int32 EnumsAt = sizeof(uint32);
	constexpr int32 ElementsAt = EnumsAt + 3 + sizeof(int32);
	if (TestTrue(TEXT("The recorded bytes are laid out as expected"), Patched.Num() == ElementsAt + 2
		&& Patched[EnumsAt] == 1 && Patched[EnumsAt + 1] == 1 && Patched[EnumsAt + 2] == 2 && Patched[ElementsAt] == 2 && Patched[ElementsAt + 1] == 1))
	{
		Patched[EnumsAt] = 200;
		Patched[EnumsAt + 1] = static_cast<uint8>(EChaosVDTracedStructTestCountedEnum::MAX);
		Patched[EnumsAt + 2] = 0x83;
		Patched[ElementsAt] = 7;

		FChaosVDTracedStructTestEnums PatchedRead;
		if (TestTrue(TEXT("Bytes with unknown enum values read"), ReadBytes(Patched, PatchedRead)))
		{
			TestSanitized(TEXT("Same version"), PatchedRead);
		}

		// The same bytes read as a bag, as for a struct CVD doesn't have.
		TestTrue(TEXT("The description loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestEnums::StaticStruct())));
		const UScriptStruct* Bag = FindType(FName(TEXT("/Script/LicenseeGame.LicenseeEnums")), Patched);
		if (TestTrue(TEXT("A struct CVD doesn't have reads into a bag"), Bag && IsRecordedStructBag(*Bag)))
		{
			CA_ASSUME(Bag);
			FStructOnScope Instance(Bag);
			FChaosVDMemoryReader Reader(Patched, FChaosVisualDebuggerTrace::GetNameTableInstance());
			if (TestTrue(TEXT("The bag reads"), ReadStruct(Reader, *Bag, Instance.GetStructMemory())))
			{
				const uint8* Enum = FindValue<uint8>(*Bag, Instance.GetStructMemory(), TEXT("Enum"));
				TestTrue(TEXT("Bag: a value the enum doesn't have becomes its first value"), Enum && *Enum == 0);
			}
		}
	}

	// Plain numbers recorded for what is now an enum go through the translation of a changed struct.
	FChaosVDTracedStructTestEnumsAsNumbers Numbers;
	Numbers.Enum = 200;
	Numbers.Counted = static_cast<uint8>(EChaosVDTracedStructTestCountedEnum::MAX);
	Numbers.Flags = 0x83;
	Numbers.Enums = { 7, 1 };
	const TArray<uint8> NumberBytes = WriteBytes(*FChaosVDTracedStructTestEnumsAsNumbers::StaticStruct(), &Numbers);
	TestTrue(TEXT("The description of the numbers loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestEnumsAsNumbers::StaticStruct())));
	FChaosVDTracedStructTestEnums Translated;
	if (TestTrue(TEXT("Numbers read into enums"), ReadBytes(NumberBytes, Translated)))
	{
		TestSanitized(TEXT("Changed struct"), Translated);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructRejectsBadDescriptionsTest, "System.ChaosVD.TracedStruct.RejectsBadDescriptions",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructRejectsBadDescriptionsTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	const TArray<uint8> Description = WriteDescription(*FChaosVDTracedStructTestAllKinds::StaticStruct());
	TestTrue(TEXT("A description loads"), LoadDescription(Description));

	int32 TruncatedLoads = 0;
	for (int32 Length = 0; Length < Description.Num(); ++Length)
	{
		TruncatedLoads += LoadDescription(TArray<uint8>(Description.GetData(), Length)) ? 1 : 0;
	}
	TestEqual(TEXT("No truncated description loads"), TruncatedLoads, 0);

	TArray<uint8> WrongHash = Description;
	WrongHash[0] ^= 0xFF;
	TestFalse(TEXT("A description whose hash doesn't match its fields doesn't load"), LoadDescription(WrongHash));

	// Corrupted descriptions must never crash or allocate without bound. Whether they load doesn't matter.
	FRandomStream Random(4321);
	for (int32 Iteration = 0; Iteration < 2000; ++Iteration)
	{
		TArray<uint8> Corrupted = Description;
		const int32 NumChanges = Random.RandRange(1, 8);
		for (int32 Change = 0; Change < NumChanges; ++Change)
		{
			Corrupted[Random.RandRange(sizeof(uint32), Corrupted.Num() - 1)] = static_cast<uint8>(Random.RandRange(0, 255));
		}
		LoadDescription(Corrupted);
	}
	return true;
}

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FChaosVDTracedStructReferencesTest, "System.ChaosVD.TracedStruct.References",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FChaosVDTracedStructReferencesTest::RunTest(const FString& Parameters)
{
	using namespace Chaos::VisualDebugger;
	using namespace Chaos::VisualDebugger::TracedStructTests;

	UObject* Struct = FChaosVDTracedStructTestAllKinds::StaticStruct();
	UObject* Package = GetTransientPackage();

	FChaosVDTracedStructTestReferences Written;
	Written.Value = 3;
	Written.Object = Struct;
	Written.Weak = Package;
	Written.Objects = { Struct, nullptr };
	Written.ByName.Add(FName(TEXT("Key")), Package);
	Written.Set.Add(Package);
	Written.Inner.Count = 4;
	Written.Nested.Count = 2;
	Written.Nested.Object = Package;
	const FChaosVDExtraDataStructEntry Entry = MakeEntry(Written);

	FChaosVDTracedStructTestReferences Read;
	if (TestTrue(TEXT("A struct with references reads into itself"), ReadBytes(Entry.Bytes, Read)))
	{
		TestEqual(TEXT("with its other fields"), Read.Value, 3);
		TestNull(TEXT("and no object, since the recorded one isn't in this process"), Read.Object.Get());
		TestEqual(TEXT("Elements of an array of references are read"), Read.Objects.Num(), 2);
		TestEqual(TEXT("and so are the values of a map"), Read.ByName.Num(), 1);
	}

	const FName Path = GetTracedStructPath(*FChaosVDTracedStructTestReferences::StaticStruct());
	TestTrue(TEXT("Its description loads"), LoadDescription(WriteDescription(*FChaosVDTracedStructTestReferences::StaticStruct())));

	// The struct is allowed, but its object fields can't show the recorded names, so it shows as a bag of its own fields.
	const UScriptStruct* Bag = FindType(Path, Entry.Bytes);
	if (!TestTrue(TEXT("A struct with recorded references shows as a bag"), Bag && IsRecordedStructBag(*Bag)))
	{
		return false;
	}
	CA_ASSUME(Bag);

	FStructOnScope Instance(Bag);
	FChaosVDMemoryReader Reader(Entry.Bytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
	TestTrue(TEXT("The bag reads"), ReadStruct(Reader, *Bag, Instance.GetStructMemory()) && Reader.Tell() == Entry.Bytes.Num());

	const void* Data = Instance.GetStructMemory();
	const FString ExpectedStruct = FString::Printf(TEXT("%s.%s (ScriptStruct)"), *Struct->GetOuter()->GetName(), *Struct->GetName());
	const FString ExpectedPackage = FString::Printf(TEXT("%s (Package)"), *Package->GetName());

	const int32* Value = FindValue<int32>(*Bag, Data, TEXT("Value"));
	TestTrue(TEXT("bag int"), Value && *Value == 3);
	const FString* Object = FindValue<FString>(*Bag, Data, TEXT("Object"));
	TestTrue(TEXT("A reference shows its outer, name and class"), Object && *Object == ExpectedStruct);
	const FString* Weak = FindValue<FString>(*Bag, Data, TEXT("Weak"));
	TestTrue(TEXT("A weak reference too, and an object without an outer shows its name and class"), Weak && *Weak == ExpectedPackage);
	const FString* Null = FindValue<FString>(*Bag, Data, TEXT("Null"));
	TestTrue(TEXT("A null reference is empty"), Null && Null->IsEmpty());
	const TArray<FString>* Objects = FindValue<TArray<FString>>(*Bag, Data, TEXT("Objects"));
	TestTrue(TEXT("array of references"), Objects && *Objects == TArray<FString>({ ExpectedStruct, FString() }));
	const TMap<FName, FString>* ByName = FindValue<TMap<FName, FString>>(*Bag, Data, TEXT("ByName"));
	const FString* Mapped = ByName ? ByName->Find(FName(TEXT("Key"))) : nullptr;
	TestTrue(TEXT("map of references"), Mapped && *Mapped == ExpectedPackage);
	TestNull(TEXT("Sets of references aren't recorded"), Bag->FindPropertyByName(TEXT("Set")));

	const FStructProperty* InnerProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Inner")));
	if (TestTrue(TEXT("A nested struct without references keeps its type"), InnerProperty && InnerProperty->Struct == FChaosVDTracedStructTestInner::StaticStruct()))
	{
		CA_ASSUME(InnerProperty);
		TestEqual(TEXT("with its value"), InnerProperty->ContainerPtrToValuePtr<FChaosVDTracedStructTestInner>(Data)->Count, 4);
	}

	const FStructProperty* NestedProperty = CastField<FStructProperty>(Bag->FindPropertyByName(TEXT("Nested")));
	if (TestTrue(TEXT("A nested struct with references is a bag too"), NestedProperty && IsRecordedStructBag(*NestedProperty->Struct)))
	{
		CA_ASSUME(NestedProperty);
		const void* NestedData = NestedProperty->ContainerPtrToValuePtr<void>(Data);
		const int32* NestedCount = FindValue<int32>(*NestedProperty->Struct, NestedData, TEXT("Count"));
		TestTrue(TEXT("with its fields"), NestedCount && *NestedCount == 2);
		const FString* NestedObject = FindValue<FString>(*NestedProperty->Struct, NestedData, TEXT("Object"));
		TestTrue(TEXT("and its reference as text"), NestedObject && *NestedObject == ExpectedPackage);
	}

	const FProperty* First = Bag->ChildProperties ? CastField<FProperty>(Bag->ChildProperties) : nullptr;
	TestTrue(TEXT("Fields keep the order of the struct"), First && First->GetFName() == FName(TEXT("Value")));

	// The cvar shows nested structs as bags too, the way a recording from another project shows.
	FScopedCVar<bool> ShowAsBags(TEXT("p.Chaos.VD.Tool.ShowTracedStructsAsPropertyBags"), /* Value = */ true);
	const UScriptStruct* ForcedBag = FindType(Path, Entry.Bytes);
	if (!TestTrue(TEXT("With the cvar on, the struct shows as a bag of the recorded fields"), ForcedBag && ForcedBag != Bag && IsRecordedStructBag(*ForcedBag)))
	{
		return false;
	}
	CA_ASSUME(ForcedBag);

	FStructOnScope ForcedInstance(ForcedBag);
	FChaosVDMemoryReader ForcedReader(Entry.Bytes, FChaosVisualDebuggerTrace::GetNameTableInstance());
	TestTrue(TEXT("The forced bag reads"), ReadStruct(ForcedReader, *ForcedBag, ForcedInstance.GetStructMemory()) && ForcedReader.Tell() == Entry.Bytes.Num());
	const FStructProperty* ForcedInner = CastField<FStructProperty>(ForcedBag->FindPropertyByName(TEXT("Inner")));
	if (TestTrue(TEXT("A nested struct CVD has is a bag when the cvar is on"), ForcedInner && IsRecordedStructBag(*ForcedInner->Struct)))
	{
		CA_ASSUME(ForcedInner);
		const int32* InnerCount = FindValue<int32>(*ForcedInner->Struct, ForcedInner->ContainerPtrToValuePtr<void>(ForcedInstance.GetStructMemory()), TEXT("Count"));
		TestTrue(TEXT("with its value"), InnerCount && *InnerCount == 4);
	}
	return true;
}

#endif
