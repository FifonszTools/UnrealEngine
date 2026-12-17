// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceVisualDebugger.h"
#include "Containers/Array.h"
#include "HAL/UnrealMemory.h"
#include "Misc/AutomationTest.h"
#include "Serialization/MemoryReader.h"
#include "Serialization/MemoryWriter.h"

#if WITH_DEV_AUTOMATION_TESTS

namespace UE::Cadence::VD::Test
{
	/** Every field set to a value its default does not have, so a field the serializer skips or swaps shows up as a mismatch. */
	static FCadenceVDFrameInfo MakeDistinctFrameInfo()
	{
		FCadenceVDFrameInfo Info;
		Info.MarkAsValid();
		Info.SolverID = 26;
		Info.EncodedStamp = UCadenceSubsystem::EncodeStamp(4321, 17.0 / 64.0);
		Info.Step = 4321;
		Info.SubStepFraction = 17.0f / 64.0f;
		Info.CarrySeconds = 0.0091;
		Info.StepSeconds = 1.0 / 30.0;
		Info.PhysicsStepsDispatched = 2;
		Info.FrameDt = 0.0167f;
		Info.TimeSeconds = 123.456;
		Info.bResimulated = true;
		Info.RewindSlotStamp = UCadenceSubsystem::EncodeStamp(4318, 5.0 / 64.0);
		Info.ResimKind = FCadenceVDFrameInfo::ResimKindResimFrame;
		Info.ResimMode = 1;
		Info.CompareResult = FCadenceVDFrameInfo::CompareResimulated;
		Info.CadenceFrameNumber = 98765;
		Info.ResultsLagSteps = 2.0f;
		Info.ResultsStep = 4319;
		Info.ResultsAlpha = 0.265625f;
		Info.ResultsTimeSeconds = 143.9;
		Info.StampFractionBits = 8;
		Info.FrameEndStamp = 0x1234;
		Info.ClockEndStamp = 0x1234;
		Info.bFrameEndStampMatched = true;
		Info.HandlerDeltaSeconds = 0.0333f;
		Info.bResimSkipped = true;
		Info.MaxSlotCorrectionCm = 7.5f;
		Info.MaxSlotCorrectionObject = TEXT("Barrier");
		Info.ResimSpreadSlice = 2;
		Info.ResimSpreadSlicesAllowed = 6;
		return Info;
	}

	/** The fields version 5 appended, back at the values a payload that predates them reads as. */
	static void ResetVersion5Fields(FCadenceVDFrameInfo& Info)
	{
		const FCadenceVDFrameInfo Defaults;
		Info.ResimSpreadSlice = Defaults.ResimSpreadSlice;
		Info.ResimSpreadSlicesAllowed = Defaults.ResimSpreadSlicesAllowed;
	}

	/** The fields versions 4 and 5 appended, back at the values a payload that predates them reads as. */
	static void ResetVersion4Fields(FCadenceVDFrameInfo& Info)
	{
		ResetVersion5Fields(Info);
		const FCadenceVDFrameInfo Defaults;
		Info.StampFractionBits = Defaults.StampFractionBits;
		Info.FrameEndStamp = Defaults.FrameEndStamp;
		Info.ClockEndStamp = Defaults.ClockEndStamp;
		Info.bFrameEndStampMatched = Defaults.bFrameEndStampMatched;
		Info.HandlerDeltaSeconds = Defaults.HandlerDeltaSeconds;
		Info.bResimSkipped = Defaults.bResimSkipped;
		Info.MaxSlotCorrectionCm = Defaults.MaxSlotCorrectionCm;
		Info.MaxSlotCorrectionObject = Defaults.MaxSlotCorrectionObject;
	}

	/** The bytes a version 4 writer appends after the version 3 fields, in the order they are declared: the layout the tests below hold Serialize to. */
	static TArray<uint8> MakeVersion4Tail(const FCadenceVDFrameInfo& Info)
	{
		TArray<uint8> Tail;
		FMemoryWriter Writer(Tail);
		FCadenceVDFrameInfo Copy = Info;
		Writer << Copy.StampFractionBits;
		Writer << Copy.FrameEndStamp;
		Writer << Copy.ClockEndStamp;
		Writer << Copy.bFrameEndStampMatched;
		Writer << Copy.HandlerDeltaSeconds;
		Writer << Copy.bResimSkipped;
		Writer << Copy.MaxSlotCorrectionCm;
		Writer << Copy.MaxSlotCorrectionObject;
		return Tail;
	}

	/** The bytes a version 5 writer appends after the version 4 fields, in the order they are declared. */
	static TArray<uint8> MakeVersion5Tail(const FCadenceVDFrameInfo& Info)
	{
		TArray<uint8> Tail;
		FMemoryWriter Writer(Tail);
		FCadenceVDFrameInfo Copy = Info;
		Writer << Copy.ResimSpreadSlice;
		Writer << Copy.ResimSpreadSlicesAllowed;
		return Tail;
	}

	static void TestFieldsEqual(FAutomationTestBase& Test, const TCHAR* What, const FCadenceVDFrameInfo& Read, const FCadenceVDFrameInfo& Written)
	{
		Test.TestEqual(FString::Printf(TEXT("%s: HasValidData"), What), Read.HasValidData(), Written.HasValidData());
		Test.TestEqual(FString::Printf(TEXT("%s: SolverID"), What), Read.SolverID, Written.SolverID);
		Test.TestEqual(FString::Printf(TEXT("%s: EncodedStamp"), What), Read.EncodedStamp, Written.EncodedStamp);
		Test.TestEqual(FString::Printf(TEXT("%s: Step"), What), Read.Step, Written.Step);
		Test.TestEqual(FString::Printf(TEXT("%s: SubStepFraction"), What), Read.SubStepFraction, Written.SubStepFraction);
		Test.TestEqual(FString::Printf(TEXT("%s: CarrySeconds"), What), Read.CarrySeconds, Written.CarrySeconds);
		Test.TestEqual(FString::Printf(TEXT("%s: StepSeconds"), What), Read.StepSeconds, Written.StepSeconds);
		Test.TestEqual(FString::Printf(TEXT("%s: PhysicsStepsDispatched"), What), Read.PhysicsStepsDispatched, Written.PhysicsStepsDispatched);
		Test.TestEqual(FString::Printf(TEXT("%s: FrameDt"), What), Read.FrameDt, Written.FrameDt);
		Test.TestEqual(FString::Printf(TEXT("%s: TimeSeconds"), What), Read.TimeSeconds, Written.TimeSeconds);
		Test.TestEqual(FString::Printf(TEXT("%s: bResimulated"), What), Read.bResimulated, Written.bResimulated);
		Test.TestEqual(FString::Printf(TEXT("%s: RewindSlotStamp"), What), Read.RewindSlotStamp, Written.RewindSlotStamp);
		Test.TestEqual(FString::Printf(TEXT("%s: ResimKind"), What), Read.ResimKind, Written.ResimKind);
		Test.TestEqual(FString::Printf(TEXT("%s: ResimMode"), What), Read.ResimMode, Written.ResimMode);
		Test.TestEqual(FString::Printf(TEXT("%s: CompareResult"), What), Read.CompareResult, Written.CompareResult);
		Test.TestEqual(FString::Printf(TEXT("%s: CadenceFrameNumber"), What), Read.CadenceFrameNumber, Written.CadenceFrameNumber);
		Test.TestEqual(FString::Printf(TEXT("%s: ResultsLagSteps"), What), Read.ResultsLagSteps, Written.ResultsLagSteps);
		Test.TestEqual(FString::Printf(TEXT("%s: ResultsStep"), What), Read.ResultsStep, Written.ResultsStep);
		Test.TestEqual(FString::Printf(TEXT("%s: ResultsAlpha"), What), Read.ResultsAlpha, Written.ResultsAlpha);
		Test.TestEqual(FString::Printf(TEXT("%s: ResultsTimeSeconds"), What), Read.ResultsTimeSeconds, Written.ResultsTimeSeconds);
		Test.TestEqual(FString::Printf(TEXT("%s: StampFractionBits"), What), Read.StampFractionBits, Written.StampFractionBits);
		Test.TestEqual(FString::Printf(TEXT("%s: FrameEndStamp"), What), Read.FrameEndStamp, Written.FrameEndStamp);
		Test.TestEqual(FString::Printf(TEXT("%s: ClockEndStamp"), What), Read.ClockEndStamp, Written.ClockEndStamp);
		Test.TestEqual(FString::Printf(TEXT("%s: bFrameEndStampMatched"), What), Read.bFrameEndStampMatched, Written.bFrameEndStampMatched);
		Test.TestEqual(FString::Printf(TEXT("%s: HandlerDeltaSeconds"), What), Read.HandlerDeltaSeconds, Written.HandlerDeltaSeconds);
		Test.TestEqual(FString::Printf(TEXT("%s: bResimSkipped"), What), Read.bResimSkipped, Written.bResimSkipped);
		Test.TestEqual(FString::Printf(TEXT("%s: MaxSlotCorrectionCm"), What), Read.MaxSlotCorrectionCm, Written.MaxSlotCorrectionCm);
		Test.TestEqual(FString::Printf(TEXT("%s: MaxSlotCorrectionObject"), What), Read.MaxSlotCorrectionObject, Written.MaxSlotCorrectionObject);
		Test.TestEqual(FString::Printf(TEXT("%s: ResimSpreadSlice"), What), Read.ResimSpreadSlice, Written.ResimSpreadSlice);
		Test.TestEqual(FString::Printf(TEXT("%s: ResimSpreadSlicesAllowed"), What), Read.ResimSpreadSlicesAllowed, Written.ResimSpreadSlicesAllowed);
	}

	/** The leading int32 Serialize writes before the fields. */
	static void OverwriteVersion(TArray<uint8>& Bytes, int32 Version)
	{
		check(Bytes.Num() >= static_cast<int32>(sizeof(int32)));
		FMemory::Memcpy(Bytes.GetData(), &Version, sizeof(int32));
	}

	/** Where Serialize writes SubStepFraction: the first byte that differs between two infos whose fractions' first bytes differ. */
	static int32 FindSubStepFractionOffset()
	{
		const uint32 FractionBitsA = 1;
		const uint32 FractionBitsB = 2;
		TArray<uint8> BytesA;
		TArray<uint8> BytesB;
		FCadenceVDFrameInfo Info = MakeDistinctFrameInfo();
		FMemory::Memcpy(&Info.SubStepFraction, &FractionBitsA, sizeof(float));
		{
			FMemoryWriter Writer(BytesA);
			Info.Serialize(Writer);
		}
		FMemory::Memcpy(&Info.SubStepFraction, &FractionBitsB, sizeof(float));
		{
			FMemoryWriter Writer(BytesB);
			Info.Serialize(Writer);
		}
		check(BytesA.Num() == BytesB.Num());
		for (int32 ByteIndex = 0; ByteIndex < BytesA.Num(); ++ByteIndex)
		{
			if (BytesA[ByteIndex] != BytesB[ByteIndex])
			{
				return ByteIndex;
			}
		}
		return INDEX_NONE;
	}

	/**
	 * The payload a version 1 or 2 writer made for Info: the current layout with SubStepFraction as the uint16 it was, in 65536ths, where the
	 * version 3 float is, without the version 4 fields nor the four trailing Results fields version 3 appended, and version 1 without
	 * CadenceFrameNumber before them.
	 */
	static TArray<uint8> MakeLegacyBytes(const FCadenceVDFrameInfo& Info, int32 Version, uint16 SubStepFraction65536ths)
	{
		check(Version == 1 || Version == 2);
		TArray<uint8> Bytes;
		{
			FMemoryWriter Writer(Bytes);
			FCadenceVDFrameInfo Copy = Info;
			Copy.Serialize(Writer);
		}
		const int32 FractionOffset = FindSubStepFractionOffset();
		check(FractionOffset != INDEX_NONE);
		Bytes.RemoveAt(FractionOffset, static_cast<int32>(sizeof(float)), EAllowShrinking::No);
		Bytes.InsertUninitialized(FractionOffset, static_cast<int32>(sizeof(uint16)));
		FMemory::Memcpy(Bytes.GetData() + FractionOffset, &SubStepFraction65536ths, sizeof(uint16));
		Bytes.SetNum(Bytes.Num() - MakeVersion5Tail(Info).Num() - MakeVersion4Tail(Info).Num() - static_cast<int32>(sizeof(float) + sizeof(int64) + sizeof(float) + sizeof(double)));
		if (Version == 1)
		{
			Bytes.SetNum(Bytes.Num() - static_cast<int32>(sizeof(uint64)));
		}
		OverwriteVersion(Bytes, Version);
		return Bytes;
	}
}

/** FCadenceVDFrameInfo::Serialize alone, no trace or viewer: the half of the CVD path a test can reach. ApplicationContextMask so it also runs in game and commandlet. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoTest, "Cadence.Unit.VD.FrameInfoSerialize",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		TestTrue(TEXT("the frame info writes"), Written.Serialize(Writer));
	}

	{
		FCadenceVDFrameInfo Read;
		FMemoryReader Reader(Bytes);
		TestTrue(TEXT("its bytes read back"), Read.Serialize(Reader));
		TestEqual(TEXT("and the read consumes every byte written"), Reader.Tell(), static_cast<int64>(Bytes.Num()));
		TestFieldsEqual(*this, TEXT("round trip"), Read, Written);
	}

	/** A newer writer appends fields after the ones this version knows and bumps the version; this reader must still read its prefix. */
	{
		TArray<uint8> NewerBytes = Bytes;
		OverwriteVersion(NewerBytes, 6);
		const int32 KnownSize = NewerBytes.Num();
		{
			FMemoryWriter Appender(NewerBytes, /*bIsPersistent*/ false, /*bSetOffset*/ true);
			int64 AppendedField = 0x1234567890ABCDEF;
			float AppendedFloat = 2.5f;
			Appender << AppendedField << AppendedFloat;
		}

		FCadenceVDFrameInfo Read;
		FMemoryReader Reader(NewerBytes);
		TestTrue(TEXT("a newer version with trailing fields reads"), Read.Serialize(Reader));
		TestEqual(TEXT("and stops after the fields it knows"), Reader.Tell(), static_cast<int64>(KnownSize));
		TestFieldsEqual(*this, TEXT("newer version"), Read, Written);
	}

	/** Version 0 was never written: such a payload is corrupt and must not be taken as a frame info. */
	{
		TArray<uint8> InvalidBytes = Bytes;
		OverwriteVersion(InvalidBytes, 0);

		FCadenceVDFrameInfo Read;
		FMemoryReader Reader(InvalidBytes);
		TestFalse(TEXT("a version below 1 is refused"), Read.Serialize(Reader));
		TestTrue(TEXT("and leaves the archive in error"), Reader.IsError());
		TestFalse(TEXT("and the info invalid"), Read.HasValidData());
	}

	return true;
}

/**
 * A version 1 payload, as recordings made before CadenceFrameNumber was appended hold: it reads, with that field at its default and
 * SubStepFraction converted from its 65536ths.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoV1ReadsTest, "Cadence.Unit.VD.FrameInfoV1Reads",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoV1ReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		TestTrue(TEXT("the frame info writes"), Written.Serialize(Writer));
	}

	/** Version 1 wrote every field up to CompareResult, SubStepFraction as the 6-bit fraction widened to 65536ths. */
	const TArray<uint8> V1Bytes = MakeLegacyBytes(Written, 1, 17 << 10);

	FCadenceVDFrameInfo Read;
	FMemoryReader Reader(V1Bytes);
	TestTrue(TEXT("a version 1 payload reads"), Read.Serialize(Reader));
	TestEqual(TEXT("and the read consumes every byte it holds"), Reader.Tell(), static_cast<int64>(V1Bytes.Num()));
	TestEqual(TEXT("and leaves CadenceFrameNumber at its default"), Read.CadenceFrameNumber, FCadenceVDFrameInfo().CadenceFrameNumber);
	TestEqual(TEXT("and converts SubStepFraction from 65536ths"), Read.SubStepFraction, 17.0f / 64.0f);

	Written.CadenceFrameNumber = FCadenceVDFrameInfo().CadenceFrameNumber;
	Written.ResultsLagSteps = FCadenceVDFrameInfo().ResultsLagSteps;
	Written.ResultsStep = FCadenceVDFrameInfo().ResultsStep;
	Written.ResultsAlpha = FCadenceVDFrameInfo().ResultsAlpha;
	Written.ResultsTimeSeconds = FCadenceVDFrameInfo().ResultsTimeSeconds;
	ResetVersion4Fields(Written);
	TestFieldsEqual(*this, TEXT("version 1"), Read, Written);
	return true;
}

/** A version 2 payload, as recordings made before SubStepFraction became a float hold: it reads, with SubStepFraction converted from its uint16 in 65536ths. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoV2ReadsTest, "Cadence.Unit.VD.FrameInfoV2Reads",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoV2ReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	const FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	const TArray<uint8> V2Bytes = MakeLegacyBytes(Written, 2, 49152);

	FCadenceVDFrameInfo Read;
	FMemoryReader Reader(V2Bytes);
	TestTrue(TEXT("a version 2 payload reads"), Read.Serialize(Reader));
	TestEqual(TEXT("and the read consumes every byte it holds"), Reader.Tell(), static_cast<int64>(V2Bytes.Num()));
	TestEqual(TEXT("and converts SubStepFraction from 65536ths"), Read.SubStepFraction, 0.75f);
	TestEqual(TEXT("and reads CadenceFrameNumber"), Read.CadenceFrameNumber, Written.CadenceFrameNumber);

	TestEqual(TEXT("and leaves ResultsStep INDEX_NONE"), Read.ResultsStep, static_cast<int64>(INDEX_NONE));
	TestEqual(TEXT("and ResultsLagSteps 0"), Read.ResultsLagSteps, 0.0f);
	TestEqual(TEXT("and ResultsAlpha 0"), Read.ResultsAlpha, 0.0f);
	TestEqual(TEXT("and ResultsTimeSeconds 0"), Read.ResultsTimeSeconds, 0.0);

	FCadenceVDFrameInfo Expected = Written;
	Expected.SubStepFraction = 0.75f;
	Expected.ResultsLagSteps = 0.0f;
	Expected.ResultsStep = INDEX_NONE;
	Expected.ResultsAlpha = 0.0f;
	Expected.ResultsTimeSeconds = 0.0;
	ResetVersion4Fields(Expected);
	TestFieldsEqual(*this, TEXT("version 2"), Read, Expected);
	return true;
}

/**
 * Version 4 appends the stamp's fraction width, the frame-end stamps, the handler delta, the resim skip and the rewind-slot correction after
 * the version 3 fields: every one non-default round trips, in that order, ahead of what later versions appended.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoV4RoundTripTest, "Cadence.Unit.VD.FrameInfoV4RoundTrip",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoV4RoundTripTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	TestEqual(TEXT("the distinct info has a non-default StampFractionBits"), Written.StampFractionBits, 8);
	TestEqual(TEXT("and FrameEndStamp"), Written.FrameEndStamp, int64(0x1234));
	TestEqual(TEXT("and ClockEndStamp"), Written.ClockEndStamp, int64(0x1234));
	TestTrue(TEXT("and bFrameEndStampMatched"), Written.bFrameEndStampMatched);
	TestEqual(TEXT("and HandlerDeltaSeconds"), Written.HandlerDeltaSeconds, 0.0333f);
	TestTrue(TEXT("and bResimSkipped"), Written.bResimSkipped);
	TestEqual(TEXT("and MaxSlotCorrectionCm"), Written.MaxSlotCorrectionCm, 7.5f);
	TestEqual(TEXT("and MaxSlotCorrectionObject"), Written.MaxSlotCorrectionObject, FString(TEXT("Barrier")));

	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		TestTrue(TEXT("the frame info writes"), Written.Serialize(Writer));
	}

	int32 WrittenVersion = 0;
	FMemory::Memcpy(&WrittenVersion, Bytes.GetData(), sizeof(int32));
	TestEqual(TEXT("at version 5"), WrittenVersion, 5);

	const TArray<uint8> Tail = MakeVersion4Tail(Written);
	const int32 LaterTailNum = MakeVersion5Tail(Written).Num();
	TestTrue(TEXT("the payload is longer than the version 4 fields and what later versions appended"), Bytes.Num() > Tail.Num() + LaterTailNum);
	if (Bytes.Num() > Tail.Num() + LaterTailNum)
	{
		TestEqual(TEXT("and holds the version 4 fields in declaration order, before what later versions appended"),
			FMemory::Memcmp(Bytes.GetData() + (Bytes.Num() - LaterTailNum - Tail.Num()), Tail.GetData(), Tail.Num()), 0);
	}

	FCadenceVDFrameInfo Read;
	FMemoryReader Reader(Bytes);
	TestTrue(TEXT("its bytes read back"), Read.Serialize(Reader));
	TestEqual(TEXT("and the read consumes every byte written"), Reader.Tell(), static_cast<int64>(Bytes.Num()));
	TestFieldsEqual(*this, TEXT("version 4 round trip"), Read, Written);
	return true;
}

/** A version 3 payload, as recordings made before the version 4 fields hold: it reads, with those fields at their defaults. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoV3ReadsTest, "Cadence.Unit.VD.FrameInfoV3Reads",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoV3ReadsTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	const FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	TArray<uint8> V3Bytes;
	{
		FMemoryWriter Writer(V3Bytes);
		FCadenceVDFrameInfo Copy = Written;
		Copy.Serialize(Writer);
	}
	V3Bytes.SetNum(V3Bytes.Num() - MakeVersion5Tail(Written).Num() - MakeVersion4Tail(Written).Num());
	OverwriteVersion(V3Bytes, 3);

	FCadenceVDFrameInfo Read;
	FMemoryReader Reader(V3Bytes);
	TestTrue(TEXT("a version 3 payload reads"), Read.Serialize(Reader));
	TestEqual(TEXT("and the read consumes every byte it holds"), Reader.Tell(), static_cast<int64>(V3Bytes.Num()));
	TestEqual(TEXT("and keeps a version 3 field"), Read.ResultsTimeSeconds, Written.ResultsTimeSeconds);
	TestEqual(TEXT("and leaves StampFractionBits at 6"), Read.StampFractionBits, 6);
	TestEqual(TEXT("FrameEndStamp INDEX_NONE"), Read.FrameEndStamp, static_cast<int64>(INDEX_NONE));
	TestEqual(TEXT("ClockEndStamp INDEX_NONE"), Read.ClockEndStamp, static_cast<int64>(INDEX_NONE));
	TestFalse(TEXT("bFrameEndStampMatched false"), Read.bFrameEndStampMatched);
	TestEqual(TEXT("HandlerDeltaSeconds 0"), Read.HandlerDeltaSeconds, 0.0f);
	TestFalse(TEXT("bResimSkipped false"), Read.bResimSkipped);
	TestEqual(TEXT("MaxSlotCorrectionCm 0"), Read.MaxSlotCorrectionCm, 0.0f);
	TestTrue(TEXT("and MaxSlotCorrectionObject empty"), Read.MaxSlotCorrectionObject.IsEmpty());

	FCadenceVDFrameInfo Expected = Written;
	ResetVersion4Fields(Expected);
	TestFieldsEqual(*this, TEXT("version 3"), Read, Expected);
	return true;
}

/** Version 5 appends the ResimSpread slice fields: the payload ends with them, and a version 4 payload, as recordings made before them hold, reads with both at 0. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoV5Test, "Cadence.Unit.VD.FrameInfoV5",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoV5Test::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD::Test;

	const FCadenceVDFrameInfo Written = MakeDistinctFrameInfo();
	TestEqual(TEXT("the distinct info has a non-default ResimSpreadSlice"), Written.ResimSpreadSlice, 2);
	TestEqual(TEXT("and ResimSpreadSlicesAllowed"), Written.ResimSpreadSlicesAllowed, 6);

	TArray<uint8> Bytes;
	{
		FMemoryWriter Writer(Bytes);
		FCadenceVDFrameInfo Copy = Written;
		TestTrue(TEXT("the frame info writes"), Copy.Serialize(Writer));
	}
	const TArray<uint8> Tail = MakeVersion5Tail(Written);
	if (!TestTrue(TEXT("the payload is longer than the version 5 fields alone"), Bytes.Num() > Tail.Num()))
	{
		return true;
	}
	TestEqual(TEXT("and ends with the version 5 fields in declaration order"), FMemory::Memcmp(Bytes.GetData() + (Bytes.Num() - Tail.Num()), Tail.GetData(), Tail.Num()), 0);

	TArray<uint8> V4Bytes = Bytes;
	V4Bytes.SetNum(V4Bytes.Num() - Tail.Num());
	OverwriteVersion(V4Bytes, 4);

	/** Read into an info that holds the version 5 values, so it is the read that puts them at 0. */
	FCadenceVDFrameInfo Read = Written;
	FMemoryReader Reader(V4Bytes);
	TestTrue(TEXT("a version 4 payload reads"), Read.Serialize(Reader));
	TestEqual(TEXT("and the read consumes every byte it holds"), Reader.Tell(), static_cast<int64>(V4Bytes.Num()));
	TestEqual(TEXT("and keeps a version 4 field"), Read.MaxSlotCorrectionObject, Written.MaxSlotCorrectionObject);
	TestEqual(TEXT("and leaves ResimSpreadSlice at 0"), Read.ResimSpreadSlice, 0);
	TestEqual(TEXT("and ResimSpreadSlicesAllowed at 0"), Read.ResimSpreadSlicesAllowed, 0);

	FCadenceVDFrameInfo Expected = Written;
	ResetVersion5Fields(Expected);
	TestFieldsEqual(*this, TEXT("version 4"), Read, Expected);
	return true;
}

/** SetFrameEnd records the predicted and the read stamp and whether they agree; a frame that never set them has neither. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoSetFrameEndTest, "Cadence.Unit.VD.FrameInfoSetFrameEnd",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoSetFrameEndTest::RunTest(const FString& Parameters)
{
	{
		FCadenceVDFrameInfo Info;
		Info.SetFrameEnd(5, 5);
		TestEqual(TEXT("the frame-end stamp is kept"), Info.FrameEndStamp, int64(5));
		TestEqual(TEXT("and the clock's"), Info.ClockEndStamp, int64(5));
		TestTrue(TEXT("equal stamps match"), Info.bFrameEndStampMatched);
	}
	{
		FCadenceVDFrameInfo Info;
		Info.SetFrameEnd(5, 6);
		TestEqual(TEXT("a mismatched frame-end stamp is kept"), Info.FrameEndStamp, int64(5));
		TestEqual(TEXT("and the clock's"), Info.ClockEndStamp, int64(6));
		TestFalse(TEXT("different stamps do not match"), Info.bFrameEndStampMatched);
	}
	{
		const FCadenceVDFrameInfo Info;
		TestEqual(TEXT("a default info has no frame-end stamp"), Info.FrameEndStamp, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("no clock stamp"), Info.ClockEndStamp, static_cast<int64>(INDEX_NONE));
		TestFalse(TEXT("and no match"), Info.bFrameEndStampMatched);
	}
	return true;
}

/**
 * SetResultsState: the state the frame drew, from the clock read after its tick. At the default lag of 2 the results step is two behind the
 * stamp's when the frame dispatched no step and one behind when it dispatched one, and the alpha is the position within it.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoSetResultsStateTest, "Cadence.Unit.VD.FrameInfoSetResultsState",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoSetResultsStateTest::RunTest(const FString& Parameters)
{
	constexpr double StepSeconds = 1.0 / 30.0;
	constexpr int64 Step = 1234;

	{
		/** Stamp fraction 0.1875, then a frame of half a step: no step dispatched, 0.6875 of a step banked. */
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(Step, 0.1875));
		Info.PhysicsStepsDispatched = 0;
		Info.SetResultsState(41.0, 0.6875 * StepSeconds, StepSeconds, true, 2.0f);
		TestEqual(TEXT("interpolated: the lag is the multiplier"), Info.ResultsLagSteps, 2.0f);
		TestEqual(TEXT("a frame that dispatched nothing displays Step - 2"), Info.ResultsStep, Step - 2);
		TestEqual(TEXT("at the banked position"), Info.ResultsAlpha, 0.6875f, 1.e-5f);
		TestEqual(TEXT("the raw results time is kept"), Info.ResultsTimeSeconds, 41.0);
	}
	{
		/** Stamp fraction 0.75, then a frame of half a step: a step dispatched, a quarter of a step banked. */
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(Step, 0.75));
		Info.PhysicsStepsDispatched = 1;
		Info.SetResultsState(41.0, 0.25 * StepSeconds, StepSeconds, true, 2.0f);
		TestEqual(TEXT("a frame that dispatched a step displays Step - 1"), Info.ResultsStep, Step - 1);
		TestEqual(TEXT("at the banked position"), Info.ResultsAlpha, 0.25f, 1.e-5f);
	}
	{
		/** The position is the raw carry less the lag, not the stamp's 1/64 fraction: 0.3 - 1.5 is -1.2, in the step two before. */
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(Step, 0.25));
		Info.SetResultsState(41.0, 0.3 * StepSeconds, StepSeconds, true, 1.5f);
		TestEqual(TEXT("an off-grid carry with lag 1.5 floors to Step - 2"), Info.ResultsStep, Step - 2);
		TestEqual(TEXT("with the rest of the step as alpha"), Info.ResultsAlpha, 0.8f, 1.e-5f);
		TestEqual(TEXT("and the lag 1.5"), Info.ResultsLagSteps, 1.5f);
	}
	{
		/** A position a rounding error under a step boundary stays on the boundary's step. */
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(Step, 0.0));
		Info.SetResultsState(41.0, (2.0 - 1.e-12) * StepSeconds, StepSeconds, true, 2.0f);
		TestEqual(TEXT("on a boundary the results step is the stamp's"), Info.ResultsStep, Step);
		TestEqual(TEXT("with alpha 0"), Info.ResultsAlpha, 0.0f, 1.e-5f);
	}
	{
		/** Fixed Tick: one step per sub-tick, results not interpolated, so the frame displays the step it dispatched. */
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(Step, 0.0));
		Info.PhysicsStepsDispatched = 1;
		Info.SetResultsState(41.0, 0.0, StepSeconds, false, 2.0f);
		TestEqual(TEXT("not interpolated: no lag"), Info.ResultsLagSteps, 0.0f);
		TestEqual(TEXT("a sub-tick that dispatched its step displays Step"), Info.ResultsStep, Step);
		TestEqual(TEXT("with alpha 0"), Info.ResultsAlpha, 0.0f);

		Info.PhysicsStepsDispatched = 0;
		Info.SetResultsState(41.0, 0.0, StepSeconds, false, 2.0f);
		TestEqual(TEXT("one that dispatched nothing displays the latest completed step, Step - 1"), Info.ResultsStep, Step - 1);
	}
	{
		FCadenceVDFrameInfo Info;
		Info.SetStamp(INDEX_NONE);
		Info.SetResultsState(5.0, 0.0, StepSeconds, true, 2.0f);
		TestEqual(TEXT("without a stamp the results step is INDEX_NONE"), Info.ResultsStep, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("the alpha 0"), Info.ResultsAlpha, 0.0f);
		TestEqual(TEXT("and the raw results time still kept"), Info.ResultsTimeSeconds, 5.0);
	}
	return true;
}

/** SetStamp decodes a stamp through UCadenceSubsystem::DecodeStamp: the step, and the fraction of the next step in 0..1. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoSetStampTest, "Cadence.Unit.VD.FrameInfoSetStamp",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoSetStampTest::RunTest(const FString& Parameters)
{
	{
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(1234, 0.1875));
		/** The fraction field is GetStampFractionBits() wide (a cvar latched per process), so 0.1875 is 12 of 64 bits-6 and 48 of 256 at the default 8. */
		const int32 FractionBits = UCadenceSubsystem::GetStampFractionBits();
		TestEqual(TEXT("a stamp is kept in full"), Info.EncodedStamp, (int64(1234) << FractionBits) | FMath::RoundToInt64(0.1875 * static_cast<double>(int64(1) << FractionBits)));
		TestEqual(TEXT("its step is decoded"), Info.Step, int64(1234));
		TestEqual(TEXT("and its fraction is 0.1875"), Info.SubStepFraction, 0.1875f, 1.e-6f);
	}
	{
		FCadenceVDFrameInfo Info;
		Info.SetStamp(UCadenceSubsystem::EncodeStamp(77, 0.0));
		TestEqual(TEXT("a stamp on a step boundary has step 77"), Info.Step, int64(77));
		TestEqual(TEXT("and fraction 0"), Info.SubStepFraction, 0.0f);
	}
	{
		FCadenceVDFrameInfo Info;
		Info.SetStamp(INDEX_NONE);
		TestEqual(TEXT("no stamp is kept as INDEX_NONE"), Info.EncodedStamp, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("with no step"), Info.Step, static_cast<int64>(INDEX_NONE));
		TestEqual(TEXT("and fraction 0"), Info.SubStepFraction, 0.0f);
	}
	return true;
}

/** SetStamp decodes with the fraction width latched when the frame is recorded, and records that width, so the viewer can decode the frame's stamps. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameInfoSetStampLatchedBitsTest, "Cadence.Unit.VD.FrameInfoSetStampLatchedBits",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameInfoSetStampLatchedBitsTest::RunTest(const FString& Parameters)
{
	/** The latched width is read, not set: it is one per process. A stamp half way through step 17 is that step and half a step at any width. */
	const int32 FractionBits = UCadenceSubsystem::GetStampFractionBits();
	FCadenceVDFrameInfo Info;
	Info.SetStamp((int64(17) << FractionBits) | (int64(1) << (FractionBits - 1)));
	TestEqual(TEXT("the stamp's step is decoded with the latched width"), Info.Step, int64(17));
	TestEqual(TEXT("and its fraction is a half"), Info.SubStepFraction, 0.5f);
	TestEqual(TEXT("and the width is recorded"), Info.StampFractionBits, FractionBits);
	return true;
}

#if WITH_CHAOS_VISUAL_DEBUGGER

#include "Cadence/CadenceStateCacheSubsystem.h"
#include "Cadence/CadenceSubsystem.h"
#include "Cadence/CadenceVisualDebuggerPrivate.h"
#include "InputAction.h"
#include "UObject/Package.h"
#include "UObject/UObjectGlobals.h"

/** The game-thread track's frame number is the stamp's step, the physics solver frame number the viewer's NetworkTick sync compares it with. Stamps are built with UCadenceSubsystem::EncodeStamp. */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDFrameNumberFromStampTest, "Cadence.Unit.VD.FrameNumberFromStamp",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDFrameNumberFromStampTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	TestEqual(TEXT("a stamp's frame number is its step, whatever its fraction"), FrameNumberFromStamp(UCadenceSubsystem::EncodeStamp(1234, 0.5)), 1234);
	TestEqual(TEXT("step 0 with no fraction is frame 0"), FrameNumberFromStamp(UCadenceSubsystem::EncodeStamp(0, 0.0)), 0);
	TestEqual(TEXT("the last step that fits int32 is kept"), FrameNumberFromStamp(UCadenceSubsystem::EncodeStamp(MAX_int32, 0.0)), MAX_int32);
	TestEqual(TEXT("no stamp has no frame number"), FrameNumberFromStamp(INDEX_NONE), INDEX_NONE);
	TestEqual(TEXT("a negative stamp has none"), FrameNumberFromStamp(int64(-64)), INDEX_NONE);
	TestEqual(TEXT("a step past int32 has none"), FrameNumberFromStamp((static_cast<int64>(MAX_int32) + 1) << UCadenceSubsystem::GetStampFractionBits()), INDEX_NONE);
	return true;
}

/**
 * An alignment-step frame's correction at the rewind slot is the largest distance between an object's predicted state at the slot and its aligned
 * server state, named after that object; an object with only one of the two has nothing to compare and is left out.
 */
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FCadenceVDMaxSlotCorrectionTest, "Cadence.Unit.VD.MaxSlotCorrection",
	EAutomationTestFlags_ApplicationContextMask | EAutomationTestFlags::EngineFilter)

bool FCadenceVDMaxSlotCorrectionTest::RunTest(const FString& Parameters)
{
	using namespace UE::Cadence::VD;

	UPackage* const Outer = GetTransientPackage();
	UObject* const Near = NewObject<UInputAction>(Outer, MakeUniqueObjectName(Outer, UInputAction::StaticClass(), TEXT("CadenceVDSlotCorrectionNear")), RF_Transient);
	UObject* const Far = NewObject<UInputAction>(Outer, MakeUniqueObjectName(Outer, UInputAction::StaticClass(), TEXT("CadenceVDSlotCorrectionFar")), RF_Transient);
	UObject* const Late = NewObject<UInputAction>(Outer, MakeUniqueObjectName(Outer, UInputAction::StaticClass(), TEXT("CadenceVDSlotCorrectionLate")), RF_Transient);

	auto MakeTracked = [](UObject* Object, const FVector& X)
	{
		FCadenceTrackedState Tracked;
		Tracked.Object = Object;
		Tracked.State.X = X;
		return Tracked;
	};

	{
		TArray<FCadenceTrackedState> Predicted;
		Predicted.Add(MakeTracked(Near, FVector(100.0, 0.0, 0.0)));
		Predicted.Add(MakeTracked(Far, FVector(0.0, 200.0, 0.0)));

		/** Aligned lists them in another order, and adds an object that had no prediction to compare with, which is furthest of all. */
		TArray<FCadenceTrackedState> Aligned;
		Aligned.Add(MakeTracked(Late, FVector(1000.0, 0.0, 0.0)));
		Aligned.Add(MakeTracked(Far, FVector(0.0, 212.0, 0.0)));
		Aligned.Add(MakeTracked(Near, FVector(103.0, 0.0, 0.0)));

		FString ObjectName = TEXT("stale");
		TestEqual(TEXT("the largest distance of an object with both states is the correction"), MaxSlotCorrection(Predicted, Aligned, ObjectName), 12.0f);
		TestEqual(TEXT("and names the object that moved it"), ObjectName, Far->GetName());
	}

	{
		FString ObjectName = TEXT("stale");
		TestEqual(TEXT("no states read is no correction"), MaxSlotCorrection(TArray<FCadenceTrackedState>(), TArray<FCadenceTrackedState>(), ObjectName), 0.0f);
		TestTrue(TEXT("and no object"), ObjectName.IsEmpty());
	}

	{
		/** The slot held no prediction under the server's state: nothing to compare with. */
		TArray<FCadenceTrackedState> Aligned;
		Aligned.Add(MakeTracked(Near, FVector(500.0, 0.0, 0.0)));
		FString ObjectName = TEXT("stale");
		TestEqual(TEXT("an object with only an aligned state is no correction"), MaxSlotCorrection(TArray<FCadenceTrackedState>(), Aligned, ObjectName), 0.0f);
		TestTrue(TEXT("and names no object"), ObjectName.IsEmpty());
	}
	return true;
}

#endif // WITH_CHAOS_VISUAL_DEBUGGER

#endif // WITH_DEV_AUTOMATION_TESTS
